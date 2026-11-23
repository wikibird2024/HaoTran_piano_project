#include "link_service.h"

#include "app_state.h"
#include "log_forward.h"
#include "router_task.h"

#include "link_protocol.h"
#include "ota_update.h"
#include "settings.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "soc/rtc_cntl_reg.h"

#include <stdio.h>
#include <string.h>

#define LINK_TASK_STACK_BYTES 8192U
#define LINK_TASK_PRIORITY    6U
#define LINK_TASK_CORE        0
#define RX_BUFFER_BYTES       (4U * 1024U)
#define RX_CHUNK_BYTES        256U
#define KEY_QUEUE_LENGTH      32U
#define IDLE_WAIT_MS          10U
#define LOG_LINES_PER_LOOP    4U
#define KEY_EVENTS_PER_LOOP   16U
#define SEND_FAILS_TO_CLOSE   5U /* in a row: the PC is gone (cable pulled, app frozen) */
#define JSON_TEXT_MAX_BYTES   1000U
#define ERROR_TEXT_MAX_BYTES  96U
#define RESTART_DELAY_MS      150U /* lets the ACK leave before the restart */

static const char *TAG = "link";

typedef struct {
    key_event_t event;
    int16_t     midi_note;
} key_item_t;

static link_service_config_t s_config;
static TaskHandle_t          s_task;
static StreamBufferHandle_t  s_rx[LINK_TRANSPORT_COUNT];
static link_decoder_t        s_decoders[LINK_TRANSPORT_COUNT]; /* link task only */
static QueueHandle_t         s_key_queue;
static volatile bool         s_has_session[LINK_TRANSPORT_COUNT];
static volatile bool         s_is_ota_status_pending;
static volatile uint32_t     s_dropped_rx_bytes;
static uint32_t              s_send_fail_count[LINK_TRANSPORT_COUNT]; /* link task only */
static uint8_t               s_tx_frame[LINK_PROTOCOL_ENCODED_MAX_BYTES]; /* link task only */
static char                  s_json_text[JSON_TEXT_MAX_BYTES];           /* link task only */

static ota_source_t ota_source_for(link_transport_t transport);

static void close_session(link_transport_t transport)
{
    if (s_has_session[transport]) {
        s_has_session[transport] = false;
        Ota_Abort(ota_source_for(transport)); /* an upload from a PC that left would block the next one */
    }
    bool is_any_open = false;
    for (uint32_t other = 0U; other < LINK_TRANSPORT_COUNT; other++) {
        is_any_open = is_any_open || s_has_session[other];
    }
    LogForward_SetEnabled(is_any_open);
}

static void send_frame(link_transport_t transport, uint8_t type, uint16_t seq, const uint8_t *body, size_t body_len)
{
    if (s_config.send[transport] == NULL) {
        return;
    }
    size_t len = LinkProtocol_Encode(type, seq, body, body_len, s_tx_frame, sizeof(s_tx_frame));
    if ((len > 0U) && s_config.send[transport](s_tx_frame, len)) {
        s_send_fail_count[transport] = 0U;
        return;
    }
    s_send_fail_count[transport]++;
    if (s_send_fail_count[transport] >= SEND_FAILS_TO_CLOSE) {
        s_send_fail_count[transport] = 0U;
        close_session(transport); /* stop paying the send timeout for a PC that is not there */
    }
}

static void send_to_sessions(uint8_t type, const uint8_t *body, size_t body_len)
{
    for (uint32_t transport = 0U; transport < LINK_TRANSPORT_COUNT; transport++) {
        if (s_has_session[transport]) {
            send_frame((link_transport_t)transport, type, 0U, body, body_len);
        }
    }
}

static void send_ack(link_transport_t transport, uint16_t seq)
{
    send_frame(transport, PROTO_CMD_ACK, seq, NULL, 0U);
}

static void send_nack(link_transport_t transport, uint16_t seq, link_error_t error, uint32_t detail, const char *text)
{
    uint8_t            body[sizeof(link_nack_header_t) + ERROR_TEXT_MAX_BYTES];
    link_nack_header_t header    = {.error_code = (uint8_t)error, .detail = detail};
    size_t             text_len  = (text != NULL) ? strnlen(text, ERROR_TEXT_MAX_BYTES) : 0U;
    memcpy(body, &header, sizeof(header));
    if (text_len > 0U) {
        memcpy(&body[sizeof(header)], text, text_len);
    }
    send_frame(transport, PROTO_CMD_NACK, seq, body, sizeof(header) + text_len);
}

