#include "settings.h"

#include "esp_log.h"
#include "nvs.h"

#include <stdio.h>

#define STORE_NAMESPACE "piano"
#define STORE_KEY       "settings"
#define STORE_VERSION   1U /* change when settings_t changes, so an old record is not misread */

static const char *TAG = "settings";

typedef struct {
    uint16_t   version;
    uint16_t   size_bytes;
    settings_t settings;
} settings_record_t;

bool Settings_Load(settings_t *settings)
{
    Settings_SetDefaults(settings);

    nvs_handle_t store;
    if (nvs_open(STORE_NAMESPACE, NVS_READONLY, &store) != ESP_OK) {
        ESP_LOGI(TAG, "no saved settings, using defaults");
        return false;
    }
    settings_record_t record;
    size_t            record_size = sizeof(record);
    esp_err_t         result      = nvs_get_blob(store, STORE_KEY, &record, &record_size);
    nvs_close(store);

    if ((result != ESP_OK) || (record_size != sizeof(record)) || (record.version != STORE_VERSION) ||
        (record.size_bytes != sizeof(settings_t))) {
        ESP_LOGW(TAG, "saved settings missing or from another version, using defaults");
        return false;
    }
    /* Run the record through the same checks as PC input: a bad value in
       flash must not reach the synth or the key scanner. */
    char       json_text[SETTINGS_JSON_MAX_BYTES];
    char       error_text[64];
    settings_t checked = *settings;
    record.settings.wifi_password[SETTINGS_WIFI_PASSWORD_MAX_CHARS] = '\0';
    size_t json_len = Settings_ToJson(&record.settings, json_text, sizeof(json_text));
    if ((json_len == 0U) || !Settings_ApplyJson(&checked, json_text, json_len, error_text, sizeof(error_text))) {
        ESP_LOGW(TAG, "saved settings rejected (%s), using defaults", error_text);
        return false;
    }
    (void)snprintf(checked.wifi_password, sizeof(checked.wifi_password), "%s", record.settings.wifi_password);
    *settings = checked;
    return true;
}

bool Settings_Save(const settings_t *settings)
{
    nvs_handle_t store;
    if (nvs_open(STORE_NAMESPACE, NVS_READWRITE, &store) != ESP_OK) {
        return false;
    }
    settings_record_t record = {
        .version    = STORE_VERSION,
        .size_bytes = (uint16_t)sizeof(settings_t),
        .settings   = *settings,
    };
    esp_err_t result = nvs_set_blob(store, STORE_KEY, &record, sizeof(record));
    if (result == ESP_OK) {
        result = nvs_commit(store);
    }
    nvs_close(store);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "save failed: %s", esp_err_to_name(result));
    }
    return result == ESP_OK;
}
