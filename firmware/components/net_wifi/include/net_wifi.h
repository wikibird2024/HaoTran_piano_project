#ifndef NET_WIFI_H
#define NET_WIFI_H

#include <stdbool.h>
#include <stdint.h>

/* WiFi station, used only while downloading a firmware update: the radio
   stays off otherwise (saves battery, leaves the air to BLE MIDI).
   Call from one task at a time (the OTA task). */

/* Starts WiFi and waits up to timeout_ms for an IP address. */
bool NetWifi_Connect(const char *ssid, const char *password, uint32_t timeout_ms);
void NetWifi_Stop(void);

#endif /* NET_WIFI_H */