/* Prints root into s_json_text, frees it, and sends it. */
static void send_json(link_transport_t transport, uint8_t type, uint16_t seq, cJSON *root)
{
    bool is_printed = (root != NULL) && (cJSON_PrintPreallocated(root, s_json_text, (int)sizeof(s_json_text), false) != 0);
    cJSON_Delete(root);
    if (!is_printed) {
        send_nack(transport, seq, PROTO_ERROR_BAD_BODY, 0U, "reply too long");
        return;
    }
    send_frame(transport, type, seq, (const uint8_t *)s_json_text, strlen(s_json_text));
}

static const char *source_name(ota_source_t source)
{
    static const char *const names[] = {"none", "usb", "ble", "url"};
    return ((size_t)source < 4U) ? names[source] : "unknown";
}

static cJSON *make_ota_status_json(void)
{
    ota_status_t status;
    Ota_GetStatus(&status);
    cJSON *root = cJSON_CreateObject();
    (void)cJSON_AddStringToObject(root, "state", Ota_StateName(status.state));
    (void)cJSON_AddStringToObject(root, "source", source_name(status.source));
    (void)cJSON_AddNumberToObject(root, "received_bytes", status.received_bytes);
    (void)cJSON_AddNumberToObject(root, "total_bytes", status.total_bytes);
    (void)cJSON_AddStringToObject(root, "message", status.message);
    return root;
}

static void send_settings(link_transport_t transport, uint16_t seq)
{
    settings_t settings;
    AppState_GetSettings(&settings);
    size_t len = Settings_ToJson(&settings, s_json_text, sizeof(s_json_text));
    if (len == 0U) {
        send_nack(transport, seq, PROTO_ERROR_BAD_BODY, 0U, "settings too long");
        return;
    }
    send_frame(transport, PROTO_CMD_SETTINGS, seq, (const uint8_t *)s_json_text, len);
}

static void handle_hello(link_transport_t transport, uint16_t seq)
{
    s_has_session[transport] = true;
    LogForward_SetEnabled(true);
    cJSON *root = cJSON_CreateObject();
    (void)cJSON_AddNumberToObject(root, "protocol", LINK_PROTOCOL_VERSION);
    if (s_config.write_device_info != NULL) {
        s_config.write_device_info(root);
    }
    send_json(transport, PROTO_CMD_DEVICE_INFO, seq, root);
    ESP_LOGI(TAG, "PC connected over %s", (transport == LINK_TRANSPORT_USB) ? "USB" : "BLE");
}

static void handle_set_settings(link_transport_t transport, const link_frame_t *frame)
{
    char error_text[ERROR_TEXT_MAX_BYTES];
    if (!AppState_ApplySettingsJson((const char *)frame->body, frame->body_len, error_text, sizeof(error_text))) {
        send_nack(transport, frame->seq, PROTO_ERROR_BAD_SETTINGS, 0U, error_text);
        return;
    }
    send_settings(transport, frame->seq);
}

static void handle_wifi_set(link_transport_t transport, const link_frame_t *frame)
{
    cJSON       *input    = cJSON_ParseWithLength((const char *)frame->body, frame->body_len);
    const cJSON *ssid     = cJSON_GetObjectItemCaseSensitive(input, "ssid");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(input, "password");
    if (!cJSON_IsString(ssid) || !cJSON_IsString(password)) {
        cJSON_Delete(input);
        send_nack(transport, frame->seq, PROTO_ERROR_BAD_BODY, 0U, "need ssid and password");
        return;
    }
    cJSON *change = cJSON_CreateObject();
    (void)cJSON_AddStringToObject(change, "wifi_ssid", ssid->valuestring);
    (void)cJSON_AddStringToObject(change, "wifi_password", password->valuestring);
    cJSON_Delete(input);
    bool is_printed = cJSON_PrintPreallocated(change, s_json_text, (int)sizeof(s_json_text), false) != 0;
    cJSON_Delete(change);

    char error_text[ERROR_TEXT_MAX_BYTES] = "too long";
    if (!is_printed || !AppState_ApplySettingsJson(s_json_text, strlen(s_json_text), error_text, sizeof(error_text))) {
        send_nack(transport, frame->seq, PROTO_ERROR_BAD_SETTINGS, 0U, error_text);
        return;
    }
    send_ack(transport, frame->seq);
}

