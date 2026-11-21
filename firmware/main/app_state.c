#include "app_state.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LISTENERS_MAX 6U

static const char *TAG = "app_state";

static SemaphoreHandle_t    s_lock;
static settings_t           s_settings; /* guarded by s_lock */
static app_state_listener_t s_listeners[LISTENERS_MAX];
static uint32_t             s_listener_count;

void AppState_Init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!Settings_Load(&s_settings)) {
        ESP_LOGI(TAG, "starting with default settings");
    }
}

void AppState_GetSettings(settings_t *settings)
{
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    *settings = s_settings;
    (void)xSemaphoreGive(s_lock);
}

bool AppState_ApplySettingsJson(const char *json_text, size_t json_len, char *error_text, size_t error_size)
{
    settings_t changed;
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    bool is_good = Settings_ApplyJson(&s_settings, json_text, json_len, error_text, error_size);
    if (is_good && !Settings_Save(&s_settings)) {
        ESP_LOGW(TAG, "settings changed but not saved: lost at the next restart");
    }
    changed = s_settings;
    (void)xSemaphoreGive(s_lock);

    if (is_good) {
        for (uint32_t i = 0U; i < s_listener_count; i++) {
            s_listeners[i](&changed);
        }
    }
    return is_good;
}

void AppState_AddListener(app_state_listener_t listener)
{
    if (s_listener_count < LISTENERS_MAX) {
        s_listeners[s_listener_count] = listener;
        s_listener_count++;
    }
}

void AppState_ToKeyLogicConfig(const settings_t *settings, key_logic_config_t *config)
{
    KeyLogic_GetDefaultConfig(config);
    config->contacts_per_key    = settings->contacts_per_key;
    config->fixed_velocity      = settings->fixed_velocity;
    config->curve               = (key_logic_curve_t)settings->velocity_curve;
    config->velocity_fast_us    = settings->velocity_fast_us;
    config->velocity_slow_us    = settings->velocity_slow_us;
    config->release_debounce_us = settings->release_debounce_us;
}

void AppState_ToRouterConfig(const settings_t *settings, note_router_config_t *config)
{
    config->channel      = (uint8_t)(settings->midi_channel - 1U); /* 1..16 -> 0..15 */
    config->base_note    = settings->base_note;
    config->octave_shift = settings->octave_shift;
    config->transpose    = settings->transpose;
}
