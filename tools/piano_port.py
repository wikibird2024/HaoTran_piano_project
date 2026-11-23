"""A small Piano64 link client for the Python tools (bench runner, tests).

Opens the piano's USB serial port (or the fake piano's pty), sends requests
and waits for the reply with the same seq; key events are collected on a
reader thread (log lines are skipped). Standard library only, Linux / macOS.
"""
from __future__ import annotations

import os
import queue
import select
import struct
import termios
import threading
import time
import tty
from dataclasses import dataclass

from piano_link import COMMANDS, ERRORS, Frame, FrameReader, encode_frame

REPLY_TIMEOUT_S = 3.0
SEQ_MAX = 0xFFFF
ERROR_NAMES = {code: name for name, code in ERRORS.items()}


class PianoError(RuntimeError):
    """No reply, a NACK, or the link closed."""


@dataclass(frozen=True)
class KeyEvent:
    time_s: float  # time.monotonic() when it arrived
    key_index: int
    is_pressed: bool
    velocity: int
    midi_note: int | None


class PianoPort:
    def __init__(self, port_path: str) -> None:
        self._fd = os.open(port_path, os.O_RDWR | os.O_NOCTTY)  # Linux raises DTR: "a PC is here"
        tty.setraw(self._fd)
        attributes = termios.tcgetattr(self._fd)
        attributes[4] = attributes[5] = termios.B115200  # USB CDC ignores it; a UART bridge does not
        termios.tcsetattr(self._fd, termios.TCSANOW, attributes)
        self.key_events: queue.Queue[KeyEvent] = queue.Queue()
        self._replies: dict[int, Frame] = {}
        self._reply_arrived = threading.Condition()
        self._seq = 0
        self._is_closed = False
        self._reader = threading.Thread(target=self._read_frames, name="piano-port-reader", daemon=True)
        self._reader.start()

    def close(self) -> None:
        self._is_closed = True
        self._reader.join(timeout=1.0)
        os.close(self._fd)

    def __enter__(self) -> PianoPort:
        return self

    def __exit__(self, *_exception) -> None:
        self.close()

    def request(self, command_name: str, body: bytes = b"", timeout_s: float = REPLY_TIMEOUT_S) -> Frame:
        """Sends a request and returns its reply; a NACK raises PianoError."""
        self._seq = self._seq % SEQ_MAX + 1
        seq = self._seq
        try:
            os.write(self._fd, encode_frame(COMMANDS[command_name], seq, body))
        except OSError as error:  # the piano restarted or the cable came out
            raise PianoError(f"link closed: {error}") from error
        give_up_at = time.monotonic() + timeout_s
        with self._reply_arrived:
            while seq not in self._replies:
                time_left_s = give_up_at - time.monotonic()
                if self._is_closed or time_left_s <= 0:
                    raise PianoError(f"no reply to {command_name} in {timeout_s:g} s")
                self._reply_arrived.wait(time_left_s)
            reply = self._replies.pop(seq)
        if reply.name == "NACK":
            error_code, detail = struct.unpack("<BI", reply.body[:5])
            text = reply.body[5:].decode("utf-8", "replace")
            raise PianoError(f"{command_name} refused: {ERROR_NAMES.get(error_code, error_code)} ({detail}) {text}")
        return reply

    def play_note(self, midi_note: int, velocity: int) -> None:
        self.request("PLAY_NOTE", bytes([midi_note, velocity]))

    def drop_old_key_events(self) -> None:
        while not self.key_events.empty():
            self.key_events.get_nowait()

    def _read_frames(self) -> None:
        reader = FrameReader()
        while not self._is_closed:
            readable, _, _ = select.select([self._fd], [], [], 0.1)
            if not readable:
                continue
            try:
                data = os.read(self._fd, 4096)
            except OSError:  # unplugged
                break
            for frame in reader.push(data):
                self._take(frame)
        self._is_closed = True
        with self._reply_arrived:
            self._reply_arrived.notify_all()

    def _take(self, frame: Frame) -> None:
        if frame.name == "KEY_EVENT":
            key_index, is_pressed, velocity, note = frame.body[:4]
            self.key_events.put(KeyEvent(time.monotonic(), key_index, bool(is_pressed), velocity,
                                         None if note == 0xFF else note))
        elif frame.seq != 0:
            with self._reply_arrived:
                self._replies[frame.seq] = frame
                self._reply_arrived.notify_all()
