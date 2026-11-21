# Piano64 - Product research: from prototype to a decent product

Author: Hao Tran · 2026-11-21 · Status: research

Status lights: 🟢 pick / good · 🟡 needs a look · 🔴 not recommended · ⚪ not checked.
Prices: USD, quantity 1, rough ranges. Nothing here was tested on hardware.

---

## Verdict

Keep the hardware plan. Change three things:

1. **Sound: sampled piano, not additive.** Play real piano samples (Salamander, CC-BY)
   from PSRAM through AMY's own PCM player. One oscillator per note instead of 21,
   so 24+ voices is realistic. Keep AMY's additive piano as a second sound.
2. **Latency: our build has ~35 ms of audio buffer today.** AMY's default is
   6 DMA blocks x 256 samples. Set a 64- or 128-sample block and 3-4 DMA blocks.
3. **Power: 1 Li-ion cell + USB-C power-bank board, not 2S / AA + DC jack.**
   Charge while playing, one USB-C port, no cell balancing.

Add a headphone jack (PCM5102A on the same I2S bus), a factory reset and auto power-off.
The old keybed stays **only if it has 2 contacts per key (Q1)**. Build cost: about $70-130.

```
 old 64-key keybed --HC138 + 3x HC165--> ESP32-S3 N16R8 --I2S--+--> MAX98357A --> old speaker
 (2 contacts/key)    (3rd HC165 = panel)  sampled piano in AMY   '--> PCM5102A --> 3.5 mm jack
 pedal, panel knob ----------------------^  (PSRAM, 24+ voices)       (jack in = speaker off)
 USB-C (MIDI + PC app + charge) <-------> ESP32 USB    BLE MIDI + link --> phone / PC
 USB-C 5 V --> power-bank board (charge + boost 5 V) <--> 1S2P 18650 (protected)
```

---

## 1. Keybed and scanning

### 1a. Keybed

| Option | Cost | Fits old case | Velocity | Verdict |
|---|---|---|---|---|
| Reuse old 64-key keybed | $0-5 (diodes, connector) | yes | only if 2 contacts | 🟢 pick, if Q1 = 2 contacts |
| Donor 61-key controller keybed | $40-100 (used/new SE61) | 🟡 61 keys, new mounts | 2 contacts | 🟡 plan B |
| New Fatar 61TP/9 (Doepfer) | €180 (~$200) | 🔴 different size | 2 contacts | 🔴 costs more than the rest |

Pick: reuse the old keybed, because it fits the case and costs nothing.
If M0 shows **1 contact per key**, there is no velocity: either play at fixed
velocity (organ-like) or move to plan B. Decide this at M0, before more work.

### 1b. Scanning

| Option | Pins | Speed | Velocity timing | Verdict |
|---|---|---|---|---|
| HC138 + 2x HC165 (built) | 6 | full scan in µs | good | 🟢 pick |
| Direct GPIO, 24 lines | 24 | fastest | good | 🔴 no free pins (bench only) |
| I2C expander (MCP23017 / TCA9555) | 2 | ~ms per scan | poor | 🔴 too slow |
| Keypad chip (TCA8418) | 2-3 | own debounce | no timestamps | 🔴 breaks velocity |
| Second MCU (RP2040) as scanner | 2 | fast | good | 🟡 overkill |

Pick: keep HC138 + HC165. Add a **3rd HC165 in the chain for panel buttons**:
8 more inputs, zero new GPIO (only GPIO 4 and 16 are free today).

---

## 2. Velocity quality

| Method | Hardware | Expression | Cost | Verdict |
|---|---|---|---|---|
| 2-contact timing (ours) | in keybed | standard synth-action | $0 | 🟢 pick |
| 3-sensor | hammer-action keybeds only | faster repeat | new keybed | 🔴 not for synth action |
| Optical per key | 64 sensors + ADC muxes | continuous position | $30-60 ⚪ | 🔴 v2 learning project |
| Hall per key | 64 sensors + magnets | continuous, aftertouch | $40-70 ⚪ | 🔴 v2 learning project |

Pick: 2-contact timing. It is what Fatar synth-action and most portable keyboards use.
It is good enough **if the scan is fast enough**:

