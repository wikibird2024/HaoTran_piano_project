# Piano64

An old 64-key keyboard turned into a digital piano: ESP32-S3, touch screen,
USB + Bluetooth MIDI, built-in sound, battery, and a PC app for tests,
logs, settings and firmware updates.

Author: Hao Tran

```
 Piano/
   Docs/       spec.md (start here), protocol.md, pinout.md, keybed-map.md
   firmware/   ESP-IDF v5.5 project (C)
   pc-app/     Tauri 2 desktop app: crates/piano_protocol (pure), crates/piano_core (I/O), src-tauri (thin), Svelte UI
   protocol/   link protocol test vectors, shared by C, Rust and Python tests
   tools/      Python tools: link codec, fake piano on a pty
```

## Commands

| Do | Command |
|---|---|
| Get the AMY synth sources (once) | `just fetch-amy` |
| Firmware unit tests on the PC | `just test-host` |
| PC library tests | `just app-test` |
| Python tools tests | `just tools-test` |
| Bench checks M1–M7 | `just bench --port /dev/ttyACM0` (`--list` for the steps, `--only m1`); JSON + JUnit in `~/Piano64/bench/` |
| Fake piano, no hardware | `just fake-piano` (connect the app to `/tmp/piano64`; Logs page: UART port `/tmp/piano64-console`; `--panic` prints a crash there) |
| All tests without hardware | `just test` |
| Build firmware | `just build` |
| Flash + log (DevKit "UART" port) | `just run` (port: `PIANO_PORT=/dev/ttyUSB0`) |
| Pins and options | `just menuconfig` -> Piano64 |
| PC app, dev mode | `cd pc-app && npm install && just app-dev` |

The PC app window needs these Linux packages once:

```
sudo apt install libwebkit2gtk-4.1-dev libsoup-3.0-dev libjavascriptcoregtk-4.1-dev libasound2-dev librsvg2-dev
```

## Status

Software is built and tested on the PC; nothing has run on the hardware
yet. See `Docs/spec.md` section 11 for what is checked and what is not.

## Third-party code

| Part | License |
|---|---|
| ESP-IDF, esp_tinyusb, esp_lvgl_port, LCD / touch drivers | Apache-2.0 |
| AMY synth (fetched, not in this repo) | MIT |
| LVGL | MIT |
| Tauri, btleplug, serialport, espflash, midir | MIT / Apache-2.0 |
