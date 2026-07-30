#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define WIFI_BSSID_STR_LEN 18
#define WIFI_CAUSE_LEN     16

/** Snapshot of WiFi state. Filled atomically by wifi_get_stats(). */
typedef struct {
    bool     connected;
    char     ip[16];
    char     ssid[33];
    char     bssid[WIFI_BSSID_STR_LEN];
    uint8_t  channel;
    int8_t   rssi;
    uint32_t wifi_uptime_s;          /* time since the current association */
    uint32_t disconnect_count;
    uint32_t reconnect_count;
    uint32_t roam_count;
    uint8_t  last_disconnect_reason;

    /* Recovery record written by the previous boot just before a deliberate
     * restart. Without this the recovery reboot erases the very evidence
     * needed to tell an AP outage from bad credentials or a watchdog reset. */
    bool     recovery_valid;
    uint32_t recovery_outage_s;
    uint16_t recovery_attempts;
    uint8_t  recovery_reason;
    uint8_t  recovery_channel;
    int8_t   recovery_rssi;
    char     recovery_bssid[WIFI_BSSID_STR_LEN];
    char     recovery_cause[WIFI_CAUSE_LEN];
} wifi_stats_t;

/** Initialize the WiFi stack and start the supervisor task. Non-blocking:
 *  the supervisor keeps trying forever, so callers never wait on the network. */
esp_err_t wifi_start(void);

/** Request a (re)connect and wait for an IP, up to timeout_ms.
 *  Used by the Improv handshake, which must report success plus the device URL. */
esp_err_t wifi_connect_blocking(int timeout_ms);

/** Request a reconnect with the credentials currently in NVS and return at
 *  once. Safe to call from the HTTP server task. */
esp_err_t wifi_reconnect_async(void);

/** True only when the station holds an IP address. */
bool wifi_is_connected(void);

/** Current IP address as a string, empty when not connected. */
void wifi_get_ip_str(char *buf, size_t len);

/** Current RSSI in dBm, 0 when not connected. */
int8_t wifi_get_rssi(void);

/** Copy the full state snapshot. */
void wifi_get_stats(wifi_stats_t *out);
