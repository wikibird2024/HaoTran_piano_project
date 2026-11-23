#ifndef LINK_PROTOCOL_H
#define LINK_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The link between the piano and the PC app, the same over USB serial and
   BLE. Spec: Docs/protocol.md. Byte-exact examples: protocol/test_vectors.json
   (the C and the Rust code both test against them).

   Frame before COBS:  type u8 | seq u16 LE | body | crc32 LE (over type..body)
   On the wire:        COBS(frame) then one 0x00 byte as the end mark.

   Pure code, no RTOS. A decoder belongs to one transport (one task). */

#define LINK_PROTOCOL_BODY_MAX_BYTES    1024U
#define LINK_PROTOCOL_HEADER_BYTES      3U /* type + seq */
#define LINK_PROTOCOL_CRC_BYTES         4U
#define LINK_PROTOCOL_FRAME_MAX_BYTES   (LINK_PROTOCOL_HEADER_BYTES + LINK_PROTOCOL_BODY_MAX_BYTES + LINK_PROTOCOL_CRC_BYTES)
/* COBS adds 1 byte per 254, plus the 0x00 end mark. */
#define LINK_PROTOCOL_ENCODED_MAX_BYTES (LINK_PROTOCOL_FRAME_MAX_BYTES + (LINK_PROTOCOL_FRAME_MAX_BYTES / 254U) + 2U)
#define LINK_PROTOCOL_VERSION           1U
#define LINK_PROTOCOL_OTA_WINDOW_FRAMES 4U    /* PC may send this many OTA_DATA frames before an ACK */
#define LINK_PROTOCOL_OTA_CHUNK_BYTES   1000U /* data bytes per OTA_DATA frame */

/* Same names in the PC app (pc-app/crates/piano_protocol/src/protocol.rs). */
typedef enum {
    PROTO_CMD_HELLO                = 0x01, /* PC -> piano, reply DEVICE_INFO */
    PROTO_CMD_DEVICE_INFO          = 0x02, /* piano -> PC, JSON */
    PROTO_CMD_LOG                  = 0x03, /* piano -> PC, text line */
    PROTO_CMD_KEY_EVENT            = 0x04, /* piano -> PC, link_key_event_body_t */
    PROTO_CMD_GET_SETTINGS         = 0x05, /* PC -> piano, reply SETTINGS */
    PROTO_CMD_SETTINGS             = 0x06, /* piano -> PC, JSON */
    PROTO_CMD_SET_SETTINGS         = 0x07, /* PC -> piano, JSON (only the fields to change), reply SETTINGS */
    PROTO_CMD_PLAY_NOTE            = 0x08, /* PC -> piano, link_play_note_body_t, reply ACK */
    PROTO_CMD_GET_STATS            = 0x09, /* PC -> piano, reply STATS */
    PROTO_CMD_STATS                = 0x0A, /* piano -> PC, JSON */
    PROTO_CMD_WIFI_SET             = 0x0B, /* PC -> piano, JSON {"ssid","password"}, reply ACK */
    PROTO_CMD_OTA_BEGIN            = 0x10, /* PC -> piano, link_ota_begin_body_t, reply ACK */
    PROTO_CMD_OTA_DATA             = 0x11, /* PC -> piano, link_ota_data_header_t + bytes, reply ACK */
    PROTO_CMD_OTA_END              = 0x12, /* PC -> piano, empty, reply ACK when the image checks out */
    PROTO_CMD_OTA_FROM_URL         = 0x13, /* PC -> piano, URL text, reply ACK, then OTA_STATUS */
    PROTO_CMD_OTA_STATUS           = 0x14, /* piano -> PC, JSON */
    PROTO_CMD_OTA_ABORT            = 0x15, /* PC -> piano, empty, reply ACK */
    PROTO_CMD_ALL_NOTES_OFF        = 0x16, /* PC -> piano, empty, reply ACK: STOP ALL silences the piano */
    PROTO_CMD_REBOOT               = 0x20, /* PC -> piano, reply ACK, then restart */
    PROTO_CMD_REBOOT_TO_BOOTLOADER = 0x21, /* PC -> piano, reply ACK, then ROM download mode */
    PROTO_CMD_ACK                  = 0x7E, /* reply, same seq as the request */
    PROTO_CMD_NACK                 = 0x7F, /* reply, link_nack_header_t + text */
} link_command_t;

