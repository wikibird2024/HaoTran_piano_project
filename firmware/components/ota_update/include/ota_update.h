#ifndef OTA_UPDATE_H
#define OTA_UPDATE_H

#include "link_protocol.h"

#include <stdbool.h>
#include <stdint.h>

/* Firmware update into the free app slot, from the PC link (USB or BLE) or
   from an HTTPS URL. One update at a time; thread safe.

   Safety: the image must be a Piano64 app (project name check), its SHA-256
   must match, and ESP-IDF checks the image before it is made bootable. The
   new app boots once on trial: main must call Ota_MarkRunningApp(true) after
   its self-test, or the bootloader goes back to the old app. */

#define OTA_MESSAGE_MAX_CHARS 63U

typedef enum {
    OTA_STATE_IDLE = 0,
    OTA_STATE_RECEIVING,       /* from the PC */
    OTA_STATE_CONNECTING_WIFI, /* URL update */
    OTA_STATE_DOWNLOADING,     /* URL update */
    OTA_STATE_READY,           /* written and checked: restart to run it */
    OTA_STATE_FAILED,
} ota_state_t;

typedef enum {
    OTA_SOURCE_NONE = 0,
    OTA_SOURCE_USB,
    OTA_SOURCE_BLE,
    OTA_SOURCE_URL,
} ota_source_t;

typedef struct {
    ota_state_t  state;
    ota_source_t source;
    uint32_t     received_bytes;
    uint32_t     total_bytes; /* 0 if not known yet */
    char         message[OTA_MESSAGE_MAX_CHARS + 1U];
} ota_status_t;

/* on_status_change runs in the caller's or the OTA task; keep it short. */
void Ota_Init(void (*on_status_change)(void));

link_error_t Ota_Begin(ota_source_t source, uint32_t image_size_bytes, const uint8_t image_sha256[LINK_PROTOCOL_SHA256_BYTES]);

/* Data must come in order. On PROTO_ERROR_OTA_WRONG_OFFSET, expected_offset
   says where the PC must go on from. */
link_error_t Ota_Write(ota_source_t source, uint32_t offset_bytes, const uint8_t *bytes, size_t len, uint32_t *expected_offset);
link_error_t Ota_End(ota_source_t source);

/* Stops an upload, but only one from this source (one PC cannot cancel
   another's). A URL download runs to its end. */
void Ota_Abort(ota_source_t source);

/* An upload with no data for this long is dropped at the next OTA_BEGIN. */
#define OTA_STALE_UPLOAD_MS 15000U

/* Joins WiFi and downloads in a background task. Returns at once. */
link_error_t Ota_StartFromUrl(const char *url, const char *wifi_ssid, const char *wifi_password);

void Ota_GetStatus(ota_status_t *status);
bool Ota_IsBusy(void);

/* True if this app is on its trial boot after an update. */
bool Ota_IsPendingVerify(void);

/* Keeps this app (is_healthy) or rolls back to the old one and restarts. */
void Ota_MarkRunningApp(bool is_healthy);

const char *Ota_StateName(ota_state_t state);

#endif /* OTA_UPDATE_H */
