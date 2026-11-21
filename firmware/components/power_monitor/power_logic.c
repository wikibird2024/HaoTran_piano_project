#include "power_logic.h"

#include <stddef.h>

typedef struct {
    uint16_t battery_mv;
    uint8_t  percent;
} level_point_t;

typedef struct {
    const level_point_t *points; /* rising voltage */
    size_t               point_count;
    uint16_t             warn_mv;
    uint16_t             cutoff_mv;
} battery_profile_t;

/* 2S Li-ion: 3.2 V per cell is the safe floor; the BMS cuts at about 2.5 V. */
static const level_point_t s_li_ion_2s_points[] = {
    {6400U, 0U}, {6800U, 10U}, {7200U, 30U}, {7400U, 50U}, {7700U, 70U}, {8000U, 85U}, {8400U, 100U},
};

/* 6 x AA alkaline: 0.9 V per cell counts as empty. */
static const level_point_t s_aa_6_points[] = {
    {5400U, 0U}, {6000U, 10U}, {6600U, 30U}, {7200U, 60U}, {7800U, 85U}, {9000U, 100U},
};

static const battery_profile_t s_profiles[POWER_BATTERY_TYPE_COUNT] = {
    [POWER_BATTERY_NONE]      = {NULL, 0U, 0U, 0U},
    [POWER_BATTERY_LI_ION_2S] = {s_li_ion_2s_points, sizeof(s_li_ion_2s_points) / sizeof(s_li_ion_2s_points[0]), 6800U, 6400U},
    [POWER_BATTERY_AA_6]      = {s_aa_6_points, sizeof(s_aa_6_points) / sizeof(s_aa_6_points[0]), 6000U, 5400U},
};

static power_battery_type_t s_battery_type;
static power_level_t        s_level;
static bool                 s_is_low_timer_running;
static uint32_t             s_low_since_ms;
static bool                 s_is_empty_timer_running;
static uint32_t             s_empty_since_ms;

void PowerLogic_Init(power_battery_type_t battery_type)
{
    s_level                  = POWER_LEVEL_OK;
    s_is_low_timer_running   = false;
    s_is_empty_timer_running = false;
    PowerLogic_SetBatteryType(battery_type);
}

void PowerLogic_SetBatteryType(power_battery_type_t battery_type)
{
    s_battery_type = (battery_type < POWER_BATTERY_TYPE_COUNT) ? battery_type : POWER_BATTERY_NONE;
}

uint16_t PowerLogic_MvFromDivider(uint32_t adc_pin_mv, uint32_t top_resistor_ohm, uint32_t bottom_resistor_ohm)
{
    if (bottom_resistor_ohm == 0U) {
        return 0U;
    }
    uint64_t millivolts = ((uint64_t)adc_pin_mv * (uint64_t)(top_resistor_ohm + bottom_resistor_ohm)) / bottom_resistor_ohm;
    return (millivolts > UINT16_MAX) ? UINT16_MAX : (uint16_t)millivolts;
}

uint8_t PowerLogic_PercentFromMv(uint16_t battery_mv)
{
    const battery_profile_t *profile = &s_profiles[s_battery_type];
    if (profile->point_count == 0U) {
        return 0U;
    }
    if (battery_mv <= profile->points[0].battery_mv) {
        return profile->points[0].percent;
    }
    for (size_t i = 1U; i < profile->point_count; i++) {
        const level_point_t *upper = &profile->points[i];
        if (battery_mv <= upper->battery_mv) {
            const level_point_t *lower = &profile->points[i - 1U];
            uint32_t span_mv  = (uint32_t)upper->battery_mv - lower->battery_mv;
            uint32_t above_mv = (uint32_t)battery_mv - lower->battery_mv;
            uint32_t span_pct = (uint32_t)upper->percent - lower->percent;
            return (uint8_t)(lower->percent + ((above_mv * span_pct) / span_mv));
        }
    }
    return profile->points[profile->point_count - 1U].percent;
}

/* True once is_below has held for confirm_ms without a break. */
static bool is_below_long_enough(bool is_below, bool *is_running, uint32_t *since_ms, uint32_t now_ms, uint32_t confirm_ms)
{
    if (!is_below) {
        *is_running = false;
        return false;
    }
    if (!*is_running) {
        *is_running = true;
        *since_ms   = now_ms;
    }
    return (uint32_t)(now_ms - *since_ms) >= confirm_ms;
}

power_status_t PowerLogic_Update(uint16_t battery_mv, uint16_t dc_in_mv, uint32_t now_ms)
{
    power_status_t status = {0};
    status.battery_mv     = battery_mv;
    status.dc_in_mv       = dc_in_mv;

    const battery_profile_t *profile     = &s_profiles[s_battery_type];
    bool                     has_dc      = dc_in_mv >= POWER_DC_PRESENT_MIN_MV;
    bool                     has_battery = (profile->point_count > 0U) && (battery_mv >= POWER_BATTERY_PRESENT_MIN_MV);

    status.battery_percent = has_battery ? PowerLogic_PercentFromMv(battery_mv) : 0U;

    if (has_dc || !has_battery) {
        /* The power path cuts the battery off while DC is in, so no drain. */
        status.source            = has_dc ? POWER_SOURCE_DC : POWER_SOURCE_USB;
        s_level                  = POWER_LEVEL_OK;
        s_is_low_timer_running   = false;
        s_is_empty_timer_running = false;
        status.level             = s_level;
        return status;
    }

    status.source = POWER_SOURCE_BATTERY;
    if (s_level != POWER_LEVEL_EMPTY) {
        bool is_empty = is_below_long_enough(
            battery_mv < profile->cutoff_mv, &s_is_empty_timer_running, &s_empty_since_ms, now_ms, POWER_EMPTY_CONFIRM_MS);
        bool is_low = is_below_long_enough(
            battery_mv < profile->warn_mv, &s_is_low_timer_running, &s_low_since_ms, now_ms, POWER_LOW_CONFIRM_MS);

        if (is_empty) {
            s_level = POWER_LEVEL_EMPTY;
        } else if (is_low) {
            s_level = POWER_LEVEL_LOW;
        } else if ((s_level == POWER_LEVEL_LOW) && (battery_mv >= (profile->warn_mv + POWER_RECOVER_HYSTERESIS_MV))) {
            s_level = POWER_LEVEL_OK;
        } else {
            /* keep the level */
        }
    }
    status.level = s_level;
    return status;
}
