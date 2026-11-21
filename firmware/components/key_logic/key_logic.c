#include "key_logic.h"

#include <math.h>
#include <string.h>

#define DEFAULT_CONTACTS_PER_KEY    2U
#define DEFAULT_FIXED_VELOCITY      100U
#define DEFAULT_VELOCITY_FAST_US    2000U
#define DEFAULT_VELOCITY_SLOW_US    60000U
#define DEFAULT_RELEASE_DEBOUNCE_US 5000U

#define CURVE_POWER_SOFT   0.5f
#define CURVE_POWER_NORMAL 1.0f
#define CURVE_POWER_HARD   2.0f

typedef enum {
    KEY_STATE_UP = 0,
    KEY_STATE_TRAVEL, /* contact A closed, waiting for contact B (2-contact only) */
    KEY_STATE_DOWN,
} key_state_t;

typedef struct {
    key_state_t state;
    uint32_t    travel_start_us;
    uint32_t    open_since_us;
    bool        is_open_timer_running;
} key_track_t;

static key_logic_config_t s_config;
static key_track_t        s_keys[KEY_LOGIC_KEY_COUNT];

static bool is_bit_set(uint64_t bits, uint32_t index)
{
    return ((bits >> index) & 1ULL) != 0ULL;
}

static void clean_config(key_logic_config_t *config)
{
    if (config->contacts_per_key != 1U) {
        config->contacts_per_key = 2U;
    }
    if ((config->fixed_velocity < KEY_LOGIC_VELOCITY_MIN) || (config->fixed_velocity > KEY_LOGIC_VELOCITY_MAX)) {
        config->fixed_velocity = DEFAULT_FIXED_VELOCITY;
    }
    if (config->curve >= KEY_LOGIC_CURVE_COUNT) {
        config->curve = KEY_LOGIC_CURVE_NORMAL;
    }
    if (config->velocity_fast_us == 0U) {
        config->velocity_fast_us = 1U;
    }
}

/* Returns true once the contact has stayed open for the debounce time.
   A contact that closes again stops the timer, so bounce never ends a note. */
static bool is_open_long_enough(key_track_t *key, bool is_open, uint32_t now_us)
{
    if (!is_open) {
        key->is_open_timer_running = false;
        return false;
    }
    if (!key->is_open_timer_running) {
        key->is_open_timer_running = true;
        key->open_since_us         = now_us;
    }
    return (uint32_t)(now_us - key->open_since_us) >= s_config.release_debounce_us;
}

static void add_event(key_event_t *events, size_t *count, uint32_t key_index, bool is_pressed, uint8_t velocity, uint32_t now_us)
{
    key_event_t *event = &events[*count];
    event->key_index   = (uint8_t)key_index;
    event->is_pressed  = is_pressed;
    event->velocity    = velocity;
    event->time_us     = now_us;
    (*count)++;
}

void KeyLogic_GetDefaultConfig(key_logic_config_t *config)
{
    config->contacts_per_key    = DEFAULT_CONTACTS_PER_KEY;
    config->fixed_velocity      = DEFAULT_FIXED_VELOCITY;
    config->curve               = KEY_LOGIC_CURVE_NORMAL;
    config->velocity_fast_us    = DEFAULT_VELOCITY_FAST_US;
    config->velocity_slow_us    = DEFAULT_VELOCITY_SLOW_US;
    config->release_debounce_us = DEFAULT_RELEASE_DEBOUNCE_US;
}

void KeyLogic_Init(const key_logic_config_t *config)
{
    memset(s_keys, 0, sizeof(s_keys));
    KeyLogic_SetConfig(config);
}

void KeyLogic_SetConfig(const key_logic_config_t *config)
{
    s_config = *config;
    clean_config(&s_config);
}

