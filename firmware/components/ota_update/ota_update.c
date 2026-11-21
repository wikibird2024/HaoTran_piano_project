#include "ota_update.h"

#include "net_wifi.h"

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

#include <stdio.h>
#include <string.h>

#define URL_TASK_STACK_BYTES 8192U
#define URL_TASK_PRIORITY    4U
#define WIFI_JOIN_TIMEOUT_MS 20000U
#define HTTP_TIMEOUT_MS      15000
#define STATUS_STEP_BYTES    (64U * 1024U) /* report progress this often */
#define URL_MAX_CHARS        200U
#define WIFI_TEXT_MAX_CHARS  65U
/* Bytes needed before the app description can be read from the image. */
#define IMAGE_HEAD_BYTES     (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))

static const char *TAG = "ota";

static bool is_piano_app(const esp_app_desc_t *new_app);

static SemaphoreHandle_t      s_lock;
static void                 (*s_on_status_change)(void);
static ota_status_t           s_status; /* guarded by s_lock */
static esp_ota_handle_t       s_handle;
static const esp_partition_t *s_partition;
static mbedtls_sha256_context s_sha;
static uint8_t                s_expected_sha256[LINK_PROTOCOL_SHA256_BYTES];
static bool                   s_is_writing;
static TickType_t             s_last_data_tick;

static char s_url[URL_MAX_CHARS + 1U];
static char s_wifi_ssid[WIFI_TEXT_MAX_CHARS];
static char s_wifi_password[WIFI_TEXT_MAX_CHARS];

const char *Ota_StateName(ota_state_t state)
{
    static const char *const names[] = {"idle", "receiving", "connecting_wifi", "downloading", "ready", "failed"};
    return ((size_t)state < (sizeof(names) / sizeof(names[0]))) ? names[state] : "unknown";
}

static void notify(void)
{
    if (s_on_status_change != NULL) {
        s_on_status_change();
    }
}

/* Call with s_lock held. */
static void set_state(ota_state_t state, const char *message)
{
    s_status.state = state;
    (void)snprintf(s_status.message, sizeof(s_status.message), "%s", message);
    if (state == OTA_STATE_FAILED) {
        ESP_LOGW(TAG, "update failed: %s", message);
    } else {
        ESP_LOGI(TAG, "%s: %s", Ota_StateName(state), message);
    }
}

static bool is_busy_locked(void)
{
    return (s_status.state == OTA_STATE_RECEIVING) || (s_status.state == OTA_STATE_CONNECTING_WIFI) ||
           (s_status.state == OTA_STATE_DOWNLOADING);
}

/* The image head comes from a receive buffer with no alignment, so the app
   description is copied out before it is read. */
static bool is_piano_image_head(const uint8_t *bytes, size_t len)
{
    esp_app_desc_t new_app;
    if (len < IMAGE_HEAD_BYTES) {
        return false;
    }
    memcpy(&new_app, &bytes[sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t)], sizeof(new_app));
    return (new_app.magic_word == ESP_APP_DESC_MAGIC_WORD) && is_piano_app(&new_app);
}

static bool is_piano_app(const esp_app_desc_t *new_app)
{
    const esp_app_desc_t *running = esp_app_get_description();
    if (strncmp(new_app->project_name, running->project_name, sizeof(new_app->project_name)) != 0) {
        return false;
    }
    ESP_LOGI(TAG, "new firmware %s (running %s)", new_app->version, running->version);
    return true;
}

/* Call with s_lock held. */
static void stop_writing(void)
{
    if (s_is_writing) {
        (void)esp_ota_abort(s_handle);
        mbedtls_sha256_free(&s_sha);
        s_is_writing = false;
    }
}

void Ota_Init(void (*on_status_change)(void))
{
    s_lock             = xSemaphoreCreateMutex();
    s_on_status_change = on_status_change;
    memset(&s_status, 0, sizeof(s_status));
}