| Scan period | Timing error at a hard hit (2 ms) | Velocity jitter (our log curve) |
|---|---|---|
| 500 µs (now) | up to 25% | ~8 steps of 127 |
| 250 µs | up to 12% | ~4 steps |
| 100 µs | up to 5% | ~2 steps |

(Our curve: 2 ms = 127, 60 ms = 1, log scale, so ~37 steps per ln unit.)
Make **250 µs the default** if the Health page shows room. Hard hits are where players notice.

---

## 3. Sound engine (the big decision)

Need: 16+ voices (sustain pedal stacks notes), real piano tone, key-to-sound under 10 ms.

| Option | Voices | Piano quality | Latency | Extra cost | Work for us | Verdict |
|---|---|---|---|---|---|---|
| A. AMY additive piano (now) | ~8 ⚪ (21 osc each) | good synth piano | tunable | $0 | none | 🟡 keep as 2nd sound |
| B. Sampled piano in AMY PCM, PSRAM | 24-32 target ⚪ | real samples | tunable | $0 | sample bank + mapping | 🟢 pick |
| C. Own / copych SF2 sampler on S3 | 17 stereo (SD) | real samples | ⚪ | $0-5 (SD) | new engine | 🟡 fallback for B |
| D. ESP32-P4 (+ C6 for radio) | ~25 stereo (SD) | real samples | tunable | $12-55 board | port all, radio via C6 | 🟡 v2 if B fails |
| E. Teensy 4.1 + audio board | high ⚪ | real samples | low | ~$32 + ~$14 ⚪ | second MCU, rewrite | 🔴 two chips, no BLE |
| F. RP2350 (Pico 2) | low | weak | ⚪ | ~$5-7 ⚪ | rewrite | 🔴 weaker than S3 |
| G. SAM2695 GM module | 64 (38 with fx) | 90s GM piano | ~1 ms UART ⚪ | $13-40 | UART + 1 pin | 🟡 cheap plan C, NRND chip |
| H. VS1053 GM module | 40-64 claimed | weak GM piano | ⚪ | $8-25 | SPI | 🔴 sound too weak |

Facts behind the table:
- AMY's piano: up to 20 partials + 1 control osc = **21 oscillators per voice** (AMY piano page).
  AMY's default is 180 oscillators; we set 250. 8 voices = 168 oscs. Real CPU load ⚪ (M4).
- The spec's "about 9 simple voices on an ESP32-S3" is **not found** in the AMY repo or docs ⚪.
- AMY plays samples from RAM with loop points and a base note (`load_sample` / C `pcm_load`).
  In our build `ram_caps_sample` is already PSRAM. One sample note = 1 oscillator.
- AMY has no keygroup map yet (its "Not done yet" list). We map note + velocity
  to the nearest sample ourselves in `sound_engine.c`. Small code.
- copych ESP32-S3 sampler (MIT) reaches ~17 stereo voices on S3, 25 on P4,
  limited by SD streaming. Samples in PSRAM avoid that limit.
- Salamander Grand Piano: CC-BY 3.0 (credit the author), 394 MB at 16-bit/44.1 kHz.
  We need a small cut of it.

Sample bank size (B), rough:

| Choice | Value |
|---|---|
| Sampled notes | every 3rd key: 22 notes |
| Velocity layers | 2 (soft, loud) + filter/level by velocity |
| Format | mono, 16-bit, 32 kHz |
| Length | ~1.5 s each, then loop + decay envelope |
| Size | 44 x ~96 KB ≈ **4.2 MB** |
| Where | file in `storage` (7.9 MB flash), copied to PSRAM (8 MB) at boot |

Pick: **B, sampled piano inside AMY**, because it costs $0, keeps every AMY
feature we use (other sounds, reverb, MIDI in), and changes only `sound_engine`.
If AMY's PCM path is too slow or clicks: C (own small sampler behind `sound_engine.h`).
If the S3 still cannot reach 16 voices: D (ESP32-P4) in a v2.

### Latency: what our build does today

AMY on ESP32 uses a 256-sample block and **6 DMA blocks**. AMY's own comment:
"6 x 256 at the default block is ... ~35 ms". Our `components/amy/CMakeLists.txt`
does not change this. So today key-to-sound is **~35 ms + scan**. 🔴

