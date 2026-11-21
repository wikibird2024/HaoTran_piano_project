#ifndef POWER_MONITOR_H
#define POWER_MONITOR_H

#include "power_logic.h"

#include <stdbool.h>
#include <stdint.h>

/* Reads the battery and DC jack voltages (one ADC pin each, through a
   resistor divider) every POWER_MONITOR_PERIOD_MS in its own task. */

#define POWER_MONITOR_PERIOD_MS 500U

typedef struct {
    int8_t               battery_gpio; /* -1 = not wired */
    int8_t               dc_in_gpio;   /* -1 = not wired */
    uint32_t             top_resistor_ohm;
    uint32_t             bottom_resistor_ohm;
    power_battery_type_t battery_type;
    /* Runs in the power task when source or level changes. */
    void (*on_change)(const power_status_t *status);
} power_monitor_config_t;

bool PowerMonitor_Start(const power_monitor_config_t *config);

/* Thread safe. */
void PowerMonitor_GetStatus(power_status_t *status);
void PowerMonitor_SetBatteryType(power_battery_type_t battery_type);

const char *PowerMonitor_SourceName(power_source_t source);
const char *PowerMonitor_LevelName(power_level_t level);

#endif /* POWER_MONITOR_H */
