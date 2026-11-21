#include "ui.h"

#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7796.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include <stdio.h>
#include <string.h>

#define SCREEN_WIDTH_PX      480U
#define SCREEN_HEIGHT_PX     320U
#define DRAW_BUFFER_LINES    40U
#define LCD_PIXEL_CLOCK_HZ   (40U * 1000U * 1000U)
#define LCD_SPI_HOST         SPI2_HOST
#define TOUCH_I2C_PORT       I2C_NUM_0
#define BACKLIGHT_PWM_HZ     5000U
#define BACKLIGHT_DUTY_BITS  LEDC_TIMER_10_BIT
#define BACKLIGHT_DUTY_MAX   1023U
#define REFRESH_PERIOD_MS    30U
#define LVGL_TASK_PRIORITY   3
#define LVGL_TASK_STACK      6144
#define LVGL_TASK_CORE       0
#define KEY_COUNT            64U
#define KEY_STRIP_LEFT_PX    16
#define KEY_WIDTH_PX         7
#define KEY_HEIGHT_PX        56
#define TEXT_MAX_CHARS       64U
#define JSON_MAX_CHARS       48U
#define OCTAVE_MIN           (-3)
#define OCTAVE_MAX           3
#define TRANSPOSE_MIN        (-12)
#define TRANSPOSE_MAX        12
#define SEMITONES            12U
#define PERCENT_FULL         100U
#define COLOR_BACKGROUND     0x101418U
#define COLOR_PANEL          0x1E252CU
#define COLOR_TEXT           0xE8ECEFU
#define COLOR_DIM            0x7A8691U
#define COLOR_ACCENT         0xF2A33AU
#define COLOR_WHITE_KEY      0xD9DDE1U
#define COLOR_BLACK_KEY      0x3A424AU
#define COLOR_WARNING        0xE5534BU

static const char *TAG = "ui";

static ui_config_t   s_config;
static bool          s_is_running;
static portMUX_TYPE  s_lock = portMUX_INITIALIZER_UNLOCKED;

/* Shared with other tasks through s_lock; drawn by the LVGL timer. */
static ui_status_t s_status;
static bool        s_is_status_new;
static uint32_t    s_passkey;
static bool        s_is_passkey_new;
static char        s_progress_title[TEXT_MAX_CHARS];
static char        s_progress_message[TEXT_MAX_CHARS];
static uint8_t     s_progress_percent = UI_NO_PROGRESS;
static bool        s_is_progress_new;
static char        s_message[TEXT_MAX_CHARS];
static bool        s_is_message_new;
static uint8_t     s_brightness_percent = PERCENT_FULL;
static bool        s_is_brightness_new;
/* One byte per key: plain byte writes from the router task, no lock. */
static volatile uint8_t s_key_velocity[KEY_COUNT];
static volatile bool    s_are_keys_new;

/* LVGL objects: LVGL task only. */
static lv_obj_t *s_octave_label;
static lv_obj_t *s_transpose_label;
static lv_obj_t *s_sound_label;
static lv_obj_t *s_volume_slider;
static lv_obj_t *s_status_label;
static lv_obj_t *s_power_label;
static lv_obj_t *s_keys[KEY_COUNT];
static lv_obj_t *s_popup;
static lv_obj_t *s_popup_label;
static lv_obj_t *s_progress_bar;
static uint8_t   s_drawn_base_note = 0xFFU;
static int8_t    s_shown_octave;
static int8_t    s_shown_transpose;

static bool is_black_key(uint32_t midi_note)
{
    static const bool black_keys[SEMITONES] = {false, true, false, true, false, false, true, false, true, false, true, false};
    return black_keys[midi_note % SEMITONES];
}

static void send_setting(const char *name, int32_t number)
{
    char json_text[JSON_MAX_CHARS];
    (void)snprintf(json_text, sizeof(json_text), "{\"%s\":%ld}", name, (long)number);
    if (s_config.on_settings_change != NULL) {
        s_config.on_settings_change(json_text);
    }
}

