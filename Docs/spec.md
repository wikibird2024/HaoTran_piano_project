# Piano64 - Specification

| Item | Value |
|---|---|
| Author | Hao Tran |
| Version | 0.3 |
| Date | 2026-11-23 |
| Status | 🟡 Software built and tested on the PC; hardware not checked yet (section 11) |

Status lights: 🟢 decided / done, 🟡 needs a look, 🔴 rejected, ⚪ not checked yet.

Other documents: [protocol.md](protocol.md) (PC link), [pinout.md](pinout.md)
(wiring), [keybed-map.md](keybed-map.md) (to fill in at milestone M0).

---

## 1. Goal

Turn an old 64-key keyboard into a new digital piano with a touch screen,
Bluetooth and a PC app, and learn embedded development while doing it.

| # | Goal | Status |
|---|---|---|
| G1 | Reuse the old 64 keys (keybed) | 🟢 code done, ⚪ keybed not mapped |
| G2 | USB MIDI keyboard for a PC / phone | 🟢 code done |
| G3 | Touch-sensitive keys (velocity) with 2-contact keys | 🟢 code done, ⚪ times to measure |
| G4 | Built-in sound on the old speaker | 🟢 code done, 🟡 polyphony risk |
| G5 | 3.5" color touch screen | 🟢 code done |
| G6 | Bluetooth MIDI + PC link over Bluetooth | 🟢 code done |
| G7 | PC app: test, logs, settings, firmware update | 🟢 code done, 🟡 app window needs system libs |
| G8 | Firmware update over USB, BLE and WiFi, with rollback | 🟢 code done |
| G9 | Battery (1 Li-ion cell, USB-C charge) | 🟡 decided, firmware limits at step 13, ⚪ board |
| G10 | Sustain pedal | 🟢 code done |
| G11 | Learn: GPIO, timers, FreeRTOS, USB, BLE, I2S, DMA, OTA | the point |

Not in scope for v1: weighted / hammer action, recording on the piano, a sequencer,
a phone app, a home update server (parked 2026-11-23). Takes are recorded on the PC (`.mid`).

---

## 2. System overview

```
 keybed --> key_matrix ----> key_logic ---> router task ---> USB MIDI  (PC, DAW)
 64 keys    (HC138+HC165,    (debounce,     (note_router:  |-> BLE MIDI  (phone, tablet)
            4 kHz scan)      velocity)      octave, pedal) |-> AMY synth -> I2S amp -> speaker
 pedal ---------------------------------------^            '-> screen key strip, PC key view

 PC app <--USB serial / BLE--> link service --> settings, logs, stats, OTA
 WiFi (only during an update) --> HTTPS download --> OTA
 battery / DC --> power path --> 5 V --> ESP32-S3 + amp      ADC --> power monitor
```

One rule drives the design: **only the router task makes MIDI, and it
never waits**. BLE MIDI goes through its own queue and task; MIDI coming in
from a DAW or phone goes straight to the synth. Every 50 ms the router
ends any note whose key is up, so a lost release can never leave a stuck
note. Scanner,
pedal, PC test notes and incoming MIDI all post inputs to it, so there is no
lock around the note logic and no output can delay a key scan.

---

## 3. Controller: ESP32-S3

| Option | Verdict | Why |
|---|---|---|
| 🟢 ESP32-S3-DevKitC-1 N16R8 | **picked** | native USB, BLE + WiFi, 8 MB PSRAM, 2 cores |
| 🟡 ESP32-P4 | fallback | only if AMY needs more CPU; needs a C6 for radio |
| 🔴 ESP32 classic / C3 / C6 | no | no native USB MIDI |

Core plan (⚪ CPU load measured at M4):

| Core 1 | Core 0 |
|---|---|
| key scan (prio 24), router (23), AMY mix (22) | AMY render (22), TinyUSB, BLE (+ BLE MIDI sender), WiFi, link (6), LVGL (3) |

AMY's own default priority is the top one (24), the same as the scanner. It
is set to 22 at build time, so the synth can never delay a key scan.

---

## 4. Keybed

Most cheap keyboards: a diode matrix, 8 drive lines x 8 or 16 sense lines.

| Key type | Contacts | Sense lines | Velocity |
|---|---|---|---|
| Simple | 1 | 8 | fixed (setting) |
| Touch-sensitive | 2 (A = top, B = bottom) | 16 | from A -> B time |

- Keep the old keybed PCB; only make an adapter from its ribbon cable.
- ⚪ Unknown until M0: contacts per key, diodes, connector pinout, lowest note.
  Fill in [keybed-map.md](keybed-map.md).
