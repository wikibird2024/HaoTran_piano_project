//! The same byte-exact vectors the firmware host tests use.

use piano_protocol::codec::{cobs_decode, cobs_encode, crc32, encode_frame, Decoder};
use piano_protocol::protocol::COMMANDS;
use serde_json::Value;

fn vectors() -> Value {
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../protocol/test_vectors.json");
    serde_json::from_str(&std::fs::read_to_string(path).expect("protocol/test_vectors.json")).unwrap()
}

fn hex_field(item: &Value, name: &str) -> Vec<u8> {
    hex::decode(item[name].as_str().unwrap()).unwrap()
}

#[test]
fn crc32_matches() {
    for item in vectors()["crc32"].as_array().unwrap() {
        assert_eq!(crc32(&hex_field(item, "input_hex")) as u64, item["crc32"].as_u64().unwrap());
    }
}

#[test]
fn cobs_matches_both_ways() {
    for item in vectors()["cobs"].as_array().unwrap() {
        let name = item["name"].as_str().unwrap();
        let input = hex_field(item, "input_hex");
        let encoded = hex_field(item, "encoded_hex");
        assert_eq!(cobs_encode(&input), encoded, "{name}");
        assert_eq!(cobs_decode(&encoded).unwrap(), input, "{name}");
    }
}

#[test]
fn frames_match_and_decode_byte_by_byte() {
    for item in vectors()["frames"].as_array().unwrap() {
        let name = item["name"].as_str().unwrap();
        let frame_type = item["type"].as_u64().unwrap() as u8;
        let seq = item["seq"].as_u64().unwrap() as u16;
        let body = hex_field(item, "body_hex");
        let wire = hex_field(item, "wire_hex");
        assert_eq!(encode_frame(frame_type, seq, &body).unwrap(), wire, "{name}");

        let mut decoder = Decoder::new();
        let mut frames = Vec::new();
        for byte in &wire {
            frames.extend(decoder.push(*byte));
        }
        assert_eq!(frames.len(), 1, "{name}");
        assert_eq!((frames[0].frame_type, frames[0].seq), (frame_type, seq), "{name}");
        assert_eq!(frames[0].body, body, "{name}");
    }
}

#[test]
fn command_numbers_match() {
    let commands = &vectors()["commands"];
    assert_eq!(commands.as_object().unwrap().len(), COMMANDS.len());
    for (name, number) in COMMANDS {
        assert_eq!(commands[name].as_u64().unwrap(), number as u64, "{name}");
    }
}

#[test]
fn corrupt_frame_is_dropped_then_resync() {
    let mut wire = encode_frame(0x01, 5, b"abc").unwrap();
    wire[2] ^= 0x40;
    let mut decoder = Decoder::new();
    assert!(decoder.push_bytes(&wire).is_empty());
    assert_eq!(decoder.crc_error_count, 1);
    let good = encode_frame(0x09, 6, &[]).unwrap();
    assert_eq!(decoder.push_bytes(&good)[0].seq, 6);
}

#[test]
fn body_too_long_is_refused() {
    assert!(encode_frame(0x03, 0, &[1u8; 1025]).is_err());
}
