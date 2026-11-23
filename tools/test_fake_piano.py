"""The fake piano's protocol side, without the pty."""
import hashlib
import json
import struct
import unittest

import fake_piano
from piano_link import COMMANDS, ERRORS, Frame, FrameReader


def make_image(size: int, project_name: bytes = b"piano64") -> bytes:
    image = bytearray((index * 13 + 5) % 256 for index in range(size))
    image[0] = fake_piano.ESP_IMAGE_MAGIC
    name_at = fake_piano.PROJECT_NAME_OFFSET
    image[name_at:name_at + fake_piano.PROJECT_NAME_BYTES] = project_name.ljust(fake_piano.PROJECT_NAME_BYTES, b"\x00")
    return bytes(image)


class FakePianoTests(unittest.TestCase):
    def setUp(self):
        self.piano = fake_piano.FakePiano()
        self.seq = 0

    def send(self, name: str, body: bytes = b"") -> list[Frame]:
        self.seq += 1
        reader = FrameReader()
        frames = []
        for wire in self.piano.handle(Frame(COMMANDS[name], self.seq, body)):
            frames += reader.push(wire)
        self.assertEqual(reader.bad_frame_count, 0)
        return frames

    def reply(self, name: str, body: bytes = b"") -> Frame:
        replies = [frame for frame in self.send(name, body) if frame.seq == self.seq]
        self.assertEqual(len(replies), 1)
        return replies[0]

    def assert_nack(self, frame: Frame, error_name: str) -> int:
        self.assertEqual(frame.name, "NACK")
        error_code, detail = struct.unpack("<BI", frame.body[:5])
        self.assertEqual(error_code, ERRORS[error_name], frame.body[5:])
        return detail

    def test_commands_need_hello_first(self):
        self.assert_nack(self.reply("GET_SETTINGS"), "NOT_ALLOWED")
        info = self.reply("HELLO").json()
        self.assertEqual(info["keys"], 64)
        self.assertEqual(self.reply("GET_SETTINGS").name, "SETTINGS")

    def test_settings_are_all_or_nothing_and_password_is_write_only(self):
        self.reply("HELLO")
        bad = json.dumps({"transpose": 3, "octave_shift": 9}).encode()
        self.assert_nack(self.reply("SET_SETTINGS", bad), "BAD_SETTINGS")
        self.assertEqual(self.piano.settings["transpose"], 0, "nothing changes on a bad field")
        good = json.dumps({"transpose": 3, "wifi_password": "secret", "from_a_newer_app": 1}).encode()
        settings = self.reply("SET_SETTINGS", good).json()
        self.assertEqual(settings["transpose"], 3)
        self.assertNotIn("wifi_password", settings)
        self.assertTrue(settings["has_wifi_password"])
        self.assertNotIn("from_a_newer_app", settings)

    def test_cross_field_rules(self):
        self.reply("HELLO")
        self.assert_nack(self.reply("SET_SETTINGS", b'{"volume_percent": 90}'), "BAD_SETTINGS")
        self.assert_nack(self.reply("SET_SETTINGS", b'{"velocity_fast_us": 60000}'), "BAD_SETTINGS")
        self.assert_nack(self.reply("SET_SETTINGS", b'{"ota_url": "http://x"}'), "BAD_SETTINGS")

    def test_all_notes_off_ends_test_notes(self):
        self.reply("HELLO")
        self.assertEqual(self.reply("PLAY_NOTE", bytes([60, 100])).name, "ACK")
        self.assertEqual(self.piano.sounding_notes, {60})
        self.assertEqual(self.reply("ALL_NOTES_OFF").name, "ACK")
        self.assertEqual(self.piano.sounding_notes, set())

    def upload(self, image: bytes) -> Frame:
        self.reply("HELLO")
        begin = struct.pack("<I", len(image)) + hashlib.sha256(image).digest()
        self.assertEqual(self.reply("OTA_BEGIN", begin).name, "ACK")
        for offset in range(0, len(image), 1000):
            ack = self.reply("OTA_DATA", struct.pack("<I", offset) + image[offset:offset + 1000])
            if ack.name != "ACK":
                return ack
        return self.reply("OTA_END")

    def test_upload_checks_offset_and_sha256(self):
        image = make_image(2500)
        self.reply("HELLO")
        begin = struct.pack("<I", len(image)) + hashlib.sha256(image).digest()
        self.reply("OTA_BEGIN", begin)
        self.reply("OTA_DATA", struct.pack("<I", 0) + image[:1000])
        detail = self.assert_nack(self.reply("OTA_DATA", struct.pack("<I", 2000) + image[2000:]), "OTA_WRONG_OFFSET")
        self.assertEqual(detail, 1000, "the piano says where it is")
        self.assertEqual(self.upload(image).name, "ACK")
        self.assertEqual(self.piano.ota_status["state"], "ready")

    def test_upload_refuses_another_project_and_a_bad_hash(self):
        self.assert_nack(self.upload(make_image(1500, b"other")), "OTA_FAILED")
        image = make_image(1500)
        self.reply("HELLO")
        self.reply("OTA_BEGIN", struct.pack("<I", len(image)) + bytes(32))
        self.reply("OTA_DATA", struct.pack("<I", 0) + image[:1000])
        self.reply("OTA_DATA", struct.pack("<I", 1000) + image[1000:])
        self.assert_nack(self.reply("OTA_END"), "OTA_FAILED")

    def test_restart_ends_the_session(self):
        self.reply("HELLO")
        self.assertEqual(self.reply("REBOOT").name, "ACK")
        self.assert_nack(self.reply("GET_STATS"), "NOT_ALLOWED")

    def test_key_event_uses_the_note_settings(self):
        self.piano.settings.update(base_note=36, octave_shift=1, transpose=2)
        frame = FrameReader().push(self.piano.key(5, True, 90))[0]
        self.assertEqual(list(frame.body), [5, 1, 90, 36 + 5 + 12 + 2])


if __name__ == "__main__":
    unittest.main()