typedef enum {
    PROTO_ERROR_NONE             = 0,
    PROTO_ERROR_UNKNOWN_COMMAND  = 1,
    PROTO_ERROR_BAD_BODY         = 2,
    PROTO_ERROR_BUSY             = 3,
    PROTO_ERROR_OTA_NOT_STARTED  = 4,
    PROTO_ERROR_OTA_WRONG_OFFSET = 5, /* detail = the offset the piano expects */
    PROTO_ERROR_OTA_FAILED       = 6,
    PROTO_ERROR_BAD_SETTINGS     = 7,
    PROTO_ERROR_NOT_ALLOWED      = 8, /* e.g. update while battery is low */
} link_error_t;

/* Fixed bodies. Little-endian, same as the ESP32-S3 and the PC, so the
   packed structs match the wire byte for byte. */
typedef struct __attribute__((packed)) {
    uint8_t key_index;
    uint8_t is_pressed;
    uint8_t velocity;
    uint8_t midi_note; /* LINK_PROTOCOL_NO_NOTE when the key gives no note */
} link_key_event_body_t;
_Static_assert(sizeof(link_key_event_body_t) == 4U, "wire size");
#define LINK_PROTOCOL_NO_NOTE 0xFFU

typedef struct __attribute__((packed)) {
    uint8_t midi_note;
    uint8_t velocity; /* 0 = note off */
} link_play_note_body_t;
_Static_assert(sizeof(link_play_note_body_t) == 2U, "wire size");

#define LINK_PROTOCOL_SHA256_BYTES 32U
typedef struct __attribute__((packed)) {
    uint32_t image_size_bytes;
    uint8_t  image_sha256[LINK_PROTOCOL_SHA256_BYTES];
} link_ota_begin_body_t;
_Static_assert(sizeof(link_ota_begin_body_t) == 36U, "wire size");

typedef struct __attribute__((packed)) {
    uint32_t offset_bytes; /* the image bytes follow this header */
} link_ota_data_header_t;
_Static_assert(sizeof(link_ota_data_header_t) == 4U, "wire size");

typedef struct __attribute__((packed)) {
    uint8_t  error_code; /* link_error_t; a text message follows */
    uint32_t detail;
} link_nack_header_t;
_Static_assert(sizeof(link_nack_header_t) == 5U, "wire size");

typedef struct {
    uint8_t        type;
    uint16_t       seq;
    const uint8_t *body; /* points into the decoder; valid until its next push */
    uint16_t       body_len;
} link_frame_t;

typedef struct {
    uint8_t  encoded[LINK_PROTOCOL_ENCODED_MAX_BYTES];
    size_t   encoded_len;
    bool     is_overflow; /* frame too long: drop bytes until the next end mark */
    uint8_t  decoded[LINK_PROTOCOL_FRAME_MAX_BYTES];
    uint32_t good_frame_count;
    uint32_t crc_error_count;
    uint32_t framing_error_count;
} link_decoder_t;

/* CRC-32 (IEEE 802.3, the zlib one). */
uint32_t LinkProtocol_Crc32(const uint8_t *bytes, size_t len);

/* COBS. Both return the output length, or 0 on a bad input or a too small output. */
size_t LinkProtocol_CobsEncode(const uint8_t *input, size_t input_len, uint8_t *output, size_t output_size);
size_t LinkProtocol_CobsDecode(const uint8_t *input, size_t input_len, uint8_t *output, size_t output_size);

/* Builds a full wire frame (with the 0x00 end mark) into output. Returns the
   byte count, or 0 if the body is too long or output too small. */
size_t LinkProtocol_Encode(uint8_t        type,
                           uint16_t       seq,
                           const uint8_t *body,
                           size_t         body_len,
                           uint8_t       *output,
                           size_t         output_size);

void LinkProtocol_DecoderInit(link_decoder_t *decoder);

/* Feeds one received byte. Returns true when it completes a good frame,
   and fills frame. Bad frames are counted and dropped. */
bool LinkProtocol_DecoderPush(link_decoder_t *decoder, uint8_t byte, link_frame_t *frame);

#endif /* LINK_PROTOCOL_H */
