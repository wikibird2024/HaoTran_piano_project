# Keybed map (milestone M0)

Author: Hao Tran - started 2026-11-21

Fill this in with a multimeter on the old keybed. It decides the scan
wiring, `contacts_per_key`, `base_note` and the key order in
`add_line_to_contacts()` (`firmware/components/key_matrix/key_matrix.c`).

## 1. Quick answers

| Question | Answer |
|---|---|
| Contacts per key (1 or 2) | ⚪ |
| Diodes on the keybed PCB? | ⚪ |
| Connector pin count | ⚪ |
| Lowest key name (e.g. C2) | ⚪ |
| Photo of the PCB, both sides | ⚪ (put in Docs/images/) |

## 2. How to measure

```
 1. Multimeter on diode test. One probe on a connector pin, the other on the next.
 2. Hold one key down. Find the pin pair that now conducts.
 3. Diode in the path: it conducts one way only. The cathode side is the drive line.
 4. 2-contact key: pressing halfway closes one pair (A), pressing fully closes a second pair (B).
 5. Repeat for keys 0, 1, 7, 8 and 63 first; the pattern usually shows after that.
```

## 3. Connector pins

| Pin | Drive or sense | Line number |
|---|---|---|
| 1 | ⚪ | ⚪ |
| 2 | ⚪ | ⚪ |
| ... | | |

## 4. Keys

Key 0 = leftmost.

| Key | Note | Drive line | Sense line A | Sense line B |
|---|---|---|---|---|
| 0 | ⚪ | ⚪ | ⚪ | ⚪ |
| 1 | | | | |
| 7 | | | | |
| 8 | | | | |
| 63 | | | | |

## 5. After filling in

- Set `contacts_per_key` and `base_note` in the PC app (Settings page).
- If the order differs from "line x 8 + column, columns 0-7 = A, 8-15 = B",
  change `add_line_to_contacts()`.
- Test M1: press every key, check the Live page shows the right key and no
  extra keys in 3-key chords.
