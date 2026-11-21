#include "note_router.h"

#include <string.h>

#define DEFAULT_CHANNEL   0U
#define DEFAULT_BASE_NOTE 36U /* C2: lowest C of a 61-key board. ⚪ set from the real lowest key */
#define NO_NOTE           (-1)
#define SEMITONES_PER_OCTAVE 12

static note_router_config_t s_config;
static int16_t              s_sounding_note[KEY_LOGIC_KEY_COUNT];
static bool                 s_is_sustain_on;

static int8_t clamp_int8(int8_t number, int8_t min, int8_t max)
{
    if (number < min) {
        return min;
    }
    if (number > max) {
        return max;
    }
    return number;
}

static void add_message(midi_message_t *messages, size_t *count, size_t max_messages, uint8_t status, uint8_t first, uint8_t second)
{
    if (*count >= max_messages) {
        return;
    }
    midi_message_t *message = &messages[*count];
    message->bytes[0]       = status;
    message->bytes[1]       = first;
    message->bytes[2]       = second;
    message->len            = 3U;
    (*count)++;
}

void NoteRouter_GetDefaultConfig(note_router_config_t *config)
{
    config->channel      = DEFAULT_CHANNEL;
    config->base_note    = DEFAULT_BASE_NOTE;
    config->octave_shift = 0;
    config->transpose    = 0;
}

void NoteRouter_Init(const note_router_config_t *config)
{
    for (uint32_t key_index = 0U; key_index < KEY_LOGIC_KEY_COUNT; key_index++) {
        s_sounding_note[key_index] = NO_NOTE;
    }
    s_is_sustain_on = false;
    NoteRouter_SetConfig(config);
}

void NoteRouter_SetConfig(const note_router_config_t *config)
{
    s_config = *config;
    if (s_config.channel > MIDI_CHANNEL_MAX) {
        s_config.channel = MIDI_CHANNEL_MAX;
    }
    if (s_config.base_note > MIDI_NOTE_MAX) {
        s_config.base_note = MIDI_NOTE_MAX;
    }
    s_config.octave_shift = clamp_int8(s_config.octave_shift, NOTE_ROUTER_OCTAVE_SHIFT_MIN, NOTE_ROUTER_OCTAVE_SHIFT_MAX);
    s_config.transpose    = clamp_int8(s_config.transpose, NOTE_ROUTER_TRANSPOSE_MIN, NOTE_ROUTER_TRANSPOSE_MAX);
}

void NoteRouter_GetConfig(note_router_config_t *config)
{
    *config = s_config;
}

int16_t NoteRouter_NoteForKey(uint8_t key_index)
{
    if (key_index >= KEY_LOGIC_KEY_COUNT) {
        return NO_NOTE;
    }
    int32_t note = (int32_t)s_config.base_note + (int32_t)key_index + ((int32_t)s_config.octave_shift * SEMITONES_PER_OCTAVE) +
                   (int32_t)s_config.transpose;
    if ((note < 0) || (note > (int32_t)MIDI_NOTE_MAX)) {
        return NO_NOTE;
    }
    return (int16_t)note;
}

int16_t NoteRouter_SoundingNote(uint8_t key_index)
{
    if (key_index >= KEY_LOGIC_KEY_COUNT) {
        return NO_NOTE;
    }
    return s_sounding_note[key_index];
}

size_t NoteRouter_HandleKey(const key_event_t *event, midi_message_t *messages, size_t max_messages)
{
    size_t count = 0U;
    if (event->key_index >= KEY_LOGIC_KEY_COUNT) {
        return 0U;
    }
    int16_t *sounding = &s_sounding_note[event->key_index];

    if (event->is_pressed) {
        int16_t note = NoteRouter_NoteForKey(event->key_index);
        if (note == NO_NOTE) {
            return 0U;
        }
        if (*sounding != NO_NOTE) {
            /* Missed release (should not happen): end the old note first. */
            add_message(messages, &count, max_messages, MIDI_STATUS_NOTE_OFF | s_config.channel, (uint8_t)*sounding, 0U);
        }
        uint8_t velocity = (event->velocity == 0U) ? 1U : event->velocity; /* velocity 0 would mean note off */
        add_message(messages, &count, max_messages, MIDI_STATUS_NOTE_ON | s_config.channel, (uint8_t)note, velocity);
        *sounding = note;
    } else {
        if (*sounding == NO_NOTE) {
            return 0U;
        }
        add_message(messages, &count, max_messages, MIDI_STATUS_NOTE_OFF | s_config.channel, (uint8_t)*sounding, 0U);
        *sounding = NO_NOTE;
    }
    return count;
}

size_t NoteRouter_HandlePedal(bool is_pressed, midi_message_t *messages, size_t max_messages)
{
    size_t count = 0U;
    if (is_pressed == s_is_sustain_on) {
        return 0U;
    }
    s_is_sustain_on = is_pressed;
    add_message(messages,
                &count,
                max_messages,
                MIDI_STATUS_CONTROL_CHANGE | s_config.channel,
                MIDI_CONTROL_SUSTAIN,
                is_pressed ? MIDI_CONTROL_ON_VALUE : 0U);
    return count;
}

size_t NoteRouter_AllNotesOff(midi_message_t *messages, size_t max_messages)
{
    size_t count = 0U;
    for (uint32_t key_index = 0U; key_index < KEY_LOGIC_KEY_COUNT; key_index++) {
        if (s_sounding_note[key_index] != NO_NOTE) {
            add_message(messages, &count, max_messages, MIDI_STATUS_NOTE_OFF | s_config.channel, (uint8_t)s_sounding_note[key_index], 0U);
            s_sounding_note[key_index] = NO_NOTE;
        }
    }
    s_is_sustain_on = false;
    add_message(messages, &count, max_messages, MIDI_STATUS_CONTROL_CHANGE | s_config.channel, MIDI_CONTROL_SUSTAIN, 0U);
    add_message(messages, &count, max_messages, MIDI_STATUS_CONTROL_CHANGE | s_config.channel, MIDI_CONTROL_ALL_NOTES_OFF, 0U);
    return count;
}