link_error_t Ota_Begin(ota_source_t source, uint32_t image_size_bytes, const uint8_t image_sha256[LINK_PROTOCOL_SHA256_BYTES])
{
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    bool is_stale = s_is_writing && ((xTaskGetTickCount() - s_last_data_tick) >= pdMS_TO_TICKS(OTA_STALE_UPLOAD_MS));
    if (is_stale) {
        stop_writing(); /* its PC went away without OTA_ABORT */
        set_state(OTA_STATE_IDLE, "old upload dropped");
    }
    if (is_busy_locked()) {
        (void)xSemaphoreGive(s_lock);
        return PROTO_ERROR_BUSY;
    }
    s_partition = esp_ota_get_next_update_partition(NULL);
    if ((s_partition == NULL) || (image_size_bytes < IMAGE_HEAD_BYTES) || (image_size_bytes > s_partition->size)) {
        set_state(OTA_STATE_FAILED, "image size does not fit the app slot");
        (void)xSemaphoreGive(s_lock);
        notify();
        return PROTO_ERROR_BAD_BODY;
    }
    if (esp_ota_begin(s_partition, OTA_WITH_SEQUENTIAL_WRITES, &s_handle) != ESP_OK) {
        set_state(OTA_STATE_FAILED, "could not open the app slot");
        (void)xSemaphoreGive(s_lock);
        notify();
        return PROTO_ERROR_OTA_FAILED;
    }
    mbedtls_sha256_init(&s_sha);
    (void)mbedtls_sha256_starts(&s_sha, 0);
    memcpy(s_expected_sha256, image_sha256, LINK_PROTOCOL_SHA256_BYTES);
    s_is_writing            = true;
    s_last_data_tick        = xTaskGetTickCount();
    s_status.source         = source;
    s_status.received_bytes = 0U;
    s_status.total_bytes    = image_size_bytes;
    set_state(OTA_STATE_RECEIVING, s_partition->label);
    (void)xSemaphoreGive(s_lock);
    notify();
    return PROTO_ERROR_NONE;
}

link_error_t Ota_Write(ota_source_t source, uint32_t offset_bytes, const uint8_t *bytes, size_t len, uint32_t *expected_offset)
{
    link_error_t result      = PROTO_ERROR_NONE;
    bool         should_tell = false;

    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    *expected_offset = s_status.received_bytes;
    if (!s_is_writing || (s_status.source != source)) {
        result = PROTO_ERROR_OTA_NOT_STARTED;
    } else if (offset_bytes != s_status.received_bytes) {
        result = PROTO_ERROR_OTA_WRONG_OFFSET; /* a lost or repeated frame: PC goes back */
    } else if ((s_status.received_bytes + len) > s_status.total_bytes) {
        result = PROTO_ERROR_BAD_BODY;
    } else if ((offset_bytes == 0U) && !is_piano_image_head(bytes, len)) {
        stop_writing();
        set_state(OTA_STATE_FAILED, "not a Piano64 firmware image");
        result      = PROTO_ERROR_OTA_FAILED;
        should_tell = true;
    } else if (esp_ota_write(s_handle, bytes, len) != ESP_OK) {
        stop_writing();
        set_state(OTA_STATE_FAILED, "flash write failed");
        result      = PROTO_ERROR_OTA_FAILED;
        should_tell = true;
    } else {
        (void)mbedtls_sha256_update(&s_sha, bytes, len);
        s_last_data_tick = xTaskGetTickCount();
        uint32_t before = s_status.received_bytes;
        s_status.received_bytes += (uint32_t)len;
        *expected_offset = s_status.received_bytes;
        should_tell      = (before / STATUS_STEP_BYTES) != (s_status.received_bytes / STATUS_STEP_BYTES);
    }
    (void)xSemaphoreGive(s_lock);
    if (should_tell) {
        notify();
    }
    return result;
}

link_error_t Ota_End(ota_source_t source)
{
    link_error_t result = PROTO_ERROR_NONE;
    uint8_t      digest[LINK_PROTOCOL_SHA256_BYTES];

    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_is_writing || (s_status.source != source)) {
        (void)xSemaphoreGive(s_lock);
        return PROTO_ERROR_OTA_NOT_STARTED;
    }
    (void)mbedtls_sha256_finish(&s_sha, digest);
    mbedtls_sha256_free(&s_sha);

    if (s_status.received_bytes != s_status.total_bytes) {
        (void)esp_ota_abort(s_handle);
        set_state(OTA_STATE_FAILED, "image is not complete");
        result = PROTO_ERROR_OTA_FAILED;
    } else if (memcmp(digest, s_expected_sha256, sizeof(digest)) != 0) {
        (void)esp_ota_abort(s_handle);
        set_state(OTA_STATE_FAILED, "SHA-256 does not match");
        result = PROTO_ERROR_OTA_FAILED;
    } else if (esp_ota_end(s_handle) != ESP_OK) {
        set_state(OTA_STATE_FAILED, "image check failed");
        result = PROTO_ERROR_OTA_FAILED;
    } else if (esp_ota_set_boot_partition(s_partition) != ESP_OK) {
        set_state(OTA_STATE_FAILED, "could not make the new app bootable");
        result = PROTO_ERROR_OTA_FAILED;
    } else {
        set_state(OTA_STATE_READY, "restart to run the new firmware");
    }
    s_is_writing = false;
    (void)xSemaphoreGive(s_lock);
    notify();
    return result;
}

void Ota_Abort(ota_source_t source)
{
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    bool was_receiving = s_is_writing && (s_status.source == source);
    if (was_receiving) {
        stop_writing();
    }
    if (was_receiving) {
        set_state(OTA_STATE_IDLE, "stopped");
    }
    (void)xSemaphoreGive(s_lock);
    if (was_receiving) {
        notify();
    }
}

