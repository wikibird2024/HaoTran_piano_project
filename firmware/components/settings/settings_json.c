#include "settings.h"

#include "cJSON.h"

#include <stdio.h>
#include <string.h>

#define DEFAULT_MIDI_CHANNEL         1U
#define DEFAULT_BASE_NOTE            36U /* C2. ⚪ set from the real lowest key (Docs/keybed-map.md) */
#define DEFAULT_CONTACTS_PER_KEY     2U  /* ⚪ count on the real keybed */
#define DEFAULT_VELOCITY_CURVE       1U  /* normal */
#define DEFAULT_FIXED_VELOCITY       100U
#define DEFAULT_VELOCITY_FAST_US     2000U
#define DEFAULT_VELOCITY_SLOW_US     60000U
#define DEFAULT_RELEASE_DEBOUNCE_US  5000U
#define DEFAULT_VOLUME_PERCENT       50U
#define DEFAULT_VOLUME_MAX_PERCENT   80U
#define DEFAULT_SOUND_PATCH          256U /* AMY "dpwe piano" */
#define DEFAULT_BRIGHTNESS_PERCENT   80U
#define DEFAULT_BLE_NAME             "Piano64"
#define HTTPS_PREFIX                 "https://"

typedef enum {
    FIELD_U8 = 0,
    FIELD_I8,
    FIELD_U16,
    FIELD_U32,
    FIELD_BOOL,
    FIELD_TEXT,
    FIELD_CHOICE, /* u8 stored, a word in JSON */
} field_kind_t;

typedef struct {
    const char        *name;
    field_kind_t       kind;
    size_t             offset;
    size_t             size; /* text: buffer size incl. the end zero */
    int64_t            min;  /* number range, or text length range */
    int64_t            max;
    const char *const *choices; /* FIELD_CHOICE: words by index */
    bool               is_secret;
} field_t;

static const char *const s_curve_words[]   = {"soft", "normal", "hard", NULL};
static const char *const s_battery_words[] = {"none", "li_ion_2s", "aa_6", NULL};

