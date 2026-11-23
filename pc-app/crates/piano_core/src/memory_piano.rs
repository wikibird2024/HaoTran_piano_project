//! A piano in memory, for fast tests of the client and the board worker.
//! It answers like the firmware (HELLO first, settings, stats, notes, OTA
//! abort, all notes off) and has knobs to be slow, to refuse new commands
//! or to drop the link. The Python fake (`tools/fake_piano.py`) does the
//! same over a real pty for the end-to-end tests.

use std::collections::{BTreeMap, BTreeSet};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use piano_protocol::codec::{encode_frame, Decoder, Frame};
use piano_protocol::protocol::*;
use serde_json::{json, Value};
use tokio::sync::{mpsc, Notify};

use crate::transport::{TransportKind, TransportLink};

const CHANNEL_DEPTH: usize = 256;

/// What the fake saw and how it behaves. Tests read and change it.
#[derive(Debug)]
pub struct MemoryPianoState {
    pub settings: Value,
    pub sounding_notes: BTreeSet<u8>,
    pub received_commands: Vec<u8>,
    pub all_notes_off_count: u32,
    pub ota_abort_count: u32,
    /// Replies to these commands wait this long first.
    pub slow_commands: BTreeMap<u8, Duration>,
    /// Old firmware: NACK `PROTO_CMD_ALL_NOTES_OFF` as unknown.
    pub is_old_firmware: bool,
    /// Commands that get no reply at all.
    pub silent_commands: BTreeSet<u8>,
}

impl Default for MemoryPianoState {
    fn default() -> Self {
        Self {
            settings: json!({ "octave_shift": 0, "transpose": 0, "volume": 60, "midi_channel": 1 }),
            sounding_notes: BTreeSet::new(),
            received_commands: Vec::new(),
            all_notes_off_count: 0,
            ota_abort_count: 0,
            slow_commands: BTreeMap::new(),
            is_old_firmware: false,
            silent_commands: BTreeSet::new(),
        }
    }
}

/// Handle kept by the test.
#[derive(Clone)]
pub struct MemoryPiano {
    pub state: Arc<Mutex<MemoryPianoState>>,
    unplug: Arc<Notify>,
    log_sender: mpsc::Sender<Vec<u8>>,
}

impl MemoryPiano {
    /// Ends the link as if the cable was pulled.
    pub fn unplug(&self) {
        self.unplug.notify_one();
    }

    /// Sends a log line on its own (seq 0), like the firmware's log forward.
    pub async fn send_log(&self, line: &str) {
        let wire = encode_frame(PROTO_CMD_LOG, 0, line.as_bytes()).expect("short line");
        let _ = self.log_sender.send(wire).await;
    }

    /// Sends a key event on its own (seq 0).
    pub async fn send_key(&self, key_index: u8, is_pressed: bool, velocity: u8, midi_note: u8) {
        let body = [key_index, u8::from(is_pressed), velocity, midi_note];
        let wire = encode_frame(PROTO_CMD_KEY_EVENT, 0, &body).expect("short body");
        let _ = self.log_sender.send(wire).await;
    }
}

