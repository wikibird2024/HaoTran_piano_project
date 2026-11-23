//! Backtrace decode against the real firmware ELF (`just build` makes it).

use std::path::{Path, PathBuf};

use piano_core::backtrace::{decode_addresses, decode_panic, sha256_of_file};
use piano_protocol::panic_text::{BacktraceFrame, PanicBlock};

fn firmware_elf() -> Option<PathBuf> {
    let elf_path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../firmware/build/piano64.elf");
    if elf_path.exists() {
        Some(elf_path)
    } else {
        eprintln!("no firmware/build/piano64.elf (run `just build`), skipping");
        None
    }
}

/// Finds a function's address by its symbol, so the test survives rebuilds.
fn address_of(elf_path: &Path, function_name: &str) -> u32 {
    let loader = addr2line::Loader::new(elf_path).unwrap();
    let text = loader.get_section_range(b".flash.text").expect(".flash.text section");
    (text.begin..text.end)
        .step_by(2)
        .find(|&address| loader.find_symbol(address) == Some(function_name))
        .map(|address| address as u32)
        .unwrap_or_else(|| panic!("{function_name} not found"))
}

fn block_at(pc: u32, elf_sha256: Option<String>) -> PanicBlock {
    PanicBlock {
        reason: "Guru Meditation Error: Core  0 panic'ed (LoadProhibited).".into(),
        core: Some(0),
        frames: vec![BacktraceFrame { pc, sp: 0x3fc9_a8f0 }],
        is_corrupted: false,
        elf_sha256,
        lines: Vec::new(),
    }
}

#[test]
fn app_main_decodes_to_its_source_line() {
    let Some(elf_path) = firmware_elf() else { return };
    let address = address_of(&elf_path, "app_main");
    let locations = decode_addresses(&elf_path, &[address]).unwrap();
    let outer = locations.last().unwrap();
    assert_eq!(outer.function.as_deref(), Some("app_main"));
    assert!(outer.file.as_deref().unwrap_or("").ends_with("main/app_main.c"), "{outer:?}");
    assert!(outer.line.unwrap_or(0) > 0);
    assert!(!outer.is_inlined);
}

#[test]
fn hash_printed_by_another_build_is_flagged() {
    let Some(elf_path) = firmware_elf() else { return };
    let address = address_of(&elf_path, "app_main");
    let file_sha256 = sha256_of_file(&elf_path).unwrap();

    let same_build = decode_panic(&elf_path, &block_at(address, Some(file_sha256[..16].to_string()))).unwrap();
    assert!(!same_build.is_elf_mismatch);
    assert_eq!(same_build.elf_sha256, file_sha256);

    let other_build = decode_panic(&elf_path, &block_at(address, Some("0000000000000000".into()))).unwrap();
    assert!(other_build.is_elf_mismatch);

    let no_hash = decode_panic(&elf_path, &block_at(address, None)).unwrap();
    assert!(!no_hash.is_elf_mismatch, "no printed hash: nothing to compare");
}

#[test]
fn address_outside_the_firmware_still_gives_one_row() {
    let Some(elf_path) = firmware_elf() else { return };
    let locations = decode_addresses(&elf_path, &[0x0000_0010]).unwrap();
    assert_eq!(locations.len(), 1);
    assert_eq!(locations[0].file, None);
}

#[test]
fn missing_elf_is_a_readable_error() {
    let error = decode_addresses(Path::new("/no/such/piano64.elf"), &[0x4200_0000]).unwrap_err();
    assert!(error.to_string().starts_with("Cannot read the firmware file /no/such/piano64.elf"));
}
