//! Requests with replies over one transport, plus events from the piano.

use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, AtomicU16, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde_json::Value;
use tokio::sync::{broadcast, mpsc, oneshot};

use piano_protocol::codec::{encode_frame, Decoder, Frame};
use piano_protocol::protocol::*;
use crate::transport::{TransportKind, TransportLink};

pub const DEFAULT_TIMEOUT: Duration = Duration::from_secs(3);
const EVENT_DEPTH: usize = 512;

#[derive(Debug, Clone, serde::Serialize)]
#[serde(tag = "kind", content = "data")]
pub enum PianoEvent {
    Log(String),
    Key(KeyEvent),
    OtaStatus(Value),
    Disconnected,
}

#[derive(Debug, thiserror::Error)]
pub enum LinkError {
    #[error("piano refused: {} ({})", .0.text, error_name(.0.error_code))]
    Nack(Nack),
    #[error("no reply from the piano in time")]
    Timeout,
    #[error("link closed")]
    Closed,
    #[error("bad reply: {0}")]
    BadReply(String),
    #[error(transparent)]
    Codec(#[from] piano_protocol::codec::CodecError),
}

type Pending = Arc<Mutex<HashMap<u16, oneshot::Sender<Frame>>>>;

pub struct PianoClient {
    kind: TransportKind,
    to_piano: mpsc::Sender<Vec<u8>>,
    pending: Pending,
    is_link_closed: Arc<AtomicBool>,
    next_seq: AtomicU16,
    events: broadcast::Sender<PianoEvent>,
    /// Dropped with the client: the reader task then lets go of the
    /// transport, so the serial port really closes.
    _shutdown: oneshot::Sender<()>,
}

impl PianoClient {
    /// Starts the reader task. Needs a tokio runtime.
    pub fn start(link: TransportLink) -> Self {
        let pending: Pending = Arc::new(Mutex::new(HashMap::new()));
        let (events, _) = broadcast::channel(EVENT_DEPTH);
        let reader_pending = pending.clone();
        let reader_events = events.clone();
        let is_link_closed = Arc::new(AtomicBool::new(false));
        let reader_is_link_closed = is_link_closed.clone();
        let mut from_piano = link.from_piano;
        let (shutdown, mut shutdown_requested) = oneshot::channel::<()>();

        tokio::spawn(async move {
            let mut decoder = Decoder::new();
            loop {
                let bytes = tokio::select! {
                    received = from_piano.recv() => match received {
                        Some(bytes) => bytes,
                        None => break, /* unplugged or the link closed */
                    },
                    _ = &mut shutdown_requested => break, /* client dropped */
                };
                for frame in decoder.push_bytes(&bytes) {
                    dispatch(frame, &reader_pending, &reader_events);
                }
            }
            drop(from_piano); /* the serial reader thread sees this and closes the port */
            /* Set before the waiting requests fail, so a caller that sees
             * `Closed` also sees `is_link_closed()`. */
            reader_is_link_closed.store(true, Ordering::SeqCst);
            reader_pending.lock().unwrap().clear(); /* waiting requests now get Closed */
            let _ = reader_events.send(PianoEvent::Disconnected);
        });
        Self {
            kind: link.kind,
            to_piano: link.to_piano,
            pending,
            is_link_closed,
            next_seq: AtomicU16::new(1),
            events,
            _shutdown: shutdown,
        }
    }

    pub fn kind(&self) -> TransportKind {
        self.kind
    }

    /// True once the link has ended (unplugged, closed, or the reader stopped).
    pub fn is_link_closed(&self) -> bool {
        self.is_link_closed.load(Ordering::SeqCst)
    }

    pub fn events(&self) -> broadcast::Receiver<PianoEvent> {
        self.events.subscribe()
    }

    fn take_seq(&self) -> u16 {
        loop {
            let seq = self.next_seq.fetch_add(1, Ordering::Relaxed);
            if seq != 0 {
                return seq; /* 0 is for frames the piano starts */
            }
        }
    }

    /// Sends a request and returns the receiver of its reply (for the OTA window).
    pub async fn send_request(&self, command: u8, body: &[u8]) -> Result<oneshot::Receiver<Frame>, LinkError> {
        let seq = self.take_seq();
        let wire = encode_frame(command, seq, body)?;
        let (reply_sender, reply) = oneshot::channel();
        self.pending.lock().unwrap().insert(seq, reply_sender);
        if self.to_piano.send(wire).await.is_err() {
            self.pending.lock().unwrap().remove(&seq);
            return Err(LinkError::Closed);
        }
        Ok(reply)
    }

    /// A reply, with a NACK turned into an error.
    pub async fn wait_reply(reply: oneshot::Receiver<Frame>, timeout: Duration) -> Result<Frame, LinkError> {
        let frame = match tokio::time::timeout(timeout, reply).await {
            Err(_) => return Err(LinkError::Timeout),
            Ok(Err(_)) => return Err(LinkError::Closed),
            Ok(Ok(frame)) => frame,
        };
        if frame.frame_type == PROTO_CMD_NACK {
            let nack = Nack::parse(&frame.body).ok_or_else(|| LinkError::BadReply("short NACK".into()))?;
            return Err(LinkError::Nack(nack));
        }
        Ok(frame)
    }

