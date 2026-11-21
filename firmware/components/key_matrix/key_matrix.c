#include "key_matrix.h"

#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>

#define SCAN_TASK_STACK_BYTES 4096U
#define SCAN_TASK_PRIORITY    (configMAX_PRIORITIES - 1U)
#define SCAN_TASK_CORE        1
#define TIMER_RESOLUTION_HZ   1000000U
#define SPI_CLOCK_HZ          (4U * 1000U * 1000U) /* 74HC165 is fine to ~25 MHz at 3.3 V; 4 MHz keeps edges clean on long wires */
#define SPI_READ_BITS         16U
#define LATCH_PULSE_US        1U
#define EVENTS_PER_SCAN_MAX   16U
#define PEDAL_DEBOUNCE_US     10000U
#define TIMER_WAIT_MS         20U /* a scan tick comes every scan_period_us; 20 ms means the timer stopped */
#define FAKE_STEP_US          500000U
#define FAKE_HOLD_US          300000U
#define FAKE_FIRST_KEY        12U

static const char *TAG = "key_matrix";

static key_matrix_config_t s_config;
static TaskHandle_t        s_scan_task;
static spi_device_handle_t s_spi;
static volatile bool       s_is_running;

/* Shared with other tasks, guarded by s_lock. Writer: scan task, except
   s_pending_logic (writer: KeyMatrix_SetLogicConfig). */
static portMUX_TYPE       s_lock = portMUX_INITIALIZER_UNLOCKED;
static key_matrix_stats_t s_stats;
static uint64_t           s_pressed_keys;
static key_logic_config_t s_pending_logic;
static bool               s_has_pending_logic;

static bool IRAM_ATTR on_timer_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *alarm, void *context)
{
    (void)timer;
    (void)alarm;
    (void)context;
    BaseType_t should_yield = pdFALSE;
    vTaskNotifyGiveFromISR(s_scan_task, &should_yield);
    return should_yield == pdTRUE;
}

static bool setup_output(int8_t pin, bool is_open_drain, uint32_t level)
{
    if (pin < 0) {
        return false;
    }
    gpio_config_t pin_config = {
        .pin_bit_mask = 1ULL << (uint32_t)pin,
        .mode         = is_open_drain ? GPIO_MODE_OUTPUT_OD : GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&pin_config) != ESP_OK) {
        return false;
    }
    return gpio_set_level((gpio_num_t)pin, level) == ESP_OK;
}

