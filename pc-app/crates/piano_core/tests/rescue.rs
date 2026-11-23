use std::path::PathBuf;

use piano_core::rescue::{load_flasher_args, load_parts, merged_image_part};

fn temp_folder(name: &str) -> PathBuf {
    let folder = std::env::temp_dir().join(format!("piano_core_{name}_{}", std::process::id()));
    std::fs::create_dir_all(folder.join("bootloader")).unwrap();
    folder
}

#[test]
fn flasher_args_parts_are_read_in_address_order() {
    let folder = temp_folder("args");
    std::fs::write(folder.join("bootloader/bootloader.bin"), [0xE9, 1, 2]).unwrap();
    std::fs::write(folder.join("piano64.bin"), [0xE9, 9]).unwrap();
    std::fs::write(
        folder.join("flasher_args.json"),
        r#"{"flash_files": {"0x20000": "piano64.bin", "0x0": "bootloader/bootloader.bin"}}"#,
    )
    .unwrap();
    let parts = load_flasher_args(&folder.join("flasher_args.json")).unwrap();
    assert_eq!(parts.iter().map(|part| part.address).collect::<Vec<_>>(), vec![0, 0x20000]);
    assert_eq!(parts[1].bytes, vec![0xE9, 9]);
    std::fs::remove_dir_all(folder).unwrap();
}

#[test]
fn flasher_args_without_bootloader_is_refused() {
    let folder = temp_folder("no_boot");
    std::fs::write(folder.join("piano64.bin"), [0xE9]).unwrap();
    std::fs::write(folder.join("flasher_args.json"), r#"{"flash_files": {"0x20000": "piano64.bin"}}"#).unwrap();
    assert!(load_flasher_args(&folder.join("flasher_args.json")).is_err());
    std::fs::remove_dir_all(folder).unwrap();
}

#[test]
fn real_firmware_build_is_readable_when_present() {
    let path = PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../firmware/build/flasher_args.json"));
    if !path.exists() {
        return; /* firmware not built on this machine */
    }
    let parts = load_flasher_args(&path).unwrap();
    assert!(parts.iter().any(|part| part.address == 0x20000), "app goes to ota_0");
}

#[test]
fn merged_image_needs_the_magic_byte() {
    assert!(merged_image_part(vec![0u8; 10]).is_err());
    assert_eq!(merged_image_part(vec![0xE9, 0]).unwrap()[0].address, 0);
}

#[test]
fn load_parts_picks_the_reader_by_file_type() {
    let folder = temp_folder("pick");
    std::fs::write(folder.join("bootloader/bootloader.bin"), [0xE9]).unwrap();
    std::fs::write(folder.join("flasher_args.json"), r#"{"flash_files": {"0x0": "bootloader/bootloader.bin"}}"#).unwrap();
    std::fs::write(folder.join("merged.bin"), [0xE9, 7, 7]).unwrap();
    assert_eq!(load_parts(&folder.join("flasher_args.json")).unwrap()[0].bytes, vec![0xE9]);
    assert_eq!(load_parts(&folder.join("merged.bin")).unwrap()[0].bytes, vec![0xE9, 7, 7]);
    assert!(load_parts(&folder.join("missing.bin")).is_err());
    std::fs::remove_dir_all(folder).unwrap();
}
