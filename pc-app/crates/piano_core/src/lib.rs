//! Piano64 PC services: everything with I/O. No Tauri here, so all of it
//! builds and tests without the WebKit system libraries
//! (Docs/pc-app-architecture.md).
//!
//! - `transport`: USB serial and BLE, both turned into byte channels.
//! - `client`: requests with replies, plus events (logs, keys, OTA status).
//! - `board`: the one board worker that owns the link (jobs, STOP ALL, reconnect).
//! - `ota`: firmware upload with a send window and resend.
//! - `rescue`: full flash over the DevKit UART port when the firmware is broken.
//! - `events`: event names and payloads for the UI, behind `EventSink`.
//! - `memory_piano`: an in-memory piano for tests.
//! - `midi` (feature `midi-input`): USB MIDI monitor.

pub mod board;
pub mod client;
pub mod events;
pub mod memory_piano;
#[cfg(feature = "midi-input")]
pub mod midi;
pub mod ota;
pub mod rescue;
pub mod transport;

pub use client::{LinkError, PianoClient, PianoEvent};
pub use piano_protocol;
