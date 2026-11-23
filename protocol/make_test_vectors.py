"""Writes test_vectors.json: byte-exact link frames for the C and Rust tests.

Independent of both: CRC from zlib, COBS written from the reference
description. Run again only when the protocol changes:
    python3 protocol/make_test_vectors.py
"""
import json
import struct
import zlib
from pathlib import Path

PROTO_CMD = {
    "HELLO": 0x01, "DEVICE_INFO": 0x02, "LOG": 0x03, "KEY_EVENT": 0x04,
    "GET_SETTINGS": 0x05, "SETTINGS": 0x06, "SET_SETTINGS": 0x07, "PLAY_NOTE": 0x08,
    "GET_STATS": 0x09, "STATS": 0x0A, "WIFI_SET": 0x0B,
    "OTA_BEGIN": 0x10, "OTA_DATA": 0x11, "OTA_END": 0x12, "OTA_FROM_URL": 0x13,
    "OTA_STATUS": 0x14, "OTA_ABORT": 0x15, "ALL_NOTES_OFF": 0x16,
    "REBOOT": 0x20, "REBOOT_TO_BOOTLOADER": 0x21, "ACK": 0x7E, "NACK": 0x7F,
}


def cobs_encode(raw: bytes) -> bytes:
    """Canonical COBS (no empty block after a final full 254-byte block)."""
    out = bytearray()
    block = bytearray()
    for index, byte in enumerate(raw):
        if byte == 0:
            out.append(len(block) + 1)
            out += block
            block = bytearray()
            continue
        block.append(byte)
        if len(block) == 254:
            out.append(255)
            out += block
            block = bytearray()
            if index == len(raw) - 1:
                return bytes(out)
    out.append(len(block) + 1)
    out += block
    return bytes(out)


def frame(command: str, seq: int, body: bytes) -> bytes:
    raw = struct.pack("<BH", PROTO_CMD[command], seq) + body
    raw += struct.pack("<I", zlib.crc32(raw) & 0xFFFFFFFF)
    return cobs_encode(raw) + b"\x00"


def main() -> None:
    pattern_1024 = bytes((i * 7 + 1) % 256 for i in range(1024))
    frame_cases = [
        ("hello", "HELLO", 1, b""),
        ("all_notes_off", "ALL_NOTES_OFF", 2, b""),
        ("ack", "ACK", 0x1234, b""),
        ("key_event", "KEY_EVENT", 0, bytes([5, 1, 100, 41])),
        ("set_settings", "SET_SETTINGS", 7, b'{"octave_shift":1}'),
        ("ota_begin", "OTA_BEGIN", 2, struct.pack("<I", 1_500_000) + bytes(range(32))),
        ("ota_data_with_zeros", "OTA_DATA", 300, struct.pack("<I", 0) + bytes([0, 0, 1, 0, 0xFF])),
        ("nack_wrong_offset", "NACK", 9, struct.pack("<BI", 5, 4000) + b"wrong offset"),
        ("body_251_no_zero", "LOG", 0xFFFF, bytes([0x41]) * 251),
        ("body_max_1024", "OTA_DATA", 65000, pattern_1024),
    ]
    cobs_cases = [
        ("empty", b""), ("one_zero", b"\x00"), ("two_zeros", b"\x00\x00"),
        ("zero_one_zero", b"\x00\x11\x00"), ("no_zero", b"\x11\x22\x33\x44"),
        ("full_block_254", bytes(range(1, 255))), ("block_255", bytes(range(0, 255))),
        ("block_255_no_zero", bytes(range(1, 256))),
        ("block_256_no_zero", bytes(range(1, 256)) + b"\x01"),
    ]
    crc_cases = [b"", b"123456789", b"Piano64", bytes(range(256))]

    vectors = {
        "comment": "Made by protocol/make_test_vectors.py. Hex strings, lower case.",
        "commands": PROTO_CMD,
        "frames": [
            {"name": name, "type": PROTO_CMD[command], "seq": seq,
             "body_hex": body.hex(), "wire_hex": frame(command, seq, body).hex()}
            for name, command, seq, body in frame_cases
        ],
        "cobs": [{"name": name, "input_hex": raw.hex(), "encoded_hex": cobs_encode(raw).hex()}
                 for name, raw in cobs_cases],
        "crc32": [{"input_hex": raw.hex(), "crc32": zlib.crc32(raw) & 0xFFFFFFFF} for raw in crc_cases],
    }
    out_path = Path(__file__).with_name("test_vectors.json")
    out_path.write_text(json.dumps(vectors, indent=1) + "\n")
    print(f"wrote {out_path}")


if __name__ == "__main__":
    main()
