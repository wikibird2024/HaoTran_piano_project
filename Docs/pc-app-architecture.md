# Piano64 PC app - architecture

Author: Hao Tran · 2026-11-21 · Status: design (build steps follow it)

Status lights: 🟢 decided · 🟡 needs a look · 🔴 not taken · ⚪ not checked

## Verdict

Split the Rust side into **three layers**, like Face_unlock `pc_tool`:
a pure crate (every format, no I/O), a services crate (all I/O, one board
worker, file saving), and **thin Tauri commands** that only forward. The
two crates build and test without the WebKit system libraries, so every
feature is tested on any PC. Python tools (fake piano, bench runner) share
one small Python codec, tested against the same `protocol/test_vectors.json`.

```
 Svelte UI (pc-app/src)        src-tauri (thin)            crates/
 ┌───────────────────┐ invoke  ┌──────────────┐  calls   ┌─────────────────────────┐
 │ Connect  Live     │ ──────▶ │ commands/*.rs │ ───────▶ │ piano_core  (all I/O)   │
 │ Logs     Settings │ ◀────── │ app_state.rs  │ ◀─────── │  board worker, storage, │
 │ Firmware Health   │ events  │ TauriSink     │ EventSink│  midi, backtrace, rescue│
 └───────────────────┘         └──────────────┘          ├─────────────────────────┤
                                                          │ piano_protocol (pure)   │
                                                          │  frames, panic text,    │
                                                          │  MIDI file, settings    │
                                                          └─────────────────────────┘
 tools/ (Python): piano_link.py codec ─▶ fake_piano.py (pty) ─▶ bench runner, app tests
```

## 1. Layers and rules

| Layer | Path | May use | Must not |
|---|---|---|---|
| Pure formats | `pc-app/crates/piano_protocol` | serde, crc32fast, sha2 | files, ports, tokio, time |
| Services | `pc-app/crates/piano_core` | tokio, serialport, btleplug, midir, espflash, addr2line | tauri |
| Tauri glue | `pc-app/src-tauri` | piano_core, tauri | logic: a command is ≤ 10 lines |
| UI | `pc-app/src` | `lib/ipc` only for backend calls | `invoke` outside `lib/ipc` |
| Python tools | `tools/` | stdlib only | third-party packages |

Rules:
- 🟢 Every byte format lives in `piano_protocol` and has unit tests.
- 🟢 Services push results through the `EventSink` trait; the Tauri crate
  implements it with `AppHandle::emit`. Tests use a recording sink.
- 🟢 Event names and payloads are constants in `piano_core::events`; the UI
  mirrors them in `src/lib/ipc/events.ts`. One place each side.