#define FIELD(name_, kind_, min_, max_) \
    {#name_, kind_, offsetof(settings_t, name_), sizeof(((settings_t *)0)->name_), min_, max_, NULL, false}
#define CHOICE_FIELD(name_, words_) \
    {#name_, FIELD_CHOICE, offsetof(settings_t, name_), sizeof(((settings_t *)0)->name_), 0, 0, words_, false}

static const field_t s_fields[] = {
    FIELD(midi_channel, FIELD_U8, 1, 16),
    FIELD(base_note, FIELD_U8, 0, 127),
    FIELD(octave_shift, FIELD_I8, -3, 3),
    FIELD(transpose, FIELD_I8, -12, 12),
    FIELD(contacts_per_key, FIELD_U8, 1, 2),
    CHOICE_FIELD(velocity_curve, s_curve_words),
    FIELD(fixed_velocity, FIELD_U8, 1, 127),
    FIELD(velocity_fast_us, FIELD_U32, 200, 20000),
    FIELD(velocity_slow_us, FIELD_U32, 5000, 300000),
    FIELD(release_debounce_us, FIELD_U32, 0, 30000),
    FIELD(volume_percent, FIELD_U8, 0, 100),
    FIELD(volume_max_percent, FIELD_U8, 10, 100),
    FIELD(sound_patch, FIELD_U16, 0, 1023),
    FIELD(screen_brightness_percent, FIELD_U8, 5, 100),
    CHOICE_FIELD(battery_type, s_battery_words),
    FIELD(is_ble_enabled, FIELD_BOOL, 0, 1),
    FIELD(ble_name, FIELD_TEXT, 1, SETTINGS_BLE_NAME_MAX_CHARS),
    FIELD(wifi_ssid, FIELD_TEXT, 0, SETTINGS_WIFI_SSID_MAX_CHARS),
    {"wifi_password", FIELD_TEXT, offsetof(settings_t, wifi_password), sizeof(((settings_t *)0)->wifi_password), 0,
     SETTINGS_WIFI_PASSWORD_MAX_CHARS, NULL, true},
    FIELD(ota_url, FIELD_TEXT, 0, SETTINGS_OTA_URL_MAX_CHARS),
};
#define FIELD_COUNT (sizeof(s_fields) / sizeof(s_fields[0]))

void Settings_SetDefaults(settings_t *settings)
{
    memset(settings, 0, sizeof(*settings));
    settings->midi_channel              = DEFAULT_MIDI_CHANNEL;
    settings->base_note                 = DEFAULT_BASE_NOTE;
    settings->octave_shift              = 0;
    settings->transpose                 = 0;
    settings->contacts_per_key          = DEFAULT_CONTACTS_PER_KEY;
    settings->velocity_curve            = DEFAULT_VELOCITY_CURVE;
    settings->fixed_velocity            = DEFAULT_FIXED_VELOCITY;
    settings->velocity_fast_us          = DEFAULT_VELOCITY_FAST_US;
    settings->velocity_slow_us          = DEFAULT_VELOCITY_SLOW_US;
    settings->release_debounce_us       = DEFAULT_RELEASE_DEBOUNCE_US;
    settings->volume_percent            = DEFAULT_VOLUME_PERCENT;
    settings->volume_max_percent        = DEFAULT_VOLUME_MAX_PERCENT;
    settings->sound_patch               = DEFAULT_SOUND_PATCH;
    settings->screen_brightness_percent = DEFAULT_BRIGHTNESS_PERCENT;
    /* Li-ion 2S limits by default: with AA cells they cut off early (safe
       side); with no battery the reading is 0 V and nothing cuts off. */
    settings->battery_type              = 1U;
    settings->is_ble_enabled            = true;
    (void)snprintf(settings->ble_name, sizeof(settings->ble_name), "%s", DEFAULT_BLE_NAME);
}

static int64_t read_number(const settings_t *settings, const field_t *field)
{
    const uint8_t *place = (const uint8_t *)settings + field->offset;
    switch (field->kind) {
        case FIELD_I8: {
            int8_t number;
            memcpy(&number, place, sizeof(number));
            return number;
        }
        case FIELD_U16: {
            uint16_t number;
            memcpy(&number, place, sizeof(number));
            return number;
        }
        case FIELD_U32: {
            uint32_t number;
            memcpy(&number, place, sizeof(number));
            return number;
        }
        case FIELD_BOOL: {
            bool is_set;
            memcpy(&is_set, place, sizeof(is_set));
            return is_set ? 1 : 0;
        }
        case FIELD_U8:
        case FIELD_CHOICE:
        default:
            return *place;
    }
}

static void write_number(settings_t *settings, const field_t *field, int64_t number)
{
    uint8_t *place = (uint8_t *)settings + field->offset;
    switch (field->kind) {
        case FIELD_I8: {
            int8_t small = (int8_t)number;
            memcpy(place, &small, sizeof(small));
            break;
        }
        case FIELD_U16: {
            uint16_t medium = (uint16_t)number;
            memcpy(place, &medium, sizeof(medium));
            break;
        }
        case FIELD_U32: {
            uint32_t large = (uint32_t)number;
            memcpy(place, &large, sizeof(large));
            break;
        }
        case FIELD_BOOL: {
            bool is_set = number != 0;
            memcpy(place, &is_set, sizeof(is_set));
            break;
        }
        case FIELD_U8:
        case FIELD_CHOICE:
        default:
            *place = (uint8_t)number;
            break;
    }
}

static size_t choice_count(const field_t *field)
{
    size_t count = 0U;
    while (field->choices[count] != NULL) {
        count++;
    }
    return count;
}

size_t Settings_ToJson(const settings_t *settings, char *text, size_t text_size)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return 0U;
    }
    for (size_t i = 0U; i < FIELD_COUNT; i++) {
        const field_t *field = &s_fields[i];
        const char    *place = (const char *)settings + field->offset;

        if (field->is_secret) {
            (void)cJSON_AddBoolToObject(root, "has_wifi_password", place[0] != '\0');
        } else if (field->kind == FIELD_TEXT) {
            (void)cJSON_AddStringToObject(root, field->name, place);
        } else if (field->kind == FIELD_BOOL) {
            (void)cJSON_AddBoolToObject(root, field->name, read_number(settings, field) != 0);
        } else if (field->kind == FIELD_CHOICE) {
            int64_t index = read_number(settings, field);
            if ((index < 0) || ((size_t)index >= choice_count(field))) {
                index = 0;
            }
            (void)cJSON_AddStringToObject(root, field->name, field->choices[index]);
        } else {
            (void)cJSON_AddNumberToObject(root, field->name, (double)read_number(settings, field));
        }
    }
    bool is_printed = cJSON_PrintPreallocated(root, text, (int)text_size, false) != 0;
    cJSON_Delete(root);
    return is_printed ? strlen(text) : 0U;
}