static void finish_url_task(ota_state_t state, const char *message)
{
    NetWifi_Stop();
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    set_state(state, message);
    (void)xSemaphoreGive(s_lock);
    notify();
    vTaskDelete(NULL);
}

static void url_task(void *context)
{
    (void)context;
    if (!NetWifi_Connect(s_wifi_ssid, s_wifi_password, WIFI_JOIN_TIMEOUT_MS)) {
        finish_url_task(OTA_STATE_FAILED, "could not join WiFi");
        return;
    }
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    set_state(OTA_STATE_DOWNLOADING, "starting download");
    (void)xSemaphoreGive(s_lock);
    notify();

    esp_http_client_config_t http_config = {
        .url               = s_url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms        = HTTP_TIMEOUT_MS,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t ota_config = {.http_config = &http_config};
    esp_https_ota_handle_t handle     = NULL;
    if (esp_https_ota_begin(&ota_config, &handle) != ESP_OK) {
        finish_url_task(OTA_STATE_FAILED, "download could not start");
        return;
    }
    esp_app_desc_t new_app;
    if ((esp_https_ota_get_img_desc(handle, &new_app) != ESP_OK) || !is_piano_app(&new_app)) {
        (void)esp_https_ota_abort(handle);
        finish_url_task(OTA_STATE_FAILED, "not a Piano64 firmware image");
        return;
    }

    esp_err_t result      = ESP_ERR_HTTPS_OTA_IN_PROGRESS;
    uint32_t  last_report = 0U;
    while (result == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        result         = esp_https_ota_perform(handle);
        uint32_t bytes = (uint32_t)esp_https_ota_get_image_len_read(handle);
        if ((bytes - last_report) >= STATUS_STEP_BYTES) {
            last_report = bytes;
            (void)xSemaphoreTake(s_lock, portMAX_DELAY);
            s_status.received_bytes = bytes;
            s_status.total_bytes    = (uint32_t)esp_https_ota_get_image_size(handle);
            (void)xSemaphoreGive(s_lock);
            notify();
        }
    }
    if ((result != ESP_OK) || !esp_https_ota_is_complete_data_received(handle)) {
        (void)esp_https_ota_abort(handle);
        finish_url_task(OTA_STATE_FAILED, "download broke off");
        return;
    }
    if (esp_https_ota_finish(handle) != ESP_OK) {
        finish_url_task(OTA_STATE_FAILED, "image check failed");
        return;
    }
    finish_url_task(OTA_STATE_READY, "restart to run the new firmware");
}

link_error_t Ota_StartFromUrl(const char *url, const char *wifi_ssid, const char *wifi_password)
{
    if ((url == NULL) || (strncmp(url, "https://", 8U) != 0) || (strlen(url) > URL_MAX_CHARS) || (wifi_ssid == NULL) ||
        (wifi_ssid[0] == '\0')) {
        return PROTO_ERROR_BAD_BODY;
    }
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    if (is_busy_locked()) {
        (void)xSemaphoreGive(s_lock);
        return PROTO_ERROR_BUSY;
    }
    (void)snprintf(s_url, sizeof(s_url), "%s", url);
    (void)snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "%s", wifi_ssid);
    (void)snprintf(s_wifi_password, sizeof(s_wifi_password), "%s", (wifi_password != NULL) ? wifi_password : "");
    s_status.source         = OTA_SOURCE_URL;
    s_status.received_bytes = 0U;
    s_status.total_bytes    = 0U;
    set_state(OTA_STATE_CONNECTING_WIFI, s_wifi_ssid);
    bool is_started = xTaskCreate(url_task, "ota_url", URL_TASK_STACK_BYTES, NULL, URL_TASK_PRIORITY, NULL) == pdPASS;
    if (!is_started) {
        set_state(OTA_STATE_FAILED, "no memory for the download task");
    }
    (void)xSemaphoreGive(s_lock);
    notify();
    return is_started ? PROTO_ERROR_NONE : PROTO_ERROR_OTA_FAILED;
}

void Ota_GetStatus(ota_status_t *status)
{
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    *status = s_status;
    (void)xSemaphoreGive(s_lock);
}

bool Ota_IsBusy(void)
{
    (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    bool is_busy = is_busy_locked();
    (void)xSemaphoreGive(s_lock);
    return is_busy;
}

bool Ota_IsPendingVerify(void)
{
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    return (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK) &&
           (state == ESP_OTA_IMG_PENDING_VERIFY);
}

void Ota_MarkRunningApp(bool is_healthy)
{
    if (!Ota_IsPendingVerify()) {
        return;
    }
    if (is_healthy) {
        ESP_LOGI(TAG, "self-test passed: keeping this firmware");
        (void)esp_ota_mark_app_valid_cancel_rollback();
    } else {
        ESP_LOGE(TAG, "self-test failed: going back to the previous firmware");
        (void)esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}