static void handle_play_note(link_transport_t transport, const link_frame_t *frame)
{
    link_play_note_body_t note;
    if ((frame->body_len != sizeof(note))) {
        send_nack(transport, frame->seq, PROTO_ERROR_BAD_BODY, 0U, "need note and velocity");
        return;
    }
    memcpy(&note, frame->body, sizeof(note));
    settings_t settings;
    AppState_GetSettings(&settings);
    uint8_t channel = (uint8_t)(settings.midi_channel - 1U);

    router_input_t input = {.type = ROUTER_INPUT_PLAY_NOTE};
    input.midi.bytes[0]  = (uint8_t)(((note.velocity > 0U) ? MIDI_STATUS_NOTE_ON : MIDI_STATUS_NOTE_OFF) | channel);
    input.midi.bytes[1]  = note.midi_note & MIDI_NOTE_MAX;
    input.midi.bytes[2]  = note.velocity & 0x7FU;
    input.midi.len       = 3U;
    if (!RouterTask_Post(&input)) {
        send_nack(transport, frame->seq, PROTO_ERROR_BUSY, 0U, "router queue full");
        return;
    }
    send_ack(transport, frame->seq);
}

static bool check_update_allowed(link_transport_t transport, uint16_t seq)
{
    char reason[ERROR_TEXT_MAX_BYTES] = "";
    if ((s_config.can_update != NULL) && !s_config.can_update(reason, sizeof(reason))) {
        send_nack(transport, seq, PROTO_ERROR_NOT_ALLOWED, 0U, reason);
        return false;
    }
    if (s_config.before_update != NULL) {
        s_config.before_update();
    }
    return true;
}

static ota_source_t ota_source_for(link_transport_t transport)
{
    return (transport == LINK_TRANSPORT_USB) ? OTA_SOURCE_USB : OTA_SOURCE_BLE;
}

static void reply_ota_result(link_transport_t transport, uint16_t seq, link_error_t error, uint32_t detail)
{
    if (error == PROTO_ERROR_NONE) {
        send_ack(transport, seq);
        return;
    }
    ota_status_t status;
    Ota_GetStatus(&status);
    send_nack(transport, seq, error, detail, status.message);
}

static void handle_ota_begin(link_transport_t transport, const link_frame_t *frame)
{
    link_ota_begin_body_t begin;
    if (frame->body_len != sizeof(begin)) {
        send_nack(transport, frame->seq, PROTO_ERROR_BAD_BODY, 0U, "need size and sha256");
        return;
    }
    if (!check_update_allowed(transport, frame->seq)) {
        return;
    }
    memcpy(&begin, frame->body, sizeof(begin));
    reply_ota_result(transport, frame->seq, Ota_Begin(ota_source_for(transport), begin.image_size_bytes, begin.image_sha256), 0U);
}

static void handle_ota_data(link_transport_t transport, const link_frame_t *frame)
{
    link_ota_data_header_t header;
    if (frame->body_len <= sizeof(header)) {
        send_nack(transport, frame->seq, PROTO_ERROR_BAD_BODY, 0U, "no data");
        return;
    }
    memcpy(&header, frame->body, sizeof(header));
    uint32_t     expected = 0U;
    (void)esp_task_wdt_reset(); /* a flash sector erase can take a while */
    link_error_t error    = Ota_Write(ota_source_for(transport),
                                   header.offset_bytes,
                                   &frame->body[sizeof(header)],
                                   frame->body_len - sizeof(header),
                                   &expected);
    reply_ota_result(transport, frame->seq, error, expected);
}

static void handle_ota_from_url(link_transport_t transport, const link_frame_t *frame)
{
    settings_t settings;
    AppState_GetSettings(&settings);
    char url[SETTINGS_OTA_URL_MAX_CHARS + 1U];
    if (frame->body_len > 0U) {
        size_t len = (frame->body_len < SETTINGS_OTA_URL_MAX_CHARS) ? frame->body_len : SETTINGS_OTA_URL_MAX_CHARS;
        memcpy(url, frame->body, len);
        url[len] = '\0';
    } else {
        (void)snprintf(url, sizeof(url), "%s", settings.ota_url);
    }
    if (!check_update_allowed(transport, frame->seq)) {
        return;
    }
    link_error_t error = Ota_StartFromUrl(url, settings.wifi_ssid, settings.wifi_password);
    if (error != PROTO_ERROR_NONE) {
        send_nack(transport, frame->seq, error, 0U, "need an https:// URL and WiFi settings, and no update running");
        return;
    }
    send_ack(transport, frame->seq);
}

