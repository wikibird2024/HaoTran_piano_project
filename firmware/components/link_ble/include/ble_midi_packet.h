#ifndef BLE_MIDI_PACKET_H
#define BLE_MIDI_PACKET_H

#include "note_router.h"

#include <stddef.h>
#include <stdint.h>

/* BLE MIDI packet format (MIDI over Bluetooth LE spec): one header byte with
   the high 6 bits of a 13-bit ms timestamp, then per message a timestamp
   byte (low 7 bits) and the MIDI bytes. Pure code, host tested. */

#define BLE_MIDI_TIMESTAMP_MASK 0x1FFFU

/* Packs messages into one packet. Stops at the first message that does not
   fit; *packed_count says how many went in. Returns the packet length. */
size_t BleMidi_EncodePacket(const midi_message_t *messages,
                            size_t                message_count,
                            uint16_t              timestamp_ms,
                            uint8_t              *packet,
                            size_t                packet_size,
                            size_t               *packed_count);

/* Reads channel messages from a packet (running status allowed). System
   messages (SysEx, real time) end the read; v1 does not use them. Returns
   the number of messages written. */
size_t BleMidi_DecodePacket(const uint8_t *packet, size_t packet_len, midi_message_t *messages, size_t max_messages);

#endif /* BLE_MIDI_PACKET_H */
