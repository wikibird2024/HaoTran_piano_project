#include "link_ble.h"

#include "ble_midi_packet.h"

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include <string.h>

#define CONNECTIONS_MAX       2U
#define NO_CONNECTION         BLE_HS_CONN_HANDLE_NONE
#define ATT_HEADER_BYTES      3U
#define WRITE_BUFFER_BYTES    512U
#define MIDI_PACKET_MAX_BYTES 64U
#define MIDI_IN_MESSAGES_MAX  16U
#define NOTIFY_RETRY_MS       2U
#define NOTIFY_WAIT_MS        100U
#define PASSKEY_RANGE         1000000U /* 6 digits */
#define US_PER_MS             1000U
#define MIDI_QUEUE_LENGTH     128U
#define MIDI_TASK_STACK_BYTES 4096U
#define MIDI_TASK_PRIORITY    4U /* below the router: BLE may wait, notes for USB and sound may not */
#define MIDI_BATCH_MAX        16U

void ble_store_config_init(void); /* from NimBLE's store/config, no public header */

static const char *TAG = "link_ble";

/* UUIDs are written least significant byte first, as NimBLE wants them. */
/* 03B80E5A-EDE8-4B33-A751-6CE34EC4C700: BLE MIDI service */
static const ble_uuid128_t s_midi_service_uuid =
    BLE_UUID128_INIT(0x00, 0xC7, 0xC4, 0x4E, 0xE3, 0x6C, 0x51, 0xA7, 0x33, 0x4B, 0xE8, 0xED, 0x5A, 0x0E, 0xB8, 0x03);
/* 7772E5DB-3868-4112-A1A9-F2669D106BF3: BLE MIDI data */
static const ble_uuid128_t s_midi_data_uuid =
    BLE_UUID128_INIT(0xF3, 0x6B, 0x10, 0x9D, 0x66, 0xF2, 0xA9, 0xA1, 0x12, 0x41, 0x68, 0x38, 0xDB, 0xE5, 0x72, 0x77);
/* 6E2A0001-5049-414E-4F36-342D4C494E4B: Piano64 link service (+0002 rx, +0003 tx) */
static const ble_uuid128_t s_link_service_uuid =
    BLE_UUID128_INIT(0x4B, 0x4E, 0x49, 0x4C, 0x2D, 0x34, 0x36, 0x4F, 0x4E, 0x41, 0x49, 0x50, 0x01, 0x00, 0x2A, 0x6E);
static const ble_uuid128_t s_link_rx_uuid =
    BLE_UUID128_INIT(0x4B, 0x4E, 0x49, 0x4C, 0x2D, 0x34, 0x36, 0x4F, 0x4E, 0x41, 0x49, 0x50, 0x02, 0x00, 0x2A, 0x6E);
static const ble_uuid128_t s_link_tx_uuid =
    BLE_UUID128_INIT(0x4B, 0x4E, 0x49, 0x4C, 0x2D, 0x34, 0x36, 0x4F, 0x4E, 0x41, 0x49, 0x50, 0x03, 0x00, 0x2A, 0x6E);

typedef struct {
    uint16_t conn_handle;
    bool     is_midi_subscribed;
} connection_t;

static link_ble_config_t s_config;
static uint8_t           s_own_address_type;
static uint16_t          s_midi_value_handle;
static uint16_t          s_link_tx_value_handle;

/* Written by the NimBLE host task; read by sender tasks through s_lock. */
static portMUX_TYPE  s_lock = portMUX_INITIALIZER_UNLOCKED;
static connection_t  s_connections[CONNECTIONS_MAX];
static uint16_t      s_link_conn_handle = NO_CONNECTION; /* the one PC that opened the link */
static QueueHandle_t s_midi_queue;     /* router -> BLE MIDI task; the router never waits */
static volatile uint32_t s_midi_dropped_count;

static void start_advertising(void);
static void midi_task(void *context);