static bool setup_input_pullup(int8_t pin)
{
    if (pin < 0) {
        return false;
    }
    gpio_config_t pin_config = {
        .pin_bit_mask = 1ULL << (uint32_t)pin,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    return gpio_config(&pin_config) == ESP_OK;
}

static bool setup_shift_register(void)
{
    for (uint32_t i = 0U; i < KEY_MATRIX_SELECT_PINS; i++) {
        if (!setup_output(s_config.select_gpio[i], false, 0U)) {
            return false;
        }
    }
    if (!setup_output(s_config.latch_gpio, false, 1U)) {
        return false;
    }
    spi_bus_config_t bus_config = {
        .mosi_io_num     = -1,
        .miso_io_num     = s_config.serial_gpio,
        .sclk_io_num     = s_config.clock_gpio,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = 4,
    };
    if (spi_bus_initialize(SPI3_HOST, &bus_config, SPI_DMA_DISABLED) != ESP_OK) {
        return false;
    }
    spi_device_interface_config_t device_config = {
        .clock_speed_hz = (int)SPI_CLOCK_HZ,
        .mode           = 0,
        .spics_io_num   = -1,
        .queue_size     = 1,
    };
    return spi_bus_add_device(SPI3_HOST, &device_config, &s_spi) == ESP_OK;
}

static bool setup_direct_gpio(void)
{
    for (uint32_t i = 0U; i < KEY_MATRIX_DRIVE_LINES; i++) {
        /* Open drain: a released line floats, so two pressed keys can never
           short two driven outputs together. */
        if (!setup_output(s_config.drive_gpio[i], true, 1U)) {
            return false;
        }
    }
    for (uint32_t i = 0U; i < s_config.sense_line_count; i++) {
        if (!setup_input_pullup(s_config.sense_gpio[i])) {
            return false;
        }
    }
    return true;
}

/* Bits set = contact closed. Lines are active low (pull-ups, diode to the
   low drive line), so the raw reading is inverted here. */
static uint16_t read_line_shift_register(uint32_t line)
{
    for (uint32_t i = 0U; i < KEY_MATRIX_SELECT_PINS; i++) {
        (void)gpio_set_level((gpio_num_t)s_config.select_gpio[i], (line >> i) & 1U);
    }
    esp_rom_delay_us(s_config.settle_us);
    (void)gpio_set_level((gpio_num_t)s_config.latch_gpio, 0U);
    esp_rom_delay_us(LATCH_PULSE_US);
    (void)gpio_set_level((gpio_num_t)s_config.latch_gpio, 1U);

    spi_transaction_t transaction = {
        .flags    = SPI_TRANS_USE_RXDATA,
        .length   = SPI_READ_BITS,
        .rxlength = SPI_READ_BITS,
    };
    if (spi_device_polling_transmit(s_spi, &transaction) != ESP_OK) {
        return 0U;
    }
    uint16_t raw = (uint16_t)(((uint16_t)transaction.rx_data[0] << 8U) | transaction.rx_data[1]);
    return (uint16_t)~raw;
}

static uint16_t read_line_direct(uint32_t line)
{
    (void)gpio_set_level((gpio_num_t)s_config.drive_gpio[line], 0U);
    esp_rom_delay_us(s_config.settle_us);
    uint16_t closed = 0U;
    for (uint32_t i = 0U; i < s_config.sense_line_count; i++) {
        if (gpio_get_level((gpio_num_t)s_config.sense_gpio[i]) == 0) {
            closed |= (uint16_t)(1U << i);
        }
    }
    (void)gpio_set_level((gpio_num_t)s_config.drive_gpio[line], 1U);
    return closed;
}

/* Matrix line/column -> key and contact. ⚪ Default guess until the keybed
   is mapped (Docs/keybed-map.md): columns 0-7 = contact A, 8-15 = contact B
   of keys line*8 + column. */
static void add_line_to_contacts(uint32_t line, uint16_t closed, uint64_t *first_contacts, uint64_t *second_contacts)
{
    for (uint32_t column = 0U; column < s_config.sense_line_count; column++) {
        if ((closed & (1U << column)) == 0U) {
            continue;
        }
        uint32_t key_index = (line * 8U) + (column & 7U);
        if (column < 8U) {
            *first_contacts |= 1ULL << key_index;
        } else {
            *second_contacts |= 1ULL << key_index;
        }
    }
}

/* Test pattern: walks up a C major scale, strikes alternate hard and soft. */
static void make_fake_contacts(uint32_t now_us, uint64_t *first_contacts, uint64_t *second_contacts)
{
    static const uint8_t scale_steps[] = {0U, 2U, 4U, 5U, 7U, 9U, 11U, 12U, 11U, 9U, 7U, 5U, 4U, 2U};
    uint32_t             step          = now_us / FAKE_STEP_US;
    uint32_t             phase_us      = now_us % FAKE_STEP_US;
    uint32_t             travel_us     = ((step & 1U) != 0U) ? 25000U : 3000U;
    uint32_t key_index = FAKE_FIRST_KEY + scale_steps[step % (sizeof(scale_steps) / sizeof(scale_steps[0]))];

    if (phase_us < FAKE_HOLD_US) {
        *first_contacts |= 1ULL << key_index;
        if (phase_us >= travel_us) {
            *second_contacts |= 1ULL << key_index;
        }
    }
}

static void read_pedal(uint32_t now_us)
{
    static bool     s_is_released_level_known;
    static int      s_released_level;
    static bool     s_is_pressed;
    static uint32_t s_changed_since_us;
    static bool     s_is_change_pending;

    if (s_config.pedal_gpio < 0) {
        return;
    }
    int level = gpio_get_level((gpio_num_t)s_config.pedal_gpio);
    if (!s_is_released_level_known) {
        /* The level at power on is "released": this handles both normally
           open and normally closed pedals, like most keyboards do. */
        s_released_level          = level;
        s_is_released_level_known = true;
        return;
    }
    bool is_pressed = level != s_released_level;
    if (is_pressed == s_is_pressed) {
        s_is_change_pending = false;
        return;
    }
    if (!s_is_change_pending) {
        s_is_change_pending = true;
        s_changed_since_us  = now_us;
        return;
    }
    if ((uint32_t)(now_us - s_changed_since_us) >= PEDAL_DEBOUNCE_US) {
        s_is_pressed        = is_pressed;
        s_is_change_pending = false;
        if (s_config.on_pedal_change != NULL) {
            s_config.on_pedal_change(is_pressed);
        }
    }
}

static void scan_once(uint32_t now_us)
{
    uint64_t first_contacts  = 0ULL;
    uint64_t second_contacts = 0ULL;

    if (s_config.backend == KEY_MATRIX_BACKEND_FAKE) {
        make_fake_contacts(now_us, &first_contacts, &second_contacts);
    } else {
        for (uint32_t line = 0U; line < KEY_MATRIX_DRIVE_LINES; line++) {
            uint16_t closed = (s_config.backend == KEY_MATRIX_BACKEND_SHIFT_REGISTER) ? read_line_shift_register(line)
                                                                                     : read_line_direct(line);
            add_line_to_contacts(line, closed, &first_contacts, &second_contacts);
        }
    }

    key_event_t events[EVENTS_PER_SCAN_MAX];
    size_t      event_count = KeyLogic_Update(first_contacts, second_contacts, now_us, events, EVENTS_PER_SCAN_MAX);
    for (size_t i = 0U; i < event_count; i++) {
        if (s_config.on_key_event != NULL) {
            s_config.on_key_event(&events[i]);
        }
    }
    read_pedal(now_us);
}

static void scan_task(void *context)
{
    (void)context;
    (void)esp_task_wdt_add(NULL);
    if (s_spi != NULL) {
        /* The scan task is the only SPI3 user: keep the bus for fast polling. */
        (void)spi_device_acquire_bus(s_spi, portMAX_DELAY);
    }

    for (;;) {
        uint32_t notify_count = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TIMER_WAIT_MS));
        if (notify_count == 0U) {
            /* No tick: do not feed the watchdog, so a dead timer resets the chip. */
            continue;
        }
        (void)esp_task_wdt_reset();

        key_logic_config_t logic;
        bool               has_new_logic = false;
        portENTER_CRITICAL(&s_lock);
        if (s_has_pending_logic) {
            logic               = s_pending_logic;
            s_has_pending_logic = false;
            has_new_logic       = true;
        }
        portEXIT_CRITICAL(&s_lock);
        if (has_new_logic) {
            KeyLogic_SetConfig(&logic);
        }

        uint32_t start_us = (uint32_t)esp_timer_get_time();
        scan_once(start_us);
        uint32_t took_us = (uint32_t)esp_timer_get_time() - start_us;
        uint64_t pressed = KeyLogic_GetPressedKeys();

        portENTER_CRITICAL(&s_lock);
        s_stats.scan_count++;
        s_stats.last_scan_us = took_us;
        if (took_us > s_stats.max_scan_us) {
            s_stats.max_scan_us = took_us;
        }
        if (notify_count > 1U) {
            s_stats.late_scan_count++;
        }
        s_pressed_keys = pressed;
        portEXIT_CRITICAL(&s_lock);
    }
}

