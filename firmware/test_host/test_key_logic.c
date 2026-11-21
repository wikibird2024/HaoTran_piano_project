#include "key_logic.h"

#include "unity.h"

#define KEY_3      (1ULL << 3U)
#define ALL_KEYS   UINT64_MAX
#define EVENTS_MAX 64U

static key_event_t s_events[EVENTS_MAX];

static key_logic_config_t default_config(void)
{
    key_logic_config_t config;
    KeyLogic_GetDefaultConfig(&config);
    return config;
}

void setUp(void)
{
    key_logic_config_t config = default_config();
    KeyLogic_Init(&config);
}

void tearDown(void)
{
}

static size_t update(uint64_t first, uint64_t second, uint32_t now_us)
{
    return KeyLogic_Update(first, second, now_us, s_events, EVENTS_MAX);
}

static void test_fast_strike_gives_max_velocity(void)
{
    TEST_ASSERT_EQUAL(0, update(KEY_3, 0U, 1000U));
    TEST_ASSERT_EQUAL(1, update(KEY_3, KEY_3, 3000U)); /* 2000 us = fast limit */
    TEST_ASSERT_EQUAL(3, s_events[0].key_index);
    TEST_ASSERT_TRUE(s_events[0].is_pressed);
    TEST_ASSERT_EQUAL(127, s_events[0].velocity);
}

static void test_slow_strike_gives_min_velocity(void)
{
    update(KEY_3, 0U, 0U);
    TEST_ASSERT_EQUAL(1, update(KEY_3, KEY_3, 60000U));
    TEST_ASSERT_EQUAL(1, s_events[0].velocity);
}

static void test_middle_strike_is_middle_velocity_on_log_scale(void)
{
    /* sqrt(2000 * 60000) = 10954 us is half way on a log scale */
    update(KEY_3, 0U, 0U);
    update(KEY_3, KEY_3, 10954U);
    TEST_ASSERT_INT_WITHIN(1, 64, s_events[0].velocity);
}

static void test_curves_order_soft_normal_hard(void)
{
    key_logic_config_t config = default_config();
    config.curve              = KEY_LOGIC_CURVE_SOFT;
    KeyLogic_SetConfig(&config);
    uint8_t soft = KeyLogic_VelocityFromTravelTime(20000U);
    config.curve = KEY_LOGIC_CURVE_NORMAL;
    KeyLogic_SetConfig(&config);
    uint8_t normal = KeyLogic_VelocityFromTravelTime(20000U);
    config.curve   = KEY_LOGIC_CURVE_HARD;
    KeyLogic_SetConfig(&config);
    uint8_t hard = KeyLogic_VelocityFromTravelTime(20000U);
    TEST_ASSERT_TRUE(soft > normal);
    TEST_ASSERT_TRUE(normal > hard);
}

static void test_both_contacts_in_one_scan_is_max_velocity(void)
{
    TEST_ASSERT_EQUAL(1, update(KEY_3, KEY_3, 500U));
    TEST_ASSERT_EQUAL(127, s_events[0].velocity);
}

static void test_release_waits_for_debounce(void)
{
    update(KEY_3, KEY_3, 0U);
    TEST_ASSERT_EQUAL(0, update(0U, 0U, 10000U));
    TEST_ASSERT_EQUAL(0, update(0U, 0U, 14999U));
    TEST_ASSERT_EQUAL(1, update(0U, 0U, 15000U));
    TEST_ASSERT_FALSE(s_events[0].is_pressed);
    TEST_ASSERT_EQUAL(0, s_events[0].velocity);
}

static void test_bounce_on_release_restarts_debounce(void)
{
    update(KEY_3, KEY_3, 0U);
    update(0U, 0U, 1000U);
    update(KEY_3, 0U, 3000U); /* bounce: contact A closed again */
    update(0U, 0U, 4000U);
    TEST_ASSERT_EQUAL(0, update(0U, 0U, 8999U));
    TEST_ASSERT_EQUAL(1, update(0U, 0U, 9000U));
}

