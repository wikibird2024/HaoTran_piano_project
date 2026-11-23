#include "app_state.h"
#include "link_service.h"
#include "log_forward.h"
#include "router_task.h"

#include "key_matrix.h"
#include "link_ble.h"
#include "link_usb.h"
#include "ota_update.h"
#include "power_monitor.h"
#include "settings.h"
#include "sound_engine.h"
#include "ui.h"

#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_sleep.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SERIAL_TEXT_BYTES     13U /* 12 hex digits + end zero */
#define STATUS_PERIOD_MS      500U
#define US_PER_MS             1000U
#define GPIO_LIST_MAX_CHARS   80U
#define DECIMAL_BASE          10
#define MUST_POST_WAIT_MS     100U /* all notes off and config must not be lost */
#define GPIO_COUNT_MAX        49U

static const char *TAG = "main";

static char s_serial_text[SERIAL_TEXT_BYTES];

/* ---- outputs of the router ------------------------------------------- */

static void send_midi_usb(const midi_message_t *messages, size_t count)
{
    (void)LinkUsb_SendMidi(messages, count);
}

static void send_midi_ble(const midi_message_t *messages, size_t count)
{
    (void)LinkBle_SendMidi(messages, count);
}

static void send_midi_sound(const midi_message_t *messages, size_t count)
{
    for (size_t i = 0U; i < count; i++) {
        SoundEngine_HandleMidi(&messages[i]);
    }
}

static void watch_key(const key_event_t *event, int16_t midi_note)
{
    LinkService_PostKeyEvent(event, midi_note);
    Ui_ShowKey(event->key_index, event->is_pressed, event->velocity);
}

/* ---- inputs of the router (from other tasks; never block) ------------- */

static void post_key_event(const key_event_t *event)
{
    router_input_t input = {.type = ROUTER_INPUT_KEY, .key = *event};
    (void)RouterTask_Post(&input);
}

static void post_pedal(bool is_pressed)
{
    router_input_t input = {.type = ROUTER_INPUT_PEDAL, .is_pedal_pressed = is_pressed};
    (void)RouterTask_Post(&input);
}

/* MIDI from a DAW or a phone plays the built-in sound directly: it never
   takes room in the router queue that the keybed needs. */
static void play_midi_in(const midi_message_t *message)
{
    SoundEngine_HandleMidi(message);
}

static void post_all_notes_off(void)
{
    router_input_t input = {.type = ROUTER_INPUT_ALL_NOTES_OFF};
    if (!RouterTask_PostWait(&input, MUST_POST_WAIT_MS)) {
        ESP_LOGE(TAG, "all notes off could not reach the router");
    }
    SoundEngine_AllNotesOff();
}

/* ---- transports -> link service ---------------------------------------- */

static void on_usb_link_bytes(const uint8_t *bytes, size_t len)
{
    LinkService_ReceiveBytes(LINK_TRANSPORT_USB, bytes, len);
}

static void on_usb_serial_open_change(bool is_open)
{
    if (!is_open) {
        LinkService_CloseSession(LINK_TRANSPORT_USB);
    }
}

static void on_ble_link_bytes(const uint8_t *bytes, size_t len)
{
    LinkService_ReceiveBytes(LINK_TRANSPORT_BLE, bytes, len);
}

static void on_ble_link_closed(void)
{
    LinkService_CloseSession(LINK_TRANSPORT_BLE);
}

static void on_ble_passkey(uint32_t passkey)
{
    Ui_ShowPasskey(passkey);
}

/* ---- settings -> modules ------------------------------------------------ */

static void apply_settings(const settings_t *settings)
{
    key_logic_config_t logic;
    AppState_ToKeyLogicConfig(settings, &logic);
    KeyMatrix_SetLogicConfig(&logic);

    router_input_t input = {.type = ROUTER_INPUT_CONFIG};
    AppState_ToRouterConfig(settings, &input.config);
    if (!RouterTask_PostWait(&input, MUST_POST_WAIT_MS)) {
        ESP_LOGE(TAG, "new note settings could not reach the router");
    }

    SoundEngine_SetVolume(settings->volume_percent, settings->volume_max_percent);
    SoundEngine_SetPatch(settings->sound_patch);
    PowerMonitor_SetBatteryType((power_battery_type_t)settings->battery_type);
    Ui_SetBrightness(settings->screen_brightness_percent);
}

