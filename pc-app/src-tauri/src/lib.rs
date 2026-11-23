//! Tauri glue only (Docs/pc-app-architecture.md §1): the logic lives in
//! `piano_core`. This file builds the app state and passes events to the
//! window; `commands.rs` forwards each UI call to the board worker.

mod commands;

use std::sync::{Arc, Mutex};

use piano_core::board::{BoardWorker, RealConnector};
use piano_core::console::ConsoleReader;
use piano_core::events::EventSink;
use piano_core::midi::MidiMonitor;
use tauri::{AppHandle, Emitter, Manager};

/// Sends `piano_core` events to the window (names in `piano_core::events`).
struct TauriSink {
    app: AppHandle,
}

impl EventSink for TauriSink {
    fn emit(&self, event_name: &str, payload: serde_json::Value) {
        let _ = self.app.emit(event_name, payload);
    }
}

pub struct AppState {
    pub worker: BoardWorker,
    pub sink: Arc<dyn EventSink>,
    pub midi: MidiMonitor,
    /// The DevKit UART console, read for panic texts; None when closed.
    pub console: Mutex<Option<ConsoleReader>>,
}

pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .setup(|app| {
            let sink: Arc<dyn EventSink> = Arc::new(TauriSink { app: app.handle().clone() });
            let runtime = tauri::async_runtime::handle();
            let worker = BoardWorker::start(sink.clone(), Arc::new(RealConnector), runtime.inner());
            app.manage(AppState { worker, sink, midi: MidiMonitor::default(), console: Mutex::new(None) });
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            commands::list_serial_ports,
            commands::scan_ble,
            commands::connect_serial,
            commands::connect_ble,
            commands::disconnect,
            commands::board_state,
            commands::stop_all,
            commands::get_settings,
            commands::set_settings,
            commands::get_stats,
            commands::play_note,
            commands::set_wifi,
            commands::update_from_url,
            commands::abort_update,
            commands::reboot,
            commands::upload_firmware,
            commands::rescue_flash,
            commands::list_midi_inputs,
            commands::open_midi_input,
            commands::close_midi_input,
            commands::open_console_port,
            commands::close_console_port,
            commands::console_port,
            commands::default_firmware_elf,
            commands::decode_panic,
        ])
        .run(tauri::generate_context!())
        .expect("Piano64 app failed to start");
}