/// Starts a fake piano and returns the PC end of its link. Needs tokio.
pub fn start_memory_piano(state: Arc<Mutex<MemoryPianoState>>) -> (TransportLink, MemoryPiano) {
    let (to_piano, mut piano_rx) = mpsc::channel::<Vec<u8>>(CHANNEL_DEPTH);
    /* Only the piano task holds `piano_tx`, so ending that task really
     * closes the PC side. Replies and test-sent frames go through `outbox`. */
    let (piano_tx, from_piano) = mpsc::channel::<Vec<u8>>(CHANNEL_DEPTH);
    let (outbox_tx, mut outbox_rx) = mpsc::channel::<Vec<u8>>(CHANNEL_DEPTH);
    let unplug = Arc::new(Notify::new());
    let piano = MemoryPiano { state: state.clone(), unplug: unplug.clone(), log_sender: outbox_tx.clone() };

    tokio::spawn(async move {
        let mut decoder = Decoder::new();
        let mut has_session = false;
        loop {
            let bytes = tokio::select! {
                received = piano_rx.recv() => match received {
                    Some(bytes) => bytes,
                    None => return,
                },
                Some(wire) = outbox_rx.recv() => {
                    let _ = piano_tx.send(wire).await;
                    continue;
                }
                _ = unplug.notified() => return, /* dropping piano_tx ends the PC side */
            };
            for frame in decoder.push_bytes(&bytes) {
                let (reply, delay) = {
                    let mut piano_state = state.lock().unwrap();
                    piano_state.received_commands.push(frame.frame_type);
                    if piano_state.silent_commands.contains(&frame.frame_type) {
                        continue;
                    }
                    let delay = piano_state.slow_commands.get(&frame.frame_type).copied().unwrap_or(Duration::ZERO);
                    (answer(&mut piano_state, &mut has_session, &frame), delay)
                };
                let sender = outbox_tx.clone();
                tokio::spawn(async move {
                    tokio::time::sleep(delay).await;
                    let _ = sender.send(reply).await;
                });
            }
        }
    });
    (TransportLink { kind: TransportKind::UsbSerial, to_piano, from_piano }, piano)
}

fn ack(seq: u16) -> Vec<u8> {
    encode_frame(PROTO_CMD_ACK, seq, &[]).expect("empty body")
}

fn nack(seq: u16, error_code: u8, text: &str) -> Vec<u8> {
    let mut body = vec![error_code];
    body.extend_from_slice(&0u32.to_le_bytes());
    body.extend_from_slice(text.as_bytes());
    encode_frame(PROTO_CMD_NACK, seq, &body).expect("short body")
}

fn json_reply(frame_type: u8, seq: u16, value: &Value) -> Vec<u8> {
    encode_frame(frame_type, seq, value.to_string().as_bytes()).expect("short JSON")
}

fn answer(state: &mut MemoryPianoState, has_session: &mut bool, frame: &Frame) -> Vec<u8> {
    if frame.frame_type != PROTO_CMD_HELLO && !*has_session {
        return nack(frame.seq, PROTO_ERROR_NOT_ALLOWED, "send HELLO first");
    }
    match frame.frame_type {
        PROTO_CMD_HELLO => {
            *has_session = true;
            let info = json!({ "name": "Piano64", "firmware_version": "0.1.0-memory", "device_id": "a1b2c3" });
            json_reply(PROTO_CMD_DEVICE_INFO, frame.seq, &info)
        }
        PROTO_CMD_GET_SETTINGS => json_reply(PROTO_CMD_SETTINGS, frame.seq, &state.settings),
        PROTO_CMD_SET_SETTINGS => match serde_json::from_slice::<Value>(&frame.body) {
            Ok(Value::Object(change)) => {
                for (field, value) in change {
                    state.settings[field] = value;
                }
                json_reply(PROTO_CMD_SETTINGS, frame.seq, &state.settings)
            }
            _ => nack(frame.seq, PROTO_ERROR_BAD_SETTINGS, "need a JSON object"),
        },
        PROTO_CMD_GET_STATS => json_reply(PROTO_CMD_STATS, frame.seq, &json!({ "scan_count": 1 })),
        PROTO_CMD_PLAY_NOTE if frame.body.len() == 2 => {
            if frame.body[1] > 0 {
                state.sounding_notes.insert(frame.body[0]);
            } else {
                state.sounding_notes.remove(&frame.body[0]);
            }
            ack(frame.seq)
        }
        PROTO_CMD_ALL_NOTES_OFF if !state.is_old_firmware => {
            state.all_notes_off_count += 1;
            state.sounding_notes.clear();
            ack(frame.seq)
        }
        PROTO_CMD_OTA_ABORT => {
            state.ota_abort_count += 1;
            ack(frame.seq)
        }
        PROTO_CMD_REBOOT | PROTO_CMD_WIFI_SET | PROTO_CMD_OTA_FROM_URL => ack(frame.seq),
        _ => nack(frame.seq, PROTO_ERROR_UNKNOWN_COMMAND, "unknown command"),
    }
}
