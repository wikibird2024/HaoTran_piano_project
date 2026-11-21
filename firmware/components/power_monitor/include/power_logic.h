#ifndef POWER_LOGIC_H
#define POWER_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

/* Battery level and low-battery cutoff decisions. Pure logic (host tested);
   power_monitor.c feeds it ADC readings. One caller (power task). */

#define POWER_DC_PRESENT_MIN_MV      4500U /* DC jack above this = adapter plugged in */
#define POWER_BATTERY_PRESENT_MIN_MV 1000U /* below this = no battery fitted */
#define POWER_LOW_CONFIRM_MS         5000U /* must stay below warn level this long */
#define POWER_EMPTY_CONFIRM_MS       10000U /* must stay below cutoff this long (amp peaks dip the voltage) */
#define POWER_RECOVER_HYSTERESIS_MV  200U

typedef enum {
    POWER_BATTERY_NONE = 0,
    POWER_BATTERY_LI_ION_2S, /* 2 cells, 7.4 V nominal, needs a BMS board */
    POWER_BATTERY_AA_6,      /* 6 x AA alkaline, 9 V fresh */
    POWER_BATTERY_TYPE_COUNT
} power_battery_type_t;

typedef enum {
    POWER_SOURCE_USB = 0, /* only the PC USB cable: no amp power budget */
    POWER_SOURCE_DC,
    POWER_SOURCE_BATTERY,
} power_source_t;

typedef enum {
    POWER_LEVEL_OK = 0,
    POWER_LEVEL_LOW,   /* warn the player */
    POWER_LEVEL_EMPTY, /* stop: notes off, amp off, deep sleep. Latched until DC comes back. */
} power_level_t;

typedef struct {
    power_source_t source;
    power_level_t  level;
    uint8_t        battery_percent;
    uint16_t       battery_mv;
    uint16_t       dc_in_mv;
} power_status_t;

void PowerLogic_Init(power_battery_type_t battery_type);
void PowerLogic_SetBatteryType(power_battery_type_t battery_type);

/* Voltage at the divider top, from the voltage at the ADC pin. */
uint16_t PowerLogic_MvFromDivider(uint32_t adc_pin_mv, uint32_t top_resistor_ohm, uint32_t bottom_resistor_ohm);

/* Percent from voltage for the set battery type (0 for none). */
uint8_t PowerLogic_PercentFromMv(uint16_t battery_mv);

/* Feeds one reading (call every few hundred ms). now_ms may wrap. */
power_status_t PowerLogic_Update(uint16_t battery_mv, uint16_t dc_in_mv, uint32_t now_ms);

#endif /* POWER_LOGIC_H */
