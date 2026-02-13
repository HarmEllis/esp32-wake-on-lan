#include "storage.h"
#include "led.h"
#include "wifi.h"
#include "wol.h"
#include "improv.h"
#include "auth.h"
#include "http_server.h"
#include "button.h"
#include "esp_log.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";

static void start_mdns(void)
{
    char hostname[HOSTNAME_MAX_LEN];
    storage_get_hostname(hostname, sizeof(hostname));

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set(hostname);
    mdns_instance_name_set("ESP32 Wake-on-LAN");
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "mDNS started: %s.local", hostname);
}

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32 Wake-on-LAN starting...");

    /* 1. Storage (NVS) */
    ESP_ERROR_CHECK(storage_init());

    /* 2. LED status indicator */
    ESP_ERROR_CHECK(led_init());

    /* 3. Auth module */
    ESP_ERROR_CHECK(auth_init());

    /* 3b. Boot button (hold 10s = factory reset) */
    ESP_ERROR_CHECK(button_init());

    /* 4. Start Improv WiFi Serial provisioning (always runs) */
    ESP_ERROR_CHECK(improv_start());

    /* 5. WiFi — connect if credentials exist */
    if (storage_has_wifi_creds()) {
        ESP_LOGI(TAG, "WiFi credentials found, connecting...");
        esp_err_t err = wifi_init_sta();
        if (err == ESP_OK) {
            /* 6. HTTP server */
            ESP_ERROR_CHECK(http_server_start());

            /* 7. mDNS */
            start_mdns();
        } else {
            ESP_LOGW(TAG, "WiFi connection failed, waiting for provisioning via Improv Serial");
            led_set_state(LED_ERROR);
        }
    } else {
        ESP_LOGI(TAG, "No WiFi credentials, waiting for Improv Serial provisioning");
        led_set_state(LED_ERROR);
    }

    /* Main loop: monitor for post-provisioning startup */
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));

        /* If WiFi just became connected and server isn't running, start it */
        if (wifi_is_connected() && !http_server_is_running()) {
            ESP_LOGI(TAG, "WiFi connected post-provisioning, starting services...");
            http_server_start();
            start_mdns();
        }
    }
}
