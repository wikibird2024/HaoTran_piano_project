#include "link_usb.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"

#include <string.h>

#define USB_VENDOR_ID          0x303AU /* Espressif */
#define USB_PRODUCT_ID         0x8164U /* ⚪ test PID; get a real one before selling anything */
#define USB_DEVICE_VERSION     0x0100U
#define USB_POWER_MA           100U
#define MIDI_CABLE             0U
#define MIDI_RX_TASK_STACK     3072U
#define MIDI_RX_TASK_PRIORITY  5U
#define MIDI_RX_POLL_MS        2U
#define USB_LOCK_WAIT_MS       5U
#define CDC_FLUSH_WAIT_TICKS   0U
#define SERIAL_WRITE_WAIT_MS   20U
#define CDC_READ_CHUNK_BYTES   64U
#define MIDI_PACKET_BYTES      4U
#define EP_CDC_NOTIFY          0x81U
#define EP_CDC_DATA_OUT        0x02U
#define EP_CDC_DATA_IN         0x82U
#define EP_MIDI_OUT            0x03U
#define EP_MIDI_IN             0x83U
#define EP_CDC_NOTIFY_SIZE     8U
#define EP_BULK_SIZE           64U

enum {
    INTERFACE_CDC = 0,
    INTERFACE_CDC_DATA,
    INTERFACE_MIDI,
    INTERFACE_MIDI_STREAMING,
    INTERFACE_COUNT
};

enum {
    STRING_LANGUAGE = 0,
    STRING_MANUFACTURER,
    STRING_PRODUCT,
    STRING_SERIAL,
    STRING_CDC,
    STRING_MIDI,
    STRING_COUNT
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MIDI_DESC_LEN)

static const char *TAG = "link_usb";

static link_usb_config_t s_config;
/* Our own writers per USB class; TinyUSB guards each class FIFO itself, so
   a long serial write never delays a MIDI note. */
static SemaphoreHandle_t s_midi_lock;
static SemaphoreHandle_t s_serial_lock;
static volatile bool     s_is_serial_open;

static const tusb_desc_device_t s_device_descriptor = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = TUSB_CLASS_MISC, /* composite with an IAD for CDC */
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VENDOR_ID,
    .idProduct          = USB_PRODUCT_ID,
    .bcdDevice          = USB_DEVICE_VERSION,
    .iManufacturer      = STRING_MANUFACTURER,
    .iProduct           = STRING_PRODUCT,
    .iSerialNumber      = STRING_SERIAL,
    .bNumConfigurations = 1,
};

static const uint8_t s_config_descriptor[] = {
    TUD_CONFIG_DESCRIPTOR(1, INTERFACE_COUNT, 0, CONFIG_TOTAL_LEN, 0, USB_POWER_MA),
    TUD_CDC_DESCRIPTOR(INTERFACE_CDC, STRING_CDC, EP_CDC_NOTIFY, EP_CDC_NOTIFY_SIZE, EP_CDC_DATA_OUT, EP_CDC_DATA_IN, EP_BULK_SIZE),
    TUD_MIDI_DESCRIPTOR(INTERFACE_MIDI, STRING_MIDI, EP_MIDI_OUT, EP_MIDI_IN, EP_BULK_SIZE),
};

static const char *s_strings[STRING_COUNT] = {
    [STRING_LANGUAGE]     = (const char[]){0x09, 0x04}, /* English */
    [STRING_MANUFACTURER] = "Hao Tran",
    [STRING_PRODUCT]      = "Piano64",
    [STRING_SERIAL]       = "000000",
    [STRING_CDC]          = "Piano64 link",
    [STRING_MIDI]         = "Piano64",
};

static bool lock_midi(void)
{
    return xSemaphoreTake(s_midi_lock, pdMS_TO_TICKS(USB_LOCK_WAIT_MS)) == pdTRUE;
}

static void unlock_midi(void)
{
    (void)xSemaphoreGive(s_midi_lock);
}

static void on_cdc_rx(int interface, cdcacm_event_t *event)
{
    (void)event;
    uint8_t bytes[CDC_READ_CHUNK_BYTES];
    size_t  len = 0U;
    while ((tinyusb_cdcacm_read((tinyusb_cdcacm_itf_t)interface, bytes, sizeof(bytes), &len) == ESP_OK) && (len > 0U)) {
        if (s_config.on_link_bytes != NULL) {
            s_config.on_link_bytes(bytes, len);
        }
    }
}

static void on_cdc_line_state(int interface, cdcacm_event_t *event)
{
    (void)interface;
    bool is_open = event->line_state_changed_data.dtr;
    if (is_open != s_is_serial_open) {
        s_is_serial_open = is_open;
        if (s_config.on_serial_open_change != NULL) {
            s_config.on_serial_open_change(is_open);
        }
    }
}

