#include "link_protocol.h"

#include <string.h>

#define CRC32_POLYNOMIAL_REVERSED 0xEDB88320UL
#define CRC32_START               0xFFFFFFFFUL
#define COBS_BLOCK_MAX_CODE       0xFFU
#define BITS_PER_BYTE             8U
#define END_MARK                  0x00U

uint32_t LinkProtocol_Crc32(const uint8_t *bytes, size_t len)
{
    uint32_t crc = CRC32_START;
    for (size_t i = 0U; i < len; i++) {
        crc ^= bytes[i];
        for (uint32_t bit = 0U; bit < BITS_PER_BYTE; bit++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1U));
            crc           = (crc >> 1U) ^ (CRC32_POLYNOMIAL_REVERSED & mask);
        }
    }
    return ~crc;
}

size_t LinkProtocol_CobsEncode(const uint8_t *input, size_t input_len, uint8_t *output, size_t output_size)
{
    size_t  code_index        = 0U;
    size_t  out_index         = 1U;
    uint8_t code              = 1U;
    bool    is_last_block_set = false;

    if (output_size == 0U) {
        return 0U;
    }
    for (size_t i = 0U; i < input_len; i++) {
        if (input[i] != 0U) {
            if (out_index >= output_size) {
                return 0U;
            }
            output[out_index] = input[i];
            out_index++;
            code++;
        }
        if ((input[i] == 0U) || (code == COBS_BLOCK_MAX_CODE)) {
            output[code_index] = code;
            code               = 1U;
            code_index         = out_index;
            /* Canonical COBS: a full 254-byte block at the very end gets no
               empty block after it. */
            if ((input[i] == 0U) || ((i + 1U) < input_len)) {
                out_index++;
                if (code_index >= output_size) {
                    return 0U;
                }
            } else {
                is_last_block_set = true;
            }
        }
    }
    if (!is_last_block_set) {
        output[code_index] = code;
    }
    return out_index;
}

size_t LinkProtocol_CobsDecode(const uint8_t *input, size_t input_len, uint8_t *output, size_t output_size)
{
    size_t in_index  = 0U;
    size_t out_index = 0U;

    while (in_index < input_len) {
        uint8_t code = input[in_index];
        in_index++;
        if (code == 0U) {
            return 0U;
        }
        for (uint32_t i = 1U; i < code; i++) {
            if ((in_index >= input_len) || (input[in_index] == 0U) || (out_index >= output_size)) {
                return 0U;
            }
            output[out_index] = input[in_index];
            out_index++;
            in_index++;
        }
        if ((code != COBS_BLOCK_MAX_CODE) && (in_index < input_len)) {
            if (out_index >= output_size) {
                return 0U;
            }
            output[out_index] = 0U;
            out_index++;
        }
    }
    return out_index;
}

size_t LinkProtocol_Encode(uint8_t type, uint16_t seq, const uint8_t *body, size_t body_len, uint8_t *output, size_t output_size)
{
    uint8_t frame[LINK_PROTOCOL_FRAME_MAX_BYTES];

    if ((body_len > LINK_PROTOCOL_BODY_MAX_BYTES) || ((body_len > 0U) && (body == NULL))) {
        return 0U;
    }
    frame[0] = type;
    frame[1] = (uint8_t)(seq & 0xFFU);
    frame[2] = (uint8_t)(seq >> 8U);
    if (body_len > 0U) {
        memcpy(&frame[LINK_PROTOCOL_HEADER_BYTES], body, body_len);
    }
    size_t   frame_len = LINK_PROTOCOL_HEADER_BYTES + body_len;
    uint32_t crc       = LinkProtocol_Crc32(frame, frame_len);
    for (uint32_t i = 0U; i < LINK_PROTOCOL_CRC_BYTES; i++) {
        frame[frame_len + i] = (uint8_t)(crc >> (i * BITS_PER_BYTE));
    }
    frame_len += LINK_PROTOCOL_CRC_BYTES;

    size_t encoded_len = LinkProtocol_CobsEncode(frame, frame_len, output, output_size);
    if ((encoded_len == 0U) || (encoded_len >= output_size)) {
        return 0U;
    }
    output[encoded_len] = END_MARK;
    return encoded_len + 1U;
}

void LinkProtocol_DecoderInit(link_decoder_t *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
}

static bool finish_frame(link_decoder_t *decoder, link_frame_t *frame)
{
    size_t frame_len = LinkProtocol_CobsDecode(decoder->encoded, decoder->encoded_len, decoder->decoded, sizeof(decoder->decoded));
    if (frame_len < (LINK_PROTOCOL_HEADER_BYTES + LINK_PROTOCOL_CRC_BYTES)) {
        decoder->framing_error_count++;
        return false;
    }
    size_t   crc_offset   = frame_len - LINK_PROTOCOL_CRC_BYTES;
    uint32_t received_crc = 0U;
    for (uint32_t i = 0U; i < LINK_PROTOCOL_CRC_BYTES; i++) {
        received_crc |= ((uint32_t)decoder->decoded[crc_offset + i]) << (i * BITS_PER_BYTE);
    }
    if (received_crc != LinkProtocol_Crc32(decoder->decoded, crc_offset)) {
        decoder->crc_error_count++;
        return false;
    }
    frame->type     = decoder->decoded[0];
    frame->seq      = (uint16_t)(decoder->decoded[1] | ((uint16_t)decoder->decoded[2] << 8U));
    frame->body     = &decoder->decoded[LINK_PROTOCOL_HEADER_BYTES];
    frame->body_len = (uint16_t)(crc_offset - LINK_PROTOCOL_HEADER_BYTES);
    decoder->good_frame_count++;
    return true;
}

bool LinkProtocol_DecoderPush(link_decoder_t *decoder, uint8_t byte, link_frame_t *frame)
{
    if (byte != END_MARK) {
        if (decoder->encoded_len >= sizeof(decoder->encoded)) {
            decoder->is_overflow = true;
        } else {
            decoder->encoded[decoder->encoded_len] = byte;
            decoder->encoded_len++;
        }
        return false;
    }

    bool is_good = false;
    if (decoder->is_overflow) {
        decoder->framing_error_count++;
    } else if (decoder->encoded_len > 0U) {
        is_good = finish_frame(decoder, frame);
    } else {
        /* Empty frame: a lone end mark, used to resync. Not an error. */
    }
    decoder->encoded_len = 0U;
    decoder->is_overflow = false;
    return is_good;
}