static int read_write_buffer(struct os_mbuf *buffer, uint8_t *bytes, uint16_t *len)
{
    uint16_t total = OS_MBUF_PKTLEN(buffer);
    if (total > WRITE_BUFFER_BYTES) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    return (ble_hs_mbuf_to_flat(buffer, bytes, WRITE_BUFFER_BYTES, len) == 0) ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static int on_midi_access(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *context, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;
    if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return 0; /* the spec says a read gives an empty value */
    }
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    uint8_t  packet[WRITE_BUFFER_BYTES];
    uint16_t len    = 0U;
    int      result = read_write_buffer(context->om, packet, &len);
    if (result != 0) {
        return result;
    }
    midi_message_t messages[MIDI_IN_MESSAGES_MAX];
    size_t         count = BleMidi_DecodePacket(packet, len, messages, MIDI_IN_MESSAGES_MAX);
    for (size_t i = 0U; (i < count) && (s_config.on_midi_in != NULL); i++) {
        s_config.on_midi_in(&messages[i]);
    }
    return 0;
}

static int on_link_access(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *context, void *arg)
{
    (void)attr_handle;
    (void)arg;
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    uint16_t link_conn = NO_CONNECTION;
    portENTER_CRITICAL(&s_lock);
    link_conn = s_link_conn_handle;
    portEXIT_CRITICAL(&s_lock);
    if (conn_handle != link_conn) {
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED; /* subscribe to tx first; one PC at a time */
    }
    uint8_t  bytes[WRITE_BUFFER_BYTES];
    uint16_t len    = 0U;
    int      result = read_write_buffer(context->om, bytes, &len);
    if ((result == 0) && (s_config.on_link_bytes != NULL)) {
        s_config.on_link_bytes(bytes, len);
    }
    return result;
}

static const struct ble_gatt_svc_def s_services[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = &s_midi_service_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid       = &s_midi_data_uuid.u,
                .access_cb  = on_midi_access,
                .flags      = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_midi_value_handle,
            },
            {0},
        },
    },
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = &s_link_service_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid      = &s_link_rx_uuid.u,
                .access_cb = on_link_access,
                .flags     = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC |
                         BLE_GATT_CHR_F_WRITE_AUTHEN,
            },
            {
                .uuid       = &s_link_tx_uuid.u,
                .access_cb  = on_link_access,
                .flags      = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN,
                .val_handle = &s_link_tx_value_handle,
            },
            {0},
        },
    },
    {0},
};

static connection_t *find_connection(uint16_t conn_handle)
{
    for (uint32_t i = 0U; i < CONNECTIONS_MAX; i++) {
        if (s_connections[i].conn_handle == conn_handle) {
            return &s_connections[i];
        }
    }
    return NULL;
}