static void test_half_press_without_bottom_gives_no_note(void)
{
    update(KEY_3, 0U, 0U);
    TEST_ASSERT_EQUAL(0, update(0U, 0U, 5000U));
    TEST_ASSERT_EQUAL(0, update(0U, 0U, 10000U)); /* back to up, silently */
    TEST_ASSERT_EQUAL(0, update(KEY_3, 0U, 20000U));
    TEST_ASSERT_EQUAL(1, update(KEY_3, KEY_3, 22000U));
    TEST_ASSERT_EQUAL(127, s_events[0].velocity);
}

static void test_bounce_of_first_contact_keeps_travel_time(void)
{
    update(KEY_3, 0U, 0U);
    update(0U, 0U, 300U); /* bounce shorter than the debounce */
    update(KEY_3, 0U, 600U);
    update(KEY_3, KEY_3, 60000U);
    TEST_ASSERT_EQUAL(1, s_events[0].velocity); /* timed from 0, not 600 */
}

static void test_one_contact_uses_fixed_velocity(void)
{
    key_logic_config_t config = default_config();
    config.contacts_per_key   = 1U;
    config.fixed_velocity     = 90U;
    KeyLogic_Init(&config);
    TEST_ASSERT_EQUAL(1, update(KEY_3, 0U, 0U));
    TEST_ASSERT_EQUAL(90, s_events[0].velocity);
    TEST_ASSERT_EQUAL(0, update(0U, 0U, 1000U));
    TEST_ASSERT_EQUAL(1, update(0U, 0U, 6000U));
    TEST_ASSERT_FALSE(s_events[0].is_pressed);
}

static void test_small_event_array_loses_no_key(void)
{
    key_event_t few[10];
    size_t      total = 0U;
    for (uint32_t scan = 0U; scan < 10U; scan++) {
        total += KeyLogic_Update(ALL_KEYS, ALL_KEYS, scan * 100U, few, 10U);
    }
    TEST_ASSERT_EQUAL(64, total);
    TEST_ASSERT_EQUAL_UINT64(ALL_KEYS, KeyLogic_GetPressedKeys());
}

static void test_timer_wrap_keeps_travel_time(void)
{
    update(KEY_3, 0U, UINT32_MAX - 999U);
    update(KEY_3, KEY_3, 1000U); /* 2000 us later, after the wrap */
    TEST_ASSERT_EQUAL(127, s_events[0].velocity);
}

static void test_pressed_keys_bitmap(void)
{
    update(KEY_3 | 1ULL, KEY_3 | 1ULL, 0U);
    TEST_ASSERT_EQUAL_UINT64(KEY_3 | 1ULL, KeyLogic_GetPressedKeys());
}

static void test_bad_config_is_cleaned(void)
{
    key_logic_config_t config = default_config();
    config.contacts_per_key   = 7U;
    config.fixed_velocity     = 0U;
    config.velocity_fast_us   = 0U;
    KeyLogic_Init(&config);
    TEST_ASSERT_EQUAL(0, update(KEY_3, 0U, 0U)); /* treated as 2 contacts */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fast_strike_gives_max_velocity);
    RUN_TEST(test_slow_strike_gives_min_velocity);
    RUN_TEST(test_middle_strike_is_middle_velocity_on_log_scale);
    RUN_TEST(test_curves_order_soft_normal_hard);
    RUN_TEST(test_both_contacts_in_one_scan_is_max_velocity);
    RUN_TEST(test_release_waits_for_debounce);
    RUN_TEST(test_bounce_on_release_restarts_debounce);
    RUN_TEST(test_half_press_without_bottom_gives_no_note);
    RUN_TEST(test_bounce_of_first_contact_keeps_travel_time);
    RUN_TEST(test_one_contact_uses_fixed_velocity);
    RUN_TEST(test_small_event_array_loses_no_key);
    RUN_TEST(test_timer_wrap_keeps_travel_time);
    RUN_TEST(test_pressed_keys_bitmap);
    RUN_TEST(test_bad_config_is_cleaned);
    return UNITY_END();
}
