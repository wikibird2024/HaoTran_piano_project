#include "power_logic.h"

#include "unity.h"

#define NO_DC_MV 0U
#define DC_12V   12000U

void setUp(void)
{
    PowerLogic_Init(POWER_BATTERY_LI_ION_2S);
}

void tearDown(void)
{
}

static void test_divider(void)
{
    TEST_ASSERT_EQUAL(4030, PowerLogic_MvFromDivider(1000U, 100000U, 33000U));
    TEST_ASSERT_EQUAL(0, PowerLogic_MvFromDivider(1000U, 100000U, 0U));
}

static void test_percent_li_ion(void)
{
    TEST_ASSERT_EQUAL(100, PowerLogic_PercentFromMv(8500U));
    TEST_ASSERT_EQUAL(0, PowerLogic_PercentFromMv(6000U));
    TEST_ASSERT_EQUAL(40, PowerLogic_PercentFromMv(7300U));
}

static void test_dc_means_ok(void)
{
    power_status_t status = PowerLogic_Update(6000U, DC_12V, 0U);
    TEST_ASSERT_EQUAL(POWER_SOURCE_DC, status.source);
    TEST_ASSERT_EQUAL(POWER_LEVEL_OK, status.level);
}

static void test_no_battery_no_dc_is_usb(void)
{
    TEST_ASSERT_EQUAL(POWER_SOURCE_USB, PowerLogic_Update(0U, NO_DC_MV, 0U).source);
    PowerLogic_SetBatteryType(POWER_BATTERY_NONE);
    TEST_ASSERT_EQUAL(POWER_SOURCE_USB, PowerLogic_Update(8000U, NO_DC_MV, 0U).source);
}

static void test_low_needs_time_and_hysteresis(void)
{
    TEST_ASSERT_EQUAL(POWER_LEVEL_OK, PowerLogic_Update(6700U, NO_DC_MV, 1000U).level);
    TEST_ASSERT_EQUAL(POWER_LEVEL_OK, PowerLogic_Update(6700U, NO_DC_MV, 5999U).level);
    TEST_ASSERT_EQUAL(POWER_LEVEL_LOW, PowerLogic_Update(6700U, NO_DC_MV, 6000U).level);
    TEST_ASSERT_EQUAL(POWER_LEVEL_LOW, PowerLogic_Update(6900U, NO_DC_MV, 7000U).level);
    TEST_ASSERT_EQUAL(POWER_LEVEL_OK, PowerLogic_Update(7000U, NO_DC_MV, 8000U).level);
}

static void test_short_dip_is_ignored(void)
{
    PowerLogic_Update(6300U, NO_DC_MV, 0U);
    PowerLogic_Update(7500U, NO_DC_MV, 9000U); /* amp peak ended */
    TEST_ASSERT_EQUAL(POWER_LEVEL_OK, PowerLogic_Update(6300U, NO_DC_MV, 12000U).level);
}

static void test_empty_latches_until_dc(void)
{
    PowerLogic_Update(6300U, NO_DC_MV, 0U);
    TEST_ASSERT_EQUAL(POWER_LEVEL_EMPTY, PowerLogic_Update(6300U, NO_DC_MV, 10000U).level);
    TEST_ASSERT_EQUAL(POWER_LEVEL_EMPTY, PowerLogic_Update(8000U, NO_DC_MV, 11000U).level);
    TEST_ASSERT_EQUAL(POWER_LEVEL_OK, PowerLogic_Update(8000U, DC_12V, 12000U).level);
}

static void test_aa_profile(void)
{
    PowerLogic_SetBatteryType(POWER_BATTERY_AA_6);
    TEST_ASSERT_EQUAL(100, PowerLogic_PercentFromMv(9200U));
    TEST_ASSERT_EQUAL(10, PowerLogic_PercentFromMv(6000U));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_divider);
    RUN_TEST(test_percent_li_ion);
    RUN_TEST(test_dc_means_ok);
    RUN_TEST(test_no_battery_no_dc_is_usb);
    RUN_TEST(test_low_needs_time_and_hysteresis);
    RUN_TEST(test_short_dip_is_ignored);
    RUN_TEST(test_empty_latches_until_dc);
    RUN_TEST(test_aa_profile);
    return UNITY_END();
}
