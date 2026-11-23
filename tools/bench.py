#!/usr/bin/env python3
"""Piano64 bench runner: the M1-M7 hardware checks (Docs/spec.md section 11,
the checklist in Docs/product-research.md), one step after another, with a
JSON and a JUnit report.

    python3 tools/bench.py --port /dev/ttyACM0                 # all steps
    python3 tools/bench.py --port /dev/ttyACM0 --only m1,m3    # some milestones
    python3 tools/bench.py --list

Steps check what the link can see by themselves (keys, chords, velocity
spread, sound load, scan timing) and ask the person at the bench about the
rest (y/n). Every run ends with ALL_NOTES_OFF, also after a failure or
Ctrl+C. `--answer-yes` answers every question with yes: for test runs
against the fake piano only, and the report says so.

Pattern from hvtt (`bench_test.py`, `run_bench_test.py`: steps, always-at-end,
JUnit); its frame code is not used (ours is COBS + CRC-32, `piano_link.py`).
Standard library only.
"""
from __future__ import annotations

import argparse
import json
import queue
import sys
import time
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Callable
from xml.etree import ElementTree

from piano_port import KeyEvent, PianoError, PianoPort

KEY_COUNT = 64
# Key order until M0 says otherwise (Docs/keybed-map.md): key = drive line x 8 + column.
KEYS_PER_DRIVE_LINE = 8
VELOCITY_SPREAD_MAX = 20  # "same force, same velocity (+-10)"
VELOCITY_HIT_COUNT = 10
SOUND_LOAD_MAX_PERCENT = 90
CHORD_HOLD_S = 1.0
CHORD_WAIT_S = 30.0
EVENT_POLL_S = 0.1
TEST_NOTE = 60  # C4
TEST_CHORD = [48, 52, 55, 60, 64, 67, 72, 76]  # 8 voices
DEFAULT_REPORT_DIR = Path.home() / "Piano64" / "bench"
NOT_STARTED = 2

NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]


def note_name(midi_note: int) -> str:
    return f"{NOTE_NAMES[midi_note % 12]}{midi_note // 12 - 1}"


# ---------------------------------------------------------------- pure checks

def missing_keys(events: list[KeyEvent]) -> list[int]:
    """Keys not seen both pressed and released."""
    pressed = {event.key_index for event in events if event.is_pressed}
    released = {event.key_index for event in events if not event.is_pressed}
    return sorted(set(range(KEY_COUNT)) - (pressed & released))


def ghost_chords() -> list[tuple[tuple[int, int, int], int]]:
    """3-key chords on 3 corners of a matrix rectangle, and the key at the 4th
    corner that shows up as a ghost when the keybed has no diodes."""
    chords = []
    for first_key in (0, KEY_COUNT - KEYS_PER_DRIVE_LINE - 2):
        same_line_key = first_key + 1
        next_line_key = first_key + KEYS_PER_DRIVE_LINE
        chords.append(((first_key, same_line_key, next_line_key), next_line_key + 1))
    return chords


def extra_keys(events: list[KeyEvent], chord: tuple[int, ...]) -> list[int]:
    """Keys pressed that are not in the chord."""
    return sorted({event.key_index for event in events if event.is_pressed} - set(chord))


def velocity_spread(velocities: list[int]) -> int:
    return max(velocities) - min(velocities) if velocities else 0


# ---------------------------------------------------------------- the bench

class Operator:
    """The person at the bench: told what to do, asked yes / no."""

    def __init__(self, is_auto_yes: bool, ask_input: Callable[[str], str] = input) -> None:
        self.is_auto_yes = is_auto_yes
        self._ask_input = ask_input

    def tell(self, text: str) -> None:
        print(f"   >> {text}", flush=True)

    def ask(self, question: str) -> tuple[bool, str]:
        """The answer and how it was given, for the report."""
        if self.is_auto_yes:
            self.tell(f"{question} [auto yes]")
            return True, "yes (auto answer, --answer-yes: not a real check)"
        while True:
            answer = self._ask_input(f"   ?? {question} [y/n] ").strip().lower()
            if answer in ("y", "yes", "n", "no"):
                is_yes = answer.startswith("y")
                return is_yes, f"operator answered {'yes' if is_yes else 'no'}"


