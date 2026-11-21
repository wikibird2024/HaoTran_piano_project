//! Tauri glue: each command is a thin call into `piano_link`. Events to the
//! window: "piano-event" (logs, keys, OTA status, disconnect),
//! "ota-progress", "rescue-progress", "midi-message".

use std::sync::Arc;
use std::time::Duration;

use piano_link::ota::{upload_firmware as upload_image, OtaOptions, OtaProgress};
use piano_link::transport::{self, BleDeviceEntry, SerialPortEntry};
use piano_link::{PianoClient, PianoEvent};
use serde_json::Value;
use tauri::{AppHandle, Emitter, State};
use tokio::sync::{broadcast::error::RecvError, Mutex};

const BLE_SCAN_TIME: Duration = Duration::from_secs(4);
const MIDI_CLIENT_NAME: &str = "Piano64 app";

#[derive(Default)]
struct AppState {
    client: Mutex<Option<Arc<PianoClient>>>,
    midi_input: std::sync::Mutex<Option<midir::MidiInputConnection<()>>>,
}

type CommandResult<T> = Result<T, String>;

fn text<E: std::fmt::Display>(error: E) -> String {
    error.to_string()
}

async fn current_client(state: &State<'_, AppState>) -> CommandResult<Arc<PianoClient>> {
    state.client.lock().await.clone().ok_or_else(|| "not connected to a piano".to_string())
}

/// Opens the session, forwards events to the window, keeps the client.
async fn take_link(app: AppHandle, state: State<'_, AppState>, link: transport::TransportLink) -> CommandResult<Value> {
    let client = Arc::new(PianoClient::start(link));
    let device_info = client.hello().await.map_err(text)?;
    let mut events = client.events();
    tokio::spawn(async move {
        loop {
            match events.recv().await {
                Ok(event) => {
                    let is_end = matches!(event, PianoEvent::Disconnected);
                    let _ = app.emit("piano-event", &event);
                    if is_end {
                        break;
                    }
                }
                Err(RecvError::Lagged(_)) => continue, /* the window was slow; skip */
                Err(RecvError::Closed) => break,
            }
        }
    });
    *state.client.lock().await = Some(client);
    Ok(device_info)
}

#[tauri::command]
fn list_serial_ports() -> Vec<SerialPortEntry> {
    transport::list_serial_ports()
}

#[tauri::command]
async fn scan_ble() -> CommandResult<Vec<BleDeviceEntry>> {
    transport::scan_ble(BLE_SCAN_TIME).await.map_err(text)
}

#[tauri::command]
async fn connect_serial(app: AppHandle, state: State<'_, AppState>, path: String) -> CommandResult<Value> {
    *state.client.lock().await = None;
    let link = transport::open_serial(&path).map_err(text)?;
    take_link(app, state, link).await
}

#[tauri::command]
async fn connect_ble(app: AppHandle, state: State<'_, AppState>, address: String) -> CommandResult<Value> {
    *state.client.lock().await = None;
    let link = transport::open_ble(&address, BLE_SCAN_TIME).await.map_err(text)?;
    take_link(app, state, link).await
}

#[tauri::command]
async fn disconnect(state: State<'_, AppState>) -> CommandResult<()> {
    *state.client.lock().await = None; /* dropping the client closes the transport */
    Ok(())
}

#[tauri::command]
async fn get_settings(state: State<'_, AppState>) -> CommandResult<Value> {
    current_client(&state).await?.get_settings().await.map_err(text)
}

#[tauri::command]
async fn set_settings(state: State<'_, AppState>, change: Value) -> CommandResult<Value> {
    current_client(&state).await?.set_settings(&change).await.map_err(text)
}

#[tauri::command]
async fn get_stats(state: State<'_, AppState>) -> CommandResult<Value> {
    current_client(&state).await?.get_stats().await.map_err(text)
}

#[tauri::command]
async fn play_note(state: State<'_, AppState>, midi_note: u8, velocity: u8) -> CommandResult<()> {
    current_client(&state).await?.play_note(midi_note, velocity).await.map_err(text)
}

#[tauri::command]
async fn set_wifi(state: State<'_, AppState>, ssid: String, password: String) -> CommandResult<()> {
    current_client(&state).await?.set_wifi(&ssid, &password).await.map_err(text)
}

