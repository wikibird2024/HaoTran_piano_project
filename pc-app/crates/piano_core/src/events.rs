//! Names and payloads of everything the services push to the UI. The Tauri
//! crate implements [`EventSink`] with `AppHandle::emit`; tests record.

use std::sync::{Arc, Mutex};

use serde::Serialize;

/// Where events go.
pub trait EventSink: Send + Sync + 'static {
    fn emit(&self, event_name: &str, payload: serde_json::Value);
}

pub type SharedSink = Arc<dyn EventSink>;

/// Serializes and emits. Our own payloads always serialize.
pub fn emit<T: Serialize>(sink: &SharedSink, event_name: &str, payload: &T) {
    if let Ok(value) = serde_json::to_value(payload) {
        sink.emit(event_name, value);
    }
}

pub const BOARD_STATE: &str = "board:state";
pub const BOARD_LOG: &str = "board:log";
pub const BOARD_KEY: &str = "board:key";
pub const BOARD_OTA_STATUS: &str = "board:ota-status";
pub const BOARD_PANIC: &str = "board:panic";
pub const OTA_PROGRESS: &str = "ota:progress";
pub const RESCUE_PROGRESS: &str = "rescue:progress";
pub const MIDI_MESSAGE: &str = "midi:message";
pub const TAKE_STATE: &str = "take:state";

/// Where a log line came from: the piano link, or the DevKit UART console
/// (the only place a panic is printed).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum LogSource {
    Link,
    Console,
}

#[derive(Debug, Clone, Serialize)]
pub struct LogBatch {
    pub source: LogSource,
    pub lines: Vec<String>,
}

#[derive(Debug, Clone, Copy, Serialize)]
pub struct RescueProgress {
    pub done_bytes: usize,
    pub total_bytes: usize,
}

#[derive(Debug, Clone, Serialize)]
pub struct MidiMessage {
    pub time_us: u64,
    pub bytes: Vec<u8>,
}

/// Keeps every event, for tests.
#[derive(Default)]
pub struct RecordingSink {
    events: Mutex<Vec<(String, serde_json::Value)>>,
}

impl RecordingSink {
    pub fn new() -> Arc<Self> {
        Arc::new(Self::default())
    }

    pub fn events_named(&self, event_name: &str) -> Vec<serde_json::Value> {
        self.events
            .lock()
            .unwrap()
            .iter()
            .filter(|(name, _)| name == event_name)
            .map(|(_, payload)| payload.clone())
            .collect()
    }
}

impl EventSink for RecordingSink {
    fn emit(&self, event_name: &str, payload: serde_json::Value) {
        self.events.lock().unwrap().push((event_name.to_string(), payload));
    }
}
