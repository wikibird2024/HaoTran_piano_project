#ifndef UI_H
#define UI_H

#include "power_logic.h"

#include <stdbool.h>
#include <stdint.h>

/* 3.5" 480x320 touch screen: ST7796 over SPI, FT6336 touch over I2C,
   drawn with LVGL. Only the LVGL task touches LVGL: the Ui_Show / Ui_Set
   functions just store values (never block), and a timer draws them. All
   are safe to call when the screen is off or not fitted. */

#define UI_NO_PROGRESS 255U

typedef struct {
    int8_t sclk_gpio;
    int8_t mosi_gpio;
    int8_t cs_gpio;
    int8_t dc_gpio;
    int8_t reset_gpio;
    int8_t backlight_gpio;
    int8_t touch_sda_gpio;
    int8_t touch_scl_gpio;
    int8_t touch_int_gpio;
    /* A touch changed a setting: JSON with only the changed fields, for
       AppState_ApplySettingsJson. Runs in the LVGL task. */
    void (*on_settings_change)(const char *json_text);
} ui_config_t;

typedef struct {
    int8_t         octave_shift;
    int8_t         transpose;
    uint8_t        base_note;
    uint8_t        volume_percent;
    uint16_t       sound_patch;
    power_status_t power;
    bool           is_usb_midi_on;
    uint8_t        ble_connections;
    bool           is_pc_app_on;
} ui_status_t;

bool Ui_Start(const ui_config_t *config);

void Ui_SetStatus(const ui_status_t *status);
void Ui_ShowKey(uint8_t key_index, bool is_pressed, uint8_t velocity);
void Ui_SetBrightness(uint8_t brightness_percent);

/* Pairing code for the PC; 0 hides it. */
void Ui_ShowPasskey(uint32_t passkey);

/* Progress box (firmware update). percent UI_NO_PROGRESS hides it. */
void Ui_ShowProgress(const char *title, uint8_t percent, const char *message);

/* A message that stays until the next one ("" hides it). */
void Ui_ShowMessage(const char *message);

#endif /* UI_H */
