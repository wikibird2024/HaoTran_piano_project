#ifndef LINK_USB_H
#define LINK_USB_H

#include "note_router.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Native USB port as one composite device "Piano64": USB MIDI (notes to the
   PC) and a CDC serial port (the link protocol to the PC app). Callbacks
   run in the USB tasks: they must not block. */

typedef struct {
    const char *serial_number; /* shown to the PC; use the chip MAC */
    void (*on_link_bytes)(const uint8_t *bytes, size_t len);
    void (*on_midi_in)(const midi_message_t *message);
    void (*on_serial_open_change)(bool is_open);
} link_usb_config_t;

bool LinkUsb_Start(const link_usb_config_t *config);

/* Thread safe. Dropped (returns false) when no PC is listening. */
bool LinkUsb_SendMidi(const midi_message_t *messages, size_t count);
bool LinkUsb_SendLinkBytes(const uint8_t *bytes, size_t len);

bool LinkUsb_IsMidiMounted(void);
bool LinkUsb_IsSerialOpen(void);

#endif /* LINK_USB_H */
