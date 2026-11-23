"""piano_link.py against protocol/test_vectors.json (the shared byte-exact examples).

Run: python3 -m unittest discover -s tools
"""
import json
import unittest
from pathlib import Path

import piano_link

VECTORS = json.loads((Path(__file__).resolve().parent.parent / "protocol" / "test_vectors.json").read_text())


class CodecMatchesVectors(unittest.TestCase):
    def test_command_numbers(self):
        self.assertEqual(piano_link.COMMANDS, VECTORS["commands"])

    def test_crc32(self):
        for case in VECTORS["crc32"]:
            self.assertEqual(piano_link.crc32(bytes.fromhex(case["input_hex"])), case["crc32"])

    def test_cobs_both_ways(self):
        for case in VECTORS["cobs"]:
            with self.subTest(case["name"]):
                raw = bytes.fromhex(case["input_hex"])
                encoded = bytes.fromhex(case["encoded_hex"])
                self.assertEqual(piano_link.cobs_encode(raw), encoded)
                self.assertEqual(piano_link.cobs_decode(encoded), raw)

    def test_frames_both_ways(self):
        for case in VECTORS["frames"]:
            with self.subTest(case["name"]):
                body = bytes.fromhex(case["body_hex"])
                wire = bytes.fromhex(case["wire_hex"])
                self.assertEqual(piano_link.encode_frame(case["type"], case["seq"], body), wire)
                frame = piano_link.decode_frame(wire[:-1])
                self.assertEqual((frame.frame_type, frame.seq, frame.body), (case["type"], case["seq"], body))


class FrameReaderTests(unittest.TestCase):
    def all_wire(self) -> bytes:
        return b"".join(bytes.fromhex(case["wire_hex"]) for case in VECTORS["frames"])

    def test_reads_every_frame_byte_by_byte(self):
        reader = piano_link.FrameReader()
        frames = []
        for byte in self.all_wire():
            frames += reader.push(bytes([byte]))
        self.assertEqual([frame.seq for frame in frames], [case["seq"] for case in VECTORS["frames"]])
        self.assertEqual(reader.bad_frame_count, 0)

    def test_bad_crc_is_dropped_and_counted(self):
        wire = bytearray(bytes.fromhex(VECTORS["frames"][0]["wire_hex"]))
        wire[-2] ^= 0x01  # last CRC byte
        good = bytes.fromhex(VECTORS["frames"][1]["wire_hex"])
        reader = piano_link.FrameReader()
        frames = reader.push(bytes(wire) + good)
        self.assertEqual([frame.name for frame in frames], ["ALL_NOTES_OFF"])
        self.assertEqual((reader.crc_error_count, reader.framing_error_count), (1, 0))

    def test_broken_cobs_is_a_framing_error(self):
        reader = piano_link.FrameReader()
        self.assertEqual(reader.push(b"\x09\x01\x02\x00"), [])
        self.assertEqual((reader.crc_error_count, reader.framing_error_count), (0, 1))

    def test_lone_zero_is_a_resync(self):
        reader = piano_link.FrameReader()
        self.assertEqual(reader.push(b"\x00\x00"), [])
        self.assertEqual(reader.bad_frame_count, 0)

    def test_too_long_body_is_refused(self):
        with self.assertRaises(piano_link.CodecError):
            piano_link.encode_frame(piano_link.COMMANDS["LOG"], 0, bytes(piano_link.BODY_MAX_BYTES + 1))


if __name__ == "__main__":
    unittest.main()
