#include "net_wifi.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include <string.h>

#define CONNECTED_BIT     (1U << 0U)
#define FAILED_BIT        (1U << 1U)
#define RETRY_COUNT_MAX   5U

static const char        *TAG = "net_wifi";
static bool               s_is_set_up;
static EventGroupHandle_t s_events;
static uint32_t           s_retry_count;
static volatile bool      s_is_stopping;

static void on_wifi_event(void *context, esp_event_base_t base, int32_t id, void *event_data)
{
    (void)context;
    (void)event_data;
    if ((base == WIFI_EVENT) && (id == WIFI_EVENT_STA_START)) {
        (void)esp_wifi_connect();
    } else if ((base == WIFI_EVENT) && (id == WIFI_EVENT_STA_DISCONNECTED)) {
        if (s_is_stopping) {
            return;
        }
        if (s_retry_count < RETRY_COUNT_MAX) {
            s_retry_count++;
            (void)esp_wifi_connect();
        } else {
            (void)xEventGroupSetBits(s_events, FAILED_BIT);
        }
    } else if ((base == IP_EVENT) && (id == IP_EVENT_STA_GOT_IP)) {
        (void)xEventGroupSetBits(s_events, CONNECTED_BIT);
    } else {
        /* other events are not used */
    }
}

static bool set_up_once(void)
{
    if (s_is_set_up) {
        return true;
    }
    s_events = xEventGroupCreate();
    if (s_events == NULL) {
        return false;
    }
    esp_err_t result = esp_netif_init();
    if (result == ESP_OK) {
        result = esp_event_loop_create_default();
        if (result == ESP_ERR_INVALID_STATE) {
            result = ESP_OK; /* already made by someone else */
        }
    }
    if (result == ESP_OK) {
        (void)esp_netif_create_default_wifi_sta();
        wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
        result                         = esp_wifi_init(&init_config);
    }
    if (result == ESP_OK) {
        result = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL);
    }
    if (result == ESP_OK) {
        result = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL);
    }
    if (result == ESP_OK) {
        result = esp_wifi_set_storage(WIFI_STORAGE_RAM); /* credentials live in our settings */
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "set up failed: %s", esp_err_to_name(result));
        return false;
    }
    s_is_set_up = true;
    return true;
}

bool NetWifi_Connect(const char *ssid, const char *password, uint32_t timeout_ms)
{
    if ((ssid == NULL) || (ssid[0] == '\0') || !set_up_once()) {
        return false;
    }
    wifi_config_t wifi_config = {0};
    (void)strncpy((char *)wifi_config.sta.ssid, ssid, sizeof(wifi_config.sta.ssid) - 1U);
    (void)strncpy((char *)wifi_config.sta.password, password, sizeof(wifi_config.sta.password) - 1U);
    wifi_config.sta.threshold.authmode = (password[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    s_retry_count = 0U;
    s_is_stopping = false;
    (void)xEventGroupClearBits(s_events, CONNECTED_BIT | FAILED_BIT);
    if ((esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) || (esp_wifi_set_config(WIFI_IF_STA, &wifi_config) != ESP_OK) ||
        (esp_wifi_start() != ESP_OK)) {
        return false;
    }
    EventBits_t bits =
        xEventGroupWaitBits(s_events, CONNECTED_BIT | FAILED_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if ((bits & CONNECTED_BIT) == 0U) {
        ESP_LOGW(TAG, "could not join \"%s\"", ssid);
        NetWifi_Stop();
        return false;
    }
    ESP_LOGI(TAG, "joined \"%s\"", ssid);
    return true;
}

void NetWifi_Stop(void)
{
    if (!s_is_set_up) {
        return;
    }
    s_is_stopping = true;
    (void)esp_wifi_disconnect();
    (void)esp_wifi_stop();
}