@dataclass
class Bench:
    port: PianoPort
    operator: Operator
    key_wait_s: float
    velocity_key: int
    device_info: dict = field(default_factory=dict)

    def key_events_until(self, is_done: Callable[[list[KeyEvent]], bool], wait_s: float,
                         progress: Callable[[list[KeyEvent]], str] | None = None) -> tuple[list[KeyEvent], bool]:
        """Collects key events until `is_done(events)` or the time is up."""
        events: list[KeyEvent] = []
        give_up_at = time.monotonic() + wait_s
        next_progress_at = time.monotonic() + 5.0
        while not is_done(events):
            if time.monotonic() >= give_up_at:
                return events, False
            try:
                events.append(self.port.key_events.get(timeout=EVENT_POLL_S))
            except queue.Empty:
                pass
            if progress and time.monotonic() >= next_progress_at:
                next_progress_at += 5.0
                self.operator.tell(progress(events))
        return events, True

    def stats(self) -> dict:
        return self.port.request("GET_STATS").json()


StepResultTuple = tuple[bool, str]


@dataclass(frozen=True)
class BenchStep:
    step_id: str
    title: str
    run: Callable[[Bench], StepResultTuple]

    @property
    def milestone(self) -> str:
        return self.step_id.split("-")[0]


@dataclass
class StepResult:
    step_id: str
    milestone: str
    title: str
    has_passed: bool
    detail: str
    duration_ms: int


def check_hello(bench: Bench) -> StepResultTuple:
    bench.device_info = bench.port.request("HELLO").json()
    key_count = bench.device_info.get("keys")
    detail = f"firmware {bench.device_info.get('firmware')}, ESP-IDF {bench.device_info.get('idf')}, {key_count} keys"
    return key_count == KEY_COUNT, detail


def check_every_key(bench: Bench) -> StepResultTuple:
    bench.port.drop_old_key_events()
    bench.operator.tell(f"Press every key once, from the left (key 0) to the right (key {KEY_COUNT - 1}).")
    events, _ = bench.key_events_until(lambda seen: not missing_keys(seen), bench.key_wait_s,
                                       lambda seen: f"{len(missing_keys(seen))} keys left")
    missing = missing_keys(events)
    if missing:
        shown = ", ".join(str(key) for key in missing[:16]) + (" ..." if len(missing) > 16 else "")
        return False, f"{KEY_COUNT - len(missing)}/{KEY_COUNT} keys; not seen: {shown}"
    return True, f"{KEY_COUNT}/{KEY_COUNT} keys pressed and released"


def check_ghost_chords(bench: Bench) -> StepResultTuple:
    details = []
    has_passed = True
    for chord, ghost_key in ghost_chords():
        bench.port.drop_old_key_events()
        bench.operator.tell(f"Hold keys {chord[0]}, {chord[1]} and {chord[2]} together for "
                            f"{CHORD_HOLD_S:g} s, then let go (a ghost would show as key {ghost_key}).")
        events, is_done = bench.key_events_until(lambda seen, chord=chord: chord_was_held(seen, chord), CHORD_WAIT_S)
        extras = extra_keys(events, chord)
        if not is_done:
            has_passed = False
            details.append(f"chord {chord}: not held together for {CHORD_HOLD_S:g} s")
        elif extras:
            has_passed = False
            details.append(f"chord {chord}: extra keys {extras}")
        else:
            details.append(f"chord {chord}: clean")
    return has_passed, "; ".join(details)


def chord_was_held(events: list[KeyEvent], chord: tuple[int, ...]) -> bool:
    """True once all chord keys were down together for CHORD_HOLD_S and then all came up."""
    pressed: set[int] = set()
    all_down_at = None
    was_held = False
    for event in events:
        (pressed.add if event.is_pressed else pressed.discard)(event.key_index)
        if set(chord) <= pressed:
            all_down_at = all_down_at or event.time_s
        elif all_down_at is not None:
            was_held = was_held or event.time_s - all_down_at >= CHORD_HOLD_S
            all_down_at = None
    if all_down_at is not None and time.monotonic() - all_down_at >= CHORD_HOLD_S:
        was_held = True
    return was_held and not (pressed & set(chord))


def check_velocity(bench: Bench) -> StepResultTuple:
    key = bench.velocity_key
    bench.port.drop_old_key_events()
    bench.operator.tell(f"Hit key {key} {VELOCITY_HIT_COUNT} times with the same medium force.")

    def hits(events: list[KeyEvent]) -> list[int]:
        return [event.velocity for event in events if event.is_pressed and event.key_index == key]

    events, is_done = bench.key_events_until(lambda seen: len(hits(seen)) >= VELOCITY_HIT_COUNT, bench.key_wait_s)
    velocities = hits(events)[:VELOCITY_HIT_COUNT]
    if not is_done:
        return False, f"only {len(velocities)} of {VELOCITY_HIT_COUNT} hits on key {key}"
    spread = velocity_spread(velocities)
    return spread <= VELOCITY_SPREAD_MAX, (f"velocities {min(velocities)}..{max(velocities)}, "
                                           f"spread {spread} (max {VELOCITY_SPREAD_MAX})")


