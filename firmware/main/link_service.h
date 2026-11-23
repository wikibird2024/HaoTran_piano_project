#ifndef LINK_SERVICE_H
#define LINK_SERVICE_H

#include "key_logic.h"

#include "cJSON.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Runs the link protocol (Docs/protocol.md) for the PC app over USB serial
   and BLE in one task. Transports only hand over bytes; the link task
   decodes, answers on the same transport, and is the only one that sends
   link frames. */

typedef enum {
    LINK_TRANSPORT_USB = 0,
    LINK_TRANSPORT_BLE,
    LINK_TRANSPORT_COUNT
} link_transport_t;

typedef struct {
    bool (*send[LINK_TRANSPORT_COUNT])(const uint8_t *bytes, size_t len);
    void (*write_device_info)(cJSON *root); /* adds fields to DEVICE_INFO */
    void (*write_stats)(cJSON *root);       /* adds fields to STATS */
    /* False (with a reason) when an update must not start, e.g. low battery. */
    bool (*can_update)(char *reason, size_t reason_size);
    void (*before_update)(void); /* notes off, amp off */
    void (*all_notes_off)(void); /* PROTO_CMD_ALL_NOTES_OFF: keys, pedal and MIDI-in notes */
    void (*before_restart)(void);
} link_service_config_t;

bool LinkService_Start(const link_service_config_t *config);

/* From transport callbacks; never blocks (bytes are dropped if the buffer is full). */
void LinkService_ReceiveBytes(link_transport_t transport, const uint8_t *bytes, size_t len);

/* The PC on this transport went away (USB port closed, BLE unsubscribed). */
void LinkService_CloseSession(link_transport_t transport);

/* Any task; never blocks. Sent to every PC with an open session. */
void LinkService_PostKeyEvent(const key_event_t *event, int16_t midi_note);
void LinkService_PostOtaStatus(void);

bool LinkService_HasSession(link_transport_t transport);

#endif /* LINK_SERVICE_H */
