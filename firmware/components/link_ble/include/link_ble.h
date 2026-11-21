#ifndef LINK_BLE_H
#define LINK_BLE_H

#include "note_router.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bluetooth LE with NimBLE: two GATT services.
   - BLE MIDI (standard): open to any phone or tablet synth app.
   - Piano link: the link protocol to the PC app. Writes need an
     authenticated pairing: the PC types the 6-digit code shown on the
     piano screen, so nobody nearby can change settings or flash firmware.
   Callbacks run in the NimBLE host task: they must not block. */

typedef struct {
    const char *device_name;
    void (*on_link_bytes)(const uint8_t *bytes, size_t len);
    void (*on_link_closed)(void);
    void (*on_midi_in)(const midi_message_t *message);
    void (*on_passkey)(uint32_t passkey); /* show it; 0 = pairing over, hide it */
} link_ble_config_t;

bool LinkBle_Start(const link_ble_config_t *config);

/* Thread safe, never blocks: messages go to a queue that the BLE MIDI task
   sends. Returns false when nobody subscribed or the queue is full. */
bool     LinkBle_SendMidi(const midi_message_t *messages, size_t count);
uint32_t LinkBle_GetDroppedMidiCount(void);
/* May wait up to ~100 ms for stack buffers: link task only. */
bool LinkBle_SendLinkBytes(const uint8_t *bytes, size_t len);

uint8_t LinkBle_GetConnectionCount(void);
bool    LinkBle_IsLinkOpen(void);

#endif /* LINK_BLE_H */
