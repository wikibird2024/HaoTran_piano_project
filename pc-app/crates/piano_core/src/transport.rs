//! USB serial and BLE, both turned into the same pair of byte channels, so
//! the client does not care which one it runs on.

use std::io::{Read, Write};
use std::time::Duration;

use anyhow::{anyhow, Context, Result};
use btleplug::api::{Central, CharPropFlags, Manager as _, Peripheral as _, ScanFilter, WriteType};
use btleplug::platform::{Manager, Peripheral};
use futures::StreamExt;
use tokio::sync::mpsc;
use uuid::Uuid;

/// USB IDs of the piano (firmware `link_usb.c`).
pub const PIANO_USB_VENDOR_ID: u16 = 0x303A;
pub const PIANO_USB_PRODUCT_ID: u16 = 0x8164;
/// Piano64 link service and characteristics (firmware `link_ble.c`).
pub const LINK_SERVICE_UUID: Uuid = Uuid::from_u128(0x6E2A0001_5049_414E_4F36_342D4C494E4B);
pub const LINK_RX_UUID: Uuid = Uuid::from_u128(0x6E2A0002_5049_414E_4F36_342D4C494E4B);
pub const LINK_TX_UUID: Uuid = Uuid::from_u128(0x6E2A0003_5049_414E_4F36_342D4C494E4B);

const SERIAL_BAUD: u32 = 115_200; /* USB CDC ignores it */
const SERIAL_READ_TIMEOUT: Duration = Duration::from_millis(50);
const CHANNEL_DEPTH: usize = 256;
const READ_CHUNK_BYTES: usize = 1024;
/// Safe for any BLE MTU BlueZ / Windows may pick; the frame end mark rejoins pieces.
const BLE_WRITE_PIECE_BYTES: usize = 180;
const BLE_CONNECT_TIMEOUT: Duration = Duration::from_secs(10);

#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize)]
pub enum TransportKind {
    UsbSerial,
    Ble,
}

/// Bytes to the piano go into `to_piano`; bytes from it come out of `from_piano`.
/// Dropping the link closes it.
pub struct TransportLink {
    pub kind: TransportKind,
    pub to_piano: mpsc::Sender<Vec<u8>>,
    pub from_piano: mpsc::Receiver<Vec<u8>>,
}

#[derive(Debug, Clone, serde::Serialize)]
pub struct SerialPortEntry {
    pub path: String,
    pub description: String,
    /// Native USB port running Piano64 firmware.
    pub is_piano: bool,
    /// A USB-UART bridge (the DevKit "UART" port): use it for rescue flash.
    pub is_uart_bridge: bool,
}

pub fn list_serial_ports() -> Vec<SerialPortEntry> {
    let Ok(ports) = serialport::available_ports() else {
        return Vec::new();
    };
    ports
        .into_iter()
        .filter_map(|port| match port.port_type {
            serialport::SerialPortType::UsbPort(usb) => Some(SerialPortEntry {
                description: format!(
                    "{} {} ({:04x}:{:04x})",
                    usb.manufacturer.clone().unwrap_or_default(),
                    usb.product.clone().unwrap_or_default(),
                    usb.vid,
                    usb.pid
                ),
                is_piano: usb.vid == PIANO_USB_VENDOR_ID && usb.pid == PIANO_USB_PRODUCT_ID,
                is_uart_bridge: usb.vid != PIANO_USB_VENDOR_ID,
                path: port.port_name,
            }),
            _ => None,
        })
        .collect()
}

/// A pseudo terminal (the fake piano, `tools/fake_piano.py`) has no modem
/// lines, so setting DTR there fails with ENOTTY. Real ports still need it.
pub(crate) fn is_pty(path: &str) -> bool {
    std::fs::canonicalize(path).is_ok_and(|real_path| real_path.starts_with("/dev/pts/"))
}

/// Opens the piano's USB serial port. DTR on tells the firmware a PC is there.
pub fn open_serial(path: &str) -> Result<TransportLink> {
    let mut port = serialport::new(path, SERIAL_BAUD)
        .timeout(SERIAL_READ_TIMEOUT)
        .open()
        .with_context(|| format!("cannot open {path}"))?;
    if !is_pty(path) {
        port.write_data_terminal_ready(true)?;
    }
    let mut writer = port.try_clone()?;
    let mut reader = port;

    let (to_piano, mut outgoing) = mpsc::channel::<Vec<u8>>(CHANNEL_DEPTH);
    let (incoming, from_piano) = mpsc::channel::<Vec<u8>>(CHANNEL_DEPTH);

    std::thread::spawn(move || {
        while let Some(bytes) = outgoing.blocking_recv() {
            if writer.write_all(&bytes).and_then(|_| writer.flush()).is_err() {
                break;
            }
        }
    });
    std::thread::spawn(move || {
        let mut chunk = [0u8; READ_CHUNK_BYTES];
        loop {
            match reader.read(&mut chunk) {
                Ok(0) => {}
                Ok(len) => {
                    if incoming.blocking_send(chunk[..len].to_vec()).is_err() {
                        break; /* client gone */
                    }
                }
                Err(error) if error.kind() == std::io::ErrorKind::TimedOut => {
                    if incoming.is_closed() {
                        break;
                    }
                }
                Err(_) => break, /* unplugged: dropping `incoming` tells the client */
            }
        }
    });
    Ok(TransportLink { kind: TransportKind::UsbSerial, to_piano, from_piano })
}

