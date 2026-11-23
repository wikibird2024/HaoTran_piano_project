"""Piano64 link codec for the Python tools (fake piano, bench runner).

Frame (Docs/protocol.md section 1):
    before COBS:  | type u8 | seq u16 LE | body 0..1024 | crc32 LE |
    on the wire:  COBS(frame) 00

Standard library only. Tested against protocol/test_vectors.json by
test_piano_link.py. Own code on purpose: protocol/make_test_vectors.py is the
independent reference and nothing imports it.
"""
from __future__ import annotations

import json
import struct
import zlib
from dataclasses import dataclass

BODY_MAX_BYTES = 1024
HEADER_BYTES = 3  # type + seq
CRC_BYTES = 4
OTA_CHUNK_BYTES = 1000
OTA_WINDOW_FRAMES = 4
BAD_CRC_TEXT = "bad CRC"

COMMANDS = {
    "HELLO": 0x01, "DEVICE_INFO": 0x02, "LOG": 0x03, "KEY_EVENT": 0x04,
    "GET_SETTINGS": 0x05, "SETTINGS": 0x06, "SET_SETTINGS": 0x07, "PLAY_NOTE": 0x08,
    "GET_STATS": 0x09, "STATS": 0x0A, "WIFI_SET": 0x0B,
    "OTA_BEGIN": 0x10, "OTA_DATA": 0x11, "OTA_END": 0x12, "OTA_FROM_URL": 0x13,
    "OTA_STATUS": 0x14, "OTA_ABORT": 0x15, "ALL_NOTES_OFF": 0x16,
    "REBOOT": 0x20, "REBOOT_TO_BOOTLOADER": 0x21, "ACK": 0x7E, "NACK": 0x7F,
}
COMMAND_NAMES = {code: name for name, code in COMMANDS.items()}

ERRORS = {
    "UNKNOWN_COMMAND": 1, "BAD_BODY": 2, "BUSY": 3, "OTA_NOT_STARTED": 4,
    "OTA_WRONG_OFFSET": 5, "OTA_FAILED": 6, "BAD_SETTINGS": 7, "NOT_ALLOWED": 8,
}


class CodecError(ValueError):
    """A frame that cannot be sent or was received broken."""


@dataclass(frozen=True)
class Frame:
    frame_type: int
    seq: int
    body: bytes

    @property
    def name(self) -> str:
        return COMMAND_NAMES.get(self.frame_type, f"0x{self.frame_type:02X}")

    def json(self) -> dict:
        return json.loads(self.body.decode("utf-8"))


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def cobs_encode(raw: bytes) -> bytes:
    """Canonical COBS: no empty block after a final full 254-byte block."""
    out = bytearray()
    block = bytearray()
    for index, byte in enumerate(raw):
        if byte == 0:
            out.append(len(block) + 1)
            out += block
            block.clear()
            continue
        block.append(byte)
        if len(block) == 254:
            out.append(255)
            out += block
            block.clear()
            if index == len(raw) - 1:
                return bytes(out)
    out.append(len(block) + 1)
    out += block
    return bytes(out)


def cobs_decode(encoded: bytes) -> bytes:
    out = bytearray()
    index = 0
    while index < len(encoded):
        code = encoded[index]
        if code == 0:
            raise CodecError("zero byte inside a COBS block")
        end = index + code
        if end > len(encoded):
            raise CodecError("COBS block runs past the end")
        out += encoded[index + 1:end]
        index = end
        if code != 255 and index < len(encoded):
            out.append(0)
    return bytes(out)


def encode_frame(frame_type: int, seq: int, body: bytes = b"") -> bytes:
    """Returns the wire bytes, end mark included."""
    if len(body) > BODY_MAX_BYTES:
        raise CodecError(f"body of {len(body)} bytes, max {BODY_MAX_BYTES}")
    raw = struct.pack("<BH", frame_type, seq) + body
    raw += struct.pack("<I", crc32(raw))
    return cobs_encode(raw) + b"\x00"


def decode_frame(encoded: bytes) -> Frame:
    """Decodes one frame without its 0x00 end mark."""
    raw = cobs_decode(encoded)
    if len(raw) < HEADER_BYTES + CRC_BYTES:
        raise CodecError("frame too short")
    if len(raw) > HEADER_BYTES + BODY_MAX_BYTES + CRC_BYTES:
        raise CodecError("frame too long")
    (expected_crc,) = struct.unpack("<I", raw[-CRC_BYTES:])
    if crc32(raw[:-CRC_BYTES]) != expected_crc:
        raise CodecError(BAD_CRC_TEXT)
    frame_type, seq = struct.unpack("<BH", raw[:HEADER_BYTES])
    return Frame(frame_type, seq, raw[HEADER_BYTES:-CRC_BYTES])


class FrameReader:
    """Collects bytes from a stream and returns whole frames.

    Broken frames are dropped and counted, like the firmware does.
    """

    # COBS adds one byte per 254, so this is a little above the longest frame.
    MAX_ENCODED_BYTES = HEADER_BYTES + BODY_MAX_BYTES + CRC_BYTES + 8

    def __init__(self) -> None:
        self._pending = bytearray()
        self.crc_error_count = 0
        self.framing_error_count = 0  # broken COBS, too short or too long

    @property
    def bad_frame_count(self) -> int:
        return self.crc_error_count + self.framing_error_count

    def drop_partial_frame(self) -> None:
        """The link ended: bytes of an unfinished frame belong to nobody."""
        self._pending.clear()

    def push(self, data: bytes) -> list[Frame]:
        frames = []
        for byte in data:
            if byte != 0:
                self._pending.append(byte)
                continue
            if self._pending:  # a lone 0x00 is a resync
                try:
                    frames.append(decode_frame(bytes(self._pending)))
                except CodecError as error:
                    if str(error) == BAD_CRC_TEXT:
                        self.crc_error_count += 1
                    else:
                        self.framing_error_count += 1
                self._pending.clear()
        if len(self._pending) > self.MAX_ENCODED_BYTES:
            self.framing_error_count += 1
            self._pending.clear()
        return frames


def nack_body(error_name: str, detail: int, text: str) -> bytes:
    return struct.pack("<BI", ERRORS[error_name], detail) + text.encode("utf-8")


def json_body(value: object) -> bytes:
    return json.dumps(value, separators=(",", ":")).encode("utf-8")
