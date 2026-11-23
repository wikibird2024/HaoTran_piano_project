//! Rescue flash through the ESP32-S3 ROM loader: works even when the
//! firmware on the piano is broken. Use the DevKit "UART" port (USB-UART
//! bridge with auto reset), or the native port after REBOOT_TO_BOOTLOADER.
//!
//! Two inputs:
//! - `build/flasher_args.json` from ESP-IDF: writes only bootloader,
//!   partition table, otadata and app, so the saved settings (NVS) stay.
//! - a merged image (`idf.py merge-bin`) at address 0: one file to hand
//!   around, but its 0xFF padding also wipes the settings.

use std::path::Path;

use anyhow::{anyhow, Context, Result};
use espflash::image_format::Segment;
use espflash::connection::{Connection, ResetAfterOperation, ResetBeforeOperation};
use espflash::flasher::Flasher;
use espflash::target::{Chip, ProgressCallbacks};
use serialport::SerialPortType;

const CONNECT_BAUD: u32 = 115_200;
const FLASH_BAUD: u32 = 921_600;
const MERGED_IMAGE_ADDRESS: u32 = 0;
const ESP_IMAGE_MAGIC: u8 = 0xE9;

struct ProgressAdapter<'a> {
    total_bytes: usize,
    on_progress: &'a mut dyn FnMut(usize, usize),
}

impl ProgressCallbacks for ProgressAdapter<'_> {
    fn init(&mut self, _address: u32, total: usize) {
        self.total_bytes = total;
        (self.on_progress)(0, total);
    }
    fn update(&mut self, current: usize) {
        (self.on_progress)(current, self.total_bytes);
    }
    fn verifying(&mut self) {}
    fn finish(&mut self, _skipped: bool) {
        (self.on_progress)(self.total_bytes, self.total_bytes);
    }
}

/// One piece of flash: address and bytes.
pub struct FlashPart {
    pub address: u32,
    pub bytes: Vec<u8>,
}

/// Reads the parts listed in ESP-IDF's `flasher_args.json` ("flash_files").
pub fn load_flasher_args(json_path: &Path) -> Result<Vec<FlashPart>> {
    let text = std::fs::read_to_string(json_path).with_context(|| format!("cannot read {}", json_path.display()))?;
    let args: serde_json::Value = serde_json::from_str(&text)?;
    let files = args["flash_files"].as_object().ok_or_else(|| anyhow!("no flash_files in {}", json_path.display()))?;
    let folder = json_path.parent().unwrap_or(Path::new("."));
    let mut parts = Vec::new();
    for (address_text, file) in files {
        let address = u32::from_str_radix(address_text.trim_start_matches("0x"), 16)
            .with_context(|| format!("bad address {address_text}"))?;
        let file_path = folder.join(file.as_str().ok_or_else(|| anyhow!("bad file entry"))?);
        let bytes = std::fs::read(&file_path).with_context(|| format!("cannot read {}", file_path.display()))?;
        parts.push(FlashPart { address, bytes });
    }
    parts.sort_by_key(|part| part.address);
    if parts.first().map(|part| part.address) != Some(MERGED_IMAGE_ADDRESS) {
        return Err(anyhow!("no bootloader at address 0 in {}", json_path.display()));
    }
    Ok(parts)
}

pub fn merged_image_part(merged_image: Vec<u8>) -> Result<Vec<FlashPart>> {
    if merged_image.first() != Some(&ESP_IMAGE_MAGIC) {
        return Err(anyhow!("not a merged image: it must start with the bootloader (0xE9)"));
    }
    Ok(vec![FlashPart { address: MERGED_IMAGE_ADDRESS, bytes: merged_image }])
}

/// Picks the reader by file type: `.json` = flasher_args.json, anything else = merged image.
pub fn load_parts(path: &Path) -> Result<Vec<FlashPart>> {
    if path.extension().is_some_and(|extension| extension == "json") {
        load_flasher_args(path)
    } else {
        let bytes = std::fs::read(path).with_context(|| format!("cannot read {}", path.display()))?;
        merged_image_part(bytes)
    }
}

/// Writes the parts. on_progress gets (done bytes, total bytes) of the part being written.
pub fn flash_parts(port_path: &str, parts: &[FlashPart], on_progress: &mut dyn FnMut(usize, usize)) -> Result<()> {
    let usb_info = serialport::available_ports()?
        .into_iter()
        .find(|port| port.port_name == port_path)
        .and_then(|port| match port.port_type {
            SerialPortType::UsbPort(info) => Some(info),
            _ => None,
        })
        .ok_or_else(|| anyhow!("{port_path} is not a USB serial port"))?;

    let serial = serialport::new(port_path, CONNECT_BAUD)
        .open_native()
        .with_context(|| format!("cannot open {port_path}"))?;
    let connection = Connection::new(
        serial,
        usb_info,
        ResetAfterOperation::HardReset,
        ResetBeforeOperation::DefaultReset,
        CONNECT_BAUD,
    );
    let mut flasher = Flasher::connect(connection, true, true, false, Some(Chip::Esp32s3), Some(FLASH_BAUD))
        .context("no answer from the ESP32-S3 ROM loader (hold BOOT and press RESET, then try again)")?;
    let segments: Vec<Segment<'_>> = parts.iter().map(|part| Segment::new(part.address, &part.bytes)).collect();
    let mut progress = ProgressAdapter { total_bytes: 0, on_progress };
    flasher.write_bins_to_flash(&segments, &mut progress)?;
    Ok(())
}
