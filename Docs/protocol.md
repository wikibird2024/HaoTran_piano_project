# Piano64 link protocol (version 1)

Author: Hao Tran - 2026-11-21

The PC app talks to the piano with this protocol over **USB serial (CDC)** or
**BLE** (link service). Same frames on both.

| Code | Where |
|---|---|
| Firmware | `firmware/components/link_protocol`, handlers in `firmware/main/link_service.c` |
| PC | `pc-app/crates/piano_protocol/src/{protocol,codec}.rs`, `pc-app/crates/piano_core/src/{client,ota}.rs` |
| Byte-exact examples | `protocol/test_vectors.json`, made by `protocol/make_test_vectors.py` (zlib CRC, its own COBS); both sides test against it |

## 1. Frame

```
 before COBS:  | type u8 | seq u16 LE | body (0..1024 bytes) | crc32 LE |
 on the wire:  COBS(frame) 00
```

- CRC-32 = the zlib / IEEE one, over type + seq + body.
- COBS removes every 0x00, so 0x00 marks the end. A lone 0x00 is a resync.
- Canonical COBS: a full 254-byte block at the very end gets no empty block
  after it.
- A bad frame (CRC, too long, broken COBS) is dropped and counted (Health page).

## 2. Sequence numbers

| Frame | seq |
|---|---|
| Request from the PC | 1..65535, skips 0 |
| Reply (ACK, NACK, data reply) | same seq as the request |
| Sent by the piano on its own (LOG, KEY_EVENT, OTA_STATUS) | 0 |

The piano answers commands only after HELLO on that transport (else NACK
`NOT_ALLOWED`). HELLO opens the session: logs and key events start.

## 3. Commands

| Name | Code | Direction | Body | Reply |
|---|---|---|---|---|
| `PROTO_CMD_HELLO` | 0x01 | PC -> piano | - | DEVICE_INFO |
| `PROTO_CMD_DEVICE_INFO` | 0x02 | piano -> PC | JSON | - |
| `PROTO_CMD_LOG` | 0x03 | piano -> PC | text line | - |
| `PROTO_CMD_KEY_EVENT` | 0x04 | piano -> PC | key, pressed, velocity, note (4 B) | - |
| `PROTO_CMD_GET_SETTINGS` | 0x05 | PC -> piano | - | SETTINGS |
| `PROTO_CMD_SETTINGS` | 0x06 | piano -> PC | JSON | - |
| `PROTO_CMD_SET_SETTINGS` | 0x07 | PC -> piano | JSON, only changed fields | SETTINGS or NACK |
| `PROTO_CMD_PLAY_NOTE` | 0x08 | PC -> piano | note, velocity (0 = off) | ACK |
| `PROTO_CMD_GET_STATS` | 0x09 | PC -> piano | - | STATS |
| `PROTO_CMD_STATS` | 0x0A | piano -> PC | JSON | - |
| `PROTO_CMD_WIFI_SET` | 0x0B | PC -> piano | JSON `{"ssid","password"}` | ACK |
| `PROTO_CMD_OTA_BEGIN` | 0x10 | PC -> piano | size u32, sha256 (36 B) | ACK |
| `PROTO_CMD_OTA_DATA` | 0x11 | PC -> piano | offset u32 + up to 1000 B | ACK or NACK |
| `PROTO_CMD_OTA_END` | 0x12 | PC -> piano | - | ACK once checked |
| `PROTO_CMD_OTA_FROM_URL` | 0x13 | PC -> piano | URL text (empty = saved one) | ACK, then OTA_STATUS |
| `PROTO_CMD_OTA_STATUS` | 0x14 | both | - / JSON | OTA_STATUS |
| `PROTO_CMD_OTA_ABORT` | 0x15 | PC -> piano | - | ACK |
| `PROTO_CMD_ALL_NOTES_OFF` | 0x16 | PC -> piano | - | ACK (keys, pedal and MIDI-in notes end; STOP ALL) |
| `PROTO_CMD_REBOOT` | 0x20 | PC -> piano | - | ACK, then restart |
| `PROTO_CMD_REBOOT_TO_BOOTLOADER` | 0x21 | PC -> piano | - | ACK, then ROM download mode |
| `PROTO_CMD_ACK` | 0x7E | piano -> PC | - | - |
| `PROTO_CMD_NACK` | 0x7F | piano -> PC | error u8, detail u32, text | - |

All multi-byte numbers are little-endian.

## 4. Errors (NACK)