static void handle_restart(link_transport_t transport, uint16_t seq, bool is_to_bootloader)
{
    send_ack(transport, seq);
    if (s_config.before_restart != NULL) {
        s_config.before_restart();
    }
    vTaskDelay(pdMS_TO_TICKS(RESTART_DELAY_MS));
    if (is_to_bootloader) {
        /* The ROM starts in download mode on the next boot, so the PC app
           can flash a rescue image even if the new firmware is broken. */
        REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
    }
    esp_restart();
}

static void handle_frame(link_transport_t transport, const link_frame_t *frame)
{
    if ((frame->type != PROTO_CMD_HELLO) && !s_has_session[transport]) {
        send_nack(transport, frame->seq, PROTO_ERROR_NOT_ALLOWED, 0U, "send HELLO first");
        return;
    }
    switch (frame->type) {
        case PROTO_CMD_HELLO:
            handle_hello(transport, frame->seq);
            break;
        case PROTO_CMD_GET_SETTINGS:
            send_settings(transport, frame->seq);
            break;
        case PROTO_CMD_SET_SETTINGS:
            handle_set_settings(transport, frame);
            break;
        case PROTO_CMD_PLAY_NOTE:
            handle_play_note(transport, frame);
            break;
        case PROTO_CMD_GET_STATS: {
            cJSON *root = cJSON_CreateObject();
            if (s_config.write_stats != NULL) {
                s_config.write_stats(root);
            }
            (void)cJSON_AddNumberToObject(root, "link_rx_dropped_bytes", s_dropped_rx_bytes);
            (void)cJSON_AddNumberToObject(root, "link_crc_errors", s_decoders[transport].crc_error_count);
            (void)cJSON_AddNumberToObject(root, "link_framing_errors", s_decoders[transport].framing_error_count);
            send_json(transport, PROTO_CMD_STATS, frame->seq, root);
            break;
        }
        case PROTO_CMD_WIFI_SET:
            handle_wifi_set(transport, frame);
            break;
        case PROTO_CMD_OTA_BEGIN:
            handle_ota_begin(transport, frame);
            break;
        case PROTO_CMD_OTA_DATA:
            handle_ota_data(transport, frame);
            break;
        case PROTO_CMD_OTA_END:
            reply_ota_result(transport, frame->seq, Ota_End(ota_source_for(transport)), 0U);
            break;
        case PROTO_CMD_OTA_ABORT:
            Ota_Abort(ota_source_for(transport));
            send_ack(transport, frame->seq);
            break;
        case PROTO_CMD_ALL_NOTES_OFF:
            if (s_config.all_notes_off != NULL) {
                s_config.all_notes_off();
            }
            send_ack(transport, frame->seq);
            break;
        case PROTO_CMD_OTA_FROM_URL:
            handle_ota_from_url(transport, frame);
            break;
        case PROTO_CMD_OTA_STATUS:
            send_json(transport, PROTO_CMD_OTA_STATUS, frame->seq, make_ota_status_json());
            break;
        case PROTO_CMD_REBOOT:
            handle_restart(transport, frame->seq, false);
            break;
        case PROTO_CMD_REBOOT_TO_BOOTLOADER:
            handle_restart(transport, frame->seq, true);
            break;
        default:
            send_nack(transport, frame->seq, PROTO_ERROR_UNKNOWN_COMMAND, frame->type, "unknown command");
            break;
    }
}

static bool read_transport(link_transport_t transport)
{
    uint8_t chunk[RX_CHUNK_BYTES];
    size_t  len = xStreamBufferReceive(s_rx[transport], chunk, sizeof(chunk), 0U);
    for (size_t i = 0U; i < len; i++) {
        link_frame_t frame;
        if (LinkProtocol_DecoderPush(&s_decoders[transport], chunk[i], &frame)) {
            handle_frame(transport, &frame);
        }
    }
    return len > 0U;
}

static bool any_session(void)
{
    for (uint32_t transport = 0U; transport < LINK_TRANSPORT_COUNT; transport++) {
        if (s_has_session[transport]) {
            return true;
        }
    }
    return false;
}

