//! One thin command per UI call. Everything that talks to the piano is a
//! board worker job, so jobs never mix and STOP ALL can cancel them.

use std::time::Duration;

use piano_core::backtrace::{self, DecodedPanic};
use piano_core::board::{BoardStatus, ConnectTarget, Job, StopReport};
use piano_core::console::ConsoleReader;
use piano_core::piano_protocol::panic_text::PanicBlock;
use piano_core::rescue;
use piano_core::transport::{self, BleDeviceEntry, SerialPortEntry};
use serde_json::Value;
use tauri::State;

use crate::AppState;

const BLE_SCAN_TIME: Duration = Duration::from_secs(4);

type CommandResult<T> = Result<T, String>;

fn text<E: std::fmt::Display>(error: E) -> String {
    error.to_string()
}

async fn run(state: &State<'_, AppState>, job: Job) -> CommandResult<Value> {
    state.worker.submit(job).await.map_err(text)
}

#[tauri::command]
pub fn list_serial_ports() -> Vec<SerialPortEntry> {
    transport::list_serial_ports()
}

#[tauri::command]
pub async fn scan_ble() -> CommandResult<Vec<BleDeviceEntry>> {
    transport::scan_ble(BLE_SCAN_TIME).await.map_err(text)
}

#[tauri::command]
pub async fn connect_serial(state: State<'_, AppState>, path: String) -> CommandResult<Value> {
    run(&state, Job::Connect(ConnectTarget::Serial(path))).await
}

#[tauri::command]
pub async fn connect_ble(state: State<'_, AppState>, address: String) -> CommandResult<Value> {
    run(&state, Job::Connect(ConnectTarget::Ble(address))).await
}

#[tauri::command]
pub async fn disconnect(state: State<'_, AppState>) -> CommandResult<()> {
    run(&state, Job::Disconnect).await.map(|_| ())
}

#[tauri::command]
pub fn board_state(state: State<'_, AppState>) -> BoardStatus {
    state.worker.status()
}

/// Skips the queue: cancels the running job, drops the rest, silences the piano.
#[tauri::command]
pub async fn stop_all(state: State<'_, AppState>) -> CommandResult<StopReport> {
    Ok(state.worker.stop_all().await)
}

#[tauri::command]
pub async fn get_settings(state: State<'_, AppState>) -> CommandResult<Value> {
    run(&state, Job::GetSettings).await
}

#[tauri::command]
pub async fn set_settings(state: State<'_, AppState>, change: Value) -> CommandResult<Value> {
    run(&state, Job::SetSettings(change)).await
}

#[tauri::command]
pub async fn get_stats(state: State<'_, AppState>) -> CommandResult<Value> {
    run(&state, Job::GetStats).await
}

#[tauri::command]
pub async fn play_note(state: State<'_, AppState>, midi_note: u8, velocity: u8) -> CommandResult<()> {
    run(&state, Job::PlayNote { midi_note, velocity }).await.map(|_| ())
}

#[tauri::command]
pub async fn set_wifi(state: State<'_, AppState>, ssid: String, password: String) -> CommandResult<()> {
    run(&state, Job::SetWifi { ssid, password }).await.map(|_| ())
}

#[tauri::command]
pub async fn update_from_url(state: State<'_, AppState>, url: String) -> CommandResult<()> {
    run(&state, Job::UpdateFromUrl(url)).await.map(|_| ())
}

#[tauri::command]
pub async fn abort_update(state: State<'_, AppState>) -> CommandResult<()> {
    run(&state, Job::AbortUpdate).await.map(|_| ())
}

#[tauri::command]
pub async fn reboot(state: State<'_, AppState>, to_bootloader: bool) -> CommandResult<()> {
    run(&state, Job::Reboot { to_bootloader }).await.map(|_| ())
}

#[tauri::command]
pub async fn upload_firmware(state: State<'_, AppState>, path: String) -> CommandResult<()> {
    let image = tokio::fs::read(&path).await.map_err(text)?;
    run(&state, Job::UploadFirmware(image)).await.map(|_| ())
}

/// `path` is ESP-IDF's build/flasher_args.json (keeps the settings) or a merged .bin (wipes them).
#[tauri::command]
pub async fn rescue_flash(state: State<'_, AppState>, port: String, path: String) -> CommandResult<()> {
    let parts = tokio::task::spawn_blocking(move || rescue::load_parts(std::path::Path::new(&path)))
        .await
        .map_err(text)?
        .map_err(|error| format!("{error:#}"))?;
    /* the flash needs the same UART port the console reader holds */
    if console_port(state.clone()).as_deref() == Some(port.as_str()) {
        close_console_port(state.clone());
    }
    run(&state, Job::RescueFlash { port_path: port, parts }).await.map(|_| ())
}

#[tauri::command]
pub fn list_midi_inputs() -> CommandResult<Vec<String>> {
    piano_core::midi::list_inputs().map_err(text)
}

/// Listens to a MIDI input (e.g. the piano's USB MIDI) to check the MIDI path on its own.
#[tauri::command]
pub fn open_midi_input(state: State<'_, AppState>, name: String) -> CommandResult<()> {
    state.midi.open(&name, state.sink.clone()).map_err(|error| format!("{error:#}"))
}

#[tauri::command]
pub fn close_midi_input(state: State<'_, AppState>) {
    state.midi.close();
}

/// Reads the DevKit UART console (panic texts). Replaces an open one.
#[tauri::command]
pub fn open_console_port(state: State<'_, AppState>, port: String) -> CommandResult<()> {
    let mut console = state.console.lock().unwrap();
    console.take(); /* closes the old reader first, so the same port can reopen */
    *console = Some(ConsoleReader::open(&port, state.sink.clone()).map_err(|error| format!("{error:#}"))?);
    Ok(())
}

#[tauri::command]
pub fn close_console_port(state: State<'_, AppState>) {
    state.console.lock().unwrap().take();
}

/// The console port being read, or None (closed or unplugged).
#[tauri::command]
pub fn console_port(state: State<'_, AppState>) -> Option<String> {
    let console = state.console.lock().unwrap();
    console.as_ref().filter(|reader| reader.is_reading()).map(|reader| reader.port_path().to_string())
}

#[tauri::command]
pub fn default_firmware_elf() -> Option<String> {
    backtrace::default_elf_path().map(|path| path.display().to_string())
}

#[tauri::command]
pub async fn decode_panic(block: PanicBlock, elf_path: String) -> CommandResult<DecodedPanic> {
    tauri::async_runtime::spawn_blocking(move || backtrace::decode_panic(std::path::Path::new(&elf_path), &block))
        .await
        .map_err(text)?
        .map_err(text)
}
