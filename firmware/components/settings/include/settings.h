#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* All user settings of the piano, saved in NVS and sent to the PC app as
   JSON. JSON key = field name, the same in the PC app and Docs/protocol.md.
   These functions do not lock: the owner (main/app_state.c) keeps the one
   live copy behind its mutex. */

#define SETTINGS_BLE_NAME_MAX_CHARS      23U
#define SETTINGS_WIFI_SSID_MAX_CHARS     32U
#define SETTINGS_WIFI_PASSWORD_MAX_CHARS 64U
#define SETTINGS_OTA_URL_MAX_CHARS       159U
#define SETTINGS_JSON_MAX_BYTES          768U

typedef struct {
    uint8_t  midi_channel; /* 1..16, as players count */
    uint8_t  base_note;    /* MIDI note of key 0 */
    int8_t   octave_shift;
    int8_t   transpose;
    uint8_t  contacts_per_key; /* 1 or 2 */
    uint8_t  velocity_curve;   /* key_logic_curve_t */
    uint8_t  fixed_velocity;
    uint32_t velocity_fast_us;
    uint32_t velocity_slow_us;
    uint32_t release_debounce_us;
    uint8_t  volume_percent;
    uint8_t  volume_max_percent; /* hearing and speaker limit; volume_percent never goes above */
    uint16_t sound_patch;        /* AMY patch number */
    uint8_t  screen_brightness_percent;
    uint8_t  battery_type; /* power_battery_type_t */
    bool     is_ble_enabled;
    char     ble_name[SETTINGS_BLE_NAME_MAX_CHARS + 1U];
    char     wifi_ssid[SETTINGS_WIFI_SSID_MAX_CHARS + 1U];
    char     wifi_password[SETTINGS_WIFI_PASSWORD_MAX_CHARS + 1U]; /* never sent out */
    char     ota_url[SETTINGS_OTA_URL_MAX_CHARS + 1U];             /* https:// only */
} settings_t;

void Settings_SetDefaults(settings_t *settings);

/* Writes settings as JSON text (no password, only "has_wifi_password").
   Returns the text length, or 0 if text_size is too small. */
size_t Settings_ToJson(const settings_t *settings, char *text, size_t text_size);

/* Applies the fields found in json_text. All or nothing: if any field is
   wrong, settings is not changed and error_text names the field.
   Unknown keys are ignored (an older piano with a newer PC app). */
bool Settings_ApplyJson(settings_t *settings, const char *json_text, size_t json_len, char *error_text, size_t error_size);

/* NVS storage (ESP only, settings_store.c). Load falls back to defaults on
   a missing or older record and returns false then. */
bool Settings_Load(settings_t *settings);
bool Settings_Save(const settings_t *settings);

#endif /* SETTINGS_H */
