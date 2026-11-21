#include "ble_midi_packet.h"

#include "unity.h"

void setUp(void)
{
}

void tearDown(void)
{
}

static void test_encode_two_notes(void)
{
    midi_message_t messages[2] = {{{0x90U, 60U, 100U}, 3U}, {{0x80U, 62U, 0U}, 3U}};
    uint8_t        packet[20];
    size_t         packed = 0U;
    size_t         len    = BleMidi_EncodePacket(messages, 2U, 0x1234U, packet, sizeof(packet), &packed);
    /* 0x1234 & 0x1FFF = 0x1234: high 6 bits 0x24, low 7 bits 0x34 */
    const uint8_t expected[] = {0xA4U, 0xB4U, 0x90U, 60U, 100U, 0xB4U, 0x80U, 62U, 0U};
    TEST_ASSERT_EQUAL(2, packed);
    TEST_ASSERT_EQUAL(sizeof(expected), len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, packet, sizeof(expected));
}

static void test_encode_stops_when_full(void)
{
    midi_message_t messages[3] = {{{0x90U, 60U, 1U}, 3U}, {{0x90U, 61U, 1U}, 3U}, {{0x90U, 62U, 1U}, 3U}};
    uint8_t        packet[10];
    size_t         packed = 0U;
    size_t         len    = BleMidi_EncodePacket(messages, 3U, 0U, packet, sizeof(packet), &packed);
    TEST_ASSERT_EQUAL(2, packed);
    TEST_ASSERT_EQUAL(9, len);
}

static void test_decode_running_status_and_program_change(void)
{
    const uint8_t  packet[] = {0x80U, 0x81U, 0x90U, 60U, 100U, 62U, 90U, 0x82U, 0xC0U, 5U};
    midi_message_t messages[4];
    TEST_ASSERT_EQUAL(3, BleMidi_DecodePacket(packet, sizeof(packet), messages, 4U));
    TEST_ASSERT_EQUAL_HEX8(0x90U, messages[1].bytes[0]);
    TEST_ASSERT_EQUAL(62, messages[1].bytes[1]);
    TEST_ASSERT_EQUAL(0xC0U, messages[2].bytes[0]);
    TEST_ASSERT_EQUAL(2, messages[2].len);
}

static void test_decode_bad_packets(void)
{
    midi_message_t messages[4];
    const uint8_t  no_header[]  = {0x10U, 0x90U, 60U, 100U};
    const uint8_t  cut[]        = {0x80U, 0x80U, 0x90U, 60U};
    const uint8_t  sysex[]      = {0x80U, 0x80U, 0xF0U, 0x01U, 0xF7U};
    const uint8_t  no_status[]  = {0x80U, 0x80U, 60U, 100U};
    TEST_ASSERT_EQUAL(0, BleMidi_DecodePacket(no_header, sizeof(no_header), messages, 4U));
    TEST_ASSERT_EQUAL(0, BleMidi_DecodePacket(cut, sizeof(cut), messages, 4U));
    TEST_ASSERT_EQUAL(0, BleMidi_DecodePacket(sysex, sizeof(sysex), messages, 4U));
    TEST_ASSERT_EQUAL(0, BleMidi_DecodePacket(no_status, sizeof(no_status), messages, 4U));
}

static void test_round_trip(void)
{
    midi_message_t messages[3] = {{{0x91U, 40U, 7U}, 3U}, {{0xB1U, 64U, 127U}, 3U}, {{0x81U, 40U, 0U}, 3U}};
    uint8_t        packet[32];
    size_t         packed = 0U;
    size_t         len    = BleMidi_EncodePacket(messages, 3U, 8000U, packet, sizeof(packet), &packed);
    midi_message_t decoded[3];
    TEST_ASSERT_EQUAL(3, BleMidi_DecodePacket(packet, len, decoded, 3U));
    for (size_t i = 0U; i < 3U; i++) {
        TEST_ASSERT_EQUAL_HEX8_ARRAY(messages[i].bytes, decoded[i].bytes, 3U);
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_encode_two_notes);
    RUN_TEST(test_encode_stops_when_full);
    RUN_TEST(test_decode_running_status_and_program_change);
    RUN_TEST(test_decode_bad_packets);
    RUN_TEST(test_round_trip);
    return UNITY_END();
}