/* ---- power ---------------------------------------------------------------- */

static void on_power_change(const power_status_t *status)
{
    if (status->level == POWER_LEVEL_EMPTY) {
        /* Battery at its safe floor: stop sound, then sleep. Deep sleep
           draws almost nothing; plugging in DC and pressing reset wakes it. */
        ESP_LOGE(TAG, "battery empty: shutting down to protect it");
        post_all_notes_off();
        SoundEngine_SetAmpEnabled(false);
        Ui_SetBrightness(0U);
        Ui_ShowMessage("Battery empty - plug in power");
        vTaskDelay(pdMS_TO_TICKS(3000U));
        /* Keep the amp off through deep sleep: a floating SD pin would
           switch it on and drain the battery further. */
        if (CONFIG_PIANO_AMP_ENABLE_GPIO >= 0) {
            (void)gpio_hold_en((gpio_num_t)CONFIG_PIANO_AMP_ENABLE_GPIO);
            gpio_deep_sleep_hold_en();
        }
        esp_deep_sleep_start();
    }
}

/* ---- link service hooks --------------------------------------------------- */

static void write_device_info(cJSON *root)
{
    settings_t settings;
    AppState_GetSettings(&settings);
    const esp_app_desc_t  *app       = esp_app_get_description();
    const esp_partition_t *partition = esp_ota_get_running_partition();
    (void)cJSON_AddStringToObject(root, "name", settings.ble_name);
    (void)cJSON_AddStringToObject(root, "firmware", app->version);
    (void)cJSON_AddStringToObject(root, "idf", esp_get_idf_version());
    (void)cJSON_AddStringToObject(root, "chip", "esp32s3");
    (void)cJSON_AddStringToObject(root, "serial", s_serial_text);
    (void)cJSON_AddNumberToObject(root, "keys", KEY_LOGIC_KEY_COUNT);
    (void)cJSON_AddStringToObject(root, "partition", (partition != NULL) ? partition->label : "?");
    (void)cJSON_AddBoolToObject(root, "is_pending_verify", Ota_IsPendingVerify());
}

