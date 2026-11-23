//! Board worker rules (Docs/pc-app-architecture.md §3) against the in-memory piano.

use std::future::Future;
use std::pin::Pin;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use piano_core::board::{BoardError, BoardState, BoardWorker, ConnectTarget, Connector, Job, StopOutcome};
use piano_core::events::{RecordingSink, BOARD_KEY, BOARD_LOG};
use piano_core::memory_piano::{start_memory_piano, MemoryPiano, MemoryPianoState};
use piano_core::piano_protocol::protocol::*;
use piano_core::transport::TransportLink;
use serde_json::json;

/// Makes a new memory piano for every connect and keeps the handles.
#[derive(Default)]
struct MemoryConnector {
    pianos: Mutex<Vec<MemoryPiano>>,
    /// Settings for the next piano made.
    next_state: Mutex<Option<MemoryPianoState>>,
}

impl MemoryConnector {
    fn last(&self) -> MemoryPiano {
        self.pianos.lock().unwrap().last().expect("a piano was made").clone()
    }
    fn piano_count(&self) -> usize {
        self.pianos.lock().unwrap().len()
    }
}

impl Connector for MemoryConnector {
    fn open(&self, _target: ConnectTarget) -> Pin<Box<dyn Future<Output = anyhow::Result<TransportLink>> + Send>> {
        let state = self.next_state.lock().unwrap().take().unwrap_or_default();
        let (link, piano) = start_memory_piano(Arc::new(Mutex::new(state)));
        self.pianos.lock().unwrap().push(piano);
        Box::pin(async move { Ok(link) })
    }
}

struct Bench {
    worker: Arc<BoardWorker>,
    connector: Arc<MemoryConnector>,
    sink: Arc<RecordingSink>,
}

async fn connected_bench(state: MemoryPianoState) -> Bench {
    let connector = Arc::new(MemoryConnector::default());
    *connector.next_state.lock().unwrap() = Some(state);
    let sink = RecordingSink::new();
    let worker = Arc::new(BoardWorker::start(sink.clone(), connector.clone(), &tokio::runtime::Handle::current()));
    worker.submit(Job::Connect(ConnectTarget::Serial("/dev/fake".into()))).await.expect("connect");
    assert_eq!(worker.status().state, BoardState::Connected);
    Bench { worker, connector, sink }
}

fn slow(command: u8, delay_ms: u64) -> MemoryPianoState {
    let mut state = MemoryPianoState::default();
    state.slow_commands.insert(command, Duration::from_millis(delay_ms));
    state
}

fn submit_later(worker: &Arc<BoardWorker>, job: Job) -> tokio::task::JoinHandle<Result<serde_json::Value, BoardError>> {
    let worker = worker.clone();
    tokio::spawn(async move { worker.submit(job).await })
}

#[tokio::test]
async fn jobs_run_in_order() {
    let bench = connected_bench(MemoryPianoState::default()).await;
    let mut answers = Vec::new();
    for octave in 0..5 {
        answers.push(submit_later(&bench.worker, Job::SetSettings(json!({ "octave_shift": octave }))));
        tokio::time::sleep(Duration::from_millis(2)).await; /* fixes the queue order */
    }
    for answer in answers {
        answer.await.unwrap().unwrap();
    }
    let settings = bench.worker.submit(Job::GetSettings).await.unwrap();
    assert_eq!(settings["octave_shift"], 4);
}

#[tokio::test]
async fn stop_skips_the_queue_and_every_job_answers() {
    let bench = connected_bench(slow(PROTO_CMD_GET_SETTINGS, 3000)).await;
    let running = submit_later(&bench.worker, Job::GetSettings);
    tokio::time::sleep(Duration::from_millis(50)).await;
    let queued = submit_later(&bench.worker, Job::SetSettings(json!({ "volume": 10 })));
    tokio::time::sleep(Duration::from_millis(50)).await;

    let started = Instant::now();
    let report = bench.worker.stop_all().await;
    assert!(started.elapsed() < Duration::from_millis(500), "stop waited behind the job");
    assert_eq!(report.outcome, StopOutcome::Confirmed);
    assert_eq!(report.dropped_job_count, 1);

    assert!(matches!(running.await.unwrap(), Err(BoardError::Stopped)));
    assert!(matches!(queued.await.unwrap(), Err(BoardError::Stopped)));
    let piano = bench.connector.last();
    let state = piano.state.lock().unwrap();
    assert!(!state.received_commands.contains(&PROTO_CMD_SET_SETTINGS), "a dropped job ran");
}

#[tokio::test]
async fn stop_silences_the_piano_and_aborts_an_upload() {
    let bench = connected_bench(MemoryPianoState::default()).await;
    bench.worker.submit(Job::PlayNote { midi_note: 60, velocity: 100 }).await.unwrap();
    let report = bench.worker.stop_all().await;
    assert_eq!(report.outcome, StopOutcome::Confirmed);
    assert_eq!(report.released_note_count, 1);
    let piano = bench.connector.last();
    let state = piano.state.lock().unwrap();
    assert_eq!(state.all_notes_off_count, 1);
    assert_eq!(state.ota_abort_count, 1);
    assert!(state.sounding_notes.is_empty());
}