def check_test_note(bench: Bench) -> StepResultTuple:
    try:
        bench.port.play_note(TEST_NOTE, 100)
        time.sleep(0.8)
    finally:
        bench.port.request("ALL_NOTES_OFF")
    return bench.operator.ask(f"Did the speaker play a clean {note_name(TEST_NOTE)}, with no click?")


def check_chord_load(bench: Bench) -> StepResultTuple:
    try:
        for note in TEST_CHORD:
            bench.port.play_note(note, 100)
        time.sleep(1.0)
        stats = bench.stats()
    finally:
        bench.port.request("ALL_NOTES_OFF")
    load_percent = stats.get("sound_load_percent", -1)
    out_of_memory_count = stats.get("sound_out_of_memory", -1)
    detail = (f"{len(TEST_CHORD)} notes: load {load_percent}% (max {SOUND_LOAD_MAX_PERCENT}), "
              f"{stats.get('sound_voices')} voices, out of memory {out_of_memory_count}")
    return 0 <= load_percent <= SOUND_LOAD_MAX_PERCENT and out_of_memory_count == 0, detail


def check_health(bench: Bench) -> StepResultTuple:
    stats = bench.stats()
    counters = ["scan_late_count", "router_dropped", "link_crc_errors", "link_framing_errors", "link_rx_dropped_bytes"]
    bad = {name: stats.get(name) for name in counters if stats.get(name) != 0}
    detail = f"scan max {stats.get('scan_max_us')} us of {stats.get('scan_period_us')} us"
    if bad:
        return False, f"{detail}; not zero: {bad}"
    return True, f"{detail}; {', '.join(counters)} all 0"


def ask_step(question: str) -> Callable[[Bench], StepResultTuple]:
    return lambda bench: bench.operator.ask(question)


STEPS = [
    BenchStep("link-hello", "Piano answers HELLO and has 64 keys", check_hello),
    BenchStep("m1-every-key", "Every key plays", check_every_key),
    BenchStep("m1-ghost-chords", "No ghost keys in 3-key chords", check_ghost_chords),
    BenchStep("m2-usb-midi", "PC sees Piano64 as USB MIDI, a DAW plays",
              ask_step("Does the PC list the USB MIDI device 'Piano64', and does a DAW play the keys you press?")),
    BenchStep("m3-velocity", "Same force gives the same velocity", check_velocity),
    BenchStep("m4-test-note", "Built-in sound plays a test note", check_test_note),
    BenchStep("m4-chord-load", "8-note chord within the sound load limit", check_chord_load),
    BenchStep("m4-health", "Scan on time, no dropped inputs or link errors", check_health),
    BenchStep("m5-screen", "Screen colours, touch and key strip",
              ask_step("Screen: colours right (red is red), touch hits where you tap, key strip lights while you play?")),
    BenchStep("m5-ble", "Bluetooth pairing and BLE MIDI",
              ask_step("Bluetooth: a phone or tablet pairs (6-digit code on the screen) and plays over BLE MIDI?")),
    BenchStep("m5-pedal", "Sustain pedal",
              ask_step("Pedal: notes hold while it is down and stop when it comes up?")),
    BenchStep("m6-update", "Update over USB, BLE and URL; bad image rolls back",
              ask_step("Updates over USB, BLE and URL worked in the PC app, and a forced bad image rolled back?")),
    BenchStep("m7-battery-cutoff", "Battery cutoff on a lab supply",
              ask_step("Lab supply below the stop voltage for 10 s: notes end, amp mutes, piano sleeps?")),
]


def pick_steps(only: str | None) -> list[BenchStep]:
    """`only`: step ids or milestones (m1, m4, link), comma separated.
    HELLO always runs first: every session starts with it."""
    if not only:
        return list(STEPS)
    wanted = [name.strip().lower() for name in only.split(",") if name.strip()]
    unknown = [name for name in wanted if not any(step.step_id == name or step.milestone == name for step in STEPS)]
    if unknown:
        raise ValueError(f"unknown step or milestone: {', '.join(unknown)} (see --list)")
    return [step for step in STEPS if step is STEPS[0] or step.step_id in wanted or step.milestone in wanted]