| Setting | Block | DMA ring | Buffer delay | Verdict |
|---|---|---|---|---|
| AMY default (our build) | 256 | 6 | ~35 ms | 🔴 feels late |
| `BLOCK_SIZE_BITS=7`, `AMY_I2S_DMA_BLOCKS=3` | 128 (2.9 ms) | 3 | ~8.7 ms | 🟡 ok |
| `BLOCK_SIZE_BITS=6`, `AMY_I2S_DMA_BLOCKS=4` | 64 (1.45 ms) | 4 | ~5.8 ms | 🟢 target, check CPU ⚪ |

Smaller blocks cost more CPU per sample and leave less slack for late renders. Measure both.

---

## 4. Amp and speaker

| Option | Input | Supply | Power | Verdict |
|---|---|---|---|---|
| MAX98357A (built) | I2S, DAC inside | 2.5-5.5 V | 3.2 W @ 4 Ω, 5 V | 🟢 pick |
| PAM8403 | analog (needs DAC) | 5 V | ~3 W @ 4 Ω ⚪ | 🔴 needs extra DAC, noisier ⚪ |
| TPA3118 / TPA3116 | analog (needs DAC) | 4.5-26 V | big at 12-21 V | 🟡 only with 12 V supply |

- Reference: Casio CT-S1 is 2.5 W + 2.5 W. So ~2-3 W is "real keyboard" loud.
- TPA3118 on 2S (~7.4 V) into 8 Ω gives only ~3 W clean (from V²/2R, ⚪).
  No real win over MAX98357A at 5 V without a 12 V rail.
- Mono is fine for one speaker. Two old speakers: 2x MAX98357A (left/right) is ~$3 more.
- Headphones: **PCM5102A board on the same I2S wires** (I2S can feed 2 receivers ⚪),
  3.5 mm jack with switch contact to a GPIO: jack in = MAX98357A SD low.
  🟡 PCM5102A is a line driver: fine for line-in and high-ohm headphones, quiet on 32 Ω ⚪.

Pick: MAX98357A + old speaker (check ohms, Q4). Add PCM5102A for the jack.

---

## 5. Power and battery

| Option | Charge inside | Play while charging | Run time ⚪ | Parts cost | Verdict |
|---|---|---|---|---|---|
| 6x AA (spec option) | no | n/a | ~6-9 h | $3 holder | 🟡 simple, users buy cells |
| 2S Li-ion + IP2326 + 2S BMS + buck-boost | yes, USB-C 15 W | 🟡 no power path | ~12 h | $8-15 + cells | 🟡 works, more parts |
| 1S2P 18650 + power-bank board (5 V boost) | yes, USB-C | yes (power path) | ~12-15 h | $2-20 + cells | 🟢 pick |

- The whole system runs on 5 V (ESP32 5V pin, MAX98357A). 2S only helps a
  12 V-class amp, which we do not pick. So 1 cell + 5 V boost is simpler.
- Board choice for 1S: IP5306-class module ($1-3 ⚪, 2.1 A charge, 2.4 A out, power path)
  or Adafruit PowerBoost 1000C ($19.95, proven load share, but only 1 A out: tight).
  🟡 IP5306: one report of output drop when the charger is plugged in; it also
  turns off below 50 mA. Bench-test both before the case is closed.
- BQ25887 (TI, 2S boost charger, balancing): no power path found in its data. 🟡
- Run-time estimate: ESP32 + BLE ~0.5 W, screen ~0.3 W, amp average ~0.4 W
  → ~1.2-1.6 W. 2x 3 Ah cells ≈ 21 Wh → ~12-15 h. All ⚪ until measured.
  Casio CT-S1 gets ~3 h on 6x AA (7.5 W draw).
- Safety: protected cells or a 1S protection board, fuse at the cell, no hot
  cells while charging + playing at full volume (check with a finger / thermometer).
- The 5-12 V DC jack goes away: one USB-C port does charge + MIDI + PC app.
  Any phone charger works. 🟡 Needs the DevKit's native USB D+/D- wired to a panel USB-C.

Pick: 1S2P 18650 + USB-C power-bank board with power path.

