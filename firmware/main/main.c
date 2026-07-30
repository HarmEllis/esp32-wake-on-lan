#include "storage.h"
#include "led.h"
#include "wifi.h"
#include "wol.h"
#include "improv.h"
#include "auth.h"
#include "http_server.h"
#include "button.h"
#include "ota_client.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

static const char *TAG = "main";

#define GOT_IP_BIT BIT0

/* Poll cadence for the service loop. Fast right after an IP event, because the
 * WiFi supervisor may not have processed its own copy of that event yet; slow
 * otherwise, as a heartbeat so a dropped event can never leave the services
 * down for good. */
#define SERVICE_POLL_FAST_MS  250
#define SERVICE_POLL_SLOW_MS  30000
#define SERVICE_FAST_TRIES    20     /* 5 s */

static EventGroupHandle_t s_net_events;
static bool s_mdns_inited;
static bool s_mdns_ready;

/* mDNS is initialized exactly once. The service record is not bound to a
 * specific address — the mdns component tracks interface and address changes
 * itself — so there is nothing to re-register when the IP changes.
 *
 * Returns false when anything failed, so the caller can retry instead of
 * advertising a service that was never registered. */
static bool start_mdns(void)
{
    if (s_mdns_ready) return true;

    /* "Initialized" is tracked separately from "service registered". A retry
     * after a partial failure would otherwise call mdns_init() again, get
     * ESP_ERR_INVALID_STATE, and never reach the step that actually failed. */
    if (!s_mdns_inited) {
        esp_err_t err = mdns_init();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "mDNS init failed: %s", esp_err_to_name(err));
            return false;
        }
        s_mdns_inited = true;
    }

    char hostname[HOSTNAME_MAX_LEN];
    storage_get_hostname(hostname, sizeof(hostname));

    esp_err_t err = mdns_hostname_set(hostname);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS hostname failed: %s", esp_err_to_name(err));
        return false;
    }

    err = mdns_instance_name_set("ESP32 Wake-on-LAN");
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS instance name failed: %s", esp_err_to_name(err));
        return false;
    }

    err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    if (err == ESP_ERR_INVALID_ARG) {
        /* Already registered by an earlier partially-successful attempt. */
        ESP_LOGD(TAG, "mDNS service already present");
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS service add failed: %s", esp_err_to_name(err));
        return false;
    }

    s_mdns_ready = true;
    ESP_LOGI(TAG, "mDNS started: %s.local", hostname);
    return true;
}

static void got_ip_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    xEventGroupSetBits(s_net_events, GOT_IP_BIT);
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

    s_net_events = xEventGroupCreate();
    ESP_ERROR_CHECK(s_net_events ? ESP_OK : ESP_ERR_NO_MEM);

    /* 5. WiFi. The supervisor task retries forever on its own, so boot never
     *    blocks on the network and a missing AP is not a terminal state.
     *
     *    The netif stack and default event loop have to exist before any
     *    handler can be registered, and we want ours registered before the
     *    station comes up so the first GOT_IP is never missed. Both calls are
     *    safe to repeat; wifi_start() tolerates them already being done. */
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &got_ip_handler, NULL, NULL));

    /* Whether every local subsystem came up. It decides, further down, if a
     * freshly installed image is allowed to confirm itself. */
    bool self_test_ok = true;

    err = wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi start failed: %s", esp_err_to_name(err));
        self_test_ok = false;
    }

    /* 5b. Improv Serial provisioning, started only after the WiFi stack is up.
     *     A host that sends credentials the instant the port opens would
     *     otherwise have them stored and then be told provisioning failed. */
    ESP_ERROR_CHECK(improv_start());

    /* 5c. OTA worker. */
    err = ota_client_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA client start failed: %s", esp_err_to_name(err));
        self_test_ok = false;
    }

    /* Everything above is the local self-test: NVS opened, the LED, auth and
     * button drivers came up, the WiFi supervisor and the OTA worker started,
     * and the app descriptor is readable. That is the whole basis on which a
     * freshly installed image confirms itself — deliberately not connectivity,
     * because an image that boots during an AP outage is still a healthy image
     * and rolling it back would be exactly wrong.
     *
     * If any of it failed, say nothing: the bootloader then rolls back on the
     * next restart, which is precisely what a new image that broke the WiFi
     * stack or the updater deserves. Confirming it here would strand the
     * device on firmware that cannot be reached or replaced. */
    if (self_test_ok) {
        ota_client_mark_image_valid();
    } else {
        ESP_LOGE(TAG, "Local self-tests failed; leaving the image unconfirmed "
                      "so the bootloader can roll back");
    }

    /* 6. Bring the network services up on the first IP, not on a poll loop.
     *    They stay up across later reconnects: httpd listens on INADDR_ANY and
     *    mDNS follows address changes by itself. */
    /* 0 = sleep until the next IP event. Only used once everything is actually
     * up; until then we always keep a timeout so no single event is
     * load-bearing. */
    uint32_t retry_ms = SERVICE_POLL_SLOW_MS;
    uint32_t svc_retry_ms = 0;
    uint32_t fast_tries = 0;

    while (1) {
        TickType_t wait = retry_ms ? pdMS_TO_TICKS(retry_ms) : portMAX_DELAY;
        EventBits_t bits = xEventGroupWaitBits(s_net_events, GOT_IP_BIT,
                                               pdTRUE, pdFALSE, wait);

        if (!wifi_is_connected()) {
            /* The IP event handler runs on whichever core takes the event and
             * can beat the supervisor to it by a few milliseconds, so an event
             * seen here does not yet mean the link is published as up. Consume
             * the event and poll briefly instead of going back to sleep on a
             * notification that has already fired and will not repeat. */
            if (bits & GOT_IP_BIT) fast_tries = SERVICE_FAST_TRIES;

            if (fast_tries) {
                fast_tries--;
                retry_ms = SERVICE_POLL_FAST_MS;
            } else {
                retry_ms = SERVICE_POLL_SLOW_MS;
            }
            continue;
        }

        fast_tries = 0;

        if (!http_server_is_running()) {
            ESP_LOGI(TAG, "Network up, starting services...");
            err = http_server_start();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "HTTP server start failed: %s", esp_err_to_name(err));
            }
        }

        /* Only advertise once the HTTP server is actually accepting, otherwise
         * mDNS would point clients at a service that is not there. */
        bool ok = http_server_is_running() && start_mdns();

        if (ok) {
            /* Recorded for observability only; the rollback decision was
             * already made from local self-tests at boot. */
            ota_client_note_network_up();
            retry_ms = 0;
            svc_retry_ms = 0;
        } else {
            /* Bounded backoff so a transient failure is retried while we stay
             * connected, instead of waiting for another IP event that may
             * never come. Tracked separately from the poll cadence above, which
             * would otherwise start this backoff at its own 30 s ceiling. */
            svc_retry_ms = svc_retry_ms ?
                (svc_retry_ms < 30000 ? svc_retry_ms * 2 : 30000) : 2000;
            retry_ms = svc_retry_ms;
            ESP_LOGW(TAG, "Service startup incomplete, retrying in %u ms",
                     (unsigned)retry_ms);
        }
    }
}
