//! Command numbers, error codes and fixed bodies. Same names as the firmware
//! (`link_protocol.h`) and Docs/protocol.md.

pub const LINK_PROTOCOL_VERSION: u8 = 1;
pub const LINK_PROTOCOL_BODY_MAX_BYTES: usize = 1024;
pub const LINK_PROTOCOL_OTA_WINDOW_FRAMES: usize = 4;
pub const LINK_PROTOCOL_OTA_CHUNK_BYTES: usize = 1000;
pub const LINK_PROTOCOL_NO_NOTE: u8 = 0xFF;

pub const PROTO_CMD_HELLO: u8 = 0x01;
pub const PROTO_CMD_DEVICE_INFO: u8 = 0x02;
pub const PROTO_CMD_LOG: u8 = 0x03;
pub const PROTO_CMD_KEY_EVENT: u8 = 0x04;
pub const PROTO_CMD_GET_SETTINGS: u8 = 0x05;
pub const PROTO_CMD_SETTINGS: u8 = 0x06;
pub const PROTO_CMD_SET_SETTINGS: u8 = 0x07;
pub const PROTO_CMD_PLAY_NOTE: u8 = 0x08;
pub const PROTO_CMD_GET_STATS: u8 = 0x09;
pub const PROTO_CMD_STATS: u8 = 0x0A;
pub const PROTO_CMD_WIFI_SET: u8 = 0x0B;
pub const PROTO_CMD_OTA_BEGIN: u8 = 0x10;
pub const PROTO_CMD_OTA_DATA: u8 = 0x11;
pub const PROTO_CMD_OTA_END: u8 = 0x12;
pub const PROTO_CMD_OTA_FROM_URL: u8 = 0x13;
pub const PROTO_CMD_OTA_STATUS: u8 = 0x14;
pub const PROTO_CMD_OTA_ABORT: u8 = 0x15;
/// STOP ALL: the piano ends every sounding note (keys, pedal, MIDI in).
pub const PROTO_CMD_ALL_NOTES_OFF: u8 = 0x16;
pub const PROTO_CMD_REBOOT: u8 = 0x20;
pub const PROTO_CMD_REBOOT_TO_BOOTLOADER: u8 = 0x21;
pub const PROTO_CMD_ACK: u8 = 0x7E;
pub const PROTO_CMD_NACK: u8 = 0x7F;

/// Every command with its name, for logs and the vector test.
pub const COMMANDS: [(&str, u8); 22] = [
    ("HELLO", PROTO_CMD_HELLO),
    ("DEVICE_INFO", PROTO_CMD_DEVICE_INFO),
    ("LOG", PROTO_CMD_LOG),
    ("KEY_EVENT", PROTO_CMD_KEY_EVENT),
    ("GET_SETTINGS", PROTO_CMD_GET_SETTINGS),
    ("SETTINGS", PROTO_CMD_SETTINGS),
    ("SET_SETTINGS", PROTO_CMD_SET_SETTINGS),
    ("PLAY_NOTE", PROTO_CMD_PLAY_NOTE),
    ("GET_STATS", PROTO_CMD_GET_STATS),
    ("STATS", PROTO_CMD_STATS),
    ("WIFI_SET", PROTO_CMD_WIFI_SET),
    ("OTA_BEGIN", PROTO_CMD_OTA_BEGIN),
    ("OTA_DATA", PROTO_CMD_OTA_DATA),
    ("OTA_END", PROTO_CMD_OTA_END),
    ("OTA_FROM_URL", PROTO_CMD_OTA_FROM_URL),
    ("OTA_STATUS", PROTO_CMD_OTA_STATUS),
    ("OTA_ABORT", PROTO_CMD_OTA_ABORT),
    ("ALL_NOTES_OFF", PROTO_CMD_ALL_NOTES_OFF),
    ("REBOOT", PROTO_CMD_REBOOT),
    ("REBOOT_TO_BOOTLOADER", PROTO_CMD_REBOOT_TO_BOOTLOADER),
    ("ACK", PROTO_CMD_ACK),
    ("NACK", PROTO_CMD_NACK),
];

pub fn command_name(command: u8) -> &'static str {
    COMMANDS
        .iter()
        .find(|(_, number)| *number == command)
        .map(|(name, _)| *name)
        .unwrap_or("UNKNOWN")
}

pub const PROTO_ERROR_NONE: u8 = 0;
pub const PROTO_ERROR_UNKNOWN_COMMAND: u8 = 1;
pub const PROTO_ERROR_BAD_BODY: u8 = 2;
pub const PROTO_ERROR_BUSY: u8 = 3;
pub const PROTO_ERROR_OTA_NOT_STARTED: u8 = 4;
pub const PROTO_ERROR_OTA_WRONG_OFFSET: u8 = 5;
pub const PROTO_ERROR_OTA_FAILED: u8 = 6;
pub const PROTO_ERROR_BAD_SETTINGS: u8 = 7;
pub const PROTO_ERROR_NOT_ALLOWED: u8 = 8;

pub fn error_name(error_code: u8) -> &'static str {
    match error_code {
        PROTO_ERROR_NONE => "none",
        PROTO_ERROR_UNKNOWN_COMMAND => "unknown command",
        PROTO_ERROR_BAD_BODY => "bad body",
        PROTO_ERROR_BUSY => "busy",
        PROTO_ERROR_OTA_NOT_STARTED => "update not started",
        PROTO_ERROR_OTA_WRONG_OFFSET => "update data out of order",
        PROTO_ERROR_OTA_FAILED => "update failed",
        PROTO_ERROR_BAD_SETTINGS => "bad settings",
        PROTO_ERROR_NOT_ALLOWED => "not allowed now",
        _ => "unknown error",
    }
}

/// A key press or release seen by the piano (`link_key_event_body_t`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize)]
pub struct KeyEvent {
    pub key_index: u8,
    pub is_pressed: bool,
    pub velocity: u8,
    pub midi_note: Option<u8>,
}

impl KeyEvent {
    pub const BODY_BYTES: usize = 4;

    pub fn parse(body: &[u8]) -> Option<Self> {
        if body.len() != Self::BODY_BYTES {
            return None;
        }
        Some(Self {
            key_index: body[0],
            is_pressed: body[1] != 0,
            velocity: body[2],
            midi_note: (body[3] != LINK_PROTOCOL_NO_NOTE).then_some(body[3]),
        })
    }
}

/// A refused request (`link_nack_header_t` + text).
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
pub struct Nack {
    pub error_code: u8,
    pub detail: u32,
    pub text: String,
}

impl Nack {
    pub const HEADER_BYTES: usize = 5;

    pub fn parse(body: &[u8]) -> Option<Self> {
        if body.len() < Self::HEADER_BYTES {
            return None;
        }
        Some(Self {
            error_code: body[0],
            detail: u32::from_le_bytes([body[1], body[2], body[3], body[4]]),
            text: String::from_utf8_lossy(&body[Self::HEADER_BYTES..]).into_owned(),
        })
    }
}

pub fn play_note_body(midi_note: u8, velocity: u8) -> Vec<u8> {
    vec![midi_note & 0x7F, velocity & 0x7F]
}

pub fn ota_begin_body(image_size_bytes: u32, image_sha256: &[u8; 32]) -> Vec<u8> {
    let mut body = image_size_bytes.to_le_bytes().to_vec();
    body.extend_from_slice(image_sha256);
    body
}

pub fn ota_data_body(offset_bytes: u32, image_bytes: &[u8]) -> Vec<u8> {
    let mut body = offset_bytes.to_le_bytes().to_vec();
    body.extend_from_slice(image_bytes);
    body
}