    pub async fn request(&self, command: u8, body: &[u8], timeout: Duration) -> Result<Frame, LinkError> {
        let reply = self.send_request(command, body).await?;
        Self::wait_reply(reply, timeout).await
    }

    async fn request_json(&self, command: u8, body: &[u8], expected: u8) -> Result<Value, LinkError> {
        let frame = self.request(command, body, DEFAULT_TIMEOUT).await?;
        if frame.frame_type != expected {
            return Err(LinkError::BadReply(format!("got {}", command_name(frame.frame_type))));
        }
        serde_json::from_slice(&frame.body).map_err(|error| LinkError::BadReply(error.to_string()))
    }

    /// Opens the session: logs and key events start flowing.
    pub async fn hello(&self) -> Result<Value, LinkError> {
        self.request_json(PROTO_CMD_HELLO, &[], PROTO_CMD_DEVICE_INFO).await
    }

    pub async fn get_settings(&self) -> Result<Value, LinkError> {
        self.request_json(PROTO_CMD_GET_SETTINGS, &[], PROTO_CMD_SETTINGS).await
    }

    /// Only the fields to change. Returns the full settings after the change.
    pub async fn set_settings(&self, change: &Value) -> Result<Value, LinkError> {
        let body = serde_json::to_vec(change).map_err(|error| LinkError::BadReply(error.to_string()))?;
        self.request_json(PROTO_CMD_SET_SETTINGS, &body, PROTO_CMD_SETTINGS).await
    }

    pub async fn get_stats(&self) -> Result<Value, LinkError> {
        self.request_json(PROTO_CMD_GET_STATS, &[], PROTO_CMD_STATS).await
    }

    pub async fn get_ota_status(&self) -> Result<Value, LinkError> {
        self.request_json(PROTO_CMD_OTA_STATUS, &[], PROTO_CMD_OTA_STATUS).await
    }

    /// Plays a note on the built-in sound; velocity 0 ends it.
    pub async fn play_note(&self, midi_note: u8, velocity: u8) -> Result<(), LinkError> {
        self.request(PROTO_CMD_PLAY_NOTE, &play_note_body(midi_note, velocity), DEFAULT_TIMEOUT).await.map(|_| ())
    }

    pub async fn set_wifi(&self, ssid: &str, password: &str) -> Result<(), LinkError> {
        let body = serde_json::json!({ "ssid": ssid, "password": password }).to_string();
        self.request(PROTO_CMD_WIFI_SET, body.as_bytes(), DEFAULT_TIMEOUT).await.map(|_| ())
    }

    /// The piano joins WiFi and downloads; follow it with OtaStatus events.
    /// An empty URL means the one saved in the settings.
    pub async fn update_from_url(&self, url: &str) -> Result<(), LinkError> {
        self.request(PROTO_CMD_OTA_FROM_URL, url.as_bytes(), DEFAULT_TIMEOUT).await.map(|_| ())
    }

    /// Every sounding note on the piano ends (keys, pedal, MIDI in).
    pub async fn all_notes_off(&self, timeout: Duration) -> Result<(), LinkError> {
        self.request(PROTO_CMD_ALL_NOTES_OFF, &[], timeout).await.map(|_| ())
    }

    pub async fn abort_update(&self) -> Result<(), LinkError> {
        self.request(PROTO_CMD_OTA_ABORT, &[], DEFAULT_TIMEOUT).await.map(|_| ())
    }

    pub async fn reboot(&self) -> Result<(), LinkError> {
        self.request(PROTO_CMD_REBOOT, &[], DEFAULT_TIMEOUT).await.map(|_| ())
    }

    /// Restarts into the ROM download mode, for a rescue flash over USB.
    pub async fn reboot_to_bootloader(&self) -> Result<(), LinkError> {
        self.request(PROTO_CMD_REBOOT_TO_BOOTLOADER, &[], DEFAULT_TIMEOUT).await.map(|_| ())
    }
}

fn dispatch(frame: Frame, pending: &Pending, events: &broadcast::Sender<PianoEvent>) {
    if frame.seq != 0 {
        if let Some(reply) = pending.lock().unwrap().remove(&frame.seq) {
            let _ = reply.send(frame);
        }
        return;
    }
    let event = match frame.frame_type {
        PROTO_CMD_LOG => Some(PianoEvent::Log(String::from_utf8_lossy(&frame.body).trim_end().to_string())),
        PROTO_CMD_KEY_EVENT => KeyEvent::parse(&frame.body).map(PianoEvent::Key),
        PROTO_CMD_OTA_STATUS => serde_json::from_slice(&frame.body).ok().map(PianoEvent::OtaStatus),
        _ => None,
    };
    if let Some(event) = event {
        let _ = events.send(event); /* no listener is fine */
    }
}