static void forget_connection(uint16_t conn_handle)
{
    bool was_link = false;
    portENTER_CRITICAL(&s_lock);
    connection_t *connection = find_connection(conn_handle);
    if (connection != NULL) {
        connection->conn_handle        = NO_CONNECTION;
        connection->is_midi_subscribed = false;
    }
    if (s_link_conn_handle == conn_handle) {
        s_link_conn_handle = NO_CONNECTION;
        was_link           = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (was_link && (s_config.on_link_closed != NULL)) {
        s_config.on_link_closed();
    }
}

static bool is_authenticated(uint16_t conn_handle)
{
    struct ble_gap_conn_desc description;
    return (ble_gap_conn_find(conn_handle, &description) == 0) && (description.sec_state.authenticated != 0U);
}

static void handle_subscribe(const struct ble_gap_event *event)
{
    uint16_t conn_handle = event->subscribe.conn_handle;
    bool     is_on       = event->subscribe.cur_notify != 0U;
    bool     was_link    = false;

    if ((event->subscribe.attr_handle == s_link_tx_value_handle) && is_on && !is_authenticated(conn_handle)) {
        /* Logs and key events only go to a paired PC: start pairing; the PC
           subscribes again once the code is typed. */
        (void)ble_gap_security_initiate(conn_handle);
        return;
    }

    portENTER_CRITICAL(&s_lock);
    if (event->subscribe.attr_handle == s_midi_value_handle) {
        connection_t *connection = find_connection(conn_handle);
        if (connection != NULL) {
            connection->is_midi_subscribed = is_on;
        }
    } else if (event->subscribe.attr_handle == s_link_tx_value_handle) {
        if (is_on && (s_link_conn_handle == NO_CONNECTION)) {
            s_link_conn_handle = conn_handle;
        } else if (!is_on && (s_link_conn_handle == conn_handle)) {
            s_link_conn_handle = NO_CONNECTION;
            was_link           = true;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (was_link && (s_config.on_link_closed != NULL)) {
        s_config.on_link_closed();
    }
}

static void handle_passkey(const struct ble_gap_event *event)
{
    if (event->passkey.params.action != BLE_SM_IOACT_DISP) {
        return; /* we only show a code; the PC types it */
    }
    struct ble_sm_io passkey = {.action = BLE_SM_IOACT_DISP, .passkey = esp_random() % PASSKEY_RANGE};
    if (s_config.on_passkey != NULL) {
        s_config.on_passkey(passkey.passkey);
    }
    ESP_LOGI(TAG, "pairing: code is on the screen");
    (void)ble_sm_inject_io(event->passkey.conn_handle, &passkey);
}

static int on_gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                portENTER_CRITICAL(&s_lock);
                connection_t *slot = find_connection(NO_CONNECTION);
                if (slot != NULL) {
                    slot->conn_handle        = event->connect.conn_handle;
                    slot->is_midi_subscribed = false;
                }
                portEXIT_CRITICAL(&s_lock);
                if (slot == NULL) {
                    (void)ble_gap_terminate(event->connect.conn_handle, BLE_ERR_CONN_LIMIT);
                }
                ESP_LOGI(TAG, "connected");
            }
            start_advertising(); /* stays visible while a slot is free */
            break;

        case BLE_GAP_EVENT_DISCONNECT:
            forget_connection(event->disconnect.conn.conn_handle);
            ESP_LOGI(TAG, "disconnected");
            start_advertising();
            break;

        case BLE_GAP_EVENT_ADV_COMPLETE:
            start_advertising();
            break;

        case BLE_GAP_EVENT_SUBSCRIBE:
            handle_subscribe(event);
            break;

        case BLE_GAP_EVENT_PASSKEY_ACTION:
            handle_passkey(event);
            break;

        case BLE_GAP_EVENT_ENC_CHANGE:
            if (s_config.on_passkey != NULL) {
                s_config.on_passkey(0U); /* pairing over: hide the code */
            }
            break;

        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            /* The PC forgot us: drop the old bond and pair again. */
            struct ble_gap_conn_desc description;
            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &description) == 0) {
                (void)ble_store_util_delete_peer(&description.peer_id_addr);
            }
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }

        default:
            break;
    }
    return 0;
}

