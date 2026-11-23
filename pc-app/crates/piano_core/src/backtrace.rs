//! Backtrace addresses → function, file and line, from the firmware ELF's
//! debug info (addr2line crate, no ESP-IDF needed on the PC).
//! Copied from Face_unlock `pc_tool` (`bench_core/src/backtrace.rs`); the
//! toolchain-binary fallback is left out.

use std::path::Path;

use piano_protocol::panic_text::{elf_sha256_matches, PanicBlock};
use serde::Serialize;
use sha2::{Digest, Sha256};

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct FrameLocation {
    pub address: u32,
    pub function: Option<String>,
    pub file: Option<String>,
    pub line: Option<u32>,
    /// Inlined into the frame that follows it (same address).
    pub is_inlined: bool,
}

#[derive(Debug, Clone, Serialize)]
pub struct DecodedPanic {
    pub elf_path: String,
    pub elf_sha256: String,
    /// The panic printed the hash of another build: the places below may be wrong.
    pub is_elf_mismatch: bool,
    pub locations: Vec<FrameLocation>,
}

#[derive(Debug, thiserror::Error)]
pub enum BacktraceError {
    #[error("Cannot read the firmware file {path}: {error}")]
    Read { path: String, error: String },
}

/// Looks up every backtrace address of `block` in the ELF at `elf_path`.
/// Loading a large ELF takes a moment: call it off the async threads.
pub fn decode_panic(elf_path: &Path, block: &PanicBlock) -> Result<DecodedPanic, BacktraceError> {
    let elf_sha256 = sha256_of_file(elf_path)?;
    let is_elf_mismatch = block
        .elf_sha256
        .as_deref()
        .is_some_and(|printed| !elf_sha256_matches(printed, &elf_sha256));
    let addresses: Vec<u32> = block.frames.iter().map(|frame| frame.pc).collect();
    Ok(DecodedPanic {
        elf_path: elf_path.display().to_string(),
        elf_sha256,
        is_elf_mismatch,
        locations: decode_addresses(elf_path, &addresses)?,
    })
}

/// Inlined callers come first and the real frame last, like `addr2line -i`.
/// An address without line info still gets its symbol name when there is one.
pub fn decode_addresses(elf_path: &Path, addresses: &[u32]) -> Result<Vec<FrameLocation>, BacktraceError> {
    let loader = addr2line::Loader::new(elf_path).map_err(|error| read_error(elf_path, error.to_string()))?;
    let mut locations = Vec::new();
    for &address in addresses {
        let mut frames_for_address = Vec::new();
        if let Ok(mut frames) = loader.find_frames(u64::from(address)) {
            while let Ok(Some(frame)) = frames.next() {
                let function = frame
                    .function
                    .as_ref()
                    .and_then(|name| name.demangle().ok().map(|text| text.to_string()));
                let (file, line) = match frame.location {
                    Some(location) => (location.file.map(str::to_string), location.line),
                    None => (None, None),
                };
                frames_for_address.push(FrameLocation { address, function, file, line, is_inlined: true });
            }
        }
        match frames_for_address.last_mut() {
            Some(outer) => outer.is_inlined = false,
            None => frames_for_address.push(FrameLocation {
                address,
                function: loader.find_symbol(u64::from(address)).map(str::to_string),
                file: None,
                line: None,
                is_inlined: false,
            }),
        }
        locations.extend(frames_for_address);
    }
    Ok(locations)
}

/// The ELF `just build` makes, when this app was built from the repo.
pub fn default_elf_path() -> Option<std::path::PathBuf> {
    let elf_path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../firmware/build/piano64.elf");
    elf_path.canonicalize().ok()
}

pub fn sha256_of_file(path: &Path) -> Result<String, BacktraceError> {
    let bytes = std::fs::read(path).map_err(|error| read_error(path, error.to_string()))?;
    Ok(Sha256::digest(&bytes).iter().map(|byte| format!("{byte:02x}")).collect())
}

fn read_error(path: &Path, error: String) -> BacktraceError {
    BacktraceError::Read { path: path.display().to_string(), error }
}