static void write_stats(cJSON *root)
{
    key_matrix_stats_t scan;
    router_stats_t     router;
    power_status_t     power;
    sound_stats_t      sound;
    KeyMatrix_GetStats(&scan);
    RouterTask_GetStats(&router);
    PowerMonitor_GetStatus(&power);
    SoundEngine_GetStats(&sound);

    (void)cJSON_AddNumberToObject(root, "uptime_ms", (double)(esp_timer_get_time() / US_PER_MS));
    (void)cJSON_AddNumberToObject(root, "heap_free_bytes", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    (void)cJSON_AddNumberToObject(root, "psram_free_bytes", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    (void)cJSON_AddNumberToObject(root, "scan_count", scan.scan_count);
    (void)cJSON_AddNumberToObject(root, "scan_period_us", CONFIG_PIANO_SCAN_PERIOD_US);
    (void)cJSON_AddNumberToObject(root, "scan_last_us", scan.last_scan_us);
    (void)cJSON_AddNumberToObject(root, "scan_max_us", scan.max_scan_us);
    (void)cJSON_AddNumberToObject(root, "scan_late_count", scan.late_scan_count);
    (void)cJSON_AddNumberToObject(root, "router_inputs", router.input_count);
    (void)cJSON_AddNumberToObject(root, "router_dropped", router.dropped_input_count);
    (void)cJSON_AddNumberToObject(root, "stuck_notes_ended", router.stuck_note_count);
    (void)cJSON_AddNumberToObject(root, "ble_midi_dropped", LinkBle_GetDroppedMidiCount());
    (void)cJSON_AddNumberToObject(root, "midi_messages", router.message_count);
    (void)cJSON_AddBoolToObject(root, "usb_midi_mounted", LinkUsb_IsMidiMounted());
    (void)cJSON_AddNumberToObject(root, "ble_connections", LinkBle_GetConnectionCount());
    (void)cJSON_AddStringToObject(root, "power_source", PowerMonitor_SourceName(power.source));
    (void)cJSON_AddStringToObject(root, "power_level", PowerMonitor_LevelName(power.level));
    (void)cJSON_AddNumberToObject(root, "battery_mv", power.battery_mv);
    (void)cJSON_AddNumberToObject(root, "battery_percent", power.battery_percent);
    (void)cJSON_AddNumberToObject(root, "dc_in_mv", power.dc_in_mv);
    (void)cJSON_AddBoolToObject(root, "sound_running", sound.is_running);
    (void)cJSON_AddNumberToObject(root, "sound_voices", sound.voice_count);
    (void)cJSON_AddNumberToObject(root, "sound_load_percent", sound.render_load_percent);
    (void)cJSON_AddNumberToObject(root, "sound_out_of_memory", sound.out_of_memory_count);
}

static bool can_update(char *reason, size_t reason_size)
{
    power_status_t power;
    PowerMonitor_GetStatus(&power);
    if ((power.source == POWER_SOURCE_BATTERY) && (power.level != POWER_LEVEL_OK)) {
        (void)snprintf(reason, reason_size, "battery low: plug in power first");
        return false;
    }
    return true;
}

static void before_update(void)
{
    post_all_notes_off();
    Ui_ShowMessage("Updating firmware...");
}

static void before_restart(void)
{
    post_all_notes_off();
    SoundEngine_SetAmpEnabled(false);
}

static void on_ota_status_change(void)
{
    LinkService_PostOtaStatus();
    ota_status_t status;
    Ota_GetStatus(&status);
    uint8_t percent = UI_NO_PROGRESS;
    if ((status.state == OTA_STATE_RECEIVING) || (status.state == OTA_STATE_DOWNLOADING)) {
        percent = (status.total_bytes > 0U) ? (uint8_t)(((uint64_t)status.received_bytes * 100U) / status.total_bytes) : 0U;
    } else if (status.state == OTA_STATE_CONNECTING_WIFI) {
        percent = 0U;
    } else if ((status.state == OTA_STATE_READY) || (status.state == OTA_STATE_FAILED)) {
        percent = (status.state == OTA_STATE_READY) ? 100U : UI_NO_PROGRESS;
        Ui_ShowMessage(status.message);
    } else {
        /* idle: hide the box */
    }
    if (status.state != OTA_STATE_FAILED) {
        Ui_ShowProgress("Firmware update", percent, status.message);
    }
}

static void on_screen_settings_change(const char *json_text)
{
    char error_text[64];
    if (!AppState_ApplySettingsJson(json_text, strlen(json_text), error_text, sizeof(error_text))) {
        ESP_LOGW(TAG, "screen change rejected: %s", error_text);
    }
}

/* ---- start-up ---------------------------------------------------------- */

/* "4,5,6" -> pins. Unused places stay KEY_MATRIX_NO_PIN. Returns the count. */
static uint32_t parse_gpio_list(const char *text, int8_t *pins, uint32_t pins_max)
{
    char copy[GPIO_LIST_MAX_CHARS];
    (void)snprintf(copy, sizeof(copy), "%s", text);
    uint32_t count = 0U;
    for (uint32_t i = 0U; i < pins_max; i++) {
        pins[i] = KEY_MATRIX_NO_PIN;
    }
    char *save = NULL;
    for (char *part = strtok_r(copy, ",", &save); (part != NULL) && (count < pins_max); part = strtok_r(NULL, ",", &save)) {
        pins[count] = (int8_t)strtol(part, NULL, DECIMAL_BASE);
        count++;
    }
    return count;
}

/* Marks a pin as used; false if it already was (two parts on one pin). */
static bool claim_pin(bool *used, int32_t pin, const char *user)
{
    if ((pin < 0) || (pin >= (int32_t)GPIO_COUNT_MAX)) {
        return true;
    }
    if (used[pin]) {
        ESP_LOGE(TAG, "GPIO %ld is set for two parts (second: %s): fix it in menuconfig", (long)pin, user);
        return false;
    }
    used[pin] = true;
    return true;
}

/* Refuses to start the keybed when its pins overlap other parts: a drive
   line on the amp enable pin would switch the amp on at boot. */
static bool are_pins_unique(const key_matrix_config_t *keybed)
{
    bool used[GPIO_COUNT_MAX] = {false};
    bool is_ok                = true;
#if CONFIG_PIANO_SOUND_ENABLED
    is_ok = claim_pin(used, CONFIG_PIANO_I2S_BCLK_GPIO, "I2S BCLK") && is_ok;
    is_ok = claim_pin(used, CONFIG_PIANO_I2S_WS_GPIO, "I2S WS") && is_ok;
    is_ok = claim_pin(used, CONFIG_PIANO_I2S_DOUT_GPIO, "I2S DOUT") && is_ok;
    is_ok = claim_pin(used, CONFIG_PIANO_AMP_ENABLE_GPIO, "amp enable") && is_ok;
#endif
#if CONFIG_PIANO_SCREEN_ENABLED
    const int32_t screen_pins[] = {CONFIG_PIANO_LCD_SCLK_GPIO,       CONFIG_PIANO_LCD_MOSI_GPIO,  CONFIG_PIANO_LCD_CS_GPIO,
                                   CONFIG_PIANO_LCD_DC_GPIO,         CONFIG_PIANO_LCD_RESET_GPIO, CONFIG_PIANO_LCD_BACKLIGHT_GPIO,
                                   CONFIG_PIANO_TOUCH_SDA_GPIO,      CONFIG_PIANO_TOUCH_SCL_GPIO, CONFIG_PIANO_TOUCH_INT_GPIO};
    for (size_t i = 0U; i < (sizeof(screen_pins) / sizeof(screen_pins[0])); i++) {
        is_ok = claim_pin(used, screen_pins[i], "screen") && is_ok;
    }
#endif
    is_ok = claim_pin(used, CONFIG_PIANO_BATTERY_ADC_GPIO, "battery ADC") && is_ok;
    is_ok = claim_pin(used, CONFIG_PIANO_DC_IN_ADC_GPIO, "DC-in ADC") && is_ok;
    is_ok = claim_pin(used, keybed->pedal_gpio, "pedal") && is_ok;
    if (keybed->backend == KEY_MATRIX_BACKEND_SHIFT_REGISTER) {
        for (uint32_t i = 0U; i < KEY_MATRIX_SELECT_PINS; i++) {
            is_ok = claim_pin(used, keybed->select_gpio[i], "keybed select") && is_ok;
        }
        is_ok = claim_pin(used, keybed->latch_gpio, "keybed latch") && is_ok;
        is_ok = claim_pin(used, keybed->clock_gpio, "keybed clock") && is_ok;
        is_ok = claim_pin(used, keybed->serial_gpio, "keybed data") && is_ok;
    } else if (keybed->backend == KEY_MATRIX_BACKEND_DIRECT_GPIO) {
        for (uint32_t i = 0U; i < KEY_MATRIX_DRIVE_LINES; i++) {
            is_ok = claim_pin(used, keybed->drive_gpio[i], "keybed drive line") && is_ok;
        }
        for (uint32_t i = 0U; i < keybed->sense_line_count; i++) {
            is_ok = claim_pin(used, keybed->sense_gpio[i], "keybed sense line") && is_ok;
        }
    } else {
        /* fake keybed uses no pins */
    }
    return is_ok;
}

static bool start_keybed(const settings_t *settings)
{
    key_matrix_config_t config = {
        .scan_period_us   = CONFIG_PIANO_SCAN_PERIOD_US,
        .settle_us        = CONFIG_PIANO_SCAN_SETTLE_US,
        .sense_line_count = KEY_MATRIX_SENSE_LINES_MAX,
        .select_gpio      = {CONFIG_PIANO_SELECT_A0_GPIO, CONFIG_PIANO_SELECT_A1_GPIO, CONFIG_PIANO_SELECT_A2_GPIO},
        .latch_gpio       = CONFIG_PIANO_LATCH_GPIO,
        .clock_gpio       = CONFIG_PIANO_SHIFT_CLOCK_GPIO,
        .serial_gpio      = CONFIG_PIANO_SHIFT_SERIAL_GPIO,
        .pedal_gpio       = CONFIG_PIANO_PEDAL_GPIO,
        .on_key_event     = post_key_event,
        .on_pedal_change  = post_pedal,
    };
#if CONFIG_PIANO_KEYBED_FAKE
    config.backend = KEY_MATRIX_BACKEND_FAKE;
#elif CONFIG_PIANO_KEYBED_DIRECT_GPIO
    config.backend = KEY_MATRIX_BACKEND_DIRECT_GPIO;
#else
    config.backend = KEY_MATRIX_BACKEND_SHIFT_REGISTER;
#endif
    (void)parse_gpio_list(CONFIG_PIANO_DIRECT_DRIVE_GPIOS, config.drive_gpio, KEY_MATRIX_DRIVE_LINES);
    uint32_t sense_count = parse_gpio_list(CONFIG_PIANO_DIRECT_SENSE_GPIOS, config.sense_gpio, KEY_MATRIX_SENSE_LINES_MAX);
    if (config.backend == KEY_MATRIX_BACKEND_DIRECT_GPIO) {
        config.sense_line_count = (uint8_t)sense_count;
    }
    AppState_ToKeyLogicConfig(settings, &config.logic);
    if (!are_pins_unique(&config)) {
        return false; /* the self-test then fails and a new firmware rolls back */
    }
    return KeyMatrix_Start(&config);
}

static bool start_sound(const settings_t *settings)
{
#if CONFIG_PIANO_SOUND_ENABLED
    sound_engine_config_t config = {
        .bclk_gpio          = CONFIG_PIANO_I2S_BCLK_GPIO,
        .ws_gpio            = CONFIG_PIANO_I2S_WS_GPIO,
        .dout_gpio          = CONFIG_PIANO_I2S_DOUT_GPIO,
        .amp_enable_gpio    = CONFIG_PIANO_AMP_ENABLE_GPIO,
        .volume_percent     = settings->volume_percent,
        .volume_max_percent = settings->volume_max_percent,
        .patch              = settings->sound_patch,
    };
    return SoundEngine_Start(&config);
#else
    (void)settings;
    return true;
#endif
}

static bool start_screen(void)
{
#if CONFIG_PIANO_SCREEN_ENABLED
    ui_config_t config = {
        .sclk_gpio      = CONFIG_PIANO_LCD_SCLK_GPIO,
        .mosi_gpio      = CONFIG_PIANO_LCD_MOSI_GPIO,
        .cs_gpio        = CONFIG_PIANO_LCD_CS_GPIO,
        .dc_gpio        = CONFIG_PIANO_LCD_DC_GPIO,
        .reset_gpio     = CONFIG_PIANO_LCD_RESET_GPIO,
        .backlight_gpio = CONFIG_PIANO_LCD_BACKLIGHT_GPIO,
        .touch_sda_gpio = CONFIG_PIANO_TOUCH_SDA_GPIO,
        .touch_scl_gpio = CONFIG_PIANO_TOUCH_SCL_GPIO,
        .touch_int_gpio     = CONFIG_PIANO_TOUCH_INT_GPIO,
        .on_settings_change = on_screen_settings_change,
    };
    return Ui_Start(&config);
#else
    return true;
#endif
}

static void make_serial_text(void)
{
    uint8_t mac[6];
    (void)esp_read_mac(mac, ESP_MAC_WIFI_STA);
    (void)snprintf(s_serial_text,
                   sizeof(s_serial_text),
                   "%02X%02X%02X%02X%02X%02X",
                   mac[0],
                   mac[1],
                   mac[2],
                   mac[3],
                   mac[4],
                   mac[5]);
}

static void start_nvs(void)
{
    esp_err_t result = nvs_flash_init();
    if ((result == ESP_ERR_NVS_NO_FREE_PAGES) || (result == ESP_ERR_NVS_NEW_VERSION_FOUND)) {
        ESP_LOGW(TAG, "NVS full or from a newer layout: erasing it (settings go back to defaults)");
        (void)nvs_flash_erase();
        result = nvs_flash_init();
    }
    ESP_ERROR_CHECK(result);
}

void app_main(void)
{
    /* Amp off first: no pop or noise until the sound engine runs. */
    SoundEngine_HoldAmpOff(CONFIG_PIANO_AMP_ENABLE_GPIO);

    start_nvs();
    make_serial_text();
    (void)LogForward_Start();
    AppState_Init();
    settings_t settings;
    AppState_GetSettings(&settings);
    ESP_LOGI(TAG, "Piano64 %s on %s", esp_app_get_description()->version, esp_ota_get_running_partition()->label);

    Ota_Init(on_ota_status_change);
    bool is_sound_ok = start_sound(&settings);
    bool is_screen_ok = start_screen();

    /* Latency order: the speaker first, then USB; BLE only queues. */
    RouterTask_AddOutput(send_midi_sound, true);
    RouterTask_AddOutput(send_midi_usb, false);
    RouterTask_AddOutput(send_midi_ble, false);
    RouterTask_AddKeyWatcher(watch_key);
    note_router_config_t router_config;
    AppState_ToRouterConfig(&settings, &router_config);
    bool is_router_ok = RouterTask_Start(&router_config, KeyMatrix_GetPressedKeys);

    link_service_config_t link_config = {
        .send              = {LinkUsb_SendLinkBytes, LinkBle_SendLinkBytes},
        .write_device_info = write_device_info,
        .write_stats       = write_stats,
        .can_update        = can_update,
        .all_notes_off     = post_all_notes_off,
        .before_update     = before_update,
        .before_restart    = before_restart,
    };
    bool is_link_ok = LinkService_Start(&link_config);

    link_usb_config_t usb_config = {
        .serial_number         = s_serial_text,
        .on_link_bytes         = on_usb_link_bytes,
        .on_midi_in            = play_midi_in,
        .on_serial_open_change = on_usb_serial_open_change,
    };
    bool is_usb_ok = LinkUsb_Start(&usb_config);

    bool is_ble_ok = true;
    if (settings.is_ble_enabled) {
        link_ble_config_t ble_config = {
            .device_name    = settings.ble_name,
            .on_link_bytes  = on_ble_link_bytes,
            .on_link_closed = on_ble_link_closed,
            .on_midi_in     = play_midi_in,
            .on_passkey     = on_ble_passkey,
        };
        is_ble_ok = LinkBle_Start(&ble_config);
    }

    power_monitor_config_t power_config = {
        .battery_gpio        = CONFIG_PIANO_BATTERY_ADC_GPIO,
        .dc_in_gpio          = CONFIG_PIANO_DC_IN_ADC_GPIO,
        .top_resistor_ohm    = CONFIG_PIANO_DIVIDER_TOP_OHM,
        .bottom_resistor_ohm = CONFIG_PIANO_DIVIDER_BOTTOM_OHM,
        .battery_type        = (power_battery_type_t)settings.battery_type,
        .on_change           = on_power_change,
    };
    bool is_power_ok = PowerMonitor_Start(&power_config);

    bool is_keybed_ok = start_keybed(&settings);
    AppState_AddListener(apply_settings);

    /* Stuck notes from before a crash or a restart: clear them everywhere. */
    post_all_notes_off();

    /* Self-test of a new firmware: keys must be scanned and the main parts
       up. If not, roll back to the firmware that worked before. */
    vTaskDelay(pdMS_TO_TICKS(CONFIG_PIANO_SELF_TEST_MS));
    key_matrix_stats_t scan;
    KeyMatrix_GetStats(&scan);
    /* Power is part of it: a firmware that cannot watch the battery must not be kept. */
    bool is_healthy = is_keybed_ok && (scan.scan_count > 0U) && is_router_ok && is_link_ok && is_usb_ok && is_ble_ok &&
                      is_sound_ok && is_power_ok;
    ESP_LOGI(TAG,
             "self-test: keybed %d (%lu scans), router %d, link %d, usb %d, ble %d, sound %d, screen %d, power %d",
             is_keybed_ok,
             (unsigned long)scan.scan_count,
             is_router_ok,
             is_link_ok,
             is_usb_ok,
             is_ble_ok,
             is_sound_ok,
             is_screen_ok,
             is_power_ok);
    Ota_MarkRunningApp(is_healthy);

    SoundEngine_SetAmpEnabled(is_sound_ok);

    for (;;) {
        power_status_t power;
        PowerMonitor_GetStatus(&power);
        AppState_GetSettings(&settings);
        ui_status_t status = {
            .octave_shift       = settings.octave_shift,
            .transpose          = settings.transpose,
            .base_note          = settings.base_note,
            .volume_percent     = settings.volume_percent,
            .sound_patch        = settings.sound_patch,
            .power              = power,
            .is_usb_midi_on     = LinkUsb_IsMidiMounted(),
            .ble_connections    = LinkBle_GetConnectionCount(),
            .is_pc_app_on       = LinkService_HasSession(LINK_TRANSPORT_USB) || LinkService_HasSession(LINK_TRANSPORT_BLE),
        };
        Ui_SetStatus(&status);
        vTaskDelay(pdMS_TO_TICKS(STATUS_PERIOD_MS));
    }
}