- The line/column -> key map is one function in `key_matrix.c`
  (`add_line_to_contacts`); it holds a guess until M0.

---

## 5. Key scanning and velocity

| Item | Value | Where |
|---|---|---|
| Scan period | 500 us (2 kHz) default; 250 us once the Health page shows room | `PIANO_SCAN_PERIOD_US` |
| Drive | 74HC138 (3 pins) | bench option: direct GPIO |
| Read | 2 x 74HC165 over SPI3 at 4 MHz | |
| Settle after select | 3 us, menuconfig | ⚪ check with a scope |
| Press debounce | none: first edge counts (low latency) | |
| Release debounce | 5 ms, setting | |
| Velocity | log scale between 2 ms (127) and 60 ms (1), 3 curves | `key_logic.c` |
| Pedal | polarity learned at power-on, 10 ms debounce | works for both pedal types |

Two-contact key states: `UP -> TRAVEL (A closed) -> DOWN (B closed: note on)
-> UP (both open for the debounce time: note off)`. A key that goes back up
before B closes gives no note. Bounce on A keeps the first travel start time.

---

## 6. Sound

| Part | Choice | Status |
|---|---|---|
| Engine | AMY (MIT, shorepine/amy), patch 256 "piano", 8 voices | 🟡 see risk |
| Amp | MAX98357A I2S (DAC + 3 W class D) | 🟢 |
| Speaker | the old built-in one | ⚪ ohms and watts |
| Safety | amp off (SD low) from the first line of boot; fade in; volume limit | 🟢 |

🟡 **Risk:** AMY's piano is additive (up to 20 partials per note). ⚪ The
voice count on an ESP32-S3 is not known until measured. If the Health page
shows load over 90% with chords: fewer partials, an AMY sample voice
(the pick in `Docs/product-research.md`), or the ESP32-P4.
🟡 **Latency:** AMY's default I2S buffer is 6 × 256 samples, about 35 ms
(its own note in `i2s.c`); a piano needs under 10 ms. See the research doc. The engine sits behind `sound_engine.h`, so
swapping it touches one component.

---

## 7. Screen

- 3.5" 480x320 ST7796 over SPI2 (40 MHz) + FT6336 capacitive touch over I2C.
- LVGL 9 via `esp_lvgl_port`. Only the LVGL task draws: other tasks store
  values and a 30 ms timer shows them, so the screen can never delay a note.
- Home screen: octave and transpose +/-, sound, volume slider, USB / BLE /
  PC icons, battery, a 64-key strip that lights with velocity.
- Pop-ups: BLE pairing code, update progress, battery empty.
- ⚪ Colour order, inversion and touch rotation are guesses until the bench.

---

## 8. Connections and PC app

| Link | What | Security |
|---|---|---|
| USB MIDI | notes to a DAW; DAW notes play the built-in sound | cable |
| USB serial (CDC) | link protocol to the PC app | cable |
| BLE MIDI | notes to phone / tablet apps | open (standard) |
| BLE link | link protocol to the PC app | 🟢 pairing with a 6-digit code on the piano screen |
| WiFi | only during a URL update | WPA2, HTTPS with the certificate bundle |

PC app: Tauri 2 (Rust) + Svelte. Pages: Connect, Live (key view, test
notes, USB MIDI monitor), Logs, Settings (with touch-curve preview),
Firmware (upload, URL update, rescue flash), Health. All logic is in Rust
crates tested without hardware; layers, board worker and saved files:
`Docs/pc-app-architecture.md`.

---

## 9. Firmware update and rescue

```
 PC app --USB/BLE--> OTA_BEGIN (size, SHA-256) --> OTA_DATA x N (4 in flight) --> OTA_END
 or: OTA_FROM_URL --> piano joins WiFi --> HTTPS download
        |
        v
 write to the free slot (ota_0 / ota_1) --> check project name + SHA-256 + ESP-IDF image check
        --> set boot slot --> restart --> trial boot --> self-test (3 s) --> keep, or roll back
```

| Safety | How |
|---|---|
| Wrong file | refused unless its project name is `piano64` |
| Broken transfer | SHA-256 over the whole image; lost frames are resent |
| Bad new firmware | bootloader rollback unless the self-test passes |
| Power cut mid-update | old slot untouched; it still boots |
| Battery low | update refused |
| Firmware dead | rescue flash over the UART port (ROM loader), keeps settings |
| Secure boot / flash encryption | 🔴 off for now: it burns eFuses for good; ask first |

