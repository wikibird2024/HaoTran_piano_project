//! The one board worker: the only code that talks to the piano.
//!
//! ```text
//!  submit(job) ─▶ queue ─▶ worker task ─▶ PianoClient ─▶ USB / BLE
//!  stop_all()  ─▶ skips the queue, cancels the running job
//!  piano events ─▶ forwarder ─▶ EventSink (+ line watchers)
//! ```
//!
//! Rules (Docs/pc-app-architecture.md §3): jobs run one at a time in order;
//! every job answers, also when dropped; STOP ALL never waits behind a job
//! and waits for at most one timeout; jobs queued before a stop or a link
//! loss never run; reconnects never stack and never resume an upload.

use std::collections::BTreeSet;
use std::future::Future;
use std::pin::Pin;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use piano_protocol::protocol::PROTO_CMD_OTA_ABORT;
use serde::Serialize;
use serde_json::Value;
use tokio::sync::{broadcast::error::RecvError, mpsc, oneshot, watch};
use tokio::time::Instant;

use crate::client::{LinkError, PianoClient, PianoEvent};
use crate::events::{self, LogBatch, LogSource, RescueProgress, SharedSink};
use crate::ota::{upload_firmware, OtaError, OtaOptions};
use crate::rescue::{flash_parts, FlashPart};
use crate::transport::{self, TransportLink};

const HELLO_TIMEOUT: Duration = Duration::from_secs(3);
/// STOP ALL sends everything at once and waits this long in total.
pub const STOP_TIMEOUT: Duration = Duration::from_millis(1500);
const RECONNECT_EVERY: Duration = Duration::from_secs(1);
/// After a restart the piano needs a few seconds; give up after this.
const RECONNECT_GIVE_UP: Duration = Duration::from_secs(45);
const BLE_SCAN_TIME: Duration = Duration::from_secs(4);
const LOG_BATCH_MAX_LINES: usize = 200;
const LOG_BATCH_MAX_AGE: Duration = Duration::from_millis(50);

pub const STOP_NEEDS_LINK_TEXT: &str =
    "STOP ALL needs a working link. If the piano keeps sounding, turn its volume down or switch it off.";

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(tag = "kind", content = "address", rename_all = "snake_case")]
pub enum ConnectTarget {
    Serial(String),
    Ble(String),
}

impl ConnectTarget {
    pub fn label(&self) -> String {
        match self {
            Self::Serial(path) => format!("USB {path}"),
            Self::Ble(address) => format!("Bluetooth {address}"),
        }
    }
}

/// Opens a transport. The real one uses USB serial / BLE; tests give a fake.
pub trait Connector: Send + Sync + 'static {
    fn open(&self, target: ConnectTarget) -> Pin<Box<dyn Future<Output = anyhow::Result<TransportLink>> + Send>>;
}

pub struct RealConnector;

