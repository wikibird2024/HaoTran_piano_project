//! Piano64 pure formats for the PC app. No files, ports, threads or clock:
//! every function takes bytes or text and returns values, so all of it is
//! unit tested.
//!
//! - `protocol` / `codec`: the link protocol, byte for byte the same as the
//!   firmware (`firmware/components/link_protocol`), checked against
//!   `protocol/test_vectors.json`.
//! - `panic_text`: ESP-IDF panic blocks and their backtrace.

pub mod codec;
pub mod panic_text;
pub mod protocol;
