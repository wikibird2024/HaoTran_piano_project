//! End to end: the real board worker and the real USB serial transport
//! against `tools/fake_piano.py` on a pty (needs `python3`, stdlib only).

use std::io::{BufRead, BufReader};
use std::process::{Child, Command, Stdio};
use std::sync::Arc;
use std::time::Duration;

use piano_core::board::{BoardState, BoardWorker, ConnectTarget, Job, RealConnector, StopOutcome};
use piano_core::console::ConsoleReader;
use piano_core::events::{RecordingSink, SharedSink, BOARD_KEY, BOARD_LOG, BOARD_PANIC, OTA_PROGRESS};
use serde_json::json;

const FAKE_PIANO: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../tools/fake_piano.py");
const PORT_LINE_START: &str = "FAKE_PIANO_PORT=";
const CONSOLE_LINE_START: &str = "FAKE_PIANO_CONSOLE=";

/// The fake piano process; killed when the test ends.
struct FakePiano {
    process: Child,
    port_path: String,
    /// Set when started with `--console-path`.
    console_path: Option<String>,
}

impl FakePiano {
    fn start(extra_args: &[&str]) -> Self {
        let mut process = Command::new("python3")
            .arg(FAKE_PIANO)
            .args(extra_args)
            .stdout(Stdio::piped())
            .spawn()
            .expect("python3 runs tools/fake_piano.py");
        let mut output = BufReader::new(process.stdout.take().unwrap());
        let mut read_value = |line_start: &str| {
            let mut line = String::new();
            output.read_line(&mut line).unwrap();
            line.trim().strip_prefix(line_start).expect(line_start).to_string()
        };
        let port_path = read_value(PORT_LINE_START);
        let console_path = extra_args.contains(&"--console-path").then(|| read_value(CONSOLE_LINE_START));
        Self { process, port_path, console_path }
    }
}

impl Drop for FakePiano {
    fn drop(&mut self) {
        let _ = self.process.kill();
        let _ = self.process.wait();
    }
}

async fn connect(fake: &FakePiano) -> (BoardWorker, Arc<RecordingSink>) {
    let sink = RecordingSink::new();
    let worker = BoardWorker::start(sink.clone(), Arc::new(RealConnector), &tokio::runtime::Handle::current());
    let device_info = worker.submit(Job::Connect(ConnectTarget::Serial(fake.port_path.clone()))).await.expect("connect");
    assert_eq!(device_info["firmware"], "0.1.0-fake");
    assert_eq!(worker.status().state, BoardState::Connected);
    (worker, sink)
}

/// An app image the piano takes: ESP magic byte and project name "piano64".
fn piano_image(size: usize) -> Vec<u8> {
    let mut image: Vec<u8> = (0..size).map(|index| (index * 13 + 5) as u8).collect();
    image[0] = 0xE9;
    let name_at = 24 + 8 + 48;
    image[name_at..name_at + 32].fill(0);
    image[name_at..name_at + 7].copy_from_slice(b"piano64");
    image
}

#[tokio::test(flavor = "multi_thread")]
async fn settings_round_trip_over_a_real_serial_port() {
    let fake = FakePiano::start(&[]);
    let (worker, _sink) = connect(&fake).await;
    let settings = worker.submit(Job::SetSettings(json!({ "transpose": 2, "wifi_password": "x" }))).await.unwrap();
    assert_eq!(settings["transpose"], 2);
    assert_eq!(settings["has_wifi_password"], true);
    assert!(settings.get("wifi_password").is_none(), "the password is write only");
    let error = worker.submit(Job::SetSettings(json!({ "octave_shift": 9 }))).await.unwrap_err();
    assert!(error.to_string().contains("octave_shift must be -3..3"), "{error}");
    assert_eq!(worker.submit(Job::GetSettings).await.unwrap()["transpose"], 2, "all or nothing");
    assert!(worker.submit(Job::GetStats).await.unwrap()["scan_count"].is_u64());
}

#[tokio::test(flavor = "multi_thread")]
async fn stop_all_silences_a_held_test_note() {
    let fake = FakePiano::start(&[]);
    let (worker, _sink) = connect(&fake).await;
    worker.submit(Job::PlayNote { midi_note: 60, velocity: 100 }).await.unwrap();
    let report = worker.stop_all().await;
    assert_eq!(report.outcome, StopOutcome::Confirmed, "{}", report.text);
    assert_eq!(report.released_note_count, 1);
    assert_eq!(worker.submit(Job::GetStats).await.unwrap()["sound_voices"], 0);
}

