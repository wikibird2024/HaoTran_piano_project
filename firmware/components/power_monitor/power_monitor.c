#include "power_monitor.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define POWER_TASK_STACK_BYTES 3072U
#define POWER_TASK_PRIORITY    2U
#define US_PER_MS              1000U
#define READ_FAILS_TO_FAULT    10U /* 5 s of failed reads: say "low", never "fine" */

static const char *TAG = "power";

typedef struct {
    bool                      is_wired;
    adc_oneshot_unit_handle_t unit;
    adc_channel_t             channel;
    adc_cali_handle_t         calibration;
} adc_pin_t;

static power_monitor_config_t s_config;
static adc_oneshot_unit_handle_t s_units[2];
static adc_pin_t              s_battery_pin;
static adc_pin_t              s_dc_pin;

/* Writer: power task (status), any task (battery type). Guarded by s_lock. */
static portMUX_TYPE         s_lock = portMUX_INITIALIZER_UNLOCKED;
static power_status_t       s_status;
static power_battery_type_t s_pending_type;
static bool                 s_has_pending_type;

const char *PowerMonitor_SourceName(power_source_t source)
{
    static const char *const names[] = {"usb", "dc", "battery"};
    return ((size_t)source < 3U) ? names[source] : "unknown";
}

const char *PowerMonitor_LevelName(power_level_t level)
{
    static const char *const names[] = {"ok", "low", "empty"};
    return ((size_t)level < 3U) ? names[level] : "unknown";
}

static bool setup_pin(int8_t gpio, adc_pin_t *pin)
{
    pin->is_wired = false;
    if (gpio < 0) {
        return true;
    }
    adc_unit_t unit_id;
    if (adc_oneshot_io_to_channel(gpio, &unit_id, &pin->channel) != ESP_OK) {
        ESP_LOGE(TAG, "GPIO %d has no ADC", gpio);
        return false;
    }
    if (s_units[unit_id] == NULL) {
        adc_oneshot_unit_init_cfg_t unit_config = {.unit_id = unit_id};
        if (adc_oneshot_new_unit(&unit_config, &s_units[unit_id]) != ESP_OK) {
            return false;
        }
    }
    pin->unit                          = s_units[unit_id];
    adc_oneshot_chan_cfg_t chan_config = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_oneshot_config_channel(pin->unit, pin->channel, &chan_config) != ESP_OK) {
        return false;
    }
    adc_cali_curve_fitting_config_t cali_config = {
        .unit_id  = unit_id,
        .chan     = pin->channel,
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_config, &pin->calibration) != ESP_OK) {
        return false;
    }
    pin->is_wired = true;
    return true;
}

/* Returns false on a read error, so it is never mistaken for "0 V = no battery". */
static bool read_mv(const adc_pin_t *pin, uint16_t *millivolts)
{
    int raw    = 0;
    int pin_mv = 0;
    *millivolts = 0U;
    if (!pin->is_wired) {
        return true; /* not fitted: 0 V is the truth */
    }
    if ((adc_oneshot_read(pin->unit, pin->channel, &raw) != ESP_OK) ||
        (adc_cali_raw_to_voltage(pin->calibration, raw, &pin_mv) != ESP_OK) || (pin_mv < 0)) {
        return false;
    }
    *millivolts = PowerLogic_MvFromDivider((uint32_t)pin_mv, s_config.top_resistor_ohm, s_config.bottom_resistor_ohm);
    return true;
}

static void power_task(void *context)
{
    (void)context;
    power_source_t last_source = POWER_SOURCE_USB;
    power_level_t  last_level  = POWER_LEVEL_OK;
    bool           is_first    = true;
    uint32_t       fail_count  = 0U;

    for (;;) {
        portENTER_CRITICAL(&s_lock);
        bool                 has_type = s_has_pending_type;
        power_battery_type_t type     = s_pending_type;
        s_has_pending_type            = false;
        portEXIT_CRITICAL(&s_lock);
        if (has_type) {
            PowerLogic_SetBatteryType(type);
        }

        uint16_t battery_mv = 0U;
        uint16_t dc_in_mv   = 0U;
        bool     is_read_ok = read_mv(&s_battery_pin, &battery_mv) && read_mv(&s_dc_pin, &dc_in_mv);
        if (!is_read_ok) {
            fail_count++;
            if (fail_count == READ_FAILS_TO_FAULT) {
                ESP_LOGE(TAG, "battery voltage cannot be read: reporting low battery (no updates)");
            }
            if (fail_count >= READ_FAILS_TO_FAULT) {
                portENTER_CRITICAL(&s_lock);
                s_status.level = POWER_LEVEL_LOW;
                s_status.source = POWER_SOURCE_BATTERY;
                portEXIT_CRITICAL(&s_lock);
            }
            vTaskDelay(pdMS_TO_TICKS(POWER_MONITOR_PERIOD_MS));
            continue;
        }
        fail_count = 0U;

        uint32_t       now_ms = (uint32_t)(esp_timer_get_time() / US_PER_MS);
        power_status_t status = PowerLogic_Update(battery_mv, dc_in_mv, now_ms);
        portENTER_CRITICAL(&s_lock);
        s_status = status;
        portEXIT_CRITICAL(&s_lock);

        if (is_first || (status.source != last_source) || (status.level != last_level)) {
            is_first    = false;
            last_source = status.source;
            last_level  = status.level;
            ESP_LOGI(TAG, "power from %s, level %s, battery %u mV", PowerMonitor_SourceName(status.source),
                     PowerMonitor_LevelName(status.level), status.battery_mv);
            if (s_config.on_change != NULL) {
                s_config.on_change(&status);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(POWER_MONITOR_PERIOD_MS));
    }
}

bool PowerMonitor_Start(const power_monitor_config_t *config)
{
    s_config = *config;
    PowerLogic_Init(config->battery_type);
    if (!setup_pin(config->battery_gpio, &s_battery_pin) || !setup_pin(config->dc_in_gpio, &s_dc_pin)) {
        return false;
    }
    return xTaskCreate(power_task, "power", POWER_TASK_STACK_BYTES, NULL, POWER_TASK_PRIORITY, NULL) == pdPASS;
}

void PowerMonitor_GetStatus(power_status_t *status)
{
    portENTER_CRITICAL(&s_lock);
    *status = s_status;
    portEXIT_CRITICAL(&s_lock);
}

void PowerMonitor_SetBatteryType(power_battery_type_t battery_type)
{
    portENTER_CRITICAL(&s_lock);
    s_pending_type     = battery_type;
    s_has_pending_type = true;
    portEXIT_CRITICAL(&s_lock);
}
