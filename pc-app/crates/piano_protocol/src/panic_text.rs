//! Collects an ESP-IDF panic block from log lines and pulls out the backtrace.
//! Copied from Face_unlock `pc_tool` (`board_protocol/src/panic_block.rs`),
//! with our naming and snake_case payloads.
//!
//! What ESP-IDF v5.5.1 prints (`esp_system/panic.c`, `port/arch/xtensa/debug_helpers.c`):
//!
//! ```text
//! Guru Meditation Error: Core  0 panic'ed (LoadProhibited). Exception was unhandled.
//!
//! Core  0 register dump:
//! PC      : 0x42008a3c  PS      : 0x00060a30  A0      : 0x82008b12  A1      : 0x3fc9a8f0
//!
//! Backtrace: 0x42008a39:0x3fc9a8f0 0x42008b0f:0x3fc9a910 |<-CORRUPTED
//!
//! ELF file SHA256: 5c1d7e0f2a3b4c5d
//!
//! Rebooting...
//! ```
//!
//! The backtrace PCs are already moved back to the call instruction
//! (`esp_cpu_process_stack_pc`), so they are decoded as printed.

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct BacktraceFrame {
    pub pc: u32,
    pub sp: u32,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct PanicBlock {
    /// First line, e.g. `Guru Meditation Error: Core  0 panic'ed (LoadProhibited). ...`
    pub reason: String,
    pub core: Option<u32>,
    pub frames: Vec<BacktraceFrame>,
    /// The piano could not follow the stack to its end.
    pub is_corrupted: bool,
    /// Hex as printed; usually only the first characters of the hash.
    pub elf_sha256: Option<String>,
    pub lines: Vec<String>,
}

/// More lines than this and the block is closed anyway.
const BLOCK_LINES_MAX: usize = 400;

#[derive(Debug, Default)]
pub struct PanicCollector {
    lines: Vec<String>,
    is_active: bool,
}

impl PanicCollector {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn is_active(&self) -> bool {
        self.is_active
    }

    /// Feed one line (cleaned with [`clean_line`]). Returns the block when it
    /// is complete, and whether the line belongs to a panic block.
    pub fn push(&mut self, line: &str) -> (Option<PanicBlock>, bool) {
        if !self.is_active {
            if !is_panic_start(line) {
                return (None, false);
            }
            self.is_active = true;
            self.lines.clear();
            self.lines.push(line.to_string());
            return (None, true);
        }
        self.lines.push(line.to_string());
        let is_end = line.starts_with("Rebooting...")
            || line.starts_with("CPU halted")
            || line.starts_with("ESP-ROM:")
            || self.lines.len() >= BLOCK_LINES_MAX;
        if is_end {
            return (Some(self.finish()), true);
        }
        (None, true)
    }

    /// Close an unfinished block (the piano went silent or the port closed).
    pub fn finish(&mut self) -> PanicBlock {
        self.is_active = false;
        build_block(std::mem::take(&mut self.lines))
    }
}

/// Removes ESP-IDF colour codes and line ends.
pub fn clean_line(line: &str) -> String {
    let mut clean = String::with_capacity(line.len());
    let mut characters = line.chars().peekable();
    while let Some(character) = characters.next() {
        if character == '\x1b' && characters.peek() == Some(&'[') {
            /* skip up to the final letter of the escape code */
            for code_character in characters.by_ref() {
                if code_character.is_ascii_alphabetic() {
                    break;
                }
            }
            continue;
        }
        if character != '\r' && character != '\n' {
            clean.push(character);
        }
    }
    clean
}

/// True when the hash a panic printed (often only the first characters)
/// belongs to the ELF file with this full SHA-256. An empty hash never matches.
pub fn elf_sha256_matches(printed_sha256: &str, file_sha256: &str) -> bool {
    let printed = printed_sha256.trim().trim_end_matches('.').to_ascii_lowercase();
    !printed.is_empty() && file_sha256.to_ascii_lowercase().starts_with(&printed)
}

fn is_panic_start(line: &str) -> bool {
    line.starts_with("Guru Meditation Error:")
        || line.starts_with("abort() was called")
        || line.starts_with("assert failed:")
        || line.contains("***ERROR*** A stack overflow in task")
}

fn build_block(lines: Vec<String>) -> PanicBlock {
    let reason = lines.first().cloned().unwrap_or_default();
    let core = parse_core(&reason);
    let mut frames = Vec::new();
    let mut is_corrupted = false;
    let mut elf_sha256 = None;
    for line in &lines {
        if let Some(rest) = line.strip_prefix("Backtrace:") {
            let (parsed, corrupted) = parse_backtrace(rest);
            frames.extend(parsed);
            is_corrupted |= corrupted;
        } else if let Some(rest) = line.strip_prefix("ELF file SHA256:") {
            elf_sha256 = Some(rest.trim().to_string());
        }
    }
    PanicBlock { reason, core, frames, is_corrupted, elf_sha256, lines }
}

/// `Core  0 panic'ed` and `... on core 0` both carry the core number.
fn parse_core(reason: &str) -> Option<u32> {
    let rest = reason.split("Core").nth(1).or_else(|| reason.split("on core").nth(1))?;
    rest.split_whitespace().next()?.parse().ok()
}

/// Parses ` 0x4200abcd:0x3fcebbd0 0x42001234:0x3fcebbf0 |<-CORRUPTED`.
pub fn parse_backtrace(text: &str) -> (Vec<BacktraceFrame>, bool) {
    let mut frames = Vec::new();
    let mut is_corrupted = false;
    for token in text.split_whitespace() {
        if token.contains("CORRUPTED") {
            is_corrupted = true;
            continue;
        }
        let Some((pc_text, sp_text)) = token.split_once(':') else {
            continue;
        };
        if let (Some(pc), Some(sp)) = (parse_hex(pc_text), parse_hex(sp_text)) {
            frames.push(BacktraceFrame { pc, sp });
        }
    }
    (frames, is_corrupted)
}

fn parse_hex(text: &str) -> Option<u32> {
    let digits = text.trim().trim_start_matches("0x").trim_start_matches("0X");
    u32::from_str_radix(digits, 16).ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Laid out exactly as ESP-IDF v5.5.1 prints it (format strings in
    /// `panic.c`, `panic_arch.c`, `debug_helpers.c`), with colour codes and
    /// CR LF as they come off the UART.
    const IDF_PANIC_TEXT: &str = "I (5123) router: note 60 on\r\n\
Guru Meditation Error: Core  0 panic'ed (LoadProhibited). Exception was unhandled.\r\n\
\r\n\
Core  0 register dump:\r\n\
PC      : 0x42008a3c  PS      : 0x00060a30  A0      : 0x82008b12  A1      : 0x3fc9a8f0  \r\n\
EXCVADDR: 0x00000000  LBEG    : 0x40056f5c  LEND    : 0x40056f72  LCOUNT  : 0x00000000  \r\n\
\r\n\
\r\n\
Backtrace: 0x42008a39:0x3fc9a8f0 0x42008b0f:0x3fc9a910 0x4037a1d5:0x3fc9a930 |<-CORRUPTED\r\n\
\r\n\
\r\n\
ELF file SHA256: 5c1d7e0f2a3b4c5d\r\n\
\r\n\
Rebooting...\r\n\
\x1b[0;32mI (31) boot: ESP-IDF v5.5.1 2nd stage bootloader\x1b[0m\r\n";

    fn collect(text: &str) -> (Vec<PanicBlock>, usize) {
        let mut collector = PanicCollector::new();
        let mut blocks = Vec::new();
        let mut panic_line_count = 0;
        for line in text.split('\n') {
            let (block, is_panic_line) = collector.push(&clean_line(line));
            panic_line_count += usize::from(is_panic_line);
            blocks.extend(block);
        }
        (blocks, panic_line_count)
    }

    #[test]
    fn reads_the_idf_panic_text() {
        let (blocks, panic_line_count) = collect(IDF_PANIC_TEXT);
        assert_eq!(blocks.len(), 1);
        let block = &blocks[0];
        assert_eq!(block.core, Some(0));
        assert!(block.reason.contains("LoadProhibited"));
        assert_eq!(block.frames.len(), 3);
        assert_eq!(block.frames[0], BacktraceFrame { pc: 0x42008a39, sp: 0x3fc9a8f0 });
        assert_eq!(block.frames[2].pc, 0x4037a1d5);
        assert!(block.is_corrupted);
        assert_eq!(block.elf_sha256.as_deref(), Some("5c1d7e0f2a3b4c5d"));
        assert_eq!(block.lines.last().map(String::as_str), Some("Rebooting..."));
        assert_eq!(panic_line_count, block.lines.len(), "lines before and after are not panic lines");
    }

    #[test]
    fn clean_line_drops_colour_codes_and_line_ends() {
        assert_eq!(clean_line("\x1b[0;31mE (12) tag: bad\x1b[0m\r"), "E (12) tag: bad");
        assert_eq!(clean_line("plain"), "plain");
    }

    #[test]
    fn elf_hash_prefix_is_compared_without_case() {
        let file = "1a2b3c4d5e6f7788aabbccddeeff00112233445566778899aabbccddeeff0011";
        assert!(elf_sha256_matches("1a2b3c4d5", file));
        assert!(elf_sha256_matches(" 1A2B3C4D5E6F... ", file));
        assert!(!elf_sha256_matches("1a2b3c4d6", file));
        assert!(!elf_sha256_matches("", file));
        assert!(!elf_sha256_matches("...", file));
    }

    #[test]
    fn abort_gives_its_core_and_unfinished_blocks_can_be_closed() {
        let mut collector = PanicCollector::new();
        assert!(collector.push("abort() was called at PC 0x4037abcd on core 1").1);
        assert!(collector.push("Backtrace: 0x4037abcd:0x3fc00000").1);
        assert!(collector.is_active());
        let block = collector.finish();
        assert_eq!(block.core, Some(1));
        assert_eq!(block.frames.len(), 1);
        assert!(!block.is_corrupted);
        assert!(!collector.is_active());
    }

    #[test]
    fn a_new_boot_closes_a_block_without_rebooting_line() {
        let (blocks, _) = collect("assert failed: x\nBacktrace: 0x42000010:0x3fc00000\nESP-ROM:esp32s3-20210327\n");
        assert_eq!(blocks.len(), 1);
        assert_eq!(blocks[0].frames.len(), 1);
    }
}