---

## 6. Firmware product features

| Feature | Now | Users expect | Verdict |
|---|---|---|---|
| Key → USB MIDI < 3 ms | scan 0.5 ms + 1 ms USB frame | yes | 🟢 code done, ⚪ measure |
| Key → sound < 10 ms | ~35 ms buffer (AMY default) | yes | 🔴 fix block + DMA |
| BLE MIDI | done | yes | 🟢, ⚪ latency 7.5-15 ms interval |
| Sampled piano + 2-4 other sounds | additive only | yes | 🟡 add samples; e-piano/organ from AMY |
| Reverb | AMY has it, off | yes for samples | 🟡 turn on, check CPU ⚪ |
| Headphone jack, speaker mute | no | yes | 🔴 missing |
| Volume knob (real) | touch slider | yes | 🟡 add, via 3rd HC165 or ADC |
| Transpose, octave | done | yes | 🟢 |
| Sustain pedal | done | yes | 🟢 |
| Settings saved | NVS | yes | 🟢 |
| Factory reset | only on NVS error | yes | 🔴 add: hold 2 keys at power-on |
| Auto power-off | no | yes on battery | 🔴 add: 20 min no keys |
| Metronome | no | nice | 🟡 AMY PCM click, cheap |
| Split / layer | no | nice | 🟡 later; router supports it |
| Local control off | no | DAW users | 🟡 small |
| Update USB / BLE + rollback | done | yes | 🟢 |
| Update over WiFi HTTPS | done | rarely | 🟡 keep, not needed for v1 |

Pick: fix latency, add samples + reverb, headphone mute, factory reset,
auto power-off. Metronome and split/layer are v1.1.

---

## 7. PC / phone app

| Option | Platforms | Effort | Value | Verdict |
|---|---|---|---|---|
| Tauri desktop app (built) | Win / Mac / Linux | done | full control, OTA | 🟢 pick |
| Flutter phone app (BLE) | Android / iOS | large | settings on phone | 🔴 not now |
| Web app (Web MIDI / Serial / BT) | Chrome, Edge; Firefox MIDI | medium | no install | 🟡 later |

- Phones already play with BLE MIDI apps (GarageBand etc.). The phone app adds only settings.
- Web: Web MIDI works in Chromium and Firefox (108+), **not Safari / iOS**.
  Web Serial: Chromium desktop, Firefox 151+. Web Bluetooth: Chromium only ⚪.
- The Svelte frontend could be reused with a Web Serial transport,
  but `piano_link` (Rust) would need a WASM build ⚪.

Pick: Tauri app is enough for v1. A web page is the cheap phone/tablet path later; skip Flutter.

---

## 8. Case and build

| Option | Cost | Effort | Look | Verdict |
|---|---|---|---|---|
| Old case + 3D-printed screen bezel + panel | $5-15 ⚪ | small | original look | 🟢 pick |
| New full 3D-printed case | $40+ ⚪ | large | custom | 🔴 ~90 cm, too big for a printer bed |
| Wood / laser-cut case | $20-60 ⚪ | medium | custom | 🟡 only if old case is broken |

Front / back panel: power switch, volume knob, 3.5 mm headphone jack,
USB-C, pedal jack. Use a small carrier PCB (JLCPCB-type, ~$5-25 with shipping ⚪)
instead of loose wires: one board for HC138/HC165, power, amp, DAC, jacks.

Pick: reuse the old case. Print only the screen bezel and a jack panel.

---

## 9. Cost of the picked set

| Part | Price range | Source |
|---|---|---|
| ESP32-S3-DevKitC-1 N16R8 | $13-17 | Digikey (N16 $13.30), Mouser ⚪ |
| HC138 + 3x HC165 + resistors | $2-4 | LCSC / AliExpress ⚪ |
| 1N4148 x130 (only if keybed has none) | $2-4 | AliExpress ⚪ |
| 3.5" ST7796S + FT6336U touch | $17-32 | Waveshare 29318, Spotpear |
| MAX98357A board | $2-6 | AliExpress / Adafruit ⚪ |
| PCM5102A board + 3.5 mm switched jack | $4-7 | AliExpress ⚪ |
| Speaker | $0 | reuse |
| 1S power-bank board (IP5306-class) | $2-5 (or $20 PowerBoost) | AliExpress ⚪ / Adafruit |
| 2x 18650 protected + holder + fuse | $10-18 | local / AliExpress ⚪ |
| USB-C panel socket, switch, knob, pedal jack | $5-10 | AliExpress ⚪ |
| Carrier PCB (5 pcs) + shipping | $5-25 | JLCPCB-type ⚪ |
| 3D print (bezel, panel) + screws | $5-15 | own printer / service ⚪ |
| **Total** | **~$70-130** | |