Partitions (16 MB): nvs, otadata, phy, ota_0 4 MB, ota_1 4 MB, storage 7.9 MB.
Firmware size now: 2.1 MB (48% of a slot free).

---

## 10. Power

🟢 Decided 2026-11-23 (`Docs/decisions/2026-11-23-project-plan.md`): one
Li-ion cell and a USB-C power-bank board. ⚪ Firmware still has the 2S / AA
limits; they change at build step 13, before the first cell is connected.

```
 USB-C (panel) --5 V--> power-bank board (charge + power path + boost 5 V) --> ESP32 5V pin + amp
                              ^
 1S2P 18650, protected --[fuse]--'          divider --> GPIO1 (battery)
 same USB-C: native USB D+/D- --> ESP32 (MIDI + PC app)
```

- One USB-C port charges, carries MIDI and the PC app. Any phone charger
  works, and the piano plays while charging (power path).
- The whole system runs on 5 V, so 1 cell + a 5 V boost is enough; the
  5-12 V DC jack goes away.
- Board: IP5306-class module or Adafruit PowerBoost 1000C (1 A out: tight).
  🟡 Bench-test the output while the charger is plugged in, and the IP5306
  turn-off below 50 mA, before the case is closed.
- Battery levels (1S, ⚪ estimates): warn about 3.3 V, stop about 3.1 V for
  10 s (amp peaks dip it), then notes off, amp off, deep sleep. The cutoff
  stays; only its limits change.
- Protected cells or a 1S protection board, fuse at the cell. Cells must
  stay cool while charging and playing loud (checklist item 10).
- ⚪ Check the DevKit's USB / 5 V diode before feeding 5 V into the 5V pin
  with a PC plugged in.

---

## 11. Status and milestones

| # | Milestone | Software | Hardware check |
|---|---|---|---|
| M0 | Map the keybed | sheet ready | ⚪ |
| M1 | Scan + log | 🟢 | ⚪ every key, no ghosts in 3-key chords |
| M2 | USB MIDI | 🟢 | ⚪ PC sees `Piano64`, a DAW plays |
| M3 | Velocity | 🟢 | ⚪ tune fast / slow times |
| M4 | Built-in sound | 🟢 | ⚪ voices vs load, no clicks |
| M5 | Screen, BLE, pedal | 🟢 | ⚪ colours, touch, pairing code |
| M6 | OTA + rollback | 🟢 | ⚪ USB, BLE, URL, forced bad image |
| M7 | Power board, case | design | ⚪ battery cutoff with a lab supply |

Verified on the PC (2026-11-21): host unit tests 6/6 programs (C, with
address + undefined-behaviour checks), Rust tests 14/14, frontend type
check 0 errors, firmware build OK with no warnings in our code (main build
and the direct-GPIO bench build). An independent code review found 3
must-fix issues (router blocking on BLE, link task watchdog, battery
cutoff off by default); all three are fixed.

🟡 Known limit: the rollback self-test checks that the parts start, not
that the PC app can reach the new firmware. A firmware with a broken link
but working keys is kept; the rescue flash over the UART port covers it.

---

## 12. Open questions

| # | Question | Blocks |
|---|---|---|
| Q1 | ⚪ 1 or 2 contacts per key? | M1, M3 |
| Q2 | ⚪ Diodes on the keybed PCB? | M1 |
| Q3 | ⚪ Lowest key name (note of key 0)? | default C2 for now |
| Q4 | ⚪ Old speaker: ohms and watts? | amp choice |
| Q5 | ⚪ Exact 3.5" module (ST7796 + FT6336?) | M5 |
| Q6 | 🟢 1S Li-ion + USB-C power-bank board, charges inside (2026-11-23) | - |
| Q7 | ⚪ USB PID: 0x8164 is a test number | before sharing the device |

---

## 13. Parts list

| Part | Qty | For |
|---|---|---|
| ESP32-S3-DevKitC-1 N16R8 | 1 (+1 spare) | controller |
| 74HC138 | 1 | drive lines |
| 74HC165 | 2 | sense lines |
| 1N4148 | 130 | only if the keybed has no diodes |
| 3.5" ST7796 + FT6336 module | 1 | screen |
| MAX98357A board | 1-2 | sound |
| USB-C power-bank board (IP5306-class or PowerBoost 1000C) | 1 | charge + 5 V |
| 18650 cell, protected | 2 (1S2P) | battery |
| Fuse 2 A + holder | 1 | battery line |
| 6.35 mm jack | 1 | pedal |
| Resistors 100k / 22k | 2 + 2 | voltage dividers |

⚪ Prices and stock not checked.