static bool apply_field(settings_t *candidate, const field_t *field, const cJSON *item, char *error_text, size_t error_size)
{
    if (field->kind == FIELD_TEXT) {
        if (!cJSON_IsString(item)) {
            (void)snprintf(error_text, error_size, "%s: must be text", field->name);
            return false;
        }
        size_t len = strlen(item->valuestring);
        if (((int64_t)len < field->min) || ((int64_t)len > field->max)) {
            (void)snprintf(error_text, error_size, "%s: length must be %d..%d", field->name, (int)field->min, (int)field->max);
            return false;
        }
        memcpy((char *)candidate + field->offset, item->valuestring, len + 1U);
        return true;
    }
    if (field->kind == FIELD_BOOL) {
        if (!cJSON_IsBool(item)) {
            (void)snprintf(error_text, error_size, "%s: must be true or false", field->name);
            return false;
        }
        write_number(candidate, field, cJSON_IsTrue(item) ? 1 : 0);
        return true;
    }
    if (field->kind == FIELD_CHOICE) {
        if (cJSON_IsString(item)) {
            for (size_t index = 0U; field->choices[index] != NULL; index++) {
                if (strcmp(item->valuestring, field->choices[index]) == 0) {
                    write_number(candidate, field, (int64_t)index);
                    return true;
                }
            }
        }
        (void)snprintf(error_text, error_size, "%s: unknown choice", field->name);
        return false;
    }
    if (!cJSON_IsNumber(item) || (item->valuedouble != (double)(int64_t)item->valuedouble)) {
        (void)snprintf(error_text, error_size, "%s: must be a whole number", field->name);
        return false;
    }
    int64_t number = (int64_t)item->valuedouble;
    if ((number < field->min) || (number > field->max)) {
        (void)snprintf(error_text, error_size, "%s: must be %ld..%ld", field->name, (long)field->min, (long)field->max);
        return false;
    }
    write_number(candidate, field, number);
    return true;
}

static bool check_whole(settings_t *candidate, char *error_text, size_t error_size)
{
    if (candidate->velocity_slow_us <= candidate->velocity_fast_us) {
        (void)snprintf(error_text, error_size, "velocity_slow_us: must be above velocity_fast_us");
        return false;
    }
    if ((candidate->ota_url[0] != '\0') && (strncmp(candidate->ota_url, HTTPS_PREFIX, strlen(HTTPS_PREFIX)) != 0)) {
        (void)snprintf(error_text, error_size, "ota_url: must start with https://");
        return false;
    }
    if (candidate->volume_percent > candidate->volume_max_percent) {
        candidate->volume_percent = candidate->volume_max_percent; /* the limit wins */
    }
    return true;
}

bool Settings_ApplyJson(settings_t *settings, const char *json_text, size_t json_len, char *error_text, size_t error_size)
{
    error_text[0] = '\0';
    cJSON *root   = cJSON_ParseWithLength(json_text, json_len);
    if (!cJSON_IsObject(root)) {
        (void)snprintf(error_text, error_size, "not a JSON object");
        cJSON_Delete(root);
        return false;
    }

    settings_t candidate = *settings;
    bool       is_good   = true;
    for (size_t i = 0U; (i < FIELD_COUNT) && is_good; i++) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, s_fields[i].name);
        if (item != NULL) {
            is_good = apply_field(&candidate, &s_fields[i], item, error_text, error_size);
        }
    }
    cJSON_Delete(root);

    if (is_good) {
        is_good = check_whole(&candidate, error_text, error_size);
    }
    if (is_good) {
        *settings = candidate;
    }
    return is_good;
}