bool KeyMatrix_Start(const key_matrix_config_t *config)
{
    s_config = *config;
    if ((s_config.backend == KEY_MATRIX_BACKEND_SHIFT_REGISTER) || (s_config.sense_line_count > KEY_MATRIX_SENSE_LINES_MAX)) {
        /* Always read all 16 lines: costs nothing extra on SPI, and a live
           change from 1 to 2 contacts per key then works without a restart. */
        s_config.sense_line_count = KEY_MATRIX_SENSE_LINES_MAX;
    }
    KeyLogic_Init(&s_config.logic);

    bool is_ready = true;
    if (s_config.backend == KEY_MATRIX_BACKEND_SHIFT_REGISTER) {
        is_ready = setup_shift_register();
    } else if (s_config.backend == KEY_MATRIX_BACKEND_DIRECT_GPIO) {
        is_ready = setup_direct_gpio();
    } else {
        ESP_LOGW(TAG, "fake keybed: playing a test pattern");
    }
    if (is_ready && (s_config.pedal_gpio >= 0)) {
        is_ready = setup_input_pullup(s_config.pedal_gpio);
    }
    if (!is_ready) {
        ESP_LOGE(TAG, "pin setup failed");
        return false;
    }

    if (xTaskCreatePinnedToCore(scan_task, "key_scan", SCAN_TASK_STACK_BYTES, NULL, SCAN_TASK_PRIORITY, &s_scan_task, SCAN_TASK_CORE) !=
        pdPASS) {
        return false;
    }

    gptimer_handle_t timer        = NULL;
    gptimer_config_t timer_config = {
        .clk_src       = GPTIMER_CLK_SRC_DEFAULT,
        .direction     = GPTIMER_COUNT_UP,
        .resolution_hz = TIMER_RESOLUTION_HZ,
    };
    gptimer_alarm_config_t alarm_config = {
        .alarm_count                = s_config.scan_period_us,
        .reload_count               = 0U,
        .flags.auto_reload_on_alarm = true,
    };
    gptimer_event_callbacks_t callbacks = {.on_alarm = on_timer_alarm};
    if ((gptimer_new_timer(&timer_config, &timer) != ESP_OK) || (gptimer_set_alarm_action(timer, &alarm_config) != ESP_OK) ||
        (gptimer_register_event_callbacks(timer, &callbacks, NULL) != ESP_OK) || (gptimer_enable(timer) != ESP_OK) ||
        (gptimer_start(timer) != ESP_OK)) {
        ESP_LOGE(TAG, "scan timer setup failed");
        return false;
    }
    s_is_running = true;
    ESP_LOGI(TAG, "scanning every %lu us, %u sense lines", (unsigned long)s_config.scan_period_us, s_config.sense_line_count);
    return true;
}

void KeyMatrix_SetLogicConfig(const key_logic_config_t *logic)
{
    portENTER_CRITICAL(&s_lock);
    s_pending_logic     = *logic;
    s_has_pending_logic = true;
    portEXIT_CRITICAL(&s_lock);
}

void KeyMatrix_GetStats(key_matrix_stats_t *stats)
{
    portENTER_CRITICAL(&s_lock);
    *stats = s_stats;
    portEXIT_CRITICAL(&s_lock);
}

uint64_t KeyMatrix_GetPressedKeys(void)
{
    portENTER_CRITICAL(&s_lock);
    uint64_t pressed = s_pressed_keys;
    portEXIT_CRITICAL(&s_lock);
    return pressed;
}

bool KeyMatrix_IsRunning(void)
{
    return s_is_running;
}
