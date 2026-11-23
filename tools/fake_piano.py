#!/usr/bin/env python3
"""Fake Piano64 on a pty: the PC app and its tests talk to it like to the
real piano over USB serial, without hardware.

    python3 tools/fake_piano.py              # prints FAKE_PIANO_PORT=<symlink to the pty>
    python3 tools/fake_piano.py --demo-every-ms 500 --console-path /tmp/piano64-console --panic

It answers like the firmware (Docs/protocol.md): HELLO first, settings with
the same field ranges (all or nothing), stats, test notes, ALL_NOTES_OFF,
Wi-Fi, firmware upload with offset, image and SHA-256 checks, OTA status,
restart. Options add log lines, key events and a second pty for the DevKit
UART console (plain text), where the ESP-IDF panic text goes, like on the
real board: the panic never comes over the link.
Standard library only.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import select
import struct
import sys
import tempfile
import time
import tty

from piano_link import COMMANDS, Frame, FrameReader, encode_frame, json_body, nack_body

KEY_COUNT = 64
OTA_SLOT_BYTES = 0x400000
ESP_IMAGE_MAGIC = 0xE9
# esp_app_desc_t starts after the 24-byte image header and the 8-byte
# segment header; project_name is 48 bytes into it.
PROJECT_NAME_OFFSET = 24 + 8 + 48
PROJECT_NAME_BYTES = 32
PROJECT_NAME = b"piano64"

# Field ranges from Docs/protocol.md section 6 (firmware settings_json.c).
INTEGER_RANGES = {
    "midi_channel": (1, 16), "base_note": (0, 127), "octave_shift": (-3, 3), "transpose": (-12, 12),
    "contacts_per_key": (1, 2), "fixed_velocity": (1, 127), "velocity_fast_us": (200, 20000),
    "velocity_slow_us": (5000, 300000), "release_debounce_us": (0, 30000), "volume_percent": (0, 100),
    "volume_max_percent": (10, 100), "sound_patch": (0, 1023), "screen_brightness_percent": (5, 100),
}
CHOICES = {"velocity_curve": ("soft", "normal", "hard"), "battery_type": ("none", "li_ion_2s", "aa_6")}
TEXT_LENGTHS = {"ble_name": (1, 23), "wifi_ssid": (0, 32), "wifi_password": (0, 64), "ota_url": (0, 159)}

DEFAULT_SETTINGS = {
    "midi_channel": 1, "base_note": 36, "octave_shift": 0, "transpose": 0, "contacts_per_key": 2,
    "velocity_curve": "normal", "fixed_velocity": 100, "velocity_fast_us": 2000, "velocity_slow_us": 60000,
    "release_debounce_us": 5000, "volume_percent": 50, "volume_max_percent": 80, "sound_patch": 256,
    "screen_brightness_percent": 80, "battery_type": "li_ion_2s", "is_ble_enabled": True, "ble_name": "Piano64",
    "wifi_ssid": "", "ota_url": "",
}

PANIC_TEXT = """\
Guru Meditation Error: Core  0 panic'ed (LoadProhibited). Exception was unhandled.

Core  0 register dump:
PC      : 0x42008a3c  PS      : 0x00060a30  A0      : 0x82008b12  A1      : 0x3fc9a8f0
EXCVADDR: 0x00000000  LBEG    : 0x40056f5c  LEND    : 0x40056f72  LCOUNT  : 0x00000000

Backtrace: 0x42008a39:0x3fc9a8f0 0x42008b0f:0x3fc9a910 0x4037a1d5:0x3fc9a930

ELF file SHA256: 5c1d7e0f2a3b4c5d

