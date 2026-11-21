#ifndef ROUTER_TASK_H
#define ROUTER_TASK_H

#include "key_logic.h"
#include "note_router.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The one task that turns inputs into MIDI and hands them to the outputs.
   Everyone else only posts inputs, so NoteRouter has a single caller and
   needs no lock. */

typedef enum {
    ROUTER_INPUT_KEY = 0,
    ROUTER_INPUT_PEDAL,
    ROUTER_INPUT_PLAY_NOTE, /* test note from the PC app: built-in sound only */
    ROUTER_INPUT_CONFIG,
    ROUTER_INPUT_ALL_NOTES_OFF,
} router_input_type_t;

typedef struct {
    router_input_type_t type;
    union {
        key_event_t          key;
        bool                 is_pedal_pressed;
        midi_message_t       midi;
        note_router_config_t config;
    };
} router_input_t;

typedef void (*router_midi_output_t)(const midi_message_t *messages, size_t count);
typedef void (*router_key_watcher_t)(const key_event_t *event, int16_t midi_note);

typedef struct {
    uint32_t input_count;
    uint32_t dropped_input_count; /* queue was full */
    uint32_t message_count;
    uint32_t stuck_note_count; /* notes ended by the stuck check */
} router_stats_t;

/* get_pressed_keys: bitmap of keys held now (KeyMatrix_GetPressedKeys).
   The router checks it every ROUTER_STUCK_CHECK_MS and ends any note whose
   key is up, so a release lost in a full queue never leaves a stuck note. */
#define ROUTER_STUCK_CHECK_MS 50U
bool RouterTask_Start(const note_router_config_t *config, uint64_t (*get_pressed_keys)(void));

/* Before RouterTask_Start only. is_sound_engine outputs also get test notes
   and incoming MIDI; the others (USB, BLE) get only the keybed's notes. */
void RouterTask_AddOutput(router_midi_output_t output, bool is_sound_engine);
void RouterTask_AddKeyWatcher(router_key_watcher_t watcher);

/* Any task or callback; never blocks. Returns false if the queue is full. */
bool RouterTask_Post(const router_input_t *input);

/* For inputs that must not be lost (all notes off, config): waits up to
   wait_ms for room. Never call it from the scan task. */
bool RouterTask_PostWait(const router_input_t *input, uint32_t wait_ms);

void RouterTask_GetStats(router_stats_t *stats);

#endif /* ROUTER_TASK_H */
