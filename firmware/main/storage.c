#include "storage.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "storage";

#define NVS_WIFI_NS     "wifi"
#define NVS_TARGETS_NS  "targets"
#define NVS_CONFIG_NS   "config"

#define KEY_SSID        "ssid"
#define KEY_PASS        "pass"
#define KEY_TARGETS     "targets"
#define KEY_TARGET_CNT  "target_cnt"
#define KEY_PSK         "psk"
#define KEY_HOSTNAME    "hostname"

esp_err_t storage_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition truncated, erasing...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

/* WiFi credentials */

esp_err_t storage_set_wifi_creds(const char *ssid, const char *password)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_WIFI_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    err = nvs_set_str(h, KEY_SSID, ssid);
    if (err == ESP_OK) err = nvs_set_str(h, KEY_PASS, password);
    if (err == ESP_OK) err = nvs_commit(h);

    nvs_close(h);
    return err;
}

esp_err_t storage_get_wifi_ssid(char *ssid, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_WIFI_NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;

    err = nvs_get_str(h, KEY_SSID, ssid, &len);
    nvs_close(h);
    return err;
}

esp_err_t storage_get_wifi_pass(char *pass, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_WIFI_NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;

    err = nvs_get_str(h, KEY_PASS, pass, &len);
    nvs_close(h);
    return err;
}

bool storage_has_wifi_creds(void)
{
    char ssid[WIFI_SSID_MAX_LEN];
    return storage_get_wifi_ssid(ssid, sizeof(ssid)) == ESP_OK && ssid[0] != '\0';
}

/* WoL targets */

esp_err_t storage_get_targets(wol_target_t *targets, int *count)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_TARGETS_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        *count = 0;
        return (err == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : err;
    }

    uint8_t cnt = 0;
    err = nvs_get_u8(h, KEY_TARGET_CNT, &cnt);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *count = 0;
        nvs_close(h);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }

    if (cnt == 0) {
        *count = 0;
        nvs_close(h);
        return ESP_OK;
    }

    size_t blob_len = cnt * sizeof(wol_target_t);
    err = nvs_get_blob(h, KEY_TARGETS, targets, &blob_len);
    if (err == ESP_OK) {
        *count = cnt;
    } else {
        *count = 0;
    }

    nvs_close(h);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

esp_err_t storage_set_targets(const wol_target_t *targets, int count)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_TARGETS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    err = nvs_set_u8(h, KEY_TARGET_CNT, (uint8_t)count);
    if (err == ESP_OK && count > 0) {
        err = nvs_set_blob(h, KEY_TARGETS, targets, count * sizeof(wol_target_t));
    } else if (err == ESP_OK) {
        err = nvs_erase_key(h, KEY_TARGETS);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    }
    if (err == ESP_OK) err = nvs_commit(h);

    nvs_close(h);
    return err;
}

esp_err_t storage_add_target(const char *name, const uint8_t mac[MAC_ADDR_LEN])
{
    wol_target_t targets[MAX_TARGETS];
    int count = 0;
    esp_err_t err = storage_get_targets(targets, &count);
    if (err != ESP_OK) return err;

    if (count >= MAX_TARGETS) {
        ESP_LOGE(TAG, "Max targets (%d) reached", MAX_TARGETS);
        return ESP_ERR_NO_MEM;
    }

    wol_target_t *t = &targets[count];
    memcpy(t->mac, mac, MAC_ADDR_LEN);
    strncpy(t->name, name, TARGET_NAME_LEN - 1);
    t->name[TARGET_NAME_LEN - 1] = '\0';
    t->active = true;

    return storage_set_targets(targets, count + 1);
}

esp_err_t storage_update_target(int id, const char *name, const uint8_t mac[MAC_ADDR_LEN])
{
    wol_target_t targets[MAX_TARGETS];
    int count = 0;
    esp_err_t err = storage_get_targets(targets, &count);
    if (err != ESP_OK) return err;

    if (id < 0 || id >= count) return ESP_ERR_INVALID_ARG;

    if (name) {
        strncpy(targets[id].name, name, TARGET_NAME_LEN - 1);
        targets[id].name[TARGET_NAME_LEN - 1] = '\0';
    }
    if (mac) {
        memcpy(targets[id].mac, mac, MAC_ADDR_LEN);
    }

    return storage_set_targets(targets, count);
}

esp_err_t storage_delete_target(int id)
{
    wol_target_t targets[MAX_TARGETS];
    int count = 0;
    esp_err_t err = storage_get_targets(targets, &count);
    if (err != ESP_OK) return err;

    if (id < 0 || id >= count) return ESP_ERR_INVALID_ARG;

    /* Shift remaining targets down */
    for (int i = id; i < count - 1; i++) {
        targets[i] = targets[i + 1];
    }

    return storage_set_targets(targets, count - 1);
}

/* Config */

esp_err_t storage_set_psk(const char *psk)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_CONFIG_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    err = nvs_set_str(h, KEY_PSK, psk);
    if (err == ESP_OK) err = nvs_commit(h);

    nvs_close(h);
    return err;
}

esp_err_t storage_get_psk(char *psk, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_CONFIG_NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;

    err = nvs_get_str(h, KEY_PSK, psk, &len);
    nvs_close(h);
    return err;
}

bool storage_has_psk(void)
{
    char psk[PSK_MAX_LEN];
    return storage_get_psk(psk, sizeof(psk)) == ESP_OK && psk[0] != '\0';
}

esp_err_t storage_set_hostname(const char *hostname)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_CONFIG_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    err = nvs_set_str(h, KEY_HOSTNAME, hostname);
    if (err == ESP_OK) err = nvs_commit(h);

    nvs_close(h);
    return err;
}

esp_err_t storage_factory_reset(void)
{
    ESP_LOGW(TAG, "Factory reset: erasing all NVS data");
    esp_err_t err = nvs_flash_erase();
    if (err != ESP_OK) return err;
    return nvs_flash_init();
}

esp_err_t storage_get_hostname(char *hostname, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_CONFIG_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        strncpy(hostname, "esp32-wol", len);
        return ESP_OK;
    }

    err = nvs_get_str(h, KEY_HOSTNAME, hostname, &len);
    nvs_close(h);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        strncpy(hostname, "esp32-wol", len);
        return ESP_OK;
    }
    return err;
}