Not counted: tools, a spare DevKit, the old keyboard.
Plan C (SAM2695 module) would add $13-40.

---

## Decent product checklist

| # | Must work before "done" | How to check | Status |
|---|---|---|---|
| 1 | Every key plays, no ghost notes in 3-key chords | M1 key test | ⚪ |
| 2 | Same force → same velocity on all keys (±10) | M3, 10 hits per key | ⚪ |
| 3 | Key → sound ≤ 10 ms | mic + key contact on a scope | 🔴 ~35 ms by design now |
| 4 | Key → USB MIDI ≤ 3 ms | scope on key + USB timing log | ⚪ |
| 5 | 16+ voices with pedal, no clicks or drops | full chords + pedal, Health page | ⚪ |
| 6 | No stuck notes in 1 h of play | soak test (router sweep exists) | 🟢 code, ⚪ bench |
| 7 | Speaker clean at max volume | max volume, low chords | ⚪ |
| 8 | Headphone jack mutes speaker | plug in / out while playing | 🔴 not built |
| 9 | ≥ 8 h on battery, safe cutoff, play while charging | timed run, lab supply cutoff test | ⚪ |
| 10 | Cells stay cool when charging + playing loud | 1 h test, touch / thermometer | ⚪ |
| 11 | Power-on to sound ≤ 3 s (sample load included) | stopwatch | ⚪ |
| 12 | Settings survive power cut; factory reset works | pull power during save | 🔴 reset missing |
| 13 | Bad firmware rolls back | forced bad image (M6) | ⚪ |
| 14 | BLE MIDI works with iPad and Android apps | GarageBand, one Android app | ⚪ |
| 15 | Auto power-off on battery | wait 20 min | 🔴 missing |
| 16 | Case closed, no rattles, all ports reachable | play loud, shake | ⚪ |
| 17 | Real USB PID (Q7), sample credit (CC-BY) in About page | read About page | ⚪ |

---

## What changes in our spec / firmware

| Pick | Changes | Effort ⚪ | Light |
|---|---|---|---|
| AMY latency settings | 2 defines in `components/amy/CMakeLists.txt`; measure CPU | hours | 🔴 do first |
| Sampled piano in AMY | sample-bank tool (Python, Salamander cut), file in `storage`, load to PSRAM at boot, note/velocity → sample map in `sound_engine.c`; spec §6 | 2-4 days | 🟡 |
| Keep AMY additive piano | becomes sound #2; no change | 0 | 🟢 |
| Scan period 250 µs | Kconfig default; check Health load | hours | 🟡 |
| 3rd HC165 for panel buttons | key_matrix reads 24 bits; pinout.md | 1 day | 🟡 |
| 1S + USB-C power-bank board | spec §10, G9, Q6; new battery type (1S thresholds ~3.3 V warn / 3.1 V stop ⚪); DC jack removed; pinout power section | 1 day + bench | 🟡 |
| USB-C on the panel | wire DevKit native USB to panel; check DevKit 5 V diode | bench | 🟡 |
| PCM5102A + jack detect | 1 GPIO (16) for detect; amp SD low when jack in; spec §6 | 1 day | 🟡 |
| Factory reset, auto power-off | small code in app_main / settings / power_monitor | 1 day | 🟡 |
| Reverb on | AMY setting; check CPU | hours | 🟡 |
| If B fails: ESP32-P4 | new board, BLE via C6, pinout, I2S, partitions: big | weeks | 🟡 v2 |
| If B fails: SAM2695 plan C | UART on GPIO 4, new engine behind `sound_engine.h` | 2-3 days | 🟡 |

---

## Not checked