#[tauri::command]
async fn update_from_url(state: State<'_, AppState>, url: String) -> CommandResult<()> {
    current_client(&state).await?.update_from_url(&url).await.map_err(text)
}

#[tauri::command]
async fn abort_update(state: State<'_, AppState>) -> CommandResult<()> {
    current_client(&state).await?.abort_update().await.map_err(text)
}

#[tauri::command]
async fn reboot(state: State<'_, AppState>, to_bootloader: bool) -> CommandResult<()> {
    let client = current_client(&state).await?;
    let result = if to_bootloader { client.reboot_to_bootloader().await } else { client.reboot().await };
    *state.client.lock().await = None;
    result.map_err(text)
}

#[tauri::command]
async fn upload_firmware(app: AppHandle, state: State<'_, AppState>, path: String) -> CommandResult<()> {
    let image = tokio::fs::read(&path).await.map_err(text)?;
    let client = current_client(&state).await?;
    upload_image(&client, &image, &OtaOptions::default(), |progress: OtaProgress| {
        let _ = app.emit("ota-progress", progress);
    })
    .await
    .map_err(text)
}

#[derive(Clone, serde::Serialize)]
struct RescueProgress {
    done_bytes: usize,
    total_bytes: usize,
}

/// `path` is ESP-IDF's build/flasher_args.json (keeps the settings) or a merged .bin (wipes them).
#[tauri::command]
async fn rescue_flash(app: AppHandle, port: String, path: String) -> CommandResult<()> {
    tokio::task::spawn_blocking(move || {
        let file = std::path::Path::new(&path);
        let parts = if file.extension().is_some_and(|extension| extension == "json") {
            piano_link::rescue::load_flasher_args(file)?
        } else {
            piano_link::rescue::merged_image_part(std::fs::read(file)?)?
        };
        piano_link::rescue::flash_parts(&port, &parts, &mut |done_bytes, total_bytes| {
            let _ = app.emit("rescue-progress", RescueProgress { done_bytes, total_bytes });
        })
    })
    .await
    .map_err(text)?
    .map_err(|error| format!("{error:#}"))
}

#[tauri::command]
fn list_midi_inputs() -> CommandResult<Vec<String>> {
    let input = midir::MidiInput::new(MIDI_CLIENT_NAME).map_err(text)?;
    Ok(input.ports().iter().filter_map(|port| input.port_name(port).ok()).collect())
}

#[derive(Clone, serde::Serialize)]
struct MidiMessage {
    time_us: u64,
    bytes: Vec<u8>,
}

/// Listens to a MIDI input (e.g. the piano's USB MIDI) to check the MIDI path on its own.
#[tauri::command]
fn open_midi_input(app: AppHandle, state: State<'_, AppState>, name: String) -> CommandResult<()> {
    let mut input = midir::MidiInput::new(MIDI_CLIENT_NAME).map_err(text)?;
    input.ignore(midir::Ignore::None);
    let port = input
        .ports()
        .into_iter()
        .find(|port| input.port_name(port).map(|port_name| port_name == name).unwrap_or(false))
        .ok_or_else(|| format!("MIDI input {name} not found"))?;
    let connection = input
        .connect(
            &port,
            "piano64-monitor",
            move |time_us, bytes, _| {
                let _ = app.emit("midi-message", MidiMessage { time_us, bytes: bytes.to_vec() });
            },
            (),
        )
        .map_err(text)?;
    *state.midi_input.lock().unwrap() = Some(connection);
    Ok(())
}

#[tauri::command]
fn close_midi_input(state: State<'_, AppState>) {
    *state.midi_input.lock().unwrap() = None;
}

pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .manage(AppState::default())
        .invoke_handler(tauri::generate_handler![
            list_serial_ports,
            scan_ble,
            connect_serial,
            connect_ble,
            disconnect,
            get_settings,
            set_settings,
            get_stats,
            play_note,
            set_wifi,
            update_from_url,
            abort_update,
            reboot,
            upload_firmware,
            rescue_flash,
            list_midi_inputs,
            open_midi_input,
            close_midi_input,
        ])
        .run(tauri::generate_context!())
        .expect("Piano64 app failed to start");
}
