#include "settings.h"

#include "unity.h"

#include <string.h>

static settings_t s_settings;
static char       s_error[96];

void setUp(void)
{
    Settings_SetDefaults(&s_settings);
    s_error[0] = '\0';
}

void tearDown(void)
{
}

static bool apply(const char *json_text)
{
    return Settings_ApplyJson(&s_settings, json_text, strlen(json_text), s_error, sizeof(s_error));
}

static void test_defaults_to_json_hides_password(void)
{
    char   text[SETTINGS_JSON_MAX_BYTES];
    size_t len = Settings_ToJson(&s_settings, text, sizeof(text));
    TEST_ASSERT_NOT_EQUAL(0, len);
    TEST_ASSERT_NOT_NULL(strstr(text, "\"octave_shift\":0"));
    TEST_ASSERT_NOT_NULL(strstr(text, "\"velocity_curve\":\"normal\""));
    TEST_ASSERT_NOT_NULL(strstr(text, "\"has_wifi_password\":false"));
    TEST_ASSERT_NULL(strstr(text, "\"wifi_password\""));
    /* Safe default: the Li-ion cutoff is on unless someone turns it off. */
    TEST_ASSERT_NOT_NULL(strstr(text, "\"battery_type\":\"li_ion_2s\""));
}

static void test_password_never_leaves(void)
{
    TEST_ASSERT_TRUE(apply("{\"wifi_password\":\"secret-123\"}"));
    char text[SETTINGS_JSON_MAX_BYTES];
    Settings_ToJson(&s_settings, text, sizeof(text));
    TEST_ASSERT_NULL(strstr(text, "secret-123"));
    TEST_ASSERT_NOT_NULL(strstr(text, "\"has_wifi_password\":true"));
}

static void test_partial_update(void)
{
    TEST_ASSERT_TRUE(apply("{\"octave_shift\":2}"));
    TEST_ASSERT_EQUAL(2, s_settings.octave_shift);
    TEST_ASSERT_EQUAL(1, s_settings.midi_channel);
}

static void test_out_of_range_rejected_with_name(void)
{
    TEST_ASSERT_FALSE(apply("{\"octave_shift\":5}"));
    TEST_ASSERT_EQUAL(0, s_settings.octave_shift);
    TEST_ASSERT_NOT_NULL(strstr(s_error, "octave_shift"));
}

static void test_all_or_nothing(void)
{
    TEST_ASSERT_FALSE(apply("{\"transpose\":3,\"midi_channel\":0}"));
    TEST_ASSERT_EQUAL(0, s_settings.transpose);
}

static void test_choice_words(void)
{
    TEST_ASSERT_TRUE(apply("{\"velocity_curve\":\"hard\",\"battery_type\":\"li_ion_2s\"}"));
    TEST_ASSERT_EQUAL(2, s_settings.velocity_curve);
    TEST_ASSERT_EQUAL(1, s_settings.battery_type);
    TEST_ASSERT_FALSE(apply("{\"velocity_curve\":\"loud\"}"));
}

static void test_cross_field_checks(void)
{
    TEST_ASSERT_FALSE(apply("{\"velocity_fast_us\":20000,\"velocity_slow_us\":10000}"));
    TEST_ASSERT_FALSE(apply("{\"ota_url\":\"http://example.com/fw.bin\"}"));
    TEST_ASSERT_TRUE(apply("{\"ota_url\":\"https://example.com/fw.bin\"}"));
}

static void test_volume_limit_wins(void)
{
    TEST_ASSERT_TRUE(apply("{\"volume_max_percent\":30}"));
    TEST_ASSERT_EQUAL(30, s_settings.volume_percent);
    TEST_ASSERT_TRUE(apply("{\"volume_percent\":90}"));
    TEST_ASSERT_EQUAL(30, s_settings.volume_percent);
}

static void test_wrong_types_rejected(void)
{
    TEST_ASSERT_FALSE(apply("{\"base_note\":1.5}"));
    TEST_ASSERT_FALSE(apply("{\"base_note\":\"60\"}"));
    TEST_ASSERT_FALSE(apply("{\"is_ble_enabled\":1}"));
    TEST_ASSERT_FALSE(apply("{\"ble_name\":\"\"}"));
    TEST_ASSERT_FALSE(apply("{\"ble_name\":\"this name is much too long for ble\"}"));
    TEST_ASSERT_FALSE(apply("[1,2]"));
    TEST_ASSERT_FALSE(apply("not json"));
}

static void test_unknown_key_ignored(void)
{
    TEST_ASSERT_TRUE(apply("{\"future_setting\":true,\"transpose\":-2}"));
    TEST_ASSERT_EQUAL(-2, s_settings.transpose);
}

static void test_round_trip(void)
{
    TEST_ASSERT_TRUE(apply("{\"transpose\":-5,\"ble_name\":\"Hao piano\",\"sound_patch\":300,\"velocity_slow_us\":90000}"));
    char   text[SETTINGS_JSON_MAX_BYTES];
    size_t len = Settings_ToJson(&s_settings, text, sizeof(text));
    settings_t copy;
    Settings_SetDefaults(&copy);
    TEST_ASSERT_TRUE(Settings_ApplyJson(&copy, text, len, s_error, sizeof(s_error)));
    TEST_ASSERT_EQUAL_MEMORY(&s_settings, &copy, sizeof(copy));
}

static void test_small_buffer_gives_zero(void)
{
    char text[16];
    TEST_ASSERT_EQUAL(0, Settings_ToJson(&s_settings, text, sizeof(text)));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_defaults_to_json_hides_password);
    RUN_TEST(test_password_never_leaves);
    RUN_TEST(test_partial_update);
    RUN_TEST(test_out_of_range_rejected_with_name);
    RUN_TEST(test_all_or_nothing);
    RUN_TEST(test_choice_words);
    RUN_TEST(test_cross_field_checks);
    RUN_TEST(test_volume_limit_wins);
    RUN_TEST(test_wrong_types_rejected);
    RUN_TEST(test_unknown_key_ignored);
    RUN_TEST(test_round_trip);
    RUN_TEST(test_small_buffer_gives_zero);
    return UNITY_END();
}