| Code | Name | detail |
|---|---|---|
| 1 | `PROTO_ERROR_UNKNOWN_COMMAND` | the command byte |
| 2 | `PROTO_ERROR_BAD_BODY` | - |
| 3 | `PROTO_ERROR_BUSY` | - |
| 4 | `PROTO_ERROR_OTA_NOT_STARTED` | - |
| 5 | `PROTO_ERROR_OTA_WRONG_OFFSET` | offset the piano expects |
| 6 | `PROTO_ERROR_OTA_FAILED` | - (text says why) |
| 7 | `PROTO_ERROR_BAD_SETTINGS` | - (text names the field) |
| 8 | `PROTO_ERROR_NOT_ALLOWED` | - (e.g. battery low, no HELLO) |

## 5. Firmware upload

```
 PC                                  piano
 OTA_BEGIN(size, sha256)  ------->   checks size, opens free slot     ACK
 OTA_DATA(0)   \
 OTA_DATA(1000) | up to 4 in flight  writes in order                  ACK each
 OTA_DATA(2000) |                    out of order -> NACK 5, detail = where it is
 OTA_DATA(3000)/
 ...
 OTA_END  ----------------------->   SHA-256 + image check, set boot  ACK
 REBOOT   ----------------------->   trial boot, self-test, keep or roll back
```

- The first data frame must hold the image header: the piano refuses any
  image whose project name is not `piano64`.
- Lost reply (5 s): the PC goes back to the last ACKed offset; the piano
  NACKs with the right offset if it got further.
- Update over the link is the app image `firmware/build/piano64.bin`, not
  the merged image.

## 6. JSON bodies

**DEVICE_INFO**: `protocol, name, firmware, idf, chip, serial, keys,
partition, is_pending_verify`.

**SETTINGS** (and SET_SETTINGS fields, all optional when setting):

| Field | Range |
|---|---|
| `midi_channel` | 1..16 |
| `base_note` | 0..127 |
| `octave_shift` | -3..3 |
| `transpose` | -12..12 |
| `contacts_per_key` | 1..2 |
| `velocity_curve` | `soft`, `normal`, `hard` |
| `fixed_velocity` | 1..127 |
| `velocity_fast_us` | 200..20000, below `velocity_slow_us` |
| `velocity_slow_us` | 5000..300000 |
| `release_debounce_us` | 0..30000 |
| `volume_percent` | 0..100, never above `volume_max_percent` |
| `volume_max_percent` | 10..100 |
| `sound_patch` | 0..1023 (256 = piano) |
| `screen_brightness_percent` | 5..100 |
| `battery_type` | `none`, `li_ion_2s`, `aa_6` |
| `is_ble_enabled` | true / false |
| `ble_name` | 1..23 chars |
| `wifi_ssid` | 0..32 chars |
| `wifi_password` | 0..64 chars, write only; read back as `has_wifi_password` |
| `ota_url` | empty or `https://...`, up to 159 chars |

SET_SETTINGS is all or nothing: one bad field and nothing changes. Unknown
fields are ignored (an older piano with a newer app).

**STATS**: uptime, free RAM / PSRAM, scan count / last / max time / late
count, router inputs / dropped, MIDI count, USB / BLE state, power source /
level / battery mV and %, sound running / voices / load % / out of memory,
link errors.

**OTA_STATUS**: `state` (`idle`, `receiving`, `connecting_wifi`,
`downloading`, `ready`, `failed`), `source` (`usb`, `ble`, `url`),
`received_bytes`, `total_bytes`, `message`.

## 7. BLE

| Service / characteristic | UUID | Properties |
|---|---|---|
| BLE MIDI service | `03B80E5A-EDE8-4B33-A751-6CE34EC4C700` | standard |
| BLE MIDI data | `7772E5DB-3868-4112-A1A9-F2669D106BF3` | read, write no response, notify |
| Link service | `6E2A0001-5049-414E-4F36-342D4C494E4B` | - |
| Link RX (PC writes) | `6E2A0002-5049-414E-4F36-342D4C494E4B` | write, needs authenticated pairing |
| Link TX (piano notifies) | `6E2A0003-5049-414E-4F36-342D4C494E4B` | notify, needs authenticated pairing |

- Pairing: the piano shows a 6-digit code; the PC types it (passkey, MITM).
- One PC link at a time; up to 2 BLE connections (e.g. phone MIDI + PC).
- Frames are cut to the MTU; the 0x00 end mark joins them again.