impl Connector for RealConnector {
    fn open(&self, target: ConnectTarget) -> Pin<Box<dyn Future<Output = anyhow::Result<TransportLink>> + Send>> {
        Box::pin(async move {
            match target {
                ConnectTarget::Serial(path) => {
                    tokio::task::spawn_blocking(move || transport::open_serial(&path)).await?
                }
                ConnectTarget::Ble(address) => transport::open_ble(&address, BLE_SCAN_TIME).await,
            }
        })
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum BoardState {
    Disconnected,
    Connecting,
    Connected,
    Busy,
    Updating,
    Reconnecting,
}

#[derive(Debug, Clone, Serialize)]
pub struct BoardStatus {
    pub state: BoardState,
    pub target: Option<ConnectTarget>,
    pub device_info: Option<Value>,
    pub job_name: Option<String>,
    pub error_text: Option<String>,
}

#[derive(Debug, thiserror::Error)]
pub enum BoardError {
    #[error("not connected to a piano")]
    NotConnected,
    #[error("stopped by STOP ALL")]
    Stopped,
    #[error("the link to the piano was lost")]
    LinkLost,
    #[error("{0}")]
    Busy(String),
    #[error(transparent)]
    Link(#[from] LinkError),
    #[error(transparent)]
    Ota(#[from] OtaError),
    #[error("{0}")]
    Failed(String),
    #[error("the board worker has stopped")]
    WorkerGone,
}

impl From<anyhow::Error> for BoardError {
    fn from(error: anyhow::Error) -> Self {
        Self::Failed(format!("{error:#}"))
    }
}

pub type JobResult = Result<Value, BoardError>;

pub enum Job {
    Connect(ConnectTarget),
    Disconnect,
    GetSettings,
    SetSettings(Value),
    GetStats,
    PlayNote { midi_note: u8, velocity: u8 },
    SetWifi { ssid: String, password: String },
    UpdateFromUrl(String),
    AbortUpdate,
    Reboot { to_bootloader: bool },
    UploadFirmware(Vec<u8>),
    /// Closes the link first: espflash then owns the port.
    RescueFlash { port_path: String, parts: Vec<FlashPart> },
}

impl Job {
    pub fn name(&self) -> &'static str {
        match self {
            Self::Connect(_) => "connect",
            Self::Disconnect => "disconnect",
            Self::GetSettings => "read settings",
            Self::SetSettings(_) => "change settings",
            Self::GetStats => "read stats",
            Self::PlayNote { .. } => "play note",
            Self::SetWifi { .. } => "set Wi-Fi",
            Self::UpdateFromUrl(_) => "update from URL",
            Self::AbortUpdate => "abort update",
            Self::Reboot { .. } => "restart",
            Self::UploadFirmware(_) => "upload firmware",
            Self::RescueFlash { .. } => "rescue flash",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum StopOutcome {
    /// The piano confirmed: all notes off and no upload running.
    Confirmed,
    /// Old firmware without ALL_NOTES_OFF: test notes were released one by one.
    NotesReleasedOnly,
    NotConnected,
    NoReply,
}

#[derive(Debug, Clone, Serialize)]
pub struct StopReport {
    pub outcome: StopOutcome,
    pub dropped_job_count: usize,
    pub released_note_count: usize,
    pub text: String,
}

/// Something that wants every log line (session log file, panic decoder).
pub trait LineWatcher: Send + Sync + 'static {
    fn on_connected(&self, device_info: &Value);
    fn on_line(&self, line: &str);
    fn on_disconnected(&self);
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum DropReason {
    Stopped,
    LinkLost,
}

struct Shared {
    status: Mutex<BoardStatus>,
    client: Mutex<Option<Arc<PianoClient>>>,
    connection_id: AtomicU64,
    held_notes: Mutex<BTreeSet<u8>>,
    stats_waiting: AtomicBool,
    queued_job_count: AtomicUsize,
    drop_reason: Mutex<DropReason>,
    generation: watch::Sender<u64>,
    line_watchers: Mutex<Vec<Arc<dyn LineWatcher>>>,
}

impl Shared {
    fn generation(&self) -> u64 {
        *self.generation.borrow()
    }

    /// Jobs queued before this never run; the running one is cancelled.
    fn drop_waiting_jobs(&self, reason: DropReason) {
        *self.drop_reason.lock().unwrap() = reason;
        self.generation.send_modify(|generation| *generation += 1);
    }

    fn current_client(&self) -> Option<Arc<PianoClient>> {
        self.client.lock().unwrap().clone()
    }
}

struct QueuedJob {
    job: Job,
    generation: u64,
    reply: oneshot::Sender<JobResult>,
}

pub struct BoardWorker {
    shared: Arc<Shared>,
    sink: SharedSink,
    jobs: mpsc::UnboundedSender<QueuedJob>,
}

impl BoardWorker {
    /// Starts the worker task on `runtime`.
    pub fn start(sink: SharedSink, connector: Arc<dyn Connector>, runtime: &tokio::runtime::Handle) -> Self {
        let (generation, _) = watch::channel(0u64);
        let shared = Arc::new(Shared {
            status: Mutex::new(BoardStatus {
                state: BoardState::Disconnected,
                target: None,
                device_info: None,
                job_name: None,
                error_text: None,
            }),
            client: Mutex::new(None),
            connection_id: AtomicU64::new(0),
            held_notes: Mutex::new(BTreeSet::new()),
            stats_waiting: AtomicBool::new(false),
            queued_job_count: AtomicUsize::new(0),
            drop_reason: Mutex::new(DropReason::Stopped),
            generation,
            line_watchers: Mutex::new(Vec::new()),
        });
        let (jobs, jobs_rx) = mpsc::unbounded_channel();
        let (link_lost, link_lost_rx) = mpsc::unbounded_channel();
        let worker = Worker {
            shared: shared.clone(),
            sink: sink.clone(),
            connector,
            link_lost,
            reconnect: None,
            options: OtaOptions::default(),
        };
        runtime.spawn(worker.run(jobs_rx, link_lost_rx));
        Self { shared, sink, jobs }
    }

    pub fn status(&self) -> BoardStatus {
        self.shared.status.lock().unwrap().clone()
    }

    pub fn add_line_watcher(&self, watcher: Arc<dyn LineWatcher>) {
        self.shared.line_watchers.lock().unwrap().push(watcher);
    }

    /// Queues a job and waits for its answer. Every job answers.
    pub async fn submit(&self, job: Job) -> JobResult {
        let is_stats = matches!(job, Job::GetStats);
        if is_stats && self.shared.stats_waiting.swap(true, Ordering::SeqCst) {
            return Err(BoardError::Busy("a stats read is still waiting".into()));
        }
        let (reply, answer) = oneshot::channel();
        self.shared.queued_job_count.fetch_add(1, Ordering::SeqCst);
        let queued = QueuedJob { job, generation: self.shared.generation(), reply };
        let result = if self.jobs.send(queued).is_err() {
            self.shared.queued_job_count.fetch_sub(1, Ordering::SeqCst);
            Err(BoardError::WorkerGone)
        } else {
            answer.await.unwrap_or(Err(BoardError::WorkerGone))
        };
        if is_stats {
            self.shared.stats_waiting.store(false, Ordering::SeqCst);
        }
        result
    }

    /// STOP ALL: cancels the running job (not a rescue flash), drops the
    /// queue, aborts an upload and silences the piano. Never queues.
    pub async fn stop_all(&self) -> StopReport {
        let dropped_job_count = self.shared.queued_job_count.load(Ordering::SeqCst);
        self.shared.drop_waiting_jobs(DropReason::Stopped);
        let held_notes: Vec<u8> = std::mem::take(&mut *self.shared.held_notes.lock().unwrap()).into_iter().collect();
        let Some(client) = self.shared.current_client() else {
            return StopReport {
                outcome: StopOutcome::NotConnected,
                dropped_job_count,
                released_note_count: 0,
                text: STOP_NEEDS_LINK_TEXT.into(),
            };
        };

        let all_off = client.all_notes_off(STOP_TIMEOUT);
        let abort = client.request(PROTO_CMD_OTA_ABORT, &[], STOP_TIMEOUT);
        let releases = futures::future::join_all(held_notes.iter().map(|&note| client.play_note(note, 0)));
        let waited = tokio::time::timeout(STOP_TIMEOUT, async { tokio::join!(all_off, abort, releases) }).await;

        let released_note_count = held_notes.len();
        let (outcome, text) = match waited {
            Ok((Ok(()), _, _)) => (StopOutcome::Confirmed, "Stopped: all notes off, no update running.".to_string()),
            Ok((Err(LinkError::Nack(_)), _, release_results)) => {
                let released = release_results.iter().filter(|result| result.is_ok()).count();
                (
                    StopOutcome::NotesReleasedOnly,
                    format!(
                        "This firmware has no ALL NOTES OFF: released {released} test notes only. Update the firmware."
                    ),
                )
            }
            _ => (StopOutcome::NoReply, format!("No reply from the piano. {STOP_NEEDS_LINK_TEXT}")),
        };
        events::emit(&self.sink, events::BOARD_STATE, &self.status());
        StopReport { outcome, dropped_job_count, released_note_count, text }
    }
}

struct Reconnect {
    target: ConnectTarget,
    next_try: Instant,
    give_up_at: Instant,
}

struct Worker {
    shared: Arc<Shared>,
    sink: SharedSink,
    connector: Arc<dyn Connector>,
    link_lost: mpsc::UnboundedSender<u64>,
    reconnect: Option<Reconnect>,
    options: OtaOptions,
}

impl Worker {
    async fn run(mut self, mut jobs: mpsc::UnboundedReceiver<QueuedJob>, mut link_lost: mpsc::UnboundedReceiver<u64>) {
        loop {
            let reconnect_at = self.reconnect.as_ref().map(|reconnect| reconnect.next_try);
            tokio::select! {
                biased;
                Some(connection_id) = link_lost.recv() => self.on_link_lost(connection_id),
                queued = jobs.recv() => match queued {
                    Some(queued) => self.run_queued(queued).await,
                    None => return, /* BoardWorker dropped */
                },
                _ = sleep_until(reconnect_at), if reconnect_at.is_some() => self.try_reconnect().await,
            }
        }
    }

    fn set_status(&self, change: impl FnOnce(&mut BoardStatus)) {
        let status = {
            let mut status = self.shared.status.lock().unwrap();
            change(&mut status);
            status.clone()
        };
        events::emit(&self.sink, events::BOARD_STATE, &status);
    }

    fn idle_state(&self) -> BoardState {
        if self.shared.current_client().is_some() {
            BoardState::Connected
        } else if self.reconnect.is_some() {
            BoardState::Reconnecting
        } else {
            BoardState::Disconnected
        }
    }

    async fn run_queued(&mut self, queued: QueuedJob) {
        self.shared.queued_job_count.fetch_sub(1, Ordering::SeqCst);
        self.check_link_closed();
        if queued.generation != self.shared.generation() {
            let reason = *self.shared.drop_reason.lock().unwrap();
            let _ = queued.reply.send(Err(match reason {
                DropReason::Stopped => BoardError::Stopped,
                DropReason::LinkLost => BoardError::LinkLost,
            }));
            return;
        }
        let job_name = queued.job.name();
        let is_rescue = matches!(queued.job, Job::RescueFlash { .. });
        let mut generation = self.shared.generation.subscribe();
        let result = if is_rescue {
            /* A half-written flash is worse than waiting: a rescue is never cancelled. */
            self.run_job(queued.job).await
        } else {
            tokio::select! {
                result = self.run_job(queued.job) => result,
                _ = generation.wait_for(|current| *current != queued.generation) => {
                    let reason = *self.shared.drop_reason.lock().unwrap();
                    Err(match reason {
                        DropReason::Stopped => BoardError::Stopped,
                        DropReason::LinkLost => BoardError::LinkLost,
                    })
                }
            }
        };
        /* The client fails waiting requests the moment the link ends, which
         * can be before the event forwarder reports it. Mark the loss now so
         * the next queued job is dropped, not run on a dead link. */
        let result = match (self.check_link_closed(), result) {
            (true, Err(BoardError::Link(LinkError::Closed))) => Err(BoardError::LinkLost),
            (_, result) => result,
        };
        let error_text = result.as_ref().err().map(|error| format!("{job_name}: {error}"));
        let state = self.idle_state();
        self.set_status(|status| {
            status.state = state;
            status.job_name = None;
            status.error_text = error_text;
            if state == BoardState::Disconnected {
                status.device_info = None;
            }
        });
        let _ = queued.reply.send(result);
    }

    fn client(&self) -> Result<Arc<PianoClient>, BoardError> {
        self.shared.current_client().ok_or(BoardError::NotConnected)
    }

    async fn run_job(&mut self, job: Job) -> JobResult {
        let job_name = job.name();
        if !matches!(job, Job::Connect(_) | Job::Disconnect) {
            self.set_status(|status| {
                status.state = BoardState::Busy;
                status.job_name = Some(job_name.into());
            });
        }
        match job {
            Job::Connect(target) => {
                self.reconnect = None;
                self.close_link();
                self.set_status(|status| {
                    status.state = BoardState::Connecting;
                    status.target = Some(target.clone());
                    status.device_info = None;
                    status.error_text = None;
                });
                self.open_link(target).await
            }
            Job::Disconnect => {
                self.reconnect = None;
                self.close_link();
                self.set_status(|status| status.target = None);
                Ok(Value::Null)
            }
            Job::GetSettings => Ok(self.client()?.get_settings().await?),
            Job::SetSettings(change) => Ok(self.client()?.set_settings(&change).await?),
            Job::GetStats => Ok(self.client()?.get_stats().await?),
            Job::PlayNote { midi_note, velocity } => {
                self.client()?.play_note(midi_note, velocity).await?;
                let mut held_notes = self.shared.held_notes.lock().unwrap();
                if velocity > 0 {
                    held_notes.insert(midi_note);
                } else {
                    held_notes.remove(&midi_note);
                }
                Ok(Value::Null)
            }
            Job::SetWifi { ssid, password } => {
                self.client()?.set_wifi(&ssid, &password).await?;
                Ok(Value::Null)
            }
            Job::UpdateFromUrl(url) => {
                self.client()?.update_from_url(&url).await?;
                Ok(Value::Null)
            }
            Job::AbortUpdate => {
                self.client()?.abort_update().await?;
                Ok(Value::Null)
            }
            Job::Reboot { to_bootloader } => {
                let client = self.client()?;
                if to_bootloader {
                    client.reboot_to_bootloader().await?;
                    self.close_link();
                    self.set_status(|status| status.target = None);
                } else {
                    client.reboot().await?;
                    /* The link drops when it restarts; the reconnect brings it back. */
                }
                Ok(Value::Null)
            }
            Job::UploadFirmware(image) => {
                let client = self.client()?;
                self.set_status(|status| status.state = BoardState::Updating);
                let sink = self.sink.clone();
                upload_firmware(&client, &image, &self.options, move |progress| {
                    events::emit(&sink, events::OTA_PROGRESS, &progress);
                })
                .await?;
                Ok(Value::Null)
            }
            Job::RescueFlash { port_path, parts } => {
                self.reconnect = None;
                self.close_link();
                self.set_status(|status| {
                    status.target = None;
                    status.state = BoardState::Busy;
                });
                let sink = self.sink.clone();
                tokio::task::spawn_blocking(move || {
                    flash_parts(&port_path, &parts, &mut |done_bytes, total_bytes| {
                        events::emit(&sink, events::RESCUE_PROGRESS, &RescueProgress { done_bytes, total_bytes });
                    })
                })
                .await
                .map_err(|error| BoardError::Failed(error.to_string()))??;
                Ok(Value::Null)
            }
        }
    }

    /// Opens the transport, says HELLO, starts forwarding events.
    async fn open_link(&mut self, target: ConnectTarget) -> JobResult {
        let link = self.connector.open(target.clone()).await?;
        let client = Arc::new(PianoClient::start(link));
        /* Listen before HELLO: the piano's first log lines follow its reply at once. */
        let piano_events = client.events();
        let device_info = match tokio::time::timeout(HELLO_TIMEOUT, client.hello()).await {
            Ok(result) => result?,
            Err(_) => return Err(BoardError::Link(LinkError::Timeout)),
        };
        let connection_id = self.shared.connection_id.fetch_add(1, Ordering::SeqCst) + 1;
        *self.shared.client.lock().unwrap() = Some(client);
        let watchers = self.shared.line_watchers.lock().unwrap().clone();
        for watcher in &watchers {
            watcher.on_connected(&device_info);
        }
        tokio::spawn(forward_events(
            piano_events,
            self.sink.clone(),
            watchers,
            self.shared.clone(),
            connection_id,
            self.link_lost.clone(),
        ));
        self.set_status(|status| {
            status.state = BoardState::Connected;
            status.target = Some(target);
            status.device_info = Some(device_info.clone());
            status.error_text = None;
        });
        Ok(device_info)
    }

    /// Our own close: the forwarder's Disconnected event is then ignored.
    fn close_link(&mut self) {
        self.shared.connection_id.fetch_add(1, Ordering::SeqCst);
        *self.shared.client.lock().unwrap() = None;
        self.shared.held_notes.lock().unwrap().clear();
        self.set_status(|status| {
            status.state = BoardState::Disconnected;
            status.device_info = None;
        });
    }

    /// Handles a link that ended before the forwarder said so. True if it had.
    fn check_link_closed(&mut self) -> bool {
        let is_closed = self.shared.current_client().is_some_and(|client| client.is_link_closed());
        if is_closed {
            self.shared.drop_waiting_jobs(DropReason::LinkLost);
            let connection_id = self.shared.connection_id.load(Ordering::SeqCst);
            self.on_link_lost(connection_id);
        }
        is_closed
    }

    fn on_link_lost(&mut self, connection_id: u64) {
        if connection_id != self.shared.connection_id.load(Ordering::SeqCst) {
            return; /* an old link we closed ourselves */
        }
        self.close_link();
        let target = self.shared.status.lock().unwrap().target.clone();
        if let Some(target) = target {
            let now = Instant::now();
            self.reconnect = Some(Reconnect { target, next_try: now + RECONNECT_EVERY, give_up_at: now + RECONNECT_GIVE_UP });
            self.set_status(|status| {
                status.state = BoardState::Reconnecting;
                status.error_text = Some("link lost, trying again".into());
            });
        }
    }

    /// One attempt; the loop calls it again later. Never two at once.
    async fn try_reconnect(&mut self) {
        let Some(reconnect) = self.reconnect.take() else {
            return;
        };
        match self.open_link(reconnect.target.clone()).await {
            Ok(_) => {}
            Err(_) if Instant::now() < reconnect.give_up_at => {
                self.reconnect = Some(Reconnect { next_try: Instant::now() + RECONNECT_EVERY, ..reconnect });
                self.set_status(|status| status.state = BoardState::Reconnecting);
            }
            Err(error) => {
                self.set_status(|status| {
                    status.state = BoardState::Disconnected;
                    status.error_text = Some(format!("the piano did not come back: {error}"));
                });
            }
        }
    }
}

async fn sleep_until(deadline: Option<Instant>) {
    match deadline {
        Some(deadline) => tokio::time::sleep_until(deadline).await,
        None => std::future::pending().await,
    }
}

async fn forward_events(
    mut piano_events: tokio::sync::broadcast::Receiver<PianoEvent>,
    sink: SharedSink,
    watchers: Vec<Arc<dyn LineWatcher>>,
    shared: Arc<Shared>,
    connection_id: u64,
    link_lost: mpsc::UnboundedSender<u64>,
) {
    let mut lines: Vec<String> = Vec::new();
    let mut flush_at: Option<Instant> = None;
    loop {
        let event = tokio::select! {
            received = piano_events.recv() => received,
            _ = sleep_until(flush_at) => {
                flush_lines(&sink, &mut lines);
                flush_at = None;
                continue;
            }
        };
        match event {
            Ok(PianoEvent::Log(line)) => {
                for watcher in &watchers {
                    watcher.on_line(&line);
                }
                lines.push(line);
                if lines.len() >= LOG_BATCH_MAX_LINES {
                    flush_lines(&sink, &mut lines);
                    flush_at = None;
                } else if flush_at.is_none() {
                    flush_at = Some(Instant::now() + LOG_BATCH_MAX_AGE);
                }
            }
            Ok(PianoEvent::Key(key)) => events::emit(&sink, events::BOARD_KEY, &key),
            Ok(PianoEvent::OtaStatus(status)) => events::emit(&sink, events::BOARD_OTA_STATUS, &status),
            Ok(PianoEvent::Disconnected) | Err(RecvError::Closed) => break,
            Err(RecvError::Lagged(_)) => continue, /* the window was slow; skip */
        }
    }
    flush_lines(&sink, &mut lines);
    for watcher in &watchers {
        watcher.on_disconnected();
    }
    if shared.connection_id.load(Ordering::SeqCst) == connection_id {
        shared.drop_waiting_jobs(DropReason::LinkLost);
        let _ = link_lost.send(connection_id);
    }
}

fn flush_lines(sink: &SharedSink, lines: &mut Vec<String>) {
    if !lines.is_empty() {
        events::emit(sink, events::BOARD_LOG, &LogBatch { source: LogSource::Link, lines: std::mem::take(lines) });
    }
}
