#ifndef NOTE_ROUTER_H
#define NOTE_ROUTER_H

#include "key_logic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Turns key events and pedal changes into MIDI messages. Remembers the note
   each key started, so a note off always matches its note on even if the
   octave changed while the key was held. Pure logic, one caller (router task). */

#define NOTE_ROUTER_OCTAVE_SHIFT_MIN  (-3)
#define NOTE_ROUTER_OCTAVE_SHIFT_MAX  3
#define NOTE_ROUTER_TRANSPOSE_MIN     (-12)
#define NOTE_ROUTER_TRANSPOSE_MAX     12
#define NOTE_ROUTER_MESSAGES_MAX      (KEY_LOGIC_KEY_COUNT + 2U) /* worst case of AllNotesOff */

#define MIDI_STATUS_NOTE_OFF          0x80U
#define MIDI_STATUS_NOTE_ON           0x90U
#define MIDI_STATUS_CONTROL_CHANGE    0xB0U
#define MIDI_STATUS_PROGRAM_CHANGE    0xC0U
#define MIDI_CONTROL_SUSTAIN          64U
#define MIDI_CONTROL_ALL_NOTES_OFF    123U
#define MIDI_CONTROL_ON_VALUE         127U
#define MIDI_NOTE_MAX                 127U
#define MIDI_CHANNEL_MAX              15U

typedef struct {
    uint8_t bytes[3];
    uint8_t len;
} midi_message_t;

typedef struct {
    uint8_t channel;      /* 0..15 (shown to users as 1..16) */
    uint8_t base_note;    /* MIDI note of key 0 with no shift */
    int8_t  octave_shift; /* -3..+3 */
    int8_t  transpose;    /* -12..+12 semitones */
} note_router_config_t;

void NoteRouter_GetDefaultConfig(note_router_config_t *config);

/* Sets the config (values out of range are clamped) and forgets all notes. */
void NoteRouter_Init(const note_router_config_t *config);

/* New config applies to the next key presses; held keys keep their note. */
void NoteRouter_SetConfig(const note_router_config_t *config);
void NoteRouter_GetConfig(note_router_config_t *config);

/* MIDI note a key gives now, or -1 if the shift puts it outside 0..127. */
int16_t NoteRouter_NoteForKey(uint8_t key_index);

/* Each Handle function writes up to max_messages messages and returns the count. */
size_t NoteRouter_HandleKey(const key_event_t *event, midi_message_t *messages, size_t max_messages);
size_t NoteRouter_HandlePedal(bool is_pressed, midi_message_t *messages, size_t max_messages);

/* Note off for every sounding key, sustain off, then CC 123. Used at boot,
   on a USB / BLE reconnect, on low battery and before an update. */
size_t NoteRouter_AllNotesOff(midi_message_t *messages, size_t max_messages);

/* MIDI note started by this key, or -1 if the key is not sounding. */
int16_t NoteRouter_SoundingNote(uint8_t key_index);

#endif /* NOTE_ROUTER_H */