#[derive(Debug, Clone, serde::Serialize)]
pub struct BleDeviceEntry {
    pub address: String,
    pub name: String,
}

async fn first_adapter() -> Result<btleplug::platform::Adapter> {
    let manager = Manager::new().await?;
    manager
        .adapters()
        .await?
        .into_iter()
        .next()
        .ok_or_else(|| anyhow!("no Bluetooth adapter found"))
}

async fn find_pianos(scan_time: Duration) -> Result<Vec<(Peripheral, BleDeviceEntry)>> {
    let adapter = first_adapter().await?;
    adapter.start_scan(ScanFilter::default()).await?;
    tokio::time::sleep(scan_time).await;
    let _ = adapter.stop_scan().await;

    let mut found = Vec::new();
    for peripheral in adapter.peripherals().await? {
        let Ok(Some(properties)) = peripheral.properties().await else {
            continue;
        };
        let has_link = properties.services.contains(&LINK_SERVICE_UUID);
        let name = properties.local_name.clone().unwrap_or_default();
        /* The link UUID is not in the advert (only the MIDI one fits), so the name is the hint. */
        if has_link || name.contains("Piano") {
            found.push((peripheral, BleDeviceEntry { address: properties.address.to_string(), name }));
        }
    }
    Ok(found)
}

pub async fn scan_ble(scan_time: Duration) -> Result<Vec<BleDeviceEntry>> {
    Ok(find_pianos(scan_time).await?.into_iter().map(|(_, entry)| entry).collect())
}

/// Connects, subscribes to the link output and starts the byte pumps. The
/// first subscribe makes the OS ask for the 6-digit code on the piano screen.
pub async fn open_ble(address: &str, scan_time: Duration) -> Result<TransportLink> {
    let (peripheral, _) = find_pianos(scan_time)
        .await?
        .into_iter()
        .find(|(_, entry)| entry.address.eq_ignore_ascii_case(address))
        .ok_or_else(|| anyhow!("piano {address} not found"))?;

    tokio::time::timeout(BLE_CONNECT_TIMEOUT, peripheral.connect())
        .await
        .map_err(|_| anyhow!("BLE connect timed out"))??;
    peripheral.discover_services().await?;
    let characteristics = peripheral.characteristics();
    let rx = characteristics
        .iter()
        .find(|item| item.uuid == LINK_RX_UUID)
        .cloned()
        .ok_or_else(|| anyhow!("piano has no link input; old firmware?"))?;
    let tx = characteristics
        .iter()
        .find(|item| item.uuid == LINK_TX_UUID && item.properties.contains(CharPropFlags::NOTIFY))
        .cloned()
        .ok_or_else(|| anyhow!("piano has no link output; old firmware?"))?;
    peripheral.subscribe(&tx).await.context("subscribe failed: pair with the code on the piano screen")?;
    let mut notifications = peripheral.notifications().await?;

    let (to_piano, mut outgoing) = mpsc::channel::<Vec<u8>>(CHANNEL_DEPTH);
    let (incoming, from_piano) = mpsc::channel::<Vec<u8>>(CHANNEL_DEPTH);

    let writer = peripheral.clone();
    tokio::spawn(async move {
        while let Some(bytes) = outgoing.recv().await {
            for piece in bytes.chunks(BLE_WRITE_PIECE_BYTES) {
                /* With response: the PC waits for each piece, so OTA data is never dropped. */
                if writer.write(&rx, piece, WriteType::WithResponse).await.is_err() {
                    return;
                }
            }
        }
        let _ = writer.disconnect().await;
    });
    tokio::spawn(async move {
        while let Some(notification) = notifications.next().await {
            if notification.uuid == LINK_TX_UUID && incoming.send(notification.value).await.is_err() {
                break;
            }
        }
    });
    Ok(TransportLink { kind: TransportKind::Ble, to_piano, from_piano })
}