static bool send_pending_items(void)
{
    bool       did_work = false;
    key_item_t item;
    for (uint32_t sent = 0U; (sent < KEY_EVENTS_PER_LOOP) && (xQueueReceive(s_key_queue, &item, 0U) == pdTRUE); sent++) {
        link_key_event_body_t body = {
            .key_index  = item.event.key_index,
            .is_pressed = item.event.is_pressed ? 1U : 0U,
            .velocity   = item.event.velocity,
            .midi_note  = (item.midi_note >= 0) ? (uint8_t)item.midi_note : LINK_PROTOCOL_NO_NOTE,
        };
        send_to_sessions(PROTO_CMD_KEY_EVENT, (const uint8_t *)&body, sizeof(body));
        (void)esp_task_wdt_reset();
        did_work = true;
    }
    if (s_is_ota_status_pending) {
        s_is_ota_status_pending = false;
        cJSON *root             = make_ota_status_json();
        bool   is_printed       = cJSON_PrintPreallocated(root, s_json_text, (int)sizeof(s_json_text), false) != 0;
        cJSON_Delete(root);
        if (is_printed) {
            send_to_sessions(PROTO_CMD_OTA_STATUS, (const uint8_t *)s_json_text, strlen(s_json_text));
        }
        did_work = true;
    }
    for (uint32_t i = 0U; i < LOG_LINES_PER_LOOP; i++) {
        char   line[LOG_FORWARD_LINE_MAX_CHARS];
        size_t len = LogForward_TakeLine(line, sizeof(line));
        if (len == 0U) {
            break;
        }
        send_to_sessions(PROTO_CMD_LOG, (const uint8_t *)line, len);
        (void)esp_task_wdt_reset();
        did_work = true;
    }
    return did_work;
}

static void link_task(void *context)
{
    (void)context;
    (void)esp_task_wdt_add(NULL);
    for (;;) {
        bool did_work = false;
        for (uint32_t transport = 0U; transport < LINK_TRANSPORT_COUNT; transport++) {
            did_work = read_transport((link_transport_t)transport) || did_work;
        }
        if (any_session()) {
            did_work = send_pending_items() || did_work;
        } else {
            xQueueReset(s_key_queue); /* nobody to show them to */
        }
        (void)esp_task_wdt_reset();
        if (!did_work) {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(IDLE_WAIT_MS));
        }
    }
}

bool LinkService_Start(const link_service_config_t *config)
{
    s_config = *config;
    for (uint32_t transport = 0U; transport < LINK_TRANSPORT_COUNT; transport++) {
        LinkProtocol_DecoderInit(&s_decoders[transport]);
        s_rx[transport] = xStreamBufferCreate(RX_BUFFER_BYTES, 1U);
        if (s_rx[transport] == NULL) {
            return false;
        }
    }
    s_key_queue = xQueueCreate(KEY_QUEUE_LENGTH, sizeof(key_item_t));
    if (s_key_queue == NULL) {
        return false;
    }
    return xTaskCreatePinnedToCore(link_task, "link", LINK_TASK_STACK_BYTES, NULL, LINK_TASK_PRIORITY, &s_task, LINK_TASK_CORE) == pdPASS;
}

void LinkService_ReceiveBytes(link_transport_t transport, const uint8_t *bytes, size_t len)
{
    if ((transport >= LINK_TRANSPORT_COUNT) || (s_rx[transport] == NULL)) {
        return;
    }
    size_t taken = xStreamBufferSend(s_rx[transport], bytes, len, 0U);
    if (taken < len) {
        s_dropped_rx_bytes += (uint32_t)(len - taken); /* the PC's resend covers it */
    }
    (void)xTaskNotifyGive(s_task);
}

void LinkService_CloseSession(link_transport_t transport)
{
    if (transport >= LINK_TRANSPORT_COUNT) {
        return;
    }
    /* From a transport task: only clear the flag; the link task's next send
       failure or HELLO sorts out the rest. Abort an upload from this PC. */
    s_has_session[transport] = false;
    Ota_Abort(ota_source_for(transport));
    LogForward_SetEnabled(any_session());
}

void LinkService_PostKeyEvent(const key_event_t *event, int16_t midi_note)
{
    if ((s_key_queue == NULL) || !any_session()) {
        return;
    }
    key_item_t item = {.event = *event, .midi_note = midi_note};
    (void)xQueueSend(s_key_queue, &item, 0U);
    (void)xTaskNotifyGive(s_task);
}

void LinkService_PostOtaStatus(void)
{
    s_is_ota_status_pending = true;
    if (s_task != NULL) {
        (void)xTaskNotifyGive(s_task);
    }
}

bool LinkService_HasSession(link_transport_t transport)
{
    return (transport < LINK_TRANSPORT_COUNT) && s_has_session[transport];
}
