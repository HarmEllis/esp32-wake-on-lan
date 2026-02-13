#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

#define MAX_TARGETS 16
#define MAC_ADDR_LEN 6
#define TARGET_NAME_LEN 32
#define PSK_MAX_LEN 64
#define HOSTNAME_MAX_LEN 32
#define WIFI_SSID_MAX_LEN 32
#define WIFI_PASS_MAX_LEN 64

typedef struct {
    uint8_t mac[MAC_ADDR_LEN];
    char name[TARGET_NAME_LEN];
    bool active;
} wol_target_t;

/** Initialize NVS and storage namespaces */
esp_err_t storage_init(void);

/** WiFi credentials */
esp_err_t storage_set_wifi_creds(const char *ssid, const char *password);
esp_err_t storage_get_wifi_ssid(char *ssid, size_t len);
esp_err_t storage_get_wifi_pass(char *pass, size_t len);
bool storage_has_wifi_creds(void);

/** WoL targets */
esp_err_t storage_get_targets(wol_target_t *targets, int *count);
esp_err_t storage_set_targets(const wol_target_t *targets, int count);
esp_err_t storage_add_target(const char *name, const uint8_t mac[MAC_ADDR_LEN]);
esp_err_t storage_update_target(int id, const char *name, const uint8_t mac[MAC_ADDR_LEN]);
esp_err_t storage_delete_target(int id);

/** Config: PSK and hostname */
esp_err_t storage_set_psk(const char *psk);
esp_err_t storage_get_psk(char *psk, size_t len);
bool storage_has_psk(void);

esp_err_t storage_set_hostname(const char *hostname);
esp_err_t storage_get_hostname(char *hostname, size_t len);

/** Erase all NVS data (factory reset) */
esp_err_t storage_factory_reset(void);