- ⚪ Q1: does the old keybed have 2 contacts per key? Gates the whole keybed choice.
- ⚪ CPU load of AMY additive piano (8 voices) and of AMY PCM voices on the S3.
- ⚪ "~9 simple voices on ESP32-S3": not found in the AMY repo or docs.
- ⚪ AMY PCM interpolation quality and click-free note stealing.
- ⚪ CPU cost of 64- or 128-sample AMY blocks; render slack with BLE + LVGL busy.
- ⚪ PSRAM headroom: 4.2 MB samples + LVGL + AMY state in 8 MB.
- ⚪ Boot time with 4 MB copied from flash to PSRAM.
- ⚪ MAX98357A + PCM5102A sharing one I2S bus; PCM5102A loudness on 32 Ω headphones.
- ⚪ Old speaker ohms and watts (Q4).
- ⚪ IP5306 output dip when the charger is plugged in; PowerBoost 1000C 1 A limit with amp peaks.
- ⚪ Power budget and run time (all numbers are estimates).
- ⚪ BLE MIDI latency with real phones.
- ⚪ Hall / optical per-key costs, PAM8403 noise, Teensy audio board price.
- ⚪ Most AliExpress / LCSC prices (ranges from memory or listings, not live carts).

## Sources

- AMY repo: https://github.com/shorepine/amy (local copy: `firmware/components/amy/amy/`, `src/i2s.c` DMA comment, `src/amy.h` block size, `docs/synth.md` PCM/load_sample, `experiments/sampler/README.md`)
- AMY piano voice: https://shorepine.github.io/amy/piano.html
- copych ESP32-S3 sampler (17 / 25 voices): https://github.com/copych/ESP32_S3_Sampler
- copych ESP32-S3 SF2 sampler (MIT): https://github.com/copych/ESP32-S3_SF2_Sampler_Synthesizer
- Salamander Grand Piano (CC-BY 3.0, sizes): https://sfzinstruments.github.io/pianos/salamander
- Espressif simple_piano example: https://components.espressif.com/components/espressif/esp_audio_render/versions/1.1.0/examples/simple_piano
- SAM2695 (Dream, 64 voices, NRND): https://docs.dream.fr/items.php?item=4
- DreamBlaster S2 price: https://www.serdashop.com/waveblaster
- M5Stack SAM2695 unit (Digikey): https://www.digikey.com/en/products/detail/m5stack-technology-co-ltd/U178/22535331
- VS1053 boards: https://www.adafruit.com/products/1381 , https://www.adafruit.com/products/3357
- Teensy 4.1: https://pjrc.com/store/teensy41.html , https://www.sparkfun.com/teensy-4-1.html
- ESP32-P4 boards: https://www.cnx-software.com/2024/08/07/esp32-p4-function-ev-board-development-board-launched-for-55-with-7-inch-display-and-camera-module/ , https://www.olimex.com/Products/IoT/ESP32-P4/ESP32-P4-DevKit/
- Doepfer keybed prices (61TP/9 €180): https://doepfer.de/preise.htm
- Nektar SE61 price: https://www.sweetwater.com/store/detail/SE61
- MAX98357A: https://www.analog.com/en/products/max98357a.html
- TPA3118D2: https://www.ti.com/product/TPA3118D2
- Casio CT-S1 specs: https://www.casio.com/us/electronic-musical-instruments/brands/casiotone/cts1/
- IP2326 (LCSC): https://www.lcsc.com/product-detail/C2832094.html
- BQ25887: https://www.ti.com/product/BQ25887
- IP5306 notes: https://done.land/components/power/powersupplies/battery/chargers/charge-discharge/ip5306/
- PowerBoost 1000C: https://adafruit.com/products/2465
- ESP32-S3 DevKit (Digikey): https://www.digikey.com/en/products/detail/espressif-systems/ESP32-S3-DEVKITC-1-N16/22320677
- Waveshare 3.5" ST7796S + FT6336U: https://www.waveshare.com/3.5inch-Capacitive-Touch-LCD.htm
- Web MIDI support: https://caniuse.com/midi
- Web Serial in Firefox 151: https://hacks.mozilla.org/2026/05/web-serial-support-in-firefox/
