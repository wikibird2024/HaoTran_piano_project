#include "note_router.h"

#include "unity.h"

static midi_message_t s_messages[NOTE_ROUTER_MESSAGES_MAX];

void setUp(void)
{
    note_router_config_t config;
    NoteRouter_GetDefaultConfig(&config);
    NoteRouter_Init(&config);
}

void tearDown(void)
{
}

static size_t key(uint8_t key_index, bool is_pressed, uint8_t velocity)
{
    key_event_t event = {.key_index = key_index, .is_pressed = is_pressed, .velocity = velocity, .time_us = 0U};
    return NoteRouter_HandleKey(&event, s_messages, NOTE_ROUTER_MESSAGES_MAX);
}

static void assert_message(size_t index, uint8_t status, uint8_t first, uint8_t second)
{
    TEST_ASSERT_EQUAL_HEX8(status, s_messages[index].bytes[0]);
    TEST_ASSERT_EQUAL(first, s_messages[index].bytes[1]);
    TEST_ASSERT_EQUAL(second, s_messages[index].bytes[2]);
    TEST_ASSERT_EQUAL(3, s_messages[index].len);
}

static void test_key_zero_is_base_note(void)
{
    TEST_ASSERT_EQUAL(1, key(0U, true, 100U));
    assert_message(0, 0x90U, 36U, 100U);
    TEST_ASSERT_EQUAL(1, key(0U, false, 0U));
    assert_message(0, 0x80U, 36U, 0U);
}

static void test_octave_change_while_held_ends_the_right_note(void)
{
    key(5U, true, 80U);
    note_router_config_t config;
    NoteRouter_GetConfig(&config);
    config.octave_shift = 1;
    NoteRouter_SetConfig(&config);
    TEST_ASSERT_EQUAL(1, key(5U, false, 0U));
    assert_message(0, 0x80U, 41U, 0U);
    key(5U, true, 80U);
    assert_message(0, 0x90U, 53U, 80U);
}

static void test_note_out_of_range_is_dropped(void)
{
    note_router_config_t config;
    NoteRouter_GetDefaultConfig(&config);
    config.base_note    = 120U;
    config.octave_shift = 3;
    NoteRouter_Init(&config);
    TEST_ASSERT_EQUAL(0, key(20U, true, 100U));
    TEST_ASSERT_EQUAL(0, key(20U, false, 0U));
    TEST_ASSERT_EQUAL(-1, NoteRouter_NoteForKey(20U));
}

static void test_velocity_zero_press_is_sent_as_one(void)
{
    key(1U, true, 0U);
    assert_message(0, 0x90U, 37U, 1U);
}

static void test_pedal_sends_only_changes(void)
{
    TEST_ASSERT_EQUAL(1, NoteRouter_HandlePedal(true, s_messages, NOTE_ROUTER_MESSAGES_MAX));
    assert_message(0, 0xB0U, 64U, 127U);
    TEST_ASSERT_EQUAL(0, NoteRouter_HandlePedal(true, s_messages, NOTE_ROUTER_MESSAGES_MAX));
    TEST_ASSERT_EQUAL(1, NoteRouter_HandlePedal(false, s_messages, NOTE_ROUTER_MESSAGES_MAX));
    assert_message(0, 0xB0U, 64U, 0U);
}

static void test_all_notes_off(void)
{
    key(0U, true, 100U);
    key(63U, true, 100U);
    TEST_ASSERT_EQUAL(4, NoteRouter_AllNotesOff(s_messages, NOTE_ROUTER_MESSAGES_MAX));
    assert_message(0, 0x80U, 36U, 0U);
    assert_message(1, 0x80U, 99U, 0U);
    assert_message(2, 0xB0U, 64U, 0U);
    assert_message(3, 0xB0U, 123U, 0U);
    TEST_ASSERT_EQUAL(0, key(0U, false, 0U)); /* already ended */
}

static void test_all_keys_held_fit_in_max_messages(void)
{
    for (uint8_t key_index = 0U; key_index < KEY_LOGIC_KEY_COUNT; key_index++) {
        key(key_index, true, 100U);
    }
    TEST_ASSERT_EQUAL(NOTE_ROUTER_MESSAGES_MAX, NoteRouter_AllNotesOff(s_messages, NOTE_ROUTER_MESSAGES_MAX));
}

static void test_config_is_clamped_and_channel_used(void)
{
    note_router_config_t config;
    NoteRouter_GetDefaultConfig(&config);
    config.channel      = 20U;
    config.octave_shift = 9;
    config.transpose    = -40;
    NoteRouter_Init(&config);
    NoteRouter_GetConfig(&config);
    TEST_ASSERT_EQUAL(15, config.channel);
    TEST_ASSERT_EQUAL(3, config.octave_shift);
    TEST_ASSERT_EQUAL(-12, config.transpose);
    key(0U, true, 10U);
    assert_message(0, 0x9FU, 36U + 36U - 12U, 10U);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_key_zero_is_base_note);
    RUN_TEST(test_octave_change_while_held_ends_the_right_note);
    RUN_TEST(test_note_out_of_range_is_dropped);
    RUN_TEST(test_velocity_zero_press_is_sent_as_one);
    RUN_TEST(test_pedal_sends_only_changes);
    RUN_TEST(test_all_notes_off);
    RUN_TEST(test_all_keys_held_fit_in_max_messages);
    RUN_TEST(test_config_is_clamped_and_channel_used);
    return UNITY_END();
}