static void start_advertising(void)
{
    uint32_t free_slots = 0U;
    portENTER_CRITICAL(&s_lock);
    for (uint32_t i = 0U; i < CONNECTIONS_MAX; i++) {
        if (s_connections[i].conn_handle == NO_CONNECTION) {
            free_slots++;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if ((free_slots == 0U) || ble_gap_adv_active()) {
        return;
    }

    /* MIDI service UUID in the advert (synth apps filter on it), name in
       the scan response (a long name would not fit next to the UUID). */
    struct ble_hs_adv_fields fields = {0};
    fields.flags                    = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128                 = &s_midi_service_uuid;
    fields.num_uuids128             = 1;
    fields.uuids128_is_complete     = 0;
    if (ble_gap_adv_set_fields(&fields) != 0) {
        ESP_LOGE(TAG, "advert data too long");
        return;
    }
    struct ble_hs_adv_fields response = {0};
    const char              *name     = ble_svc_gap_device_name();
    response.name                     = (const uint8_t *)name;
    response.name_len                 = (uint8_t)strlen(name);
    response.name_is_complete         = 1;
    (void)ble_gap_adv_rsp_set_fields(&response);

    struct ble_gap_adv_params params = {0};
    params.conn_mode                 = BLE_GAP_CONN_MODE_UND;
    params.disc_mode                 = BLE_GAP_DISC_MODE_GEN;
    if (ble_gap_adv_start(s_own_address_type, NULL, BLE_HS_FOREVER, &params, on_gap_event, NULL) != 0) {
        ESP_LOGW(TAG, "advertising did not start");
    }
}

static void on_sync(void)
{
    (void)ble_hs_util_ensure_addr(0);
    (void)ble_hs_id_infer_auto(0, &s_own_address_type);
    start_advertising();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "BLE host reset, reason %d", reason);
}

static void host_task(void *context)
{
    (void)context;
    nimble_port_run(); /* returns only after nimble_port_stop() */
    nimble_port_freertos_deinit();
}

/* Sends bytes as notifications of one characteristic, in pieces that fit
   the connection's MTU. Waits briefly when the stack is out of buffers. */
static bool notify_in_pieces(uint16_t conn_handle, uint16_t value_handle, const uint8_t *bytes, size_t len)
{
    size_t   piece_max = (size_t)ble_att_mtu(conn_handle);
    uint32_t waited_ms = 0U;
    piece_max          = (piece_max > ATT_HEADER_BYTES) ? (piece_max - ATT_HEADER_BYTES) : 20U;

    size_t sent = 0U;
    while (sent < len) {
        size_t          piece  = ((len - sent) < piece_max) ? (len - sent) : piece_max;
        struct os_mbuf *buffer = ble_hs_mbuf_from_flat(&bytes[sent], (uint16_t)piece);
        if ((buffer != NULL) && (ble_gattc_notify_custom(conn_handle, value_handle, buffer) == 0)) {
            sent += piece;
            continue;
        }
        if (waited_ms >= NOTIFY_WAIT_MS) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(NOTIFY_RETRY_MS));
        waited_ms += NOTIFY_RETRY_MS;
    }
    return true;
}

bool LinkBle_Start(const link_ble_config_t *config)
{
    s_config = *config;
    for (uint32_t i = 0U; i < CONNECTIONS_MAX; i++) {
        s_connections[i].conn_handle = NO_CONNECTION;
    }
    s_midi_queue = xQueueCreate(MIDI_QUEUE_LENGTH, sizeof(midi_message_t));
    if ((s_midi_queue == NULL) ||
        (xTaskCreate(midi_task, "ble_midi_tx", MIDI_TASK_STACK_BYTES, NULL, MIDI_TASK_PRIORITY, NULL) != pdPASS)) {
        return false;
    }
    if (nimble_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "NimBLE init failed");
        return false;
    }
    ble_hs_cfg.reset_cb         = on_reset;
    ble_hs_cfg.sync_cb          = on_sync;
    ble_hs_cfg.store_status_cb  = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap        = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding       = 1;
    ble_hs_cfg.sm_mitm          = 1;
    ble_hs_cfg.sm_sc            = 1;
    ble_hs_cfg.sm_our_key_dist  = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    if ((ble_gatts_count_cfg(s_services) != 0) || (ble_gatts_add_svcs(s_services) != 0)) {
        ESP_LOGE(TAG, "GATT table rejected");
        return false;
    }
    (void)ble_svc_gap_device_name_set(config->device_name);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
    ESP_LOGI(TAG, "BLE started as \"%s\"", config->device_name);
    return true;
}

static bool any_midi_subscriber(void)
{
    bool has_subscriber = false;
    portENTER_CRITICAL(&s_lock);
    for (uint32_t i = 0U; i < CONNECTIONS_MAX; i++) {
        has_subscriber = has_subscriber || ((s_connections[i].conn_handle != NO_CONNECTION) && s_connections[i].is_midi_subscribed);
    }
    portEXIT_CRITICAL(&s_lock);
    return has_subscriber;
}

