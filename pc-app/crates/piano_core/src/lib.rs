//! Piano64 link for the PC app.
//!
//! - `protocol` / `codec`: the link protocol, byte for byte the same as the
//!   firmware (`firmware/components/link_protocol`), checked against
//!   `protocol/test_vectors.json`.
//! - `transport`: USB serial and BLE, both turned into byte channels.
//! - `client`: requests with replies, plus events (logs, keys, OTA status).
//! - `ota`: firmware upload with a send window and resend.
//! - `rescue`: full flash over the DevKit UART port when the firmware is broken.

pub mod client;
pub mod codec;
pub mod ota;
pub mod protocol;
pub mod rescue;
pub mod transport;

pub use client::{LinkError, PianoClient, PianoEvent};
