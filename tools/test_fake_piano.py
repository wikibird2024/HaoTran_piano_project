"""The fake piano's protocol side, without the pty."""
import hashlib
import json
import struct
import unittest

import fake_piano
from piano_link import COMMANDS, ERRORS, Frame, FrameReader, encode_frame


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

    def test_stats_carry_the_link_error_counts(self):
        self.reply("HELLO")
        self.piano.reader.push(b"\x09\x01\x02\x00")
        stats = self.reply("GET_STATS").json()
        self.assertEqual((stats["link_crc_errors"], stats["link_framing_errors"]), (0, 1))

    def test_key_event_uses_the_note_settings(self):
        self.piano.settings.update(base_note=36, octave_shift=1, transpose=2)
        frame = FrameReader().push(self.piano.key(5, True, 90))[0]
        self.assertEqual(list(frame.body), [5, 1, 90, 36 + 5 + 12 + 2])


if __name__ == "__main__":
    unittest.main()


class FakePianoOnPtyTests(unittest.TestCase):
    """The real process on a pty, like the PC app sees it."""

    def setUp(self):
        import subprocess
        import sys
        from pathlib import Path
        script = Path(__file__).resolve().parent / "fake_piano.py"
        self.process = subprocess.Popen([sys.executable, str(script)], stdout=subprocess.PIPE, text=True)
        self.port_path = self.process.stdout.readline().strip().removeprefix("FAKE_PIANO_PORT=")

    def tearDown(self):
        self.process.kill()
        self.process.wait()
        self.process.stdout.close()

    def hello(self, port_fd: int) -> Frame:
        import os
        import select
        os.write(port_fd, encode_frame(COMMANDS["HELLO"], 1))
        reader = FrameReader()
        while True:
            readable, _, _ = select.select([port_fd], [], [], 2.0)
            self.assertTrue(readable, "no reply from the fake piano")
            for frame in reader.push(os.read(port_fd, 4096)):
                if frame.seq == 1:
                    return frame

    def open_within(self, limit_s: float) -> int:
        import os
        import time
        give_up_at = time.monotonic() + limit_s
        while True:
            try:
                return os.open(self.port_path, os.O_RDWR | os.O_NOCTTY)
            except OSError:
                if time.monotonic() > give_up_at:
                    raise
                time.sleep(0.02)

    def test_a_crashed_client_does_not_lock_the_port(self):
        import fcntl
        import os
        import termios
        import tty
        port_fd = os.open(self.port_path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(port_fd)
        fcntl.ioctl(port_fd, termios.TIOCEXCL)  # what the serialport crate does on open
        self.assertEqual(self.hello(port_fd).name, "DEVICE_INFO")
        os.close(port_fd)  # a crash: no TIOCNXCL before the close
        port_fd = self.open_within(1.0)  # the app's reconnect waits 1 s too
        tty.setraw(port_fd)
        self.assertEqual(self.hello(port_fd).name, "DEVICE_INFO", "a new session needs HELLO again")
        os.close(port_fd)