Rebooting..."""


def settings_error(change: dict, settings: dict) -> str | None:
    """Why the change is refused, or None. Unknown fields are ignored."""
    merged = {**settings, **{name: value for name, value in change.items() if name in DEFAULT_SETTINGS
                             or name == "wifi_password"}}
    for name, value in change.items():
        if name in INTEGER_RANGES:
            low, high = INTEGER_RANGES[name]
            if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
                return f"{name} must be {low}..{high}"
        elif name in CHOICES:
            if value not in CHOICES[name]:
                return f"{name} must be one of {', '.join(CHOICES[name])}"
        elif name in TEXT_LENGTHS:
            low, high = TEXT_LENGTHS[name]
            if not isinstance(value, str) or not low <= len(value.encode()) <= high:
                return f"{name} must be {low}..{high} characters"
        elif name == "is_ble_enabled" and not isinstance(value, bool):
            return "is_ble_enabled must be true or false"
    if merged["velocity_fast_us"] >= merged["velocity_slow_us"]:
        return "velocity_fast_us must be below velocity_slow_us"
    if merged["volume_percent"] > merged["volume_max_percent"]:
        return "volume_percent must not be above volume_max_percent"
    if merged["ota_url"] and not merged["ota_url"].startswith("https://"):
        return "ota_url must start with https://"
    return None


class FakePiano:
    """The protocol side, no I/O: frames in, wire bytes out."""

    def __init__(self) -> None:
        self.settings = dict(DEFAULT_SETTINGS)
        self.wifi_password = ""
        self.has_session = False
        self.sounding_notes: set[int] = set()
        self.all_notes_off_count = 0
        self.restart_count = 0
        self.reader = FrameReader()  # its error counts go into the stats, like the firmware's decoder
        self.started_at = time.monotonic()
        self.ota_size = 0
        self.ota_sha256 = b""
        self.ota_received = bytearray()
        self.ota_status = {"state": "idle", "source": "usb", "received_bytes": 0, "total_bytes": 0, "message": ""}

    # Frames the piano starts on its own (seq 0).
    def log(self, line: str) -> bytes:
        return encode_frame(COMMANDS["LOG"], 0, line.encode("utf-8")[:1024])

    def key(self, key_index: int, is_pressed: bool, velocity: int) -> bytes:
        note = self.settings["base_note"] + key_index + 12 * self.settings["octave_shift"] + self.settings["transpose"]
        note = note if 0 <= note <= 127 else 0xFF
        body = bytes([key_index, int(is_pressed), velocity, note])
        return encode_frame(COMMANDS["KEY_EVENT"], 0, body)

    def ota_status_frame(self, seq: int = 0) -> bytes:
        return encode_frame(COMMANDS["OTA_STATUS"], seq, json_body(self.ota_status))

    def handle(self, frame: Frame) -> list[bytes]:
        def ack() -> list[bytes]:
            return [encode_frame(COMMANDS["ACK"], frame.seq)]

        def nack(error_name: str, text: str, detail: int = 0) -> list[bytes]:
            return [encode_frame(COMMANDS["NACK"], frame.seq, nack_body(error_name, detail, text))]

        def reply(name: str, value: object) -> list[bytes]:
            return [encode_frame(COMMANDS[name], frame.seq, json_body(value))]

        name = frame.name
        if name == "HELLO":
            self.has_session = True
            return reply("DEVICE_INFO", self.device_info()) + [self.log("fake piano: session open")]
        if not self.has_session:
            return nack("NOT_ALLOWED", "send HELLO first")
        if name == "GET_SETTINGS":
            return reply("SETTINGS", self.readable_settings())
        if name == "SET_SETTINGS":
            try:
                change = frame.json()
            except ValueError:
                return nack("BAD_BODY", "need JSON")
            if not isinstance(change, dict):
                return nack("BAD_SETTINGS", "need a JSON object")
            error_text = settings_error(change, self.settings)
            if error_text:
                return nack("BAD_SETTINGS", error_text)
            for field, value in change.items():
                if field == "wifi_password":
                    self.wifi_password = value
                elif field in DEFAULT_SETTINGS:
                    self.settings[field] = value
            return reply("SETTINGS", self.readable_settings())
        if name == "GET_STATS":
            return reply("STATS", self.stats())
        if name == "PLAY_NOTE":
            if len(frame.body) != 2 or frame.body[0] > 127 or frame.body[1] > 127:
                return nack("BAD_BODY", "need note and velocity, 0..127")
            note, velocity = frame.body
            (self.sounding_notes.add if velocity else self.sounding_notes.discard)(note)
            return ack()
        if name == "ALL_NOTES_OFF":
            self.all_notes_off_count += 1
            self.sounding_notes.clear()
            return ack()
        if name == "WIFI_SET":
            try:
                wifi = frame.json()
                self.settings["wifi_ssid"] = str(wifi["ssid"])
                self.wifi_password = str(wifi["password"])
            except (ValueError, KeyError, TypeError):
                return nack("BAD_BODY", "need {\"ssid\", \"password\"}")
            return ack()
        if name in ("OTA_BEGIN", "OTA_DATA", "OTA_END", "OTA_ABORT", "OTA_FROM_URL", "OTA_STATUS"):
            return self.handle_ota(frame, ack, nack)
        if name in ("REBOOT", "REBOOT_TO_BOOTLOADER"):
            self.restart_count += 1
            self.has_session = False  # the PC must say HELLO again, as after a real restart
            self.sounding_notes.clear()
            return ack()
        return nack("UNKNOWN_COMMAND", "unknown command", frame.frame_type)

    def handle_ota(self, frame: Frame, ack, nack) -> list[bytes]:
        name = frame.name
        if name == "OTA_STATUS":
            return [self.ota_status_frame(frame.seq)]
        if name == "OTA_ABORT":
            self.ota_size = 0
            self.ota_received.clear()
            self.ota_status.update(state="idle", received_bytes=0, total_bytes=0, message="stopped")
            return ack()
        if name == "OTA_FROM_URL":
            self.ota_status.update(state="failed", source="url", message="the fake piano has no Wi-Fi")
            return ack() + [self.ota_status_frame()]
        if name == "OTA_BEGIN":
            if len(frame.body) != 36:
                return nack("BAD_BODY", "need size u32 + sha256")
            (size,) = struct.unpack("<I", frame.body[:4])
            if not 0 < size <= OTA_SLOT_BYTES:
                return nack("OTA_FAILED", f"image of {size} bytes does not fit the slot")
            self.ota_size, self.ota_sha256 = size, frame.body[4:]
            self.ota_received.clear()
            self.ota_status.update(state="receiving", source="usb", received_bytes=0, total_bytes=size, message="")
            return ack()
        if self.ota_size == 0:
            return nack("OTA_NOT_STARTED", "send OTA_BEGIN first")
        if name == "OTA_DATA":
            if len(frame.body) < 5:
                return nack("BAD_BODY", "need offset + data")
            (offset,) = struct.unpack("<I", frame.body[:4])
            if offset != len(self.ota_received):
                return nack("OTA_WRONG_OFFSET", "wrong offset", len(self.ota_received))
            data = frame.body[4:]
            if len(self.ota_received) + len(data) > self.ota_size:
                return nack("OTA_FAILED", "more data than OTA_BEGIN said")
            if offset == 0 and not self.is_our_image(data):
                self.ota_size = 0
                return nack("OTA_FAILED", "not a piano64 image")
            self.ota_received += data
            self.ota_status["received_bytes"] = len(self.ota_received)
            return ack()
        # OTA_END
        if len(self.ota_received) != self.ota_size:
            return nack("OTA_FAILED", f"got {len(self.ota_received)} of {self.ota_size} bytes")
        if hashlib.sha256(self.ota_received).digest() != self.ota_sha256:
            self.ota_size = 0
            self.ota_status.update(state="failed", message="SHA-256 does not match")
            return nack("OTA_FAILED", "SHA-256 does not match")
        self.ota_size = 0
        self.ota_status.update(state="ready", message="restart to run the new firmware")
        return ack() + [self.ota_status_frame()]

    @staticmethod
    def is_our_image(first_chunk: bytes) -> bool:
        name_field = first_chunk[PROJECT_NAME_OFFSET:PROJECT_NAME_OFFSET + PROJECT_NAME_BYTES]
        return first_chunk[:1] == bytes([ESP_IMAGE_MAGIC]) and name_field.rstrip(b"\x00") == PROJECT_NAME

    def readable_settings(self) -> dict:
        return {**self.settings, "has_wifi_password": bool(self.wifi_password)}

    def device_info(self) -> dict:
        return {
            "protocol": 1, "name": self.settings["ble_name"], "firmware": "0.1.0-fake", "idf": "v5.5.1",
            "chip": "esp32s3", "serial": "fa:ce:00:00:00:64", "keys": KEY_COUNT, "partition": "ota_0",
            "is_pending_verify": False,
        }

    def stats(self) -> dict:
        uptime_ms = int((time.monotonic() - self.started_at) * 1000)
        return {
            "uptime_ms": uptime_ms, "heap_free_bytes": 180000, "psram_free_bytes": 7800000,
            "scan_count": uptime_ms // 2, "scan_period_us": 2000, "scan_last_us": 310, "scan_max_us": 420,
            "scan_late_count": 0, "router_inputs": 0, "router_dropped": 0, "stuck_notes_ended": 0,
            "ble_midi_dropped": 0, "midi_messages": 0, "usb_midi_mounted": True, "ble_connections": 0,
            "power_source": "usb", "power_level": "ok", "battery_mv": 0, "battery_percent": 0, "dc_in_mv": 5000,
            "sound_running": True, "sound_voices": len(self.sounding_notes), "sound_load_percent": 12,
            "sound_out_of_memory": 0, "link_rx_dropped_bytes": 0,
            "link_crc_errors": self.reader.crc_error_count, "link_framing_errors": self.reader.framing_error_count,
        }


NO_CLIENT_POLL_S = 0.05


def open_pty() -> tuple[int, str]:
    """Raw pty, so no byte is changed or echoed. The port end is closed at
    once: the PC app opens it."""
    controller_fd, port_fd = os.openpty()
    tty.setraw(port_fd)
    tty.setraw(controller_fd)
    port_path = os.ttyname(port_fd)
    os.close(port_fd)
    return controller_fd, port_path


def write_console(console_fd: int | None, text: str) -> None:
    """Console text ends lines with CR LF like ESP-IDF. Nobody reading:
    the pty buffer fills and the rest is dropped, like a UART."""
    if console_fd is None:
        return
    try:
        os.write(console_fd, (text.replace("\n", "\r\n") + "\r\n").encode("utf-8"))
    except OSError:  # BlockingIOError when the buffer is full
        pass


def point_link_at(link_path: str, port_path: str) -> None:
    """Swaps the symlink in one step, so a client never sees it missing."""
    new_link_path = f"{link_path}.new"
    if os.path.lexists(new_link_path):
        os.unlink(new_link_path)
    os.symlink(port_path, new_link_path)
    os.replace(new_link_path, link_path)


def serve(args: argparse.Namespace) -> None:
    """One pty per client session, behind one fixed symlink.

    When a client goes away the fake makes a new pty, like a USB device that
    comes back after a replug. Reusing the old one fails: a client that
    crashed leaves its exclusive lock (TIOCEXCL) on it, and Linux keeps that
    lock while the fake holds the other end.
    """
    piano = FakePiano()
    reader = piano.reader
    link_path = args.link_path or os.path.join(tempfile.gettempdir(), f"fake_piano_{os.getpid()}")
    controller_fd, port_path = open_pty()
    point_link_at(link_path, port_path)
    print(f"FAKE_PIANO_PORT={link_path}", flush=True)
    console_fd = None
    if args.console_path:
        console_fd, console_port_path = open_pty()
        os.set_blocking(console_fd, False)
        point_link_at(args.console_path, console_port_path)
        print(f"FAKE_PIANO_CONSOLE={args.console_path}", flush=True)

    demo_every_s = args.demo_every_ms / 1000 if args.demo_every_ms else None
    next_demo_at = time.monotonic() + (demo_every_s or 0)
    demo_count = 0
    has_sent_panic = False
    has_client = False
    try:
        while True:
            wait_s = max(0.0, next_demo_at - time.monotonic()) if demo_every_s else None
            readable, _, _ = select.select([controller_fd], [], [], wait_s)
            out = []
            if readable:
                try:
                    data = os.read(controller_fd, 4096)
                    has_client = True
                except OSError:  # EIO: no client has the port open
                    if has_client:  # it went away: new pty, new session
                        has_client = False
                        piano.has_session = False
                        reader.drop_partial_frame()
                        os.close(controller_fd)
                        controller_fd, port_path = open_pty()
                        point_link_at(link_path, port_path)
                        if args.verbose:
                            print(f"client gone, now on {port_path}", file=sys.stderr)
                    time.sleep(NO_CLIENT_POLL_S)
                    continue
                for frame in reader.push(data):
                    if args.verbose:
                        print(f"<- {frame.name} seq {frame.seq} ({len(frame.body)} B)", file=sys.stderr)
                    out += piano.handle(frame)
                    if frame.name == "HELLO" and args.panic and not has_sent_panic:
                        has_sent_panic = True
                        write_console(console_fd, PANIC_TEXT)
            if demo_every_s and time.monotonic() >= next_demo_at:
                next_demo_at += demo_every_s
                if piano.has_session:
                    key_index = demo_count % KEY_COUNT
                    out += [piano.log(f"fake piano: demo {demo_count}"),
                            piano.key(key_index, True, 90), piano.key(key_index, False, 0)]
                    write_console(console_fd, f"\x1b[0;32mI ({demo_count}) fake: console demo {demo_count}\x1b[0m")
                    demo_count += 1
            for wire in out:
                try:
                    os.write(controller_fd, wire)
                except OSError:
                    break  # the client went away; the next read sees it
    except KeyboardInterrupt:
        pass
    finally:
        for path in (link_path, args.console_path):
            if path and os.path.islink(path):
                os.unlink(path)
        os.close(controller_fd)
        if console_fd is not None:
            os.close(console_fd)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--link-path", help="also make this symlink to the pty, e.g. /tmp/piano64")
    parser.add_argument("--demo-every-ms", type=int, default=0, help="send a log line and a key press this often")
    parser.add_argument("--console-path", help="second pty for the UART console, e.g. /tmp/piano64-console")
    parser.add_argument("--panic", action="store_true", help="print an ESP-IDF panic text on the console after HELLO")
    parser.add_argument("--verbose", action="store_true", help="print each frame received on stderr")
    args = parser.parse_args()
    if args.panic and not args.console_path:
        parser.error("--panic needs --console-path: the real piano prints a panic only on its UART console")
    serve(args)


if __name__ == "__main__":
    main()
