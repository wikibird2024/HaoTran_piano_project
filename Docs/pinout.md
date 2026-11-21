# Piano64 pinout - ESP32-S3-DevKitC-1 N16R8

Author: Hao Tran - 2026-11-21

All pins can be changed in `idf.py menuconfig` -> Piano64. ⚪ Check every
pin against the DevKit pinout sheet before wiring.

Do not use: GPIO 0, 3, 45, 46 (strapping), 19 / 20 (native USB), 26-37
(flash + octal PSRAM on N16R8), 43 / 44 (UART0 console = "UART" USB port).

| GPIO | Use | Part pin | Note |
|---|---|---|---|
| 1 | Battery voltage | divider 100k / 22k | ADC1 |
| 2 | DC jack voltage | divider 100k / 22k | ADC1 |
| 5 | I2S BCLK | MAX98357A BCLK | |
| 6 | I2S WS | MAX98357A LRC | |
| 7 | I2S data | MAX98357A DIN | |
| 8 | Touch SDA | FT6336 SDA | internal pull-up on; add 4.7k if the wire is long |
| 9 | LCD DC | ST7796 DC / RS | |
| 10 | LCD CS | ST7796 CS | |
| 11 | LCD MOSI | ST7796 SDA / MOSI | SPI2 |
| 12 | LCD SCLK | ST7796 SCL / SCK | SPI2, 40 MHz |
| 14 | LCD reset | ST7796 RST | |
| 15 | Amp enable | MAX98357A SD | low = amp off; 100k pull-down keeps it off during boot |
| 17 | Touch INT | FT6336 INT | |
| 18 | Touch SCL | FT6336 SCL | |
| 21 | LCD backlight | module BL / LED | PWM; use a transistor if the module needs > 20 mA |
| 38 | Drive select A0 | 74HC138 A (pin 1) | |
| 39 | Drive select A1 | 74HC138 B (pin 2) | |
| 40 | Drive select A2 | 74HC138 C (pin 3) | |
| 41 | Sense latch | 74HC165 PL (pin 1), both chips | active low |
| 42 | Sense clock | 74HC165 CP (pin 2), both chips | SPI3 clock, 4 MHz |
| 47 | Sense data | first 74HC165 Q7 (pin 9) | SPI3 MISO; second chip's Q7 -> first chip's DS (pin 10) |
| 48 | Sustain pedal | 6.35 mm jack tip | sleeve to GND; internal pull-up |
| 4, 16 | free | | |

## Keybed wiring (shift-register build)

```
 74HC138 Y0..Y7 (active low) ---> keybed drive lines 0..7
 keybed sense lines 0..7  ---> 74HC165 #2 (far chip)   D0..D7   (10k pull-up each to 3.3 V)
 keybed sense lines 8..15 ---> 74HC165 #1 (chip on GPIO47) D0..D7
 (SPI reads #1 D7 first: bits 15..8 = #1 D7..D0, bits 7..0 = #2 D7..D0)
 74HC138: G1 = 3.3 V, G2A = G2B = GND, VCC = 3.3 V
 74HC165: CE (pin 15) = GND, VCC = 3.3 V
```

- Every switch needs a diode toward its drive line (cathode to the drive
  line) so chords do not ghost. ⚪ Check if the old PCB has them.
- 100-330 ohm in series with each drive line limits current on a short.
- ⚪ The line/column -> key order is set at M0 (`add_line_to_contacts()` in
  `firmware/components/key_matrix/key_matrix.c`).

## Bench test without the screen (direct GPIO backend)

menuconfig -> Piano64 -> Keybed -> "Every line on a GPIO". Defaults: drive
4,5,6,7,15,16,17,18; sense 8,9,10,11,12,13,14,21,38,39,40,41,42,47,1,2.
These overlap the screen, amp and power pins, so turn off Sound and Screen
for this test.

## Power

```
 battery + --[2 A fuse]--> DC jack switch contact --+--> buck-boost IN (3-14 V in, 5 V 2 A out)
 DC jack + ---------------------------------------+
                (a plug in the jack opens the switch: the battery is cut off)
 buck-boost OUT 5 V --> DevKit 5V pin + MAX98357A VIN
```

- Use a DC jack **with a switch contact** (most keyboards have one; check
  the old jack). Plain OR diodes or a single P-MOSFET are not safe: either
  the battery drains into a lower adapter voltage, or a 12 V adapter pushes
  current into the Li-ion battery through the MOSFET's body diode.
- Alternative without a switched jack: an ideal-diode controller
  (e.g. LTC4412 + P-MOSFET) made for wall / battery switch-over.
- ⚪ Check the DevKit's USB / 5V diode before feeding 5 V into the 5V pin
  with a PC cable plugged in.