/* MIDI from the PC (a DAW playing the piano's own sound). It must be read
   even when unused, or the PC side blocks. */
static void midi_rx_task(void *context)
{
    (void)context;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(MIDI_RX_POLL_MS));
        uint8_t packet[MIDI_PACKET_BYTES];
        for (;;) {
            bool has_packet = false;
            if (lock_midi()) {
                has_packet = tud_midi_available() && tud_midi_packet_read(packet);
                unlock_midi();
            }
            if (!has_packet) {
                break;
            }
            /* packet[0] = cable + code index; bytes 1..3 = the MIDI message */
            midi_message_t message = {.bytes = {packet[1], packet[2], packet[3]}, .len = 3U};
            uint8_t        type    = packet[1] & 0xF0U;
            if ((type == MIDI_STATUS_PROGRAM_CHANGE) || (type == 0xD0U)) {
                message.len = 2U;
            }
            if ((type >= MIDI_STATUS_NOTE_OFF) && (type < 0xF0U) && (s_config.on_midi_in != NULL)) {
                s_config.on_midi_in(&message);
            }
        }
    }
}

bool LinkUsb_Start(const link_usb_config_t *config)
{
    s_config   = *config;
    s_midi_lock   = xSemaphoreCreateMutex();
    s_serial_lock = xSemaphoreCreateMutex();
    if ((s_midi_lock == NULL) || (s_serial_lock == NULL)) {
        return false;
    }
    if (config->serial_number != NULL) {
        s_strings[STRING_SERIAL] = config->serial_number;
    }

    tinyusb_config_t usb_config = {
        .device_descriptor        = &s_device_descriptor,
        .string_descriptor        = s_strings,
        .string_descriptor_count  = STRING_COUNT,
        .external_phy             = false,
        .configuration_descriptor = s_config_descriptor,
    };
    if (tinyusb_driver_install(&usb_config) != ESP_OK) {
        ESP_LOGE(TAG, "USB driver install failed");
        return false;
    }

    tinyusb_config_cdcacm_t cdc_config = {
        .usb_dev                      = TINYUSB_USBDEV_0,
        .cdc_port                     = TINYUSB_CDC_ACM_0,
        .callback_rx                  = on_cdc_rx,
        .callback_rx_wanted_char      = NULL,
        .callback_line_state_changed  = on_cdc_line_state,
        .callback_line_coding_changed = NULL,
    };
    if (tusb_cdc_acm_init(&cdc_config) != ESP_OK) {
        ESP_LOGE(TAG, "CDC init failed");
        return false;
    }
    if (xTaskCreate(midi_rx_task, "usb_midi_rx", MIDI_RX_TASK_STACK, NULL, MIDI_RX_TASK_PRIORITY, NULL) != pdPASS) {
        return false;
    }
    ESP_LOGI(TAG, "USB MIDI + serial started");
    return true;
}

bool LinkUsb_SendMidi(const midi_message_t *messages, size_t count)
{
    if (!lock_midi()) {
        return false;
    }
    bool is_sent = tud_midi_mounted();
    for (size_t i = 0U; is_sent && (i < count); i++) {
        is_sent = tud_midi_stream_write(MIDI_CABLE, messages[i].bytes, messages[i].len) == messages[i].len;
    }
    unlock_midi();
    return is_sent;
}

bool LinkUsb_SendLinkBytes(const uint8_t *bytes, size_t len)
{
    /* Cable pulled: no DTR drop comes, but the device is no longer mounted. */
    if (!s_is_serial_open || !tud_mounted()) {
        return false;
    }
    if (xSemaphoreTake(s_serial_lock, pdMS_TO_TICKS(SERIAL_WRITE_WAIT_MS)) != pdTRUE) {
        return false;
    }
    /* The TX buffer can be full while the PC is slow to read: retry for a
       short, bounded time instead of cutting a frame in half. */
    TickType_t start   = xTaskGetTickCount();
    size_t     written = 0U;
    while (written < len) {
        written += tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, &bytes[written], len - written);
        (void)tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, CDC_FLUSH_WAIT_TICKS);
        if ((written < len) && ((xTaskGetTickCount() - start) >= pdMS_TO_TICKS(SERIAL_WRITE_WAIT_MS))) {
            break;
        }
        if (written < len) {
            vTaskDelay(1);
        }
    }
    (void)xSemaphoreGive(s_serial_lock);
    return written == len;
}

bool LinkUsb_IsMidiMounted(void)
{
    bool is_mounted = false;
    if (lock_midi()) {
        is_mounted = tud_midi_mounted();
        unlock_midi();
    }
    return is_mounted;
}

bool LinkUsb_IsSerialOpen(void)
{
    return s_is_serial_open;
}