#[tokio::test]
async fn stop_on_old_firmware_releases_test_notes_one_by_one() {
    let state = MemoryPianoState { is_old_firmware: true, ..MemoryPianoState::default() };
    let bench = connected_bench(state).await;
    bench.worker.submit(Job::PlayNote { midi_note: 60, velocity: 100 }).await.unwrap();
    bench.worker.submit(Job::PlayNote { midi_note: 64, velocity: 100 }).await.unwrap();
    let report = bench.worker.stop_all().await;
    assert_eq!(report.outcome, StopOutcome::NotesReleasedOnly);
    assert!(report.text.contains("released 2"), "{}", report.text);
    assert!(bench.connector.last().state.lock().unwrap().sounding_notes.is_empty());
}

#[tokio::test]
async fn stop_without_a_link_says_it_is_not_a_power_switch() {
    let sink = RecordingSink::new();
    let worker = BoardWorker::start(sink, Arc::new(MemoryConnector::default()), &tokio::runtime::Handle::current());
    let report = worker.stop_all().await;
    assert_eq!(report.outcome, StopOutcome::NotConnected);
    assert!(report.text.contains("switch it off"));
}

#[tokio::test]
async fn stop_waits_for_at_most_one_timeout() {
    let mut state = MemoryPianoState::default();
    state.silent_commands.insert(PROTO_CMD_ALL_NOTES_OFF);
    state.silent_commands.insert(PROTO_CMD_OTA_ABORT);
    state.silent_commands.insert(PROTO_CMD_PLAY_NOTE);
    let bench = connected_bench(state).await;
    let started = Instant::now();
    let report = bench.worker.stop_all().await;
    assert_eq!(report.outcome, StopOutcome::NoReply);
    assert!(started.elapsed() < Duration::from_millis(2000));
    assert!(report.text.contains("switch it off"));
}

#[tokio::test]
async fn only_one_stats_read_waits() {
    let bench = connected_bench(slow(PROTO_CMD_GET_STATS, 300)).await;
    let first = submit_later(&bench.worker, Job::GetStats);
    tokio::time::sleep(Duration::from_millis(30)).await;
    let second = bench.worker.submit(Job::GetStats).await;
    assert!(matches!(second, Err(BoardError::Busy(_))));
    assert!(first.await.unwrap().is_ok());
    assert!(bench.worker.submit(Job::GetStats).await.is_ok(), "the flag must clear");
}

#[tokio::test]
async fn a_late_reply_from_before_a_stop_is_ignored() {
    let bench = connected_bench(slow(PROTO_CMD_GET_SETTINGS, 300)).await;
    let stopped = submit_later(&bench.worker, Job::GetSettings);
    tokio::time::sleep(Duration::from_millis(30)).await;
    bench.worker.stop_all().await;
    assert!(matches!(stopped.await.unwrap(), Err(BoardError::Stopped)));
    tokio::time::sleep(Duration::from_millis(400)).await; /* the old reply arrives now */
    let stats = bench.worker.submit(Job::GetStats).await.unwrap();
    assert_eq!(stats["scan_count"], 1, "got the old settings reply instead of stats");
}

#[tokio::test]
async fn link_loss_drops_queued_jobs_then_reconnects_once() {
    let bench = connected_bench(slow(PROTO_CMD_GET_SETTINGS, 3000)).await;
    let running = submit_later(&bench.worker, Job::GetSettings);
    tokio::time::sleep(Duration::from_millis(30)).await;
    let queued = submit_later(&bench.worker, Job::SetSettings(json!({ "volume": 1 })));
    tokio::time::sleep(Duration::from_millis(30)).await;

    bench.connector.last().unplug();
    assert!(running.await.unwrap().is_err());
    let queued_result = queued.await.unwrap();
    assert!(matches!(queued_result, Err(BoardError::LinkLost)), "queued job got {queued_result:?}");
    assert_eq!(bench.worker.status().state, BoardState::Reconnecting);

    let deadline = Instant::now() + Duration::from_secs(5);
    while bench.worker.status().state != BoardState::Connected {
        assert!(Instant::now() < deadline, "did not reconnect");
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    assert_eq!(bench.connector.piano_count(), 2, "reconnect attempts stacked");
    let new_piano = bench.connector.last();
    assert!(!new_piano.state.lock().unwrap().received_commands.contains(&PROTO_CMD_SET_SETTINGS));
}

#[tokio::test]
async fn our_own_disconnect_does_not_reconnect() {
    let bench = connected_bench(MemoryPianoState::default()).await;
    bench.worker.submit(Job::Disconnect).await.unwrap();
    tokio::time::sleep(Duration::from_millis(1500)).await;
    assert_eq!(bench.worker.status().state, BoardState::Disconnected);
    assert_eq!(bench.connector.piano_count(), 1);
    assert!(matches!(bench.worker.submit(Job::GetSettings).await, Err(BoardError::NotConnected)));
}

#[tokio::test]
async fn logs_come_in_batches_and_keys_at_once() {
    let bench = connected_bench(MemoryPianoState::default()).await;
    let piano = bench.connector.last();
    for line in ["I (1) boot: one", "I (2) boot: two", "I (3) boot: three"] {
        piano.send_log(line).await;
    }
    piano.send_key(5, true, 100, 41).await;
    tokio::time::sleep(Duration::from_millis(150)).await;

    let batches = bench.sink.events_named(BOARD_LOG);
    assert_eq!(batches.len(), 1, "{batches:?}");
    assert_eq!(batches[0]["lines"].as_array().unwrap().len(), 3);
    let keys = bench.sink.events_named(BOARD_KEY);
    assert_eq!(keys.len(), 1);
    assert_eq!(keys[0]["key_index"], 5);
}