#[tokio::test(flavor = "multi_thread")]
async fn firmware_upload_reaches_ready() {
    let fake = FakePiano::start(&[]);
    let (worker, sink) = connect(&fake).await;
    let image = piano_image(25_000);
    worker.submit(Job::UploadFirmware(image.clone())).await.expect("upload");
    let progress = sink.events_named(OTA_PROGRESS);
    assert_eq!(progress.last().unwrap()["sent_bytes"], image.len());
}

#[tokio::test(flavor = "multi_thread")]
async fn logs_and_keys_reach_the_sink() {
    let fake = FakePiano::start(&["--demo-every-ms", "50"]);
    let (worker, sink) = connect(&fake).await;
    tokio::time::sleep(Duration::from_millis(400)).await;
    let link_lines = log_lines(&sink, "link");
    assert!(link_lines.iter().any(|line| line.contains("demo")), "{link_lines:?}");
    let keys = sink.events_named(BOARD_KEY);
    assert!(keys.iter().any(|key| key["is_pressed"] == true), "{keys:?}");
    drop(worker);
}

fn log_lines(sink: &RecordingSink, source: &str) -> Vec<String> {
    sink.events_named(BOARD_LOG)
        .iter()
        .filter(|batch| batch["source"] == source)
        .flat_map(|batch| batch["lines"].as_array().unwrap().clone())
        .map(|line| line.as_str().unwrap().to_string())
        .collect()
}

#[tokio::test(flavor = "multi_thread")]
async fn panic_on_the_console_port_becomes_a_panic_event() {
    let fake = FakePiano::start(&["--demo-every-ms", "50", "--console-path", &temp_console_path(), "--panic"]);
    let sink = RecordingSink::new();
    let shared_sink: SharedSink = sink.clone();
    let console = ConsoleReader::open(fake.console_path.as_deref().unwrap(), shared_sink).expect("console opens");
    let (worker, link_sink) = connect(&fake).await; /* the fake panics after HELLO */
    tokio::time::sleep(Duration::from_millis(400)).await;

    let panics = sink.events_named(BOARD_PANIC);
    assert_eq!(panics.len(), 1, "{panics:?}");
    assert_eq!(panics[0]["source"], "console");
    assert_eq!(panics[0]["block"]["core"], 0);
    assert_eq!(panics[0]["block"]["frames"][0]["pc"], 0x4200_8a39);
    assert_eq!(panics[0]["block"]["frames"].as_array().unwrap().len(), 3);
    let console_lines = log_lines(&sink, "console");
    assert!(console_lines.iter().any(|line| line == "Rebooting..."), "{console_lines:?}");
    assert!(console_lines.iter().any(|line| line.starts_with("I (")), "colour codes are gone: {console_lines:?}");
    assert!(link_sink.events_named(BOARD_PANIC).is_empty(), "the link never carries a panic");

    assert!(console.is_reading());
    console.close();
    let end_lines = log_lines(&sink, "console");
    assert_eq!(end_lines.last().map(String::as_str), Some("console port closed"));
    drop(worker);
}

fn temp_console_path() -> String {
    std::env::temp_dir().join(format!("fake_piano_console_{}_{:?}", std::process::id(), std::thread::current().id()))
        .display()
        .to_string()
}

#[tokio::test(flavor = "multi_thread")]
async fn killed_piano_means_link_lost_then_reconnecting() {
    let mut fake = FakePiano::start(&[]);
    let (worker, _sink) = connect(&fake).await;
    fake.process.kill().unwrap();
    fake.process.wait().unwrap();
    let deadline = tokio::time::Instant::now() + Duration::from_secs(3);
    while worker.status().state == BoardState::Connected {
        assert!(tokio::time::Instant::now() < deadline, "the worker never saw the link end");
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    assert!(matches!(worker.status().state, BoardState::Reconnecting | BoardState::Disconnected));
}

#[tokio::test(flavor = "multi_thread")]
async fn a_second_session_can_connect_after_the_first_closes() {
    let fake = FakePiano::start(&[]);
    let (first_worker, _sink) = connect(&fake).await;
    first_worker.submit(Job::Disconnect).await.unwrap();
    drop(first_worker);
    tokio::time::sleep(Duration::from_millis(300)).await; /* the serial threads let go of the port */
    let (second_worker, _sink) = connect(&fake).await;
    assert!(second_worker.submit(Job::GetStats).await.is_ok());
}
