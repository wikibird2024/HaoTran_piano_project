#include "link_protocol.h"

#include "cJSON.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEX_BUFFER_BYTES 4096U

static cJSON *s_vectors;

static size_t hex_to_bytes(const char *hex, uint8_t *bytes, size_t bytes_size)
{
    size_t len = strlen(hex) / 2U;
    TEST_ASSERT_TRUE(len <= bytes_size);
    for (size_t i = 0U; i < len; i++) {
        unsigned int byte = 0U;
        TEST_ASSERT_EQUAL(1, sscanf(&hex[i * 2U], "%2x", &byte));
        bytes[i] = (uint8_t)byte;
    }
    return len;
}

static cJSON *load_vectors(void)
{
    FILE *file = fopen(TEST_VECTORS_PATH, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, "protocol/test_vectors.json not found");
    (void)fseek(file, 0, SEEK_END);
    long size = ftell(file);
    (void)fseek(file, 0, SEEK_SET);
    char *text = malloc((size_t)size + 1U);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_EQUAL((size_t)size, fread(text, 1U, (size_t)size, file));
    text[size] = '\0';
    (void)fclose(file);
    cJSON *root = cJSON_Parse(text);
    free(text);
    TEST_ASSERT_NOT_NULL(root);
    return root;
}

void setUp(void)
{
}

void tearDown(void)
{
}

static void test_crc32_vectors(void)
{
    uint8_t      bytes[HEX_BUFFER_BYTES];
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(s_vectors, "crc32"))
    {
        size_t len      = hex_to_bytes(cJSON_GetObjectItem(item, "input_hex")->valuestring, bytes, sizeof(bytes));
        double expected = cJSON_GetObjectItem(item, "crc32")->valuedouble;
        TEST_ASSERT_EQUAL_UINT32((uint32_t)expected, LinkProtocol_Crc32(bytes, len));
    }
}

static void test_cobs_vectors_both_ways(void)
{
    uint8_t      input[HEX_BUFFER_BYTES];
    uint8_t      expected[HEX_BUFFER_BYTES];
    uint8_t      output[HEX_BUFFER_BYTES];
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(s_vectors, "cobs"))
    {
        const char *name         = cJSON_GetObjectItem(item, "name")->valuestring;
        size_t      input_len    = hex_to_bytes(cJSON_GetObjectItem(item, "input_hex")->valuestring, input, sizeof(input));
        size_t      expected_len = hex_to_bytes(cJSON_GetObjectItem(item, "encoded_hex")->valuestring, expected, sizeof(expected));

        size_t encoded_len = LinkProtocol_CobsEncode(input, input_len, output, sizeof(output));
        TEST_ASSERT_EQUAL_MESSAGE(expected_len, encoded_len, name);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(expected, output, expected_len, name);

        size_t decoded_len = LinkProtocol_CobsDecode(expected, expected_len, output, sizeof(output));
        TEST_ASSERT_EQUAL_MESSAGE(input_len, decoded_len, name);
        if (input_len > 0U) {
            TEST_ASSERT_EQUAL_MEMORY_MESSAGE(input, output, input_len, name);
        }
    }
}

static void test_frame_vectors_encode_and_decode(void)
{
    uint8_t      body[HEX_BUFFER_BYTES];
    uint8_t      wire[HEX_BUFFER_BYTES];
    uint8_t      output[HEX_BUFFER_BYTES];
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(s_vectors, "frames"))
    {
        const char *name     = cJSON_GetObjectItem(item, "name")->valuestring;
        uint8_t     type     = (uint8_t)cJSON_GetObjectItem(item, "type")->valueint;
        uint16_t    seq      = (uint16_t)cJSON_GetObjectItem(item, "seq")->valueint;
        size_t      body_len = hex_to_bytes(cJSON_GetObjectItem(item, "body_hex")->valuestring, body, sizeof(body));
        size_t      wire_len = hex_to_bytes(cJSON_GetObjectItem(item, "wire_hex")->valuestring, wire, sizeof(wire));

        size_t out_len = LinkProtocol_Encode(type, seq, body, body_len, output, sizeof(output));
        TEST_ASSERT_EQUAL_MESSAGE(wire_len, out_len, name);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(wire, output, wire_len, name);

        link_decoder_t decoder;
        link_frame_t   frame;
        LinkProtocol_DecoderInit(&decoder);
        for (size_t i = 0U; i < (wire_len - 1U); i++) {
            TEST_ASSERT_FALSE(LinkProtocol_DecoderPush(&decoder, wire[i], &frame));
        }
        TEST_ASSERT_TRUE_MESSAGE(LinkProtocol_DecoderPush(&decoder, wire[wire_len - 1U], &frame), name);
        TEST_ASSERT_EQUAL(type, frame.type);
        TEST_ASSERT_EQUAL(seq, frame.seq);
        TEST_ASSERT_EQUAL(body_len, frame.body_len);
        if (body_len > 0U) {
            TEST_ASSERT_EQUAL_MEMORY(body, frame.body, body_len);
        }
    }
}

