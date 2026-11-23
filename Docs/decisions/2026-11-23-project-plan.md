# Project plan: hardware first

Date 2026-11-23 · Author: Hao Tran
Goal: a working, decent Piano64 (the 17-item checklist in `product-research.md`).
Done when: the checklist is 17/17 🟢, or each exception is written down.

## Options

| | Option | Risk |
|---|---|---|
| 🟢 | A. Hardware first, milestone order | low: unknowns found early |
| 🟡 | B. All PC features first | builds on unchecked guesses |
| 🔴 | C. Sound + power changes first | days lost if the keybed fails |

Choice: **A**, because Q1 (1 or 2 contacts per key) can change the whole
keybed plan. PC work only where it helps the bench.

## Decided with Hao (2026-11-23)

| Item | Choice |
|---|---|
| Bench | DevKit + old keybed: start bring-up now |
| Power | 1S Li-ion (1S2P 18650) + USB-C power-bank board (spec §10) |
| PC ideas | keep 3 (storage) + 4 (`.mid` takes); park 6 (Flutter app) + 7 (home OTA server) |
| Sound | default: measure AMY additive first, then piano samples |
| 1 contact per key | stop and decide: fixed velocity or plan B keybed |
| Secure boot | stays off (burns eFuses; ask first) |

## Plan (🔧 = needs the board)

| # | Step | Check |
|---|---|---|
| 1 | This file; spec: 1S power, parked ideas | read through |
| 2 | Crash reports in Logs ([panic decode](2026-11-23-panic-decode.md)) | real panic text test |
| 3 | Bench runner + JUnit for M1–M7 | runs vs the fake piano |
| 4 🔧 | M0: map the keybed | Q1–Q3 answered |
| 5 🔧 | Flash; USB link, logs, PC sees `Piano64` | M2 check |
| 6 🔧 | M1: every key, no ghosts | runner report |
| 7 🔧 | M3: velocity times | ±10 at the same force |
| 8 🔧 | M4: AMY buffer 35 → < 10 ms, voices vs load | scope + mic, Health |
| 9 🔧 | Piano samples in AMY | 16+ voices, no clicks |
| 10 🔧 | M5: screen, touch, BLE pairing, pedal | iPad + Android |
| 11 🔧 | M6: OTA USB/BLE/URL + forced bad image | rolls back |
| 12 | Storage + `.mid` takes (any gap) | temp-dir, write → read back |
| 13 🔧 | M7: 1S power, new limits, headphone jack, factory reset, auto power-off | lab supply cutoff |
| 14 🔧 | Case + the 17-item checklist | 17/17 |

Safety kept at every step: amp off from boot, volume limit, battery cutoff
(step 13 changes its limits, never removes it), 50 ms stuck-note sweep,
link watchdog, OTA rollback, STOP ALL.

## Open

- Q4 speaker, Q5 screen module, Q7 USB PID.
- 1S limits (~3.3 V warn / 3.1 V stop) are estimates: set before the first cell.