static void on_step_button(lv_event_t *event)
{
    intptr_t step = (intptr_t)lv_event_get_user_data(event);
    /* user data: +1/-1 octave, +2/-2 = +1/-1 transpose */
    if ((step == 1) || (step == -1)) {
        int32_t octave = s_shown_octave + (int32_t)step;
        if ((octave >= OCTAVE_MIN) && (octave <= OCTAVE_MAX)) {
            send_setting("octave_shift", octave);
        }
    } else {
        int32_t transpose = s_shown_transpose + (int32_t)(step / 2);
        if ((transpose >= TRANSPOSE_MIN) && (transpose <= TRANSPOSE_MAX)) {
            send_setting("transpose", transpose);
        }
    }
}

static void on_volume_released(lv_event_t *event)
{
    lv_obj_t *slider = lv_event_get_target_obj(event);
    send_setting("volume_percent", lv_slider_get_value(slider));
}

static void on_popup_clicked(lv_event_t *event)
{
    (void)event;
    lv_obj_add_flag(s_popup, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

static void make_step_buttons(lv_obj_t *parent, intptr_t step, lv_coord_t x_px)
{
    const char *texts[2] = {LV_SYMBOL_MINUS, LV_SYMBOL_PLUS};
    for (uint32_t i = 0U; i < 2U; i++) {
        lv_obj_t *button = lv_button_create(parent);
        lv_obj_set_size(button, 56, 48);
        lv_obj_align(button, LV_ALIGN_TOP_LEFT, x_px + (lv_coord_t)(i * 120U), 64);
        lv_obj_set_style_bg_color(button, lv_color_hex(COLOR_PANEL), 0);
        lv_obj_add_event_cb(button, on_step_button, LV_EVENT_CLICKED, (void *)((i == 0U) ? -step : step));
        lv_obj_t *label = make_label(button, &lv_font_montserrat_20, COLOR_TEXT);
        lv_label_set_text(label, texts[i]);
        lv_obj_center(label);
    }
}

static void build_screen(void)
{
    lv_obj_t *screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(COLOR_BACKGROUND), 0);

    lv_obj_t *title = make_label(screen, &lv_font_montserrat_20, COLOR_TEXT);
    lv_label_set_text(title, "Piano64");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 16, 10);
    s_status_label = make_label(screen, &lv_font_montserrat_20, COLOR_DIM);
    lv_obj_align(s_status_label, LV_ALIGN_TOP_RIGHT, -110, 10);
    s_power_label = make_label(screen, &lv_font_montserrat_20, COLOR_TEXT);
    lv_obj_align(s_power_label, LV_ALIGN_TOP_RIGHT, -16, 10);

    lv_obj_t *octave_title = make_label(screen, &lv_font_montserrat_14, COLOR_DIM);
    lv_label_set_text(octave_title, "OCTAVE");
    lv_obj_align(octave_title, LV_ALIGN_TOP_LEFT, 16, 44);
    make_step_buttons(screen, 1, 16);
    s_octave_label = make_label(screen, &lv_font_montserrat_48, COLOR_ACCENT);
    lv_obj_align(s_octave_label, LV_ALIGN_TOP_LEFT, 80, 60);

    lv_obj_t *transpose_title = make_label(screen, &lv_font_montserrat_14, COLOR_DIM);
    lv_label_set_text(transpose_title, "TRANSPOSE");
    lv_obj_align(transpose_title, LV_ALIGN_TOP_LEFT, 256, 44);
    make_step_buttons(screen, 2, 256);
    s_transpose_label = make_label(screen, &lv_font_montserrat_48, COLOR_ACCENT);
    lv_obj_align(s_transpose_label, LV_ALIGN_TOP_LEFT, 316, 60);

    s_sound_label = make_label(screen, &lv_font_montserrat_20, COLOR_TEXT);
    lv_obj_align(s_sound_label, LV_ALIGN_TOP_LEFT, 16, 130);

    lv_obj_t *volume_title = make_label(screen, &lv_font_montserrat_14, COLOR_DIM);
    lv_label_set_text(volume_title, LV_SYMBOL_VOLUME_MAX "  VOLUME");
    lv_obj_align(volume_title, LV_ALIGN_TOP_LEFT, 16, 170);
    s_volume_slider = lv_slider_create(screen);
    lv_obj_set_size(s_volume_slider, 340, 16);
    lv_obj_align(s_volume_slider, LV_ALIGN_TOP_LEFT, 120, 172);
    lv_slider_set_range(s_volume_slider, 0, (int32_t)PERCENT_FULL);
    lv_obj_set_style_bg_color(s_volume_slider, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_volume_slider, lv_color_hex(COLOR_ACCENT), LV_PART_KNOB);
    lv_obj_add_event_cb(s_volume_slider, on_volume_released, LV_EVENT_RELEASED, NULL);

    for (uint32_t key_index = 0U; key_index < KEY_COUNT; key_index++) {
        lv_obj_t *key = lv_obj_create(screen);
        lv_obj_remove_style_all(key);
        lv_obj_set_size(key, KEY_WIDTH_PX - 1, KEY_HEIGHT_PX);
        lv_obj_set_pos(key, KEY_STRIP_LEFT_PX + (lv_coord_t)(key_index * KEY_WIDTH_PX), (lv_coord_t)(SCREEN_HEIGHT_PX - KEY_HEIGHT_PX - 16U));
        lv_obj_set_style_bg_opa(key, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(key, 2, 0);
        s_keys[key_index] = key;
    }

    s_popup = lv_obj_create(screen);
    lv_obj_set_size(s_popup, 400, 170);
    lv_obj_center(s_popup);
    lv_obj_set_style_bg_color(s_popup, lv_color_hex(COLOR_PANEL), 0);
    lv_obj_set_style_border_color(s_popup, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_add_event_cb(s_popup, on_popup_clicked, LV_EVENT_CLICKED, NULL);
    s_popup_label = make_label(s_popup, &lv_font_montserrat_20, COLOR_TEXT);
    lv_label_set_long_mode(s_popup_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_popup_label, 360);
    lv_obj_align(s_popup_label, LV_ALIGN_TOP_MID, 0, 0);
    s_progress_bar = lv_bar_create(s_popup);
    lv_obj_set_size(s_progress_bar, 340, 14);
    lv_obj_align(s_progress_bar, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_set_style_bg_color(s_progress_bar, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_add_flag(s_popup, LV_OBJ_FLAG_HIDDEN);
}

static void draw_keys(uint8_t base_note)
{
    for (uint32_t key_index = 0U; key_index < KEY_COUNT; key_index++) {
        uint8_t  velocity = s_key_velocity[key_index];
        uint32_t color    = is_black_key(base_note + key_index) ? COLOR_BLACK_KEY : COLOR_WHITE_KEY;
        lv_color_t shown  = lv_color_hex(color);
        if (velocity > 0U) {
            /* Harder strike = closer to the full accent colour. */
            uint8_t mix = (uint8_t)(96U + ((uint32_t)velocity * 159U) / 127U);
            shown       = lv_color_mix(lv_color_hex(COLOR_ACCENT), shown, mix);
        }
        lv_obj_set_style_bg_color(s_keys[key_index], shown, 0);
    }
}

static void draw_status(const ui_status_t *status)
{
    s_shown_octave    = status->octave_shift;
    s_shown_transpose = status->transpose;
    lv_label_set_text_fmt(s_octave_label, "%+d", status->octave_shift);
    lv_label_set_text_fmt(s_transpose_label, "%+d", status->transpose);
    lv_label_set_text_fmt(s_sound_label, LV_SYMBOL_AUDIO "  Sound %u%s", status->sound_patch, (status->sound_patch == 256U) ? " - Piano" : "");
    if (!lv_slider_is_dragged(s_volume_slider)) {
        lv_slider_set_value(s_volume_slider, status->volume_percent, LV_ANIM_OFF);
    }

    char links[TEXT_MAX_CHARS];
    (void)snprintf(links,
                   sizeof(links),
                   "%s %s%s",
                   status->is_usb_midi_on ? LV_SYMBOL_USB : "",
                   (status->ble_connections > 0U) ? LV_SYMBOL_BLUETOOTH : "",
                   status->is_pc_app_on ? " PC" : "");
    lv_label_set_text(s_status_label, links);

    const power_status_t *power = &status->power;
    if (power->source == POWER_SOURCE_BATTERY) {
        const char *symbol = (power->battery_percent > 75U)   ? LV_SYMBOL_BATTERY_FULL
                             : (power->battery_percent > 50U) ? LV_SYMBOL_BATTERY_3
                             : (power->battery_percent > 25U) ? LV_SYMBOL_BATTERY_2
                             : (power->battery_percent > 10U) ? LV_SYMBOL_BATTERY_1
                                                              : LV_SYMBOL_BATTERY_EMPTY;
        lv_label_set_text_fmt(s_power_label, "%s %u%%", symbol, power->battery_percent);
        lv_obj_set_style_text_color(
            s_power_label, lv_color_hex((power->level == POWER_LEVEL_OK) ? COLOR_TEXT : COLOR_WARNING), 0);
    } else {
        lv_label_set_text(s_power_label, LV_SYMBOL_CHARGE);
        lv_obj_set_style_text_color(s_power_label, lv_color_hex(COLOR_TEXT), 0);
    }
}

static void show_popup(const char *text, uint8_t percent)
{
    if ((text == NULL) || (text[0] == '\0')) {
        lv_obj_add_flag(s_popup, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_label_set_text(s_popup_label, text);
    if (percent <= PERCENT_FULL) {
        lv_bar_set_value(s_progress_bar, percent, LV_ANIM_OFF);
        lv_obj_remove_flag(s_progress_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_progress_bar, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(s_popup, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_popup);
}

static void set_backlight(uint8_t percent)
{
    if (s_config.backlight_gpio < 0) {
        return;
    }
    uint32_t duty = ((uint32_t)percent * BACKLIGHT_DUTY_MAX) / PERCENT_FULL;
    (void)ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    (void)ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

/* Runs in the LVGL task: the only place that draws. */
static void on_refresh_timer(lv_timer_t *timer)
{
    (void)timer;
    ui_status_t status;
    bool        is_status_new;
    uint32_t    passkey;
    bool        is_passkey_new;
    char        progress_text[2U * TEXT_MAX_CHARS + 2U];
    uint8_t     progress_percent;
    bool        is_progress_new;
    char        message[TEXT_MAX_CHARS];
    bool        is_message_new;
    uint8_t     brightness;
    bool        is_brightness_new;

    portENTER_CRITICAL(&s_lock);
    status            = s_status;
    is_status_new     = s_is_status_new;
    passkey           = s_passkey;
    is_passkey_new    = s_is_passkey_new;
    progress_percent  = s_progress_percent;
    is_progress_new   = s_is_progress_new;
    (void)snprintf(progress_text, sizeof(progress_text), "%s\n%s", s_progress_title, s_progress_message);
    memcpy(message, s_message, sizeof(message));
    is_message_new    = s_is_message_new;
    brightness        = s_brightness_percent;
    is_brightness_new = s_is_brightness_new;
    s_is_status_new = s_is_passkey_new = s_is_progress_new = s_is_message_new = s_is_brightness_new = false;
    portEXIT_CRITICAL(&s_lock);

    if (is_status_new) {
        draw_status(&status);
    }
    if (s_are_keys_new || (is_status_new && (status.base_note != s_drawn_base_note))) {
        s_are_keys_new    = false;
        s_drawn_base_note = status.base_note;
        draw_keys(status.base_note);
    }
    if (is_message_new) {
        show_popup(message, UI_NO_PROGRESS);
    }
    if (is_progress_new) {
        show_popup((progress_percent == UI_NO_PROGRESS) ? "" : progress_text, progress_percent);
    }
    if (is_passkey_new) {
        char text[TEXT_MAX_CHARS];
        (void)snprintf(text, sizeof(text), LV_SYMBOL_BLUETOOTH "  Pairing code\n\n%06lu", (unsigned long)passkey);
        show_popup((passkey == 0U) ? "" : text, UI_NO_PROGRESS);
    }
    if (is_brightness_new) {
        set_backlight(brightness);
    }
}

static bool start_backlight(void)
{
    if (s_config.backlight_gpio < 0) {
        return true;
    }
    ledc_timer_config_t timer_config = {
        .speed_mode      = LEDC_LOW_SPEED_MODE,
        .duty_resolution = BACKLIGHT_DUTY_BITS,
        .timer_num       = LEDC_TIMER_0,
        .freq_hz         = BACKLIGHT_PWM_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ledc_channel_config_t channel_config = {
        .gpio_num   = s_config.backlight_gpio,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = LEDC_CHANNEL_0,
        .timer_sel  = LEDC_TIMER_0,
        .duty       = 0U, /* dark until the first frame is drawn */
    };
    return (ledc_timer_config(&timer_config) == ESP_OK) && (ledc_channel_config(&channel_config) == ESP_OK);
}

static bool start_display(lv_display_t **display)
{
    spi_bus_config_t bus_config = {
        .sclk_io_num     = s_config.sclk_gpio,
        .mosi_io_num     = s_config.mosi_gpio,
        .miso_io_num     = -1,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = (int)(SCREEN_WIDTH_PX * DRAW_BUFFER_LINES * sizeof(uint16_t)),
    };
    if (spi_bus_initialize(LCD_SPI_HOST, &bus_config, SPI_DMA_CH_AUTO) != ESP_OK) {
        return false;
    }
    esp_lcd_panel_io_handle_t     io        = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num       = s_config.dc_gpio,
        .cs_gpio_num       = s_config.cs_gpio,
        .pclk_hz           = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits      = 8,
        .lcd_param_bits    = 8,
        .spi_mode          = 0,
        .trans_queue_depth = 10,
    };
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_config, &io) != ESP_OK) {
        return false;
    }
    esp_lcd_panel_handle_t     panel        = NULL;
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = s_config.reset_gpio,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_BGR, /* ⚪ common on ST7796 modules; flip if red and blue swap */
        .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_st7796(io, &panel_config, &panel) != ESP_OK) {
        return false;
    }
    (void)esp_lcd_panel_reset(panel);
    (void)esp_lcd_panel_init(panel);
    (void)esp_lcd_panel_invert_color(panel, true); /* ⚪ most ST7796 IPS modules need this */
    (void)esp_lcd_panel_disp_on_off(panel, true);

    lvgl_port_cfg_t port_config = ESP_LVGL_PORT_INIT_CONFIG();
    port_config.task_priority   = LVGL_TASK_PRIORITY;
    port_config.task_stack      = LVGL_TASK_STACK;
    port_config.task_affinity   = LVGL_TASK_CORE;
    if (lvgl_port_init(&port_config) != ESP_OK) {
        return false;
    }
    /* The panel is 320x480 portrait: swap to 480x320 landscape. */
    lvgl_port_display_cfg_t display_config = {
        .io_handle     = io,
        .panel_handle  = panel,
        .buffer_size   = SCREEN_WIDTH_PX * DRAW_BUFFER_LINES,
        .double_buffer = true,
        .hres          = SCREEN_WIDTH_PX,
        .vres          = SCREEN_HEIGHT_PX,
        .rotation      = {.swap_xy = true, .mirror_x = true, .mirror_y = false},
        .color_format  = LV_COLOR_FORMAT_RGB565,
        .flags         = {.buff_dma = 1, .swap_bytes = 1},
    };
    *display = lvgl_port_add_disp(&display_config);
    return *display != NULL;
}

static bool start_touch(lv_display_t *display)
{
    if ((s_config.touch_sda_gpio < 0) || (s_config.touch_scl_gpio < 0)) {
        return true;
    }
    i2c_master_bus_handle_t bus        = NULL;
    i2c_master_bus_config_t bus_config = {
        .i2c_port                     = TOUCH_I2C_PORT,
        .sda_io_num                   = s_config.touch_sda_gpio,
        .scl_io_num                   = s_config.touch_scl_gpio,
        .clk_source                   = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt            = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_config, &bus) != ESP_OK) {
        return false;
    }
    esp_lcd_panel_io_handle_t     io        = NULL;
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    io_config.scl_speed_hz                  = 400000U;
    if (esp_lcd_new_panel_io_i2c(bus, &io_config, &io) != ESP_OK) {
        return false;
    }
    esp_lcd_touch_config_t touch_config = {
        .x_max        = SCREEN_WIDTH_PX,
        .y_max        = SCREEN_HEIGHT_PX,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = (gpio_num_t)s_config.touch_int_gpio,
        .flags        = {.swap_xy = 1, .mirror_x = 1, .mirror_y = 0}, /* ⚪ match the panel turn on the bench */
    };
    esp_lcd_touch_handle_t touch = NULL;
    if (esp_lcd_touch_new_i2c_ft5x06(io, &touch_config, &touch) != ESP_OK) {
        return false;
    }
    lvgl_port_touch_cfg_t port_touch = {.disp = display, .handle = touch};
    return lvgl_port_add_touch(&port_touch) != NULL;
}

bool Ui_Start(const ui_config_t *config)
{
    s_config = *config;
    lv_display_t *display = NULL;
    if (!start_backlight() || !start_display(&display)) {
        ESP_LOGE(TAG, "screen start failed");
        return false;
    }
    if (!start_touch(display)) {
        ESP_LOGW(TAG, "touch start failed: screen shows, touch does not work");
    }
    if (!lvgl_port_lock(0U)) {
        return false;
    }
    build_screen();
    (void)lv_timer_create(on_refresh_timer, REFRESH_PERIOD_MS, NULL);
    lvgl_port_unlock();

    s_is_running = true;
    s_are_keys_new = true;
    portENTER_CRITICAL(&s_lock);
    s_is_brightness_new = true;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "screen started");
    return true;
}

void Ui_SetStatus(const ui_status_t *status)
{
    portENTER_CRITICAL(&s_lock);
    bool is_changed = memcmp(&s_status, status, sizeof(*status)) != 0;
    if (is_changed) {
        s_status        = *status;
        s_is_status_new = true;
    }
    portEXIT_CRITICAL(&s_lock);
}

void Ui_ShowKey(uint8_t key_index, bool is_pressed, uint8_t velocity)
{
    if (key_index >= KEY_COUNT) {
        return;
    }
    s_key_velocity[key_index] = is_pressed ? ((velocity == 0U) ? 1U : velocity) : 0U;
    s_are_keys_new            = true;
}

void Ui_SetBrightness(uint8_t brightness_percent)
{
    portENTER_CRITICAL(&s_lock);
    s_brightness_percent = (brightness_percent > PERCENT_FULL) ? (uint8_t)PERCENT_FULL : brightness_percent;
    s_is_brightness_new  = true;
    portEXIT_CRITICAL(&s_lock);
}

void Ui_ShowPasskey(uint32_t passkey)
{
    portENTER_CRITICAL(&s_lock);
    s_passkey        = passkey;
    s_is_passkey_new = true;
    portEXIT_CRITICAL(&s_lock);
}

void Ui_ShowProgress(const char *title, uint8_t percent, const char *message)
{
    portENTER_CRITICAL(&s_lock);
    (void)snprintf(s_progress_title, sizeof(s_progress_title), "%s", (title != NULL) ? title : "");
    (void)snprintf(s_progress_message, sizeof(s_progress_message), "%s", (message != NULL) ? message : "");
    s_progress_percent = percent;
    s_is_progress_new  = true;
    portEXIT_CRITICAL(&s_lock);
}

void Ui_ShowMessage(const char *message)
{
    portENTER_CRITICAL(&s_lock);
    (void)snprintf(s_message, sizeof(s_message), "%s", (message != NULL) ? message : "");
    s_is_message_new = true;
    portEXIT_CRITICAL(&s_lock);
}