/* Sends a batch to every subscriber, one BLE MIDI packet per notification:
   a packet cut by the MTU would lose its header and garble the notes. */
static void send_batch(const midi_message_t *messages, size_t count)
{
    uint16_t targets[CONNECTIONS_MAX];
    uint32_t target_count = 0U;
    portENTER_CRITICAL(&s_lock);
    for (uint32_t i = 0U; i < CONNECTIONS_MAX; i++) {
        if ((s_connections[i].conn_handle != NO_CONNECTION) && s_connections[i].is_midi_subscribed) {
            targets[target_count] = s_connections[i].conn_handle;
            target_count++;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    uint16_t timestamp_ms = (uint16_t)((esp_timer_get_time() / US_PER_MS) & BLE_MIDI_TIMESTAMP_MASK);
    for (uint32_t i = 0U; i < target_count; i++) {
        size_t mtu_payload = (size_t)ble_att_mtu(targets[i]);
        mtu_payload        = (mtu_payload > ATT_HEADER_BYTES) ? (mtu_payload - ATT_HEADER_BYTES) : 20U;
        size_t packet_max  = (mtu_payload < MIDI_PACKET_MAX_BYTES) ? mtu_payload : MIDI_PACKET_MAX_BYTES;
        size_t done        = 0U;
        while (done < count) {
            uint8_t packet[MIDI_PACKET_MAX_BYTES];
            size_t  packed = 0U;
            size_t  len    = BleMidi_EncodePacket(&messages[done], count - done, timestamp_ms, packet, packet_max, &packed);
            if ((packed == 0U) || !notify_in_pieces(targets[i], s_midi_value_handle, packet, len)) {
                break; /* this client is gone or too slow; the others still get theirs */
            }
            done += packed;
        }
    }
}

static void midi_task(void *context)
{
    (void)context;
    for (;;) {
        midi_message_t batch[MIDI_BATCH_MAX];
        if (xQueueReceive(s_midi_queue, &batch[0], portMAX_DELAY) != pdTRUE) {
            continue;
        }
        size_t count = 1U;
        while ((count < MIDI_BATCH_MAX) && (xQueueReceive(s_midi_queue, &batch[count], 0U) == pdTRUE)) {
            count++;
        }
        send_batch(batch, count);
    }
}

bool LinkBle_SendMidi(const midi_message_t *messages, size_t count)
{
    if ((s_midi_queue == NULL) || !any_midi_subscriber()) {
        return false;
    }
    bool is_queued = true;
    for (size_t i = 0U; i < count; i++) {
        if (xQueueSend(s_midi_queue, &messages[i], 0U) != pdTRUE) {
            s_midi_dropped_count++;
            is_queued = false;
        }
    }
    return is_queued;
}

uint32_t LinkBle_GetDroppedMidiCount(void)
{
    return s_midi_dropped_count;
}

bool LinkBle_SendLinkBytes(const uint8_t *bytes, size_t len)
{
    portENTER_CRITICAL(&s_lock);
    uint16_t link_conn = s_link_conn_handle;
    portEXIT_CRITICAL(&s_lock);
    if (link_conn == NO_CONNECTION) {
        return false;
    }
    return notify_in_pieces(link_conn, s_link_tx_value_handle, bytes, len);
}

uint8_t LinkBle_GetConnectionCount(void)
{
    uint8_t count = 0U;
    portENTER_CRITICAL(&s_lock);
    for (uint32_t i = 0U; i < CONNECTIONS_MAX; i++) {
        if (s_connections[i].conn_handle != NO_CONNECTION) {
            count++;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return count;
}

bool LinkBle_IsLinkOpen(void)
{
    portENTER_CRITICAL(&s_lock);
    bool is_open = s_link_conn_handle != NO_CONNECTION;
    portEXIT_CRITICAL(&s_lock);
    return is_open;
}