def run_steps(bench: Bench, steps: list[BenchStep]) -> list[StepResult]:
    """Runs every step, then ALL_NOTES_OFF: no test note is ever left sounding.
    A crash is that step's failure; Ctrl+C stops the run. Both keep the
    results so far, so the report is still written."""
    results: list[StepResult] = []
    try:
        for number, step in enumerate(steps, 1):
            print(f"[{number}/{len(steps)}] {step.title}", flush=True)
            started = time.perf_counter()
            is_stopped = False
            try:
                has_passed, detail = step.run(bench)
            except KeyboardInterrupt:
                is_stopped, has_passed, detail = True, False, "stopped (Ctrl+C)"
            except Exception as error:  # noqa: BLE001 - a crash is this step's failure, the run goes on
                has_passed, detail = False, f"error: {error}"
            duration_ms = round((time.perf_counter() - started) * 1000)
            results.append(StepResult(step.step_id, step.milestone, step.title, has_passed, detail, duration_ms))
            print(f"   {'PASS' if has_passed else 'FAIL'}: {detail}", flush=True)
            if is_stopped:
                break
    finally:
        try:
            bench.port.request("ALL_NOTES_OFF")
        except PianoError as error:
            results.append(StepResult("end-all-notes-off", "end", "All notes off at the end", False, str(error), 0))
            print(f"   FAIL: all notes off at the end: {error}", file=sys.stderr)
    return results


def write_reports(results: list[StepResult], report_dir: Path, started_at: str, device_info: dict,
                  is_auto_yes: bool, junit_path: Path | None = None) -> tuple[Path, Path]:
    """<report_dir>/<YYYYMMDD_HHMMSS>.json and .xml (JUnit: one testcase per step)."""
    report_dir.mkdir(parents=True, exist_ok=True)
    stamp = started_at[:19].replace("-", "").replace(":", "").replace("T", "_")
    json_path = report_dir / f"{stamp}.json"
    number = 1
    while json_path.exists():
        number += 1
        json_path = report_dir / f"{stamp}_{number}.json"
    has_passed = bool(results) and all(result.has_passed for result in results)
    report = {"started_at": started_at, "has_passed": has_passed, "is_auto_yes": is_auto_yes,
              "device_info": device_info, "steps": [asdict(result) for result in results]}
    json_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    failure_count = sum(not result.has_passed for result in results)
    total_s = sum(result.duration_ms for result in results) / 1000
    suite = ElementTree.Element("testsuite", name="Piano64 bench", tests=str(len(results)),
                                failures=str(failure_count), time=f"{total_s:.3f}", timestamp=started_at)
    for result in results:
        case = ElementTree.SubElement(suite, "testcase", classname=f"piano64.{result.milestone}",
                                      name=f"{result.step_id}: {result.title}", time=f"{result.duration_ms / 1000:.3f}")
        if not result.has_passed:
            ElementTree.SubElement(case, "failure", message=result.detail).text = result.detail
        else:
            ElementTree.SubElement(case, "system-out").text = result.detail
    junit_path = junit_path or json_path.with_suffix(".xml")
    junit_path.parent.mkdir(parents=True, exist_ok=True)
    ElementTree.ElementTree(suite).write(junit_path, encoding="utf-8", xml_declaration=True)
    return json_path, junit_path


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", help="the piano's USB serial port, e.g. /dev/ttyACM0 (or /tmp/piano64 for the fake)")
    parser.add_argument("--only", help="step ids or milestones, comma separated (see --list)")
    parser.add_argument("--list", action="store_true", help="list the steps and stop")
    parser.add_argument("--report-dir", type=Path, default=DEFAULT_REPORT_DIR, help=f"default {DEFAULT_REPORT_DIR}")
    parser.add_argument("--junit", type=Path, help="JUnit file (default: next to the JSON report)")
    parser.add_argument("--key-wait-s", type=float, default=180.0, help="time for key steps (default 180)")
    parser.add_argument("--velocity-key", type=int, default=24, help="key for the velocity step (24 = C4 if key 0 is C2)")
    parser.add_argument("--answer-yes", action="store_true", help="answer every question yes: test runs on the fake only")
    args = parser.parse_args(argv)

    if args.list:
        for step in STEPS:
            print(f"{step.step_id:20} {step.title}")
        return 0
    if not args.port:
        parser.error("--port is needed")
    try:
        steps = pick_steps(args.only)
    except ValueError as error:
        print(f"Not started: {error}", file=sys.stderr)
        return NOT_STARTED
    try:
        port = PianoPort(args.port)
    except OSError as error:
        print(f"Not started: cannot open {args.port}: {error}", file=sys.stderr)
        return NOT_STARTED

    started_at = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    with port:
        bench = Bench(port, Operator(args.answer_yes), args.key_wait_s, args.velocity_key)
        results = run_steps(bench, steps)
    json_path, junit_path = write_reports(results, args.report_dir, started_at, bench.device_info,
                                          args.answer_yes, args.junit)
    failed = [result.step_id for result in results if not result.has_passed]
    print(f"{'PASSED' if not failed else 'FAILED: ' + ', '.join(failed)}\nreport: {json_path}\njunit:  {junit_path}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
