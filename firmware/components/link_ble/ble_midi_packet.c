#include "ble_midi_packet.h"

#define HIGH_BIT              0x80U
#define TIMESTAMP_HIGH_SHIFT  7U
#define TIMESTAMP_HIGH_MASK   0x3FU
#define TIMESTAMP_LOW_MASK    0x7FU
#define STATUS_TYPE_MASK      0xF0U
#define SYSTEM_STATUS_MIN     0xF0U
#define STATUS_PROGRAM_CHANGE 0xC0U
#define STATUS_CHANNEL_PRESS  0xD0U
#define PACKET_HEADER_BYTES   1U
#define TIMESTAMP_BYTES       1U

static uint8_t data_len_for_status(uint8_t status)
{
    uint8_t type = status & STATUS_TYPE_MASK;
    return ((type == STATUS_PROGRAM_CHANGE) || (type == STATUS_CHANNEL_PRESS)) ? 1U : 2U;
}

size_t BleMidi_EncodePacket(const midi_message_t *messages,
                            size_t                message_count,
                            uint16_t              timestamp_ms,
                            uint8_t              *packet,
                            size_t                packet_size,
                            size_t               *packed_count)
{
    *packed_count = 0U;
    if (packet_size < PACKET_HEADER_BYTES) {
        return 0U;
    }
    uint16_t timestamp = timestamp_ms & BLE_MIDI_TIMESTAMP_MASK;
    size_t   len       = 0U;
    packet[len]        = (uint8_t)(HIGH_BIT | ((timestamp >> TIMESTAMP_HIGH_SHIFT) & TIMESTAMP_HIGH_MASK));
    len++;

    for (size_t i = 0U; i < message_count; i++) {
        const midi_message_t *message = &messages[i];
        if ((len + TIMESTAMP_BYTES + message->len) > packet_size) {
            break;
        }
        packet[len] = (uint8_t)(HIGH_BIT | (timestamp & TIMESTAMP_LOW_MASK));
        len++;
        for (uint8_t j = 0U; j < message->len; j++) {
            packet[len] = message->bytes[j];
            len++;
        }
        (*packed_count)++;
    }
    return (*packed_count > 0U) ? len : 0U;
}

size_t BleMidi_DecodePacket(const uint8_t *packet, size_t packet_len, midi_message_t *messages, size_t max_messages)
{
    size_t  count  = 0U;
    size_t  pos    = PACKET_HEADER_BYTES;
    uint8_t status = 0U;

    if ((packet_len < 2U) || ((packet[0] & HIGH_BIT) == 0U)) {
        return 0U;
    }
    while ((pos < packet_len) && (count < max_messages)) {
        if ((packet[pos] & HIGH_BIT) != 0U) {
            pos++; /* timestamp byte */
            if (pos >= packet_len) {
                break;
            }
            if ((packet[pos] & HIGH_BIT) != 0U) {
                status = packet[pos];
                pos++;
            }
        }
        if ((status == 0U) || (status >= SYSTEM_STATUS_MIN)) {
            break;
        }
        uint8_t data_len = data_len_for_status(status);
        if ((pos + data_len) > packet_len) {
            break;
        }
        midi_message_t *message = &messages[count];
        message->bytes[0]       = status;
        message->bytes[1]       = 0U;
        message->bytes[2]       = 0U;
        for (uint8_t j = 0U; j < data_len; j++) {
            if ((packet[pos + j] & HIGH_BIT) != 0U) {
                return count; /* data byte with the high bit: broken packet */
            }
            message->bytes[1U + j] = packet[pos + j];
        }
        message->len = (uint8_t)(1U + data_len);
        pos += data_len;
        count++;
    }
    return count;
}