- 🟢 Errors cross to the UI as text, written for a person ("No reply from
  the piano in 3 s"), never `{:?}` dumps.

## 2. Module map (today → target)

| Today (`pc-app/piano_link/src`) | Target | Change |
|---|---|---|
| `protocol.rs`, `codec.rs` | `piano_protocol::{protocol, codec}` | move |
| - | `piano_protocol::panic_text` | new (idea 2), from Face_unlock `panic_block.rs` |
| - | `piano_protocol::midi_file` | new (idea 4): SMF type 0 write + read |
| - | `piano_protocol::settings` | new: field list, mirrors firmware `settings_json.c` |
| `transport.rs` | `piano_core::transport` | move |
| `client.rs` | `piano_core::client` | move (request/reply by seq stays) |
| `ota.rs`, `rescue.rs` | `piano_core::{ota, rescue}` | move |
| - | `piano_core::board` | new: the one board worker (§3) |
| - | `piano_core::storage` | new (idea 3): `~/Piano64/` (§4) |
| - | `piano_core::midi` | moved out of `src-tauri/lib.rs`: monitor + take recorder (idea 4) |
| - | `piano_core::backtrace` | new (idea 2): addr2line on the firmware ELF |
| - | `piano_core::events` | new: `EventSink`, event names, payload structs |
| `src-tauri/src/lib.rs` (234 lines, logic inside) | `src-tauri/src/{lib, commands}.rs` | 🟢 done: logic in piano_core, each command one job |

Tests move with their code: `tests/vectors.rs` → piano_protocol,
`tests/{ota,rescue}.rs` → piano_core.

## 3. The board worker

One owner for the link. Everything that talks to the piano is a **job**.

```
 UI command ─▶ BoardWorker::submit(job) ─▶ queue ─▶ worker task ─▶ PianoClient ─▶ USB / BLE
                       │                               │   ▲
 STOP ALL ─────────────┴─ bypasses the queue ──────────┘   │ replies by seq
                                                           │
 piano events (LOG, KEY_EVENT, OTA_STATUS) ─▶ fan-out ─▶ EventSink + session log file
```

| # | Rule | Why | Test |
|---|---|---|---|
| 1 | One task runs jobs, in order | frames and pages never mix | `jobs_run_in_order` |
| 2 | Every job answers, also when dropped | a waiting page must never lock | `dropped_job_answers_stopped` |
| 3 | STOP ALL skips the queue | a stop never waits behind an upload | `stop_skips_queue` |
| 4 | STOP ALL: cancel the job, drop the queue, send OTA_ABORT, release test notes | a held test note or an upload ends now | `stop_releases_notes` |
| 5 | STOP ALL is not a power switch | needs a working link; the UI says so | text check |
| 6 | One stats read waits at a time | a slow BLE link must not fill the queue | `one_stats_read_at_a_time` |
| 7 | Never stack reconnects; queued jobs die on link loss | nothing runs by surprise later | `queued_jobs_fail_on_link_loss` |
| 8 | Reconnect never resumes an upload | a half image must restart from 0 | `upload_not_resumed` |
| 9 | Rescue flash is a job: it closes the link first | only one owner of the port | `rescue_closes_link` |
| 10 | Replies from before a stop are ignored | the seq map is cleared on stop | `late_reply_ignored` |

State shown in the UI: `Disconnected → Connecting → Connected → Busy(job)
→ Updating(%) → Reconnecting`. One event `board:state` carries it.

Live data (keys, logs, OTA status) does not go through the queue: the
client's reader fans it out at once.

STOP ALL also needs the piano to silence its own sound: add
`PROTO_CMD_ALL_NOTES_OFF` (0x16, ACK) to the protocol; the firmware posts
the router's existing ALL_NOTES_OFF input. 🟡 small firmware change, with
a new test vector.

## 4. Files the app saves

One folder, so the HaoTranNAS desktop app can back it up (Hao adds the
folder there; nothing changes in the NAS repo).

```
 ~/Piano64/                      (PIANO64_HOME overrides it; tests use a temp dir)
   settings/  2026-11-21_204512_<device>.json   on every connect + every change
   logs/      2026-11-21_204512_<device>.log    one per connection, 20 MB then a new file
   crashes/   2026-11-21_204833_<device>.txt    panic text + decoded backtrace
   takes/     2026-11-21_210002.mid             USB MIDI recordings
   bench/     20261121_211500.json + .xml       bench report + JUnit (tools/bench.py)
```

| Rule | Why |
|---|---|
| Write to `name.tmp`, then rename | a crash never leaves half a file |
| Never overwrite, never delete | the NAS keeps history; Hao deletes by hand |
| `<device>` = MAC tail from DEVICE_INFO, made file-safe | two pianos never mix |
| Settings saved only when they changed | no thousand equal files |
| Restore = pick a file, send SET_SETTINGS | uses the firmware's own check (all or nothing) |

The Wi-Fi password is write-only on the piano, so it is never in a saved
file. ⚪ Check after the first real save.

## 5. Events and commands

| Event | Payload | From |
|---|---|---|
| `board:state` | state, device info, error text | board worker |
| `board:log` | source (`link` / `console`), lines (≤ 200 or 50 ms) | client reader, console reader |
| `board:key` | key, pressed, velocity, note | client reader |
| `board:panic` | source, panic block (decoded on request) | console reader |
| `ota:progress` | sent, total, resends | upload job |
| `rescue:progress` | done, total | rescue job |
| `midi:message` | time, bytes | MIDI monitor |
| `take:state` | recording, notes, length ms | take recorder |

Commands keep today's names (`connect_serial`, `get_settings`, …) plus
`stop_all`, `board_state`, `open_folder`, `list_saved_settings`,
`restore_settings`, `start_take`, `stop_take`, `decode_panic`,
`open_console_port`, `close_console_port`, `console_port`, `default_firmware_elf`.

## 6. Panic decode (idea 2)

🟢 Built 2026-11-23 (`Docs/decisions/2026-11-23-panic-decode.md`).

```
 DevKit UART port ─▶ ConsoleReader (piano_core::console, own thread, read-only)
  115200, plain text      │ lines                 │ lines
                          ▼                       ▼
                   PanicWatcher ─▶ PanicCollector (piano_protocol::panic_text)
                          │ board:panic { source, block }   board:log { source: "console" }
                          ▼
   Logs page card ─▶ decode_panic ─▶ piano_core::backtrace (addr2line crate, ELF hash check)
                                      → function, file:line per frame (inlined ones too)
```

- 🟢 The panic text never comes over the link: ESP-IDF prints it on the UART
  console (UART0); the USB-Serial-JTAG second console cannot work while
  TinyUSB owns the chip's USB. So the link has no panic watcher.
- 🟢 Backtrace PCs are printed already moved to the call instruction
  (`esp_cpu_process_stack_pc`, ESP-IDF v5.5.1): decoded as printed.
- 🟢 Open: RTS off, then DTR off. DTR alone would set IO0 low (flash mode at
  the next reset), RTS alone resets the chip. ⚪ Bench: opening does not reset.
- 🟢 Rescue flash closes the console reader when it uses the same port.
- 🟢 A pty (fake piano) is opened without the exclusive lock, so a crashed app
  does not lock it for good.
- Crash files (`crashes/<time>.txt`) come with step E (storage).
- Later (proposal): a core dump summary in flash, sent over the link after
  the restart, for a closed piano without the UART cable.

## 7. Python tools (`tools/`)

| File | What | Tested by |
|---|---|---|
| `piano_link.py` | codec + frame reader (own code, stdlib) | `test_piano_link.py` vs `protocol/test_vectors.json` |
| `fake_piano.py` | the piano on a pty: HELLO, settings, stats, notes, OTA, logs, keys, `--panic` | `piano_core` tests run against it |
| `piano_port.py` | link client: request/reply by seq, key events, logs | `test_bench.py` (vs the fake) |
| `bench.py` | 🟢 M1–M7 steps, ALL_NOTES_OFF at the end, JSON + JUnit report (pattern from hvtt) | `test_bench.py`: pure checks + a run against the fake piano |
| `ota_server/serve.py` | home HTTPS server for OTA_FROM_URL (idea 7) | curl + firmware client test |

The vector generator `protocol/make_test_vectors.py` stays separate: it is
the independent reference, so no other code imports it.

hvtt's frame codec is not reused: it reads fixed fields with an 8-bit sum,
our link is COBS + CRC-32. Only its runner and report pattern are copied.

## 8. Phone app (idea 6)

Flutter in `mobile/`: settings over the BLE link service (pairing code on
the piano screen), its own Dart codec tested against
`protocol/test_vectors.json`, and a `FakeLink` for widget tests (pattern from
Protocol Lab). Out of scope there: firmware upload (PC does it).

## 9. Build order

| Step | What | Check |
|---|---|---|
| A | 🟢 done 2026-11-23: Split into `piano_protocol` + `piano_core`, thin commands, `EventSink` | all moved tests pass, frontend builds |
| B | 🟢 done 2026-11-23: Idea 1: `tools/piano_link.py`, `fake_piano.py`, `just fake-piano`; `piano_core` tests against it | tests pass |
| C | 🟢 done 2026-11-23: Board worker + STOP ALL (+ `ALL_NOTES_OFF` in firmware) | worker tests, firmware build, host tests |
| D | 🟢 done 2026-11-23: Idea 2: panic decode + console port | real panic text test |
| E | Idea 3: storage | temp-dir tests |
| F | Idea 4: takes as `.mid` | write → read back |
| G | 🟢 done 2026-11-23: Idea 5: bench runner (`just bench`) | runs against the fake, JUnit valid |
| H | Idea 6: Flutter app | `flutter test` |
| I | Idea 7: home OTA server + firmware CA option | server test, firmware build |

## Not checked (⚪)

- Tauri window: still needs the Linux packages (README).
- 🟢 `serialport` on a pty: DTR fails there (ENOTTY), so `open_serial` skips DTR
  on `/dev/pts/*` only; real ports still need it.
- Panic text over the console port on the real board, and that opening
  the port (RTS, then DTR off) does not reset the board.
- Anything on hardware.
