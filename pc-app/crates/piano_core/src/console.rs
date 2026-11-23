//! The DevKit "UART" port: ESP-IDF's console at 115200. A panic is printed
//! only here (the link task is dead by then), so the Logs page reads this
//! port as a second log source and every source has its own panic watcher.
//!
//! The reader never writes to the port. On open, Linux raises DTR and RTS;
//! the DevKit's auto-reset circuit turns DTR alone into "IO0 low" (flash
//! mode at the next reset) and RTS alone into "EN low" (reset). So RTS goes
//! off first, then DTR: the chip is never reset or left set for flash mode.

use std::io::Read;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use anyhow::{Context, Result};
use piano_protocol::panic_text::{clean_line, PanicBlock, PanicCollector};
use serde::Serialize;
use serde_json::Value;

use crate::board::LineWatcher;
use crate::events::{self, LogBatch, LogSource, SharedSink};
use crate::transport::is_pty;

pub const CONSOLE_BAUD: u32 = 115_200;
const READ_TIMEOUT: Duration = Duration::from_millis(100);
const BATCH_MAX_AGE: Duration = Duration::from_millis(50);
const BATCH_MAX_LINES: usize = 200;
/// A console line longer than this is cut (binary noise, wrong baud rate).
const LINE_MAX_BYTES: usize = 1024;

#[derive(Debug, Clone, Serialize)]
pub struct PanicEvent {
    pub source: LogSource,
    pub block: PanicBlock,
}

/// Finds panic blocks in one source's lines and sends `board:panic`.
pub struct PanicWatcher {
    source: LogSource,
    collector: Mutex<PanicCollector>,
    sink: SharedSink,
}

impl PanicWatcher {
    pub fn new(source: LogSource, sink: SharedSink) -> Arc<Self> {
        Arc::new(Self { source, collector: Mutex::new(PanicCollector::new()), sink })
    }

    fn send(&self, block: PanicBlock) {
        events::emit(&self.sink, events::BOARD_PANIC, &PanicEvent { source: self.source, block });
    }

    /// The source stopped: a half-read panic is still worth showing.
    pub fn close_open_block(&self) {
        let mut collector = self.collector.lock().unwrap();
        if collector.is_active() {
            let block = collector.finish();
            drop(collector);
            self.send(block);
        }
    }
}

impl LineWatcher for PanicWatcher {
    fn on_connected(&self, _device_info: &Value) {}

    fn on_line(&self, line: &str) {
        let (block, _) = self.collector.lock().unwrap().push(&clean_line(line));
        if let Some(block) = block {
            self.send(block);
        }
    }

    fn on_disconnected(&self) {
        self.close_open_block();
    }
}

/// Reads the console port on its own thread until closed or unplugged.
pub struct ConsoleReader {
    port_path: String,
    is_stop_wanted: Arc<AtomicBool>,
    thread: Option<JoinHandle<()>>,
}

impl ConsoleReader {
    pub fn open(port_path: &str, sink: SharedSink) -> Result<Self> {
        let builder = serialport::new(port_path, CONSOLE_BAUD).timeout(READ_TIMEOUT);
        /* A pty (the fake piano) keeps the exclusive lock of a crashed app
        while the fake holds its other end, so it could never be opened again. */
        #[cfg(unix)]
        let builder = builder.exclusive(!is_pty(port_path));
        let mut port = builder.open().with_context(|| format!("cannot open {port_path}"))?;
        if !is_pty(port_path) {
            /* order matters: see the module comment */
            port.write_request_to_send(false)?;
            port.write_data_terminal_ready(false)?;
        }
        let is_stop_wanted = Arc::new(AtomicBool::new(false));
        let stop_flag = is_stop_wanted.clone();
        let path = port_path.to_string();
        let thread = std::thread::Builder::new()
            .name("console-reader".into())
            .spawn(move || read_until_stopped(port, &path, &stop_flag, &sink))?;
        Ok(Self { port_path: port_path.to_string(), is_stop_wanted, thread: Some(thread) })
    }