static void test_command_numbers_match_vectors(void)
{
    const cJSON *commands = cJSON_GetObjectItem(s_vectors, "commands");
    TEST_ASSERT_EQUAL(PROTO_CMD_HELLO, cJSON_GetObjectItem(commands, "HELLO")->valueint);
    TEST_ASSERT_EQUAL(PROTO_CMD_OTA_DATA, cJSON_GetObjectItem(commands, "OTA_DATA")->valueint);
    TEST_ASSERT_EQUAL(PROTO_CMD_OTA_ABORT, cJSON_GetObjectItem(commands, "OTA_ABORT")->valueint);
    TEST_ASSERT_EQUAL(PROTO_CMD_ALL_NOTES_OFF, cJSON_GetObjectItem(commands, "ALL_NOTES_OFF")->valueint);
    TEST_ASSERT_EQUAL(PROTO_CMD_REBOOT_TO_BOOTLOADER, cJSON_GetObjectItem(commands, "REBOOT_TO_BOOTLOADER")->valueint);
    TEST_ASSERT_EQUAL(PROTO_CMD_NACK, cJSON_GetObjectItem(commands, "NACK")->valueint);
    TEST_ASSERT_EQUAL(22, cJSON_GetArraySize(commands));
}

static void test_bad_crc_is_counted_and_dropped(void)
{
    uint8_t wire[64];
    size_t  wire_len = LinkProtocol_Encode(PROTO_CMD_HELLO, 1U, NULL, 0U, wire, sizeof(wire));
    wire[1] ^= 0x40U; /* stays non-zero, so only the CRC can catch it */
    link_decoder_t decoder;
    link_frame_t   frame;
    LinkProtocol_DecoderInit(&decoder);
    bool is_good = false;
    for (size_t i = 0U; i < wire_len; i++) {
        is_good = LinkProtocol_DecoderPush(&decoder, wire[i], &frame);
    }
    TEST_ASSERT_FALSE(is_good);
    TEST_ASSERT_EQUAL(1, decoder.crc_error_count);
}

static void test_overflow_then_resync(void)
{
    link_decoder_t decoder;
    link_frame_t   frame;
    LinkProtocol_DecoderInit(&decoder);
    for (size_t i = 0U; i < 3000U; i++) {
        (void)LinkProtocol_DecoderPush(&decoder, 0x55U, &frame);
    }
    TEST_ASSERT_FALSE(LinkProtocol_DecoderPush(&decoder, 0x00U, &frame));
    TEST_ASSERT_EQUAL(1, decoder.framing_error_count);

    uint8_t wire[64];
    size_t  wire_len = LinkProtocol_Encode(PROTO_CMD_GET_STATS, 77U, NULL, 0U, wire, sizeof(wire));
    bool    is_good  = false;
    for (size_t i = 0U; i < wire_len; i++) {
        is_good = LinkProtocol_DecoderPush(&decoder, wire[i], &frame);
    }
    TEST_ASSERT_TRUE(is_good);
    TEST_ASSERT_EQUAL(77, frame.seq);
}

static void test_limits(void)
{
    static uint8_t big_body[LINK_PROTOCOL_BODY_MAX_BYTES + 1U];
    static uint8_t output[LINK_PROTOCOL_ENCODED_MAX_BYTES];
    TEST_ASSERT_EQUAL(0, LinkProtocol_Encode(PROTO_CMD_LOG, 0U, big_body, sizeof(big_body), output, sizeof(output)));
    TEST_ASSERT_NOT_EQUAL(0, LinkProtocol_Encode(PROTO_CMD_LOG, 0U, big_body, LINK_PROTOCOL_BODY_MAX_BYTES, output, sizeof(output)));
    TEST_ASSERT_EQUAL(0, LinkProtocol_Encode(PROTO_CMD_LOG, 0U, big_body, 10U, output, 8U));

    const uint8_t with_zero[] = {0x03U, 0x11U, 0x00U, 0x22U};
    uint8_t       decoded[8];
    TEST_ASSERT_EQUAL(0, LinkProtocol_CobsDecode(with_zero, sizeof(with_zero), decoded, sizeof(decoded)));
    const uint8_t too_short[] = {0x05U, 0x11U};
    TEST_ASSERT_EQUAL(0, LinkProtocol_CobsDecode(too_short, sizeof(too_short), decoded, sizeof(decoded)));
}

static void test_encoded_max_is_enough_for_worst_case(void)
{
    static uint8_t no_zero_body[LINK_PROTOCOL_BODY_MAX_BYTES];
    static uint8_t output[LINK_PROTOCOL_ENCODED_MAX_BYTES];
    memset(no_zero_body, 0xAA, sizeof(no_zero_body));
    size_t len = LinkProtocol_Encode(PROTO_CMD_OTA_DATA, 0xFFFFU, no_zero_body, sizeof(no_zero_body), output, sizeof(output));
    TEST_ASSERT_NOT_EQUAL(0, len);
    TEST_ASSERT_TRUE(len <= LINK_PROTOCOL_ENCODED_MAX_BYTES);
}

int main(void)
{
    s_vectors = load_vectors();
    UNITY_BEGIN();
    RUN_TEST(test_crc32_vectors);
    RUN_TEST(test_cobs_vectors_both_ways);
    RUN_TEST(test_frame_vectors_encode_and_decode);
    RUN_TEST(test_command_numbers_match_vectors);
    RUN_TEST(test_bad_crc_is_counted_and_dropped);
    RUN_TEST(test_overflow_then_resync);
    RUN_TEST(test_limits);
    RUN_TEST(test_encoded_max_is_enough_for_worst_case);
    int failures = UNITY_END();
    cJSON_Delete(s_vectors);
    return failures;
}