uint8_t KeyLogic_VelocityFromTravelTime(uint32_t travel_time_us)
{
    const uint32_t fast_us = s_config.velocity_fast_us;
    const uint32_t slow_us = s_config.velocity_slow_us;

    if ((slow_us <= fast_us) || (travel_time_us <= fast_us)) {
        return KEY_LOGIC_VELOCITY_MAX;
    }
    if (travel_time_us >= slow_us) {
        return KEY_LOGIC_VELOCITY_MIN;
    }

    /* Log scale: strike speed spans about 30x, and the ear hears loudness
       on a log scale too, so equal time ratios give equal velocity steps. */
    float strength = logf((float)slow_us / (float)travel_time_us) / logf((float)slow_us / (float)fast_us);

    float power = CURVE_POWER_NORMAL;
    if (s_config.curve == KEY_LOGIC_CURVE_SOFT) {
        power = CURVE_POWER_SOFT;
    } else if (s_config.curve == KEY_LOGIC_CURVE_HARD) {
        power = CURVE_POWER_HARD;
    }
    strength = powf(strength, power);

    const float range    = (float)(KEY_LOGIC_VELOCITY_MAX - KEY_LOGIC_VELOCITY_MIN);
    uint32_t    velocity = KEY_LOGIC_VELOCITY_MIN + (uint32_t)((strength * range) + 0.5f);
    if (velocity > KEY_LOGIC_VELOCITY_MAX) {
        velocity = KEY_LOGIC_VELOCITY_MAX;
    }
    return (uint8_t)velocity;
}

static void update_one_contact_key(key_track_t *key,
                                   uint32_t     key_index,
                                   bool         is_first_closed,
                                   uint32_t     now_us,
                                   key_event_t *events,
                                   size_t      *count)
{
    if (key->state != KEY_STATE_DOWN) {
        if (is_first_closed) {
            key->state                 = KEY_STATE_DOWN;
            key->is_open_timer_running = false;
            add_event(events, count, key_index, true, s_config.fixed_velocity, now_us);
        }
        return;
    }
    if (is_open_long_enough(key, !is_first_closed, now_us)) {
        key->state                 = KEY_STATE_UP;
        key->is_open_timer_running = false;
        add_event(events, count, key_index, false, 0U, now_us);
    }
}

static void update_two_contact_key(key_track_t *key,
                                   uint32_t     key_index,
                                   bool         is_first_closed,
                                   bool         is_second_closed,
                                   uint32_t     now_us,
                                   key_event_t *events,
                                   size_t      *count)
{
    switch (key->state) {
        case KEY_STATE_UP:
            if (is_second_closed) {
                /* Both contacts closed inside one scan: faster than we can time. */
                key->state = KEY_STATE_DOWN;
                add_event(events, count, key_index, true, KEY_LOGIC_VELOCITY_MAX, now_us);
            } else if (is_first_closed) {
                key->state                 = KEY_STATE_TRAVEL;
                key->travel_start_us       = now_us;
                key->is_open_timer_running = false;
            }
            break;

        case KEY_STATE_TRAVEL:
            if (is_second_closed) {
                key->state                 = KEY_STATE_DOWN;
                key->is_open_timer_running = false;
                uint8_t velocity           = KeyLogic_VelocityFromTravelTime(now_us - key->travel_start_us);
                add_event(events, count, key_index, true, velocity, now_us);
            } else if (is_open_long_enough(key, !is_first_closed, now_us)) {
                /* Key went back up without reaching the bottom: no note. */
                key->state                 = KEY_STATE_UP;
                key->is_open_timer_running = false;
            }
            break;

        case KEY_STATE_DOWN:
        default:
            /* Note off only when the key is fully back up (both contacts open). */
            if (is_open_long_enough(key, !is_first_closed && !is_second_closed, now_us)) {
                key->state                 = KEY_STATE_UP;
                key->is_open_timer_running = false;
                add_event(events, count, key_index, false, 0U, now_us);
            }
            break;
    }
}

size_t KeyLogic_Update(uint64_t first_contacts, uint64_t second_contacts, uint32_t now_us, key_event_t *events, size_t max_events)
{
    size_t count = 0U;

    for (uint32_t key_index = 0U; key_index < KEY_LOGIC_KEY_COUNT; key_index++) {
        if (count >= max_events) {
            break; /* the rest is handled on the next scan */
        }
        key_track_t *key             = &s_keys[key_index];
        bool         is_first_closed = is_bit_set(first_contacts, key_index);

        if (s_config.contacts_per_key == 1U) {
            update_one_contact_key(key, key_index, is_first_closed, now_us, events, &count);
        } else {
            bool is_second_closed = is_bit_set(second_contacts, key_index);
            update_two_contact_key(key, key_index, is_first_closed, is_second_closed, now_us, events, &count);
        }
    }
    return count;
}

uint64_t KeyLogic_GetPressedKeys(void)
{
    uint64_t pressed = 0ULL;
    for (uint32_t key_index = 0U; key_index < KEY_LOGIC_KEY_COUNT; key_index++) {
        if (s_keys[key_index].state == KEY_STATE_DOWN) {
            pressed |= (1ULL << key_index);
        }
    }
    return pressed;
}