    pub fn port_path(&self) -> &str {
        &self.port_path
    }

    /// False once the port was unplugged or closed.
    pub fn is_reading(&self) -> bool {
        self.thread.as_ref().is_some_and(|thread| !thread.is_finished())
    }

    /// Stops the reader and frees the port (waits at most one read timeout).
    pub fn close(mut self) {
        self.stop_and_join();
    }

    fn stop_and_join(&mut self) {
        self.is_stop_wanted.store(true, Ordering::SeqCst);
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

impl Drop for ConsoleReader {
    fn drop(&mut self) {
        self.stop_and_join();
    }
}

fn read_until_stopped(mut port: Box<dyn serialport::SerialPort>, port_path: &str, is_stop_wanted: &AtomicBool, sink: &SharedSink) {
    let panic_watcher = PanicWatcher::new(LogSource::Console, sink.clone());
    let mut splitter = LineSplitter::default();
    let mut lines: Vec<String> = Vec::new();
    let mut oldest_line_at = Instant::now();
    let mut buffer = [0u8; 512];
    let end_text = loop {
        if is_stop_wanted.load(Ordering::SeqCst) {
            break "console port closed".to_string();
        }
        match port.read(&mut buffer) {
            Ok(0) => {}
            Ok(byte_count) => {
                for line in splitter.push(&buffer[..byte_count]) {
                    panic_watcher.on_line(&line);
                    if lines.is_empty() {
                        oldest_line_at = Instant::now();
                    }
                    lines.push(clean_line(&line));
                }
            }
            Err(error) if error.kind() == std::io::ErrorKind::TimedOut => {}
            Err(error) => break format!("console port {port_path} lost: {error}"),
        }
        if lines.len() >= BATCH_MAX_LINES || (!lines.is_empty() && oldest_line_at.elapsed() >= BATCH_MAX_AGE) {
            send_lines(sink, &mut lines);
        }
    };
    lines.extend(splitter.take_rest());
    lines.push(end_text);
    send_lines(sink, &mut lines);
    panic_watcher.close_open_block();
}

fn send_lines(sink: &SharedSink, lines: &mut Vec<String>) {
    if !lines.is_empty() {
        events::emit(sink, events::BOARD_LOG, &LogBatch { source: LogSource::Console, lines: std::mem::take(lines) });
    }
}

/// Bytes → whole lines (without the line end).
#[derive(Default)]
pub struct LineSplitter {
    pending: Vec<u8>,
}

impl LineSplitter {
    pub fn push(&mut self, bytes: &[u8]) -> Vec<String> {
        let mut lines = Vec::new();
        for &byte in bytes {
            if byte == b'\n' {
                lines.push(self.take_line());
            } else if self.pending.len() < LINE_MAX_BYTES {
                self.pending.push(byte);
            } else {
                lines.push(self.take_line());
                self.pending.push(byte);
            }
        }
        lines
    }

    /// What is left without a line end, if anything.
    pub fn take_rest(&mut self) -> Option<String> {
        (!self.pending.is_empty()).then(|| self.take_line())
    }

    fn take_line(&mut self) -> String {
        let line = String::from_utf8_lossy(&self.pending).trim_end_matches('\r').to_string();
        self.pending.clear();
        line
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn splitter_joins_pieces_and_drops_cr() {
        let mut splitter = LineSplitter::default();
        assert!(splitter.push(b"Guru Medi").is_empty());
        assert_eq!(splitter.push(b"tation\r\nBack"), vec!["Guru Meditation".to_string()]);
        assert_eq!(splitter.take_rest().as_deref(), Some("Back"));
        assert_eq!(splitter.take_rest(), None);
    }

    #[test]
    fn splitter_cuts_endless_lines() {
        let mut splitter = LineSplitter::default();
        let lines = splitter.push(&[b'x'; LINE_MAX_BYTES + 10]);
        assert_eq!(lines.len(), 1);
        assert_eq!(lines[0].len(), LINE_MAX_BYTES);
    }
}
