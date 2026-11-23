# Panic decode in the Logs page (build step D, idea 2)

Date 2026-11-23 · Author: Hao Tran
Goal: an ESP-IDF panic shows as a card in the Logs page, with file:line per frame.
Done when: a real panic text test passes and the card decodes `piano64.elf`
in the app window against the fake piano.

## Found

The panic text never comes over our link: the console is UART0 (DevKit
"UART" port, 115200), and the USB-Serial-JTAG secondary console cannot work
while TinyUSB owns the chip's USB. So the app reads a second port.

## Options

| | Option | Effort | Risk |
|---|---|---|---|
| 🟢 | 1. UART port + Face_unlock code (`panic_block.rs`, `backtrace.rs`) | small | needs a 2nd cable |
| 🟡 | 2. Core dump summary in flash, sent over the link after restart | medium | firmware + partition change |
| 🔴 | 3. Toolchain `addr2line` binary | small | needs ESP-IDF on the PC |

Choice: **1** now (proven, no firmware change); 2 later for the finished piano.

## Plan

| # | Step | Check |
|---|---|---|
| 1 | `piano_protocol::panic_text` (copy) | Face_unlock tests + fake's text |
| 2 | `piano_core::backtrace` (addr2line 0.25) + ELF hash check | decodes `app_main` in `piano64.elf` |
| 3 | `piano_core::console`: read-only, DTR/RTS off | pty test → `board:panic` |
| 4 | ~~Link LOG lines through the collector~~ dropped: the link never carries a panic | - |
| 5 | Fake piano `--console-path` | tools tests |
| 6 | Commands `open_console_port`, `close_console_port`, `decode_panic` | build, clippy |
| 7 | Crash card + port picker in Logs | svelte-check, real window |

Defaults (easy to change): ELF = `firmware/build/piano64.elf`; crash files
wait for step E (storage); rescue flash closes the console reader first.

## Open

- ⚪ Opening the UART port with DTR/RTS off does not reset the board (bench).
