#ifndef KEY_LOGIC_H
#define KEY_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Turns raw contact states from the key scanner into key press / release
   events with a velocity. Pure logic: no hardware, no RTOS, so it runs in
   the host unit tests too. Not thread safe: one caller (the scan task). */

#define KEY_LOGIC_KEY_COUNT      64U
#define KEY_LOGIC_VELOCITY_MIN   1U
#define KEY_LOGIC_VELOCITY_MAX   127U

typedef enum {
    KEY_LOGIC_CURVE_SOFT = 0, /* light touch already gives loud notes */
    KEY_LOGIC_CURVE_NORMAL,
    KEY_LOGIC_CURVE_HARD, /* needs a strong strike for loud notes */
    KEY_LOGIC_CURVE_COUNT
} key_logic_curve_t;

typedef struct {
    uint8_t           contacts_per_key;    /* 1 = no velocity, 2 = velocity from contact A -> B time */
    uint8_t           fixed_velocity;      /* used when contacts_per_key is 1 */
    key_logic_curve_t curve;
    uint32_t          velocity_fast_us;    /* A -> B time at or below this gives velocity 127 */
    uint32_t          velocity_slow_us;    /* A -> B time at or above this gives velocity 1 */
    uint32_t          release_debounce_us; /* contact must stay open this long to count as open */
} key_logic_config_t;

typedef struct {
    uint8_t  key_index;  /* 0..63, left to right */
    bool     is_pressed; /* true = note on, false = note off */
    uint8_t  velocity;   /* 1..127 on press, 0 on release */
    uint32_t time_us;    /* scan time when the event was found */
} key_event_t;

/* Fills a config with the defaults used before the keybed is measured. */
void KeyLogic_GetDefaultConfig(key_logic_config_t *config);

/* Sets the config and puts every key in the released state. */
void KeyLogic_Init(const key_logic_config_t *config);

/* Changes the config without losing the state of held keys. */
void KeyLogic_SetConfig(const key_logic_config_t *config);

/* Feeds one full scan. Bit n of first_contacts / second_contacts is key n's
   contact A (top, closes first) / contact B (bottom). second_contacts is
   ignored for 1-contact keys. now_us may wrap. Writes up to max_events
   events and returns how many were written; extra events wait for the next
   call, so no key is lost when the array is small. */
size_t KeyLogic_Update(uint64_t     first_contacts,
                       uint64_t     second_contacts,
                       uint32_t     now_us,
                       key_event_t *events,
                       size_t       max_events);

/* Velocity for an A -> B travel time with the current config. Exposed for
   tests and for the PC app's curve preview. */
uint8_t KeyLogic_VelocityFromTravelTime(uint32_t travel_time_us);

/* Bitmap of keys that are sounding now (pressed or waiting for release). */
uint64_t KeyLogic_GetPressedKeys(void);

#endif /* KEY_LOGIC_H */
