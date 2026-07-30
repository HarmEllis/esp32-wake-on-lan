#include "wifi.h"
#include "storage.h"
#include "led.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "wifi";

/* ── Tunables ────────────────────────────────────────────────── */

#define SUPERVISOR_TICK_MS      250     /* also bounds the watchdog interval */
#define CONNECT_TIMEOUT_MS      20000   /* per association attempt */
#define TEARDOWN_DEADLINE_MS    5000    /* hard limit on the disconnect drain */
#define TEARDOWN_QUIET_MS       400     /* silence that ends the drain */
#define BACKOFF_MIN_MS          1000
#define BACKOFF_MAX_MS          60000   /* we retry forever, so cap generously */
#define MAX_SCAN_APS            32
#define SCAN_MAX_TRIES          2
#define SCAN_RETRY_DELAY_MS     400

/* Restart the driver after this many failed rounds, before falling back to a
 * full reboot. A wedged driver often recovers from a stop/start. */
#define DRIVER_RESTART_AFTER    6
#define WIFI_DOWN_REBOOT_MS     (15 * 60 * 1000)

/* Roaming. A candidate must beat the current AP by the hysteresis margin and
 * clear the absolute floor, otherwise we stay put — pendulum roaming between
 * two similar APs is worse than a slightly weak link. */
#define ROAM_RSSI_LOW_DBM       (-75)
#define ROAM_RSSI_HYSTERESIS_DB   8
#define ROAM_CANDIDATE_MIN_DBM  (-78)
#define ROAM_MIN_INTERVAL_MS    90000

/* An association only counts as genuinely established once it has held this
 * long. Until then a loss is treated as a failed attempt, so a flapping AP
 * cannot reset the backoff and the outage clock on every cycle. */
#define LINK_STABLE_MIN_S       30

#define INIT_DONE_BIT           BIT0
#define RECOVERY_MAGIC          0x57464930u  /* "WFI0" */

/* ── Messages ────────────────────────────────────────────────── */

typedef enum {
    MSG_CONNECT_REQ,
    MSG_EV_CONNECTED,
    MSG_EV_DISCONNECTED,
    MSG_EV_GOT_IP,
    MSG_EV_LOST_IP,
    MSG_EV_RSSI_LOW,
} msg_kind_t;

typedef struct {
    msg_kind_t kind;
    uint32_t   req_id;
    uint8_t    reason;
    uint8_t    bssid[6];
    uint8_t    channel;
    uint32_t   ip;
} wifi_msg_t;

/* Completion is delivered by value on its own queue. A late result for an
 * abandoned request can then be recognised by its id and discarded, instead of
 * being picked up by whichever caller happens to be waiting. */
typedef struct {
    uint32_t  req_id;
    esp_err_t result;
} wifi_done_t;

typedef enum {
    ST_IDLE,        /* nothing in flight; waiting for a command */
    ST_TEARDOWN,    /* draining an association before a new attempt */
    ST_CONNECTING,
    ST_CONNECTED,
    ST_BACKOFF,
} sup_state_t;

typedef enum {
    LIFE_INIT_PENDING,
    LIFE_READY,
    LIFE_FAILED,
} life_t;

typedef struct {
    uint8_t bssid[6];
    uint8_t channel;
    int8_t  rssi;
} candidate_t;

typedef struct {
    uint32_t magic;      /* written last: a torn record must not read as valid */
    uint32_t outage_s;
    uint16_t attempts;
    uint8_t  reason;
    uint8_t  channel;
    int8_t   rssi;
    char     bssid[WIFI_BSSID_STR_LEN];
    char     cause[WIFI_CAUSE_LEN];
} recovery_rec_t;

static RTC_DATA_ATTR recovery_rec_t s_recovery;

/* ── State ───────────────────────────────────────────────────── */

static portMUX_TYPE       s_mux = portMUX_INITIALIZER_UNLOCKED;
static wifi_stats_t       s_pub;
static QueueHandle_t      s_q;            /* commands + driver events */
static QueueHandle_t      s_done_q;       /* {req_id, result} completions */
static EventGroupHandle_t s_init_eg;
static SemaphoreHandle_t  s_blocking_lock;
static esp_netif_t       *s_netif;
static TaskHandle_t       s_task;
static esp_event_handler_instance_t s_wifi_evt;
static esp_event_handler_instance_t s_ip_evt;
static esp_err_t          s_init_result = ESP_FAIL;
static volatile life_t    s_life = LIFE_INIT_PENDING;
static uint32_t           s_req_seq;      /* guarded by s_blocking_lock */

/* Supervisor-local. Never touched from another task. */
static sup_state_t s_state = ST_IDLE;
static uint32_t s_cur_req;               /* request the current attempt serves */
static uint32_t s_attempt;
static int64_t  s_deadline_us;
static int64_t  s_quiet_until_us;        /* teardown silence window */
static int64_t  s_backoff_until_us;
static int64_t  s_down_since_us;
static int64_t  s_next_roam_us;
static int64_t  s_assoc_since_us;
static bool     s_attempt_is_roam;
static candidate_t s_target;
static bool     s_have_target;
static bool     s_pending_connect;

/* Last values seen while actually associated. The published snapshot is zeroed
 * on disconnect, so the recovery record has to read these instead. */
static char    s_last_bssid[WIFI_BSSID_STR_LEN];
static uint8_t s_last_channel;
static int8_t  s_last_rssi;

/* ── Helpers ─────────────────────────────────────────────────── */

static const char *reason_name(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:             return "auth-expire";
    case WIFI_REASON_AUTH_FAIL:               return "auth-fail";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:  return "4way-timeout";
    case WIFI_REASON_HANDSHAKE_TIMEOUT:       return "handshake-timeout";
    case WIFI_REASON_NO_AP_FOUND:             return "no-ap";
    case WIFI_REASON_CONNECTION_FAIL:         return "connection-fail";
    case WIFI_REASON_BEACON_TIMEOUT:          return "beacon-timeout";
    case WIFI_REASON_ASSOC_LEAVE:             return "assoc-leave";
    default:                                  return "other";
    }
}

static void bssid_to_str(const uint8_t bssid[6], char *out, size_t len)
{
    snprintf(out, len, "%02x:%02x:%02x:%02x:%02x:%02x",
             bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5]);
}

static bool sta_has_ip(void)
{
    if (!s_netif) return false;
    esp_netif_ip_info_t ip = {0};
    return esp_netif_get_ip_info(s_netif, &ip) == ESP_OK && ip.ip.addr != 0;
}

static bool sta_associated(void)
{
    wifi_ap_record_t ap;
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
}

static uint32_t backoff_ms(uint32_t attempt)
{
    uint32_t ms = BACKOFF_MIN_MS;
    while (attempt-- > 0 && ms < BACKOFF_MAX_MS) ms *= 2;
    return ms > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : ms;
}

/* Critical sections below only copy prepared fixed-size data — no formatting,
 * logging, driver calls, NVS access or delays while the spinlock is held. */
static void pub_clear_link(void)
{
    portENTER_CRITICAL(&s_mux);
    s_pub.connected = false;
    s_pub.ip[0] = '\0';
    s_pub.rssi = 0;
    s_pub.wifi_uptime_s = 0;
    portEXIT_CRITICAL(&s_mux);
}

static void complete_request(esp_err_t result)
{
    if (s_cur_req == 0) return;
    wifi_done_t d = { .req_id = s_cur_req, .result = result };
    s_cur_req = 0;
    /* Depth is 1 and the caller drains before waiting, so a full queue only
     * means a previous result was never collected. Overwrite it. */
    if (xQueueSend(s_done_q, &d, 0) != pdTRUE) {
        wifi_done_t stale;
        xQueueReceive(s_done_q, &stale, 0);
        xQueueSend(s_done_q, &d, 0);
    }
}

/* ── Event handler: posts messages, touches no shared state ──── */

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    wifi_msg_t m = {0};
    bool post = false;

    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_CONNECTED) {
            wifi_event_sta_connected_t *e = (wifi_event_sta_connected_t *)data;
            m.kind = MSG_EV_CONNECTED;
            if (e) {
                memcpy(m.bssid, e->bssid, sizeof(m.bssid));
                m.channel = e->channel;
            }
            post = true;
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *e = (wifi_event_sta_disconnected_t *)data;
            m.kind = MSG_EV_DISCONNECTED;
            m.reason = e ? e->reason : 0;
            post = true;
        } else if (id == WIFI_EVENT_STA_BSS_RSSI_LOW) {
            m.kind = MSG_EV_RSSI_LOW;
            post = true;
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP) {
            ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
            m.kind = MSG_EV_GOT_IP;
            if (e) m.ip = e->ip_info.ip.addr;
            post = true;
        } else if (id == IP_EVENT_STA_LOST_IP) {
            m.kind = MSG_EV_LOST_IP;
            post = true;
        }
    }

    /* A dropped lifecycle event must never be load-bearing: step() reconciles
     * the state machine against the driver every tick, so a drop delays a
     * transition by one tick instead of wedging the supervisor. */
    if (post && s_q && xQueueSend(s_q, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, dropped kind=%d (state reconciles)", (int)m.kind);
    }
}

/* ── Driver operations, supervisor only ─────────────────────── */

static esp_err_t apply_sta_config(const char *ssid, const char *pass,
                                  const candidate_t *cand)
{
    wifi_config_t cfg = {0};
    strncpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid) - 1);
    strncpy((char *)cfg.sta.password, pass, sizeof(cfg.sta.password) - 1);
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = false;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    /* The supervisor owns every retry. Letting the driver retry internally
     * would leave a connect transaction running while we believe we are idle,
     * and the next scan or set_config then fails with ESP_ERR_WIFI_STATE. */
    cfg.sta.failure_retry_cnt = 0;

    /* 802.11k/v: lets the AP steer us. It does not implement our roam policy. */
    cfg.sta.rm_enabled = 1;
    cfg.sta.btm_enabled = 1;
    cfg.sta.mbo_enabled = 1;

    if (cand) {
        /* We already ranked the APs, so pin the winner and skip the driver's
         * own all-channel scan. */
        cfg.sta.bssid_set = true;
        memcpy(cfg.sta.bssid, cand->bssid, sizeof(cfg.sta.bssid));
        cfg.sta.channel = cand->channel;
        cfg.sta.scan_method = WIFI_FAST_SCAN;
    } else {
        cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    }

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err != ESP_OK) ESP_LOGW(TAG, "set_config: %s", esp_err_to_name(err));
    return err;
}

/* Scan for our SSID only. Filtering in the driver keeps every AP of interest
 * inside MAX_SCAN_APS, so a dense 2.4 GHz band cannot push our own APs out of
 * the result set. current_out receives the RSSI of the BSSID we are on, taken
 * from this same sweep; found_current tells the caller whether that value is
 * real rather than a stale beacon reading. */
static bool scan_for_best(const char *ssid, const uint8_t *current_bssid,
                          candidate_t *best, int8_t *current_out,
                          bool *found_current)
{
    wifi_scan_config_t scan = {
        .ssid = (uint8_t *)ssid,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    bool found = false;

    if (found_current) *found_current = false;

    for (int try = 0; try < SCAN_MAX_TRIES && !found; try++) {
        if (try > 0) vTaskDelay(pdMS_TO_TICKS(SCAN_RETRY_DELAY_MS));

        esp_err_t err = esp_wifi_scan_start(&scan, true);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scan_start: %s", esp_err_to_name(err));
            esp_wifi_clear_ap_list();
            return false;
        }

        wifi_ap_record_t *aps = calloc(MAX_SCAN_APS, sizeof(*aps));
        if (!aps) {
            esp_wifi_clear_ap_list();
            return false;
        }

        uint16_t count = MAX_SCAN_APS;
        err = esp_wifi_scan_get_ap_records(&count, aps);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scan_get_ap_records: %s", esp_err_to_name(err));
            free(aps);
            esp_wifi_clear_ap_list();
            return false;
        }

        for (uint16_t i = 0; i < count; i++) {
            if (strncmp((const char *)aps[i].ssid, ssid, sizeof(aps[i].ssid)) != 0) {
                continue;
            }
            if (current_bssid && memcmp(aps[i].bssid, current_bssid, 6) == 0) {
                if (current_out) *current_out = aps[i].rssi;
                if (found_current) *found_current = true;
            }
            if (!found || aps[i].rssi > best->rssi) {
                best->rssi = aps[i].rssi;
                best->channel = aps[i].primary;
                memcpy(best->bssid, aps[i].bssid, sizeof(best->bssid));
                found = true;
            }
        }
        free(aps);
        /* Records were fetched, but clear anyway so a retry starts clean. */
        esp_wifi_clear_ap_list();
    }
    return found;
}

static void arm_rssi_threshold(void)
{
    /* One-shot by design: the driver reports the crossing once and we must ask
     * again. Re-armed on a fresh association and after each roam evaluation,
     * never immediately while the link is still weak — that would turn a
     * persistently poor signal into a scan storm. */
    esp_err_t err = esp_wifi_set_rssi_threshold(ROAM_RSSI_LOW_DBM);
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGD(TAG, "set_rssi_threshold: %s", esp_err_to_name(err));
    }
}

static void store_recovery(const char *cause)
{
    s_recovery.outage_s = s_down_since_us ?
        (uint32_t)((esp_timer_get_time() - s_down_since_us) / 1000000) : 0;
    s_recovery.attempts = (uint16_t)s_attempt;
    portENTER_CRITICAL(&s_mux);
    s_recovery.reason = s_pub.last_disconnect_reason;
    portEXIT_CRITICAL(&s_mux);
    s_recovery.channel = s_last_channel;
    s_recovery.rssi = s_last_rssi;
    strlcpy(s_recovery.bssid, s_last_bssid, sizeof(s_recovery.bssid));
    strlcpy(s_recovery.cause, cause, sizeof(s_recovery.cause));
    /* Magic last: a brownout midway through must not leave a record that reads
     * as valid but carries garbage. */
    s_recovery.magic = RECOVERY_MAGIC;
}

/* ── Attempt lifecycle ───────────────────────────────────────── */

static void enter_backoff(void)
{
    uint32_t ms = backoff_ms(s_attempt);
    s_attempt++;
    s_backoff_until_us = esp_timer_get_time() + (int64_t)ms * 1000;
    s_state = ST_BACKOFF;
    ESP_LOGI(TAG, "Retry in %u ms (attempt %u)", (unsigned)ms, (unsigned)s_attempt);
}

/* Every failed attempt funnels through here so the outage clock, the published
 * link state and the retry metrics can never drift apart. */
static void fail_attempt(const char *why)
{
    if (why) ESP_LOGW(TAG, "Attempt failed: %s", why);
    s_attempt_is_roam = false;
    pub_clear_link();
    if (!s_down_since_us) s_down_since_us = esp_timer_get_time();
    complete_request(ESP_FAIL);
    led_set_state(LED_CONNECTING);
    enter_backoff();
}

static void enter_teardown(void)
{
    /* Ask the driver to drop the association, then drain events until it
     * reports unassociated AND has been quiet for a while. Correlating "the
     * next disconnect" with our own request is not possible — a spontaneous
     * one can already be in flight — so we quarantine the whole teardown
     * window instead of trying to match a single event. */
    esp_err_t err = esp_wifi_disconnect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_CONNECT) {
        ESP_LOGD(TAG, "disconnect: %s", esp_err_to_name(err));
    }
    int64_t now = esp_timer_get_time();
    s_deadline_us = now + (int64_t)TEARDOWN_DEADLINE_MS * 1000;
    s_quiet_until_us = now + (int64_t)TEARDOWN_QUIET_MS * 1000;
    s_state = ST_TEARDOWN;
}

static void issue_connect(void)
{
    char ssid[WIFI_SSID_MAX_LEN] = {0};
    char pass[WIFI_PASS_MAX_LEN] = {0};

    if (storage_get_wifi_ssid(ssid, sizeof(ssid)) != ESP_OK || ssid[0] == '\0') {
        ESP_LOGW(TAG, "No WiFi credentials stored");
        complete_request(ESP_ERR_NOT_FOUND);
        s_state = ST_IDLE;
        return;
    }
    storage_get_wifi_pass(pass, sizeof(pass));

    portENTER_CRITICAL(&s_mux);
    strlcpy(s_pub.ssid, ssid, sizeof(s_pub.ssid));
    portEXIT_CRITICAL(&s_mux);

    /* A roam already has its target from the scan that decided to move. */
    if (!s_attempt_is_roam) {
        candidate_t best = { .rssi = -128 };
        s_have_target = scan_for_best(ssid, NULL, &best, NULL, NULL);
        if (s_have_target) {
            s_target = best;
            char b[WIFI_BSSID_STR_LEN];
            bssid_to_str(best.bssid, b, sizeof(b));
            ESP_LOGI(TAG, "Best AP for %s: %s ch %u (RSSI %d)",
                     ssid, b, best.channel, best.rssi);
        } else {
            ESP_LOGW(TAG, "SSID %s not seen; trying all channels", ssid);
        }
    }

    if (apply_sta_config(ssid, pass, s_have_target ? &s_target : NULL) != ESP_OK) {
        fail_attempt("set_config");
        return;
    }

    led_set_state(LED_CONNECTING);
    esp_err_t err = esp_wifi_connect();
    if (err == ESP_ERR_WIFI_STATE) {
        /* A connect transaction is still winding down. Not an AP failure, but
         * still a failed attempt as far as the outage clock is concerned. */
        fail_attempt("driver busy");
        return;
    }
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
        fail_attempt("connect call");
        return;
    }

    s_deadline_us = esp_timer_get_time() + (int64_t)CONNECT_TIMEOUT_MS * 1000;
    s_state = ST_CONNECTING;
}

/* Publish the association details straight from the driver. mark_connected()
 * can be reached by reconciliation after a dropped WIFI_EVENT_STA_CONNECTED,
 * and then the message-driven path never ran — the published BSSID would still
 * describe the AP we were on before. */
static void publish_assoc_from_driver(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return;

    char b[WIFI_BSSID_STR_LEN];
    bssid_to_str(ap.bssid, b, sizeof(b));
    strlcpy(s_last_bssid, b, sizeof(s_last_bssid));
    s_last_channel = ap.primary;
    s_last_rssi = ap.rssi;

    portENTER_CRITICAL(&s_mux);
    memcpy(s_pub.bssid, b, sizeof(s_pub.bssid));
    s_pub.channel = ap.primary;
    s_pub.rssi = ap.rssi;
    portEXIT_CRITICAL(&s_mux);
}

/* Called when the supervisor observes a live, addressed link. Shared by the
 * GOT_IP message and by step()'s reconciliation, so a dropped event costs one
 * tick rather than the whole attempt. */
static void mark_connected(const char *ip_or_null)
{
    char ip[16] = "";
    if (ip_or_null) {
        strlcpy(ip, ip_or_null, sizeof(ip));
    } else if (s_netif) {
        esp_netif_ip_info_t info = {0};
        if (esp_netif_get_ip_info(s_netif, &info) == ESP_OK) {
            snprintf(ip, sizeof(ip), IPSTR, IP2STR(&info.ip));
        }
    }

    /* Keep the radio awake: this device answers unsolicited inbound HTTP, so
     * modem sleep costs reachability. Applied on every association. */
    esp_wifi_set_ps(WIFI_PS_NONE);

    publish_assoc_from_driver();

    portENTER_CRITICAL(&s_mux);
    s_pub.connected = true;
    strlcpy(s_pub.ip, ip, sizeof(s_pub.ip));
    s_pub.reconnect_count++;
    if (s_attempt_is_roam) s_pub.roam_count++;
    portEXIT_CRITICAL(&s_mux);

    /* Deliberately does NOT clear s_attempt or s_down_since_us yet. A link that
     * comes up and collapses seconds later must not reset the backoff or the
     * outage clock — otherwise a flapping AP spins here forever and the
     * recovery restart never fires. step() credits the success once the
     * association has held for LINK_STABLE_MIN_S. */
    s_attempt_is_roam = false;
    s_assoc_since_us = esp_timer_get_time();
    s_state = ST_CONNECTED;
    led_set_state(LED_CONNECTED);
    ESP_LOGI(TAG, "Connected with IP: %s", ip);
    complete_request(ESP_OK);
    arm_rssi_threshold();
}

static void link_lost(const char *why)
{
    int64_t now = esp_timer_get_time();
    uint32_t held_s = s_assoc_since_us ?
        (uint32_t)((now - s_assoc_since_us) / 1000000) : 0;

    ESP_LOGW(TAG, "Link lost after %us: %s", (unsigned)held_s, why);
    pub_clear_link();
    led_set_state(LED_CONNECTING);
    if (!s_down_since_us) s_down_since_us = now;
    s_assoc_since_us = 0;

    if (held_s < LINK_STABLE_MIN_S) {
        /* Never really established. Count it as a failed attempt so the backoff
         * grows and the outage clock keeps running toward the restart. */
        enter_backoff();
    } else {
        /* A link that held and then dropped deserves an immediate retry. */
        s_attempt = 0;
        s_backoff_until_us = now;
        s_state = ST_BACKOFF;
    }
}

static void evaluate_roam(void)
{
    /* Arm the cooldown before doing any work, so every early return below
     * still costs 90 seconds. Otherwise a failing scan or missing AP info
     * would let this run again on the very next 250 ms tick. */
    s_next_roam_us = esp_timer_get_time() + (int64_t)ROAM_MIN_INTERVAL_MS * 1000;

    char ssid[WIFI_SSID_MAX_LEN] = {0};
    if (storage_get_wifi_ssid(ssid, sizeof(ssid)) != ESP_OK || ssid[0] == '\0') {
        arm_rssi_threshold();
        return;
    }

    wifi_ap_record_t cur = {0};
    if (esp_wifi_sta_get_ap_info(&cur) != ESP_OK) {
        arm_rssi_threshold();
        return;
    }

    candidate_t best = { .rssi = -128 };
    int8_t cur_rssi = 0;
    bool saw_current = false;
    if (!scan_for_best(ssid, cur.bssid, &best, &cur_rssi, &saw_current)) {
        arm_rssi_threshold();
        return;
    }

    /* Without the current AP in this sweep there is no like-for-like
     * comparison, so defer rather than measure against a stale beacon. */
    if (!saw_current) {
        ESP_LOGI(TAG, "Current BSSID absent from scan; deferring roam");
        arm_rssi_threshold();
        return;
    }

    if (memcmp(best.bssid, cur.bssid, 6) == 0 ||
        best.rssi < ROAM_CANDIDATE_MIN_DBM ||
        best.rssi < cur_rssi + ROAM_RSSI_HYSTERESIS_DB) {
        ESP_LOGI(TAG, "No better AP (cur %d, best %d); staying", cur_rssi, best.rssi);
        arm_rssi_threshold();
        return;
    }

    char b[WIFI_BSSID_STR_LEN];
    bssid_to_str(best.bssid, b, sizeof(b));
    ESP_LOGI(TAG, "Roaming to %s ch %u (RSSI %d, was %d)",
             b, best.channel, best.rssi, cur_rssi);

    s_attempt_is_roam = true;
    s_target = best;
    s_have_target = true;
    enter_teardown();
}

/* ── Message handling ────────────────────────────────────────── */

static void handle_msg(const wifi_msg_t *m)
{
    switch (m->kind) {
    case MSG_CONNECT_REQ:
        /* A newer request supersedes whatever is in flight; complete the old
         * waiter rather than leaving it to time out. */
        if (s_cur_req && s_cur_req != m->req_id) complete_request(ESP_FAIL);
        s_cur_req = m->req_id;
        s_attempt = 0;
        s_attempt_is_roam = false;
        s_have_target = false;
        s_pending_connect = true;
        /* Leave ST_CONNECTING/ST_CONNECTED at once. Any success event already
         * queued from the previous attempt is then ignored below, so it cannot
         * complete this request with a link we are about to tear down. */
        s_state = ST_IDLE;
        break;

    case MSG_EV_CONNECTED: {
        if (s_state != ST_CONNECTING) break;   /* stale or unexpected */
        char b[WIFI_BSSID_STR_LEN];
        bssid_to_str(m->bssid, b, sizeof(b));
        strlcpy(s_last_bssid, b, sizeof(s_last_bssid));
        s_last_channel = m->channel;
        portENTER_CRITICAL(&s_mux);
        memcpy(s_pub.bssid, b, sizeof(s_pub.bssid));
        s_pub.channel = m->channel;
        portEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "Associated with %s ch %u", b, m->channel);
        break;
    }

    case MSG_EV_DISCONNECTED:
        portENTER_CRITICAL(&s_mux);
        s_pub.last_disconnect_reason = m->reason;
        s_pub.disconnect_count++;
        portEXIT_CRITICAL(&s_mux);
        pub_clear_link();
        ESP_LOGI(TAG, "Disconnected: reason=%u (%s)", m->reason,
                 reason_name(m->reason));

        if (s_state == ST_TEARDOWN) {
            /* Expected during the drain. Extend the silence window so a burst
             * of teardown events is fully absorbed before we reconfigure. */
            s_quiet_until_us = esp_timer_get_time() +
                               (int64_t)TEARDOWN_QUIET_MS * 1000;
            break;
        }
        if (s_state == ST_CONNECTING) {
            /* After esp_wifi_connect() this is a real failure of the attempt,
             * roam or not. */
            fail_attempt(reason_name(m->reason));
            break;
        }
        if (s_state == ST_CONNECTED) {
            link_lost(reason_name(m->reason));
        }
        break;

    case MSG_EV_GOT_IP: {
        /* Only the attempt that is actually connecting may be completed by an
         * address. A DHCP renewal or a late event from an abandoned attempt
         * must not cancel a pending reconnect. */
        if (s_state != ST_CONNECTING) {
            ESP_LOGD(TAG, "Ignoring GOT_IP in state %d", (int)s_state);
            break;
        }
        char ip[16] = "";
        esp_ip4_addr_t a = { .addr = m->ip };
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a));
        mark_connected(ip);
        break;
    }

    case MSG_EV_LOST_IP:
        /* The lease can go away while we stay associated. Without this the
         * published state would keep claiming reachability. */
        pub_clear_link();
        if (s_state == ST_CONNECTED) link_lost("lost IP");
        break;

    case MSG_EV_RSSI_LOW:
        if (s_state == ST_CONNECTED && esp_timer_get_time() >= s_next_roam_us) {
            ESP_LOGI(TAG, "RSSI below %d dBm", ROAM_RSSI_LOW_DBM);
            evaluate_roam();
        }
        break;
    }
}

static void step(void)
{
    int64_t now = esp_timer_get_time();

    if (s_pending_connect) {
        s_pending_connect = false;
        if (!s_down_since_us) s_down_since_us = now;
        enter_teardown();
        return;
    }

    switch (s_state) {
    case ST_IDLE:
        break;

    case ST_TEARDOWN:
        /* Leave only once the driver agrees we are unassociated and the event
         * burst has gone quiet. */
        if (!sta_associated() && now >= s_quiet_until_us) {
            issue_connect();
            break;
        }
        if (now >= s_deadline_us) {
            /* Still associated, or events still arriving. Connecting on top of
             * a pending teardown would fail the new attempt, so reset the
             * driver instead. */
            ESP_LOGW(TAG, "Teardown did not settle; restarting driver");
            esp_wifi_stop();
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_err_t err = esp_wifi_start();
            if (err != ESP_OK) ESP_LOGE(TAG, "wifi_start: %s", esp_err_to_name(err));
            fail_attempt("teardown stuck");
        }
        break;

    case ST_CONNECTING:
        /* Reconcile: a dropped GOT_IP must not cost us the attempt. */
        if (sta_has_ip() && sta_associated()) {
            mark_connected(NULL);
            break;
        }
        if (now >= s_deadline_us) fail_attempt("timeout");
        break;

    case ST_CONNECTED: {
        /* Reconcile: a dropped DISCONNECTED or LOST_IP must not leave us
         * believing a dead link is healthy. */
        if (!sta_associated()) {
            /* The DISCONNECTED message never arrived, so account for it here —
             * otherwise the counter silently undercounts exactly the outages
             * that were busy enough to fill the queue. */
            portENTER_CRITICAL(&s_mux);
            s_pub.disconnect_count++;
            portEXIT_CRITICAL(&s_mux);
            link_lost("not associated");
            break;
        }
        if (!sta_has_ip()) { link_lost("no address"); break; }

        uint32_t held_s = (uint32_t)((now - s_assoc_since_us) / 1000000);

        /* Credit the success only once the association has proved it holds. */
        if (held_s >= LINK_STABLE_MIN_S && (s_attempt || s_down_since_us)) {
            ESP_LOGI(TAG, "Link stable for %us; clearing retry state", (unsigned)held_s);
            s_attempt = 0;
            s_down_since_us = 0;
        }

        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            s_last_rssi = ap.rssi;
            s_last_channel = ap.primary;
            uint32_t up = held_s;
            portENTER_CRITICAL(&s_mux);
            s_pub.rssi = ap.rssi;
            s_pub.channel = ap.primary;
            s_pub.wifi_uptime_s = up;
            portEXIT_CRITICAL(&s_mux);

            /* Fallback for a threshold event that never fires. */
            if (ap.rssi <= ROAM_RSSI_LOW_DBM && now >= s_next_roam_us) {
                evaluate_roam();
            }
        }
        break;
    }

    case ST_BACKOFF:
        if (now < s_backoff_until_us) break;

        if (s_down_since_us &&
            (now - s_down_since_us) >= (int64_t)WIFI_DOWN_REBOOT_MS * 1000) {
            ESP_LOGE(TAG, "WiFi down for %d min; restarting",
                     WIFI_DOWN_REBOOT_MS / 60000);
            store_recovery("wifi-down");
            vTaskDelay(pdMS_TO_TICKS(200));   /* let the log drain */
            esp_restart();
        }

        if (s_attempt > 0 && (s_attempt % DRIVER_RESTART_AFTER) == 0) {
            ESP_LOGW(TAG, "Restarting WiFi driver after %u failed attempts",
                     (unsigned)s_attempt);
            esp_wifi_stop();
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_err_t err = esp_wifi_start();
            if (err != ESP_OK) ESP_LOGE(TAG, "wifi_start: %s", esp_err_to_name(err));
        }
        enter_teardown();
        break;
    }
}

/* ── Initialization, inside the supervisor ──────────────────── */

/* Stages completed, so a failure can be unwound in reverse order. */
typedef enum {
    IS_NONE = 0,
    IS_NETIF_CREATED,
    IS_WIFI_INIT,
    IS_WIFI_HANDLER,
    IS_IP_HANDLER,
    IS_WIFI_STARTED,
} init_stage_t;

static init_stage_t s_stage = IS_NONE;

static void unwind_init(void)
{
    if (s_stage >= IS_WIFI_STARTED) esp_wifi_stop();
    if (s_stage >= IS_IP_HANDLER && s_ip_evt) {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, s_ip_evt);
        s_ip_evt = NULL;
    }
    if (s_stage >= IS_WIFI_HANDLER && s_wifi_evt) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, s_wifi_evt);
        s_wifi_evt = NULL;
    }
    if (s_stage >= IS_WIFI_INIT) esp_wifi_deinit();
    if (s_stage >= IS_NETIF_CREATED && s_netif) {
        esp_netif_destroy_default_wifi(s_netif);
        s_netif = NULL;
    }
    s_stage = IS_NONE;
}

static esp_err_t stack_init(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) return err;

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    s_netif = esp_netif_create_default_wifi_sta();
    if (!s_netif) return ESP_FAIL;
    s_stage = IS_NETIF_CREATED;

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;
    s_stage = IS_WIFI_INIT;

    /* Before any other setter: the app owns the credentials in its own NVS
     * namespace, so letting the driver mirror them into nvs.net80211 on every
     * reconnect is pure flash wear. */
    esp_wifi_set_storage(WIFI_STORAGE_RAM);

    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              &event_handler, NULL, &s_wifi_evt);
    if (err != ESP_OK) return err;
    s_stage = IS_WIFI_HANDLER;

    err = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                              &event_handler, NULL, &s_ip_evt);
    if (err != ESP_OK) return err;
    s_stage = IS_IP_HANDLER;

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) return err;

    /* A world-safe domain makes channels 12-13 passive-only, so an AP that
     * auto-selected channel 13 looks unreachable. Non-fatal: an unsupported
     * code must not brick the device before the API is even up. */
    esp_err_t cc = esp_wifi_set_country_code("NL", true);
    if (cc != ESP_OK) {
        ESP_LOGW(TAG, "set_country_code: %s — using driver default",
                 esp_err_to_name(cc));
    }

    char hostname[HOSTNAME_MAX_LEN];
    if (storage_get_hostname(hostname, sizeof(hostname)) == ESP_OK && hostname[0]) {
        /* Without this the DHCP lease shows "espressif" instead of the
         * configured name. Must happen before the interface comes up. */
        esp_netif_set_hostname(s_netif, hostname);
    }

    err = esp_wifi_start();
    if (err != ESP_OK) return err;
    s_stage = IS_WIFI_STARTED;
    return ESP_OK;
}

static void wifi_task(void *arg)
{
    /* All mutating driver calls, including initialization, happen on this task
     * so there is exactly one writer to the WiFi driver. */
    esp_err_t err = stack_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi init failed: %s", esp_err_to_name(err));
        unwind_init();
        led_set_state(LED_ERROR);
        s_init_result = err;
        s_life = LIFE_FAILED;
        xEventGroupSetBits(s_init_eg, INIT_DONE_BIT);
        /* wifi_start() owns the queues and frees them once it sees the result. */
        s_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    s_init_result = ESP_OK;
    s_life = LIFE_READY;
    xEventGroupSetBits(s_init_eg, INIT_DONE_BIT);

    if (storage_has_wifi_creds()) {
        /* Exactly one startup attempt, queued rather than polled: nothing here
         * watches NVS, so a credential write cannot race the supervisor. */
        wifi_msg_t m = { .kind = MSG_CONNECT_REQ, .req_id = 0 };
        xQueueSend(s_q, &m, 0);
        led_set_state(LED_CONNECTING);
    } else {
        ESP_LOGW(TAG, "No WiFi credentials stored");
        led_set_state(LED_ERROR);
    }

    /* Subscribed only now that initialization is complete. Every branch stays
     * well under the watchdog period and the timer is reset each tick. */
    bool wdt = esp_task_wdt_add(NULL) == ESP_OK;

    for (;;) {
        if (wdt) esp_task_wdt_reset();

        wifi_msg_t m;
        if (xQueueReceive(s_q, &m, pdMS_TO_TICKS(SUPERVISOR_TICK_MS)) == pdTRUE) {
            do {
                handle_msg(&m);
                if (wdt) esp_task_wdt_reset();
            } while (xQueueReceive(s_q, &m, 0) == pdTRUE);
        }

        if (wdt) esp_task_wdt_reset();
        step();
    }
}

/* ── Public API ──────────────────────────────────────────────── */

static void free_resources(void)
{
    if (s_q)             { vQueueDelete(s_q);                 s_q = NULL; }
    if (s_done_q)        { vQueueDelete(s_done_q);            s_done_q = NULL; }
    if (s_init_eg)       { vEventGroupDelete(s_init_eg);      s_init_eg = NULL; }
    if (s_blocking_lock) { vSemaphoreDelete(s_blocking_lock); s_blocking_lock = NULL; }
}

esp_err_t wifi_start(void)
{
    if (s_life == LIFE_READY) return ESP_OK;
    if (s_task) return ESP_ERR_INVALID_STATE;   /* init still in flight */

    s_q = xQueueCreate(16, sizeof(wifi_msg_t));
    s_done_q = xQueueCreate(1, sizeof(wifi_done_t));
    s_init_eg = xEventGroupCreate();
    s_blocking_lock = xSemaphoreCreateMutex();
    if (!s_q || !s_done_q || !s_init_eg || !s_blocking_lock) {
        free_resources();
        return ESP_ERR_NO_MEM;
    }

    /* Surface the previous boot's recovery record, then invalidate it so a
     * later power cycle does not replay stale data. */
    if (s_recovery.magic == RECOVERY_MAGIC) {
        portENTER_CRITICAL(&s_mux);
        s_pub.recovery_valid = true;
        s_pub.recovery_outage_s = s_recovery.outage_s;
        s_pub.recovery_attempts = s_recovery.attempts;
        s_pub.recovery_reason = s_recovery.reason;
        s_pub.recovery_channel = s_recovery.channel;
        s_pub.recovery_rssi = s_recovery.rssi;
        memcpy(s_pub.recovery_bssid, s_recovery.bssid, sizeof(s_pub.recovery_bssid));
        memcpy(s_pub.recovery_cause, s_recovery.cause, sizeof(s_pub.recovery_cause));
        portEXIT_CRITICAL(&s_mux);
        ESP_LOGW(TAG, "Recovered from deliberate restart: cause=%s outage=%us "
                 "attempts=%u last_reason=%u",
                 s_recovery.cause, (unsigned)s_recovery.outage_s,
                 (unsigned)s_recovery.attempts, s_recovery.reason);
        s_recovery.magic = 0;
    }

    if (xTaskCreate(wifi_task, "wifi_sup", 4096, NULL, 4, &s_task) != pdPASS) {
        free_resources();
        return ESP_FAIL;
    }

    /* Wait for the supervisor to report the outcome of driver initialization so
     * callers still get a hard error on a genuinely broken stack. */
    EventBits_t bits = xEventGroupWaitBits(s_init_eg, INIT_DONE_BIT, pdFALSE,
                                           pdFALSE, pdMS_TO_TICKS(10000));
    if (!(bits & INIT_DONE_BIT)) {
        /* Never read s_init_result without the completion barrier. */
        ESP_LOGE(TAG, "WiFi init did not report within 10 s");
        return ESP_ERR_TIMEOUT;
    }
    if (s_life != LIFE_READY) {
        free_resources();
        return s_init_result;
    }
    return ESP_OK;
}

esp_err_t wifi_reconnect_async(void)
{
    /* A non-null queue is not enough: after a failed init the supervisor is
     * gone and nothing would ever consume the message. */
    if (s_life != LIFE_READY || !s_q) return ESP_ERR_INVALID_STATE;
    wifi_msg_t m = { .kind = MSG_CONNECT_REQ, .req_id = 0 };
    return xQueueSend(s_q, &m, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t wifi_connect_blocking(int timeout_ms)
{
    /* Provisioning can arrive before the supervisor finished initializing, so
     * wait for the outcome rather than rejecting a request whose credentials
     * were already stored. */
    if (s_init_eg) {
        xEventGroupWaitBits(s_init_eg, INIT_DONE_BIT, pdFALSE, pdFALSE,
                            pdMS_TO_TICKS(timeout_ms));
    }
    if (s_life != LIFE_READY || !s_q || !s_done_q || !s_blocking_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!storage_has_wifi_creds()) return ESP_ERR_NOT_FOUND;

    /* Serializes blocking callers against each other only. The supervisor never
     * takes this lock, so an async reconnect can never queue behind a blocking
     * provisioning attempt. */
    if (xSemaphoreTake(s_blocking_lock, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    uint32_t id = ++s_req_seq;
    if (id == 0) id = ++s_req_seq;   /* 0 means "nobody waiting" */

    /* Discard any result left behind by a caller that timed out, so it cannot
     * be mistaken for ours. */
    wifi_done_t stale;
    while (xQueueReceive(s_done_q, &stale, 0) == pdTRUE) { }

    wifi_msg_t m = { .kind = MSG_CONNECT_REQ, .req_id = id };
    if (xQueueSend(s_q, &m, pdMS_TO_TICKS(1000)) != pdTRUE) {
        xSemaphoreGive(s_blocking_lock);
        return ESP_ERR_NO_MEM;
    }

    /* Wait for a completion carrying OUR id. Results for older requests are
     * dropped, which is what makes the handshake safe across callers. */
    esp_err_t result = ESP_ERR_TIMEOUT;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        int64_t left_us = deadline - esp_timer_get_time();
        if (left_us <= 0) break;
        wifi_done_t d;
        if (xQueueReceive(s_done_q, &d, pdMS_TO_TICKS(left_us / 1000 + 1)) != pdTRUE) {
            break;
        }
        if (d.req_id == id) { result = d.result; break; }
    }

    xSemaphoreGive(s_blocking_lock);

    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Blocking connect failed: %s", esp_err_to_name(result));
    }
    return result;
}

bool wifi_is_connected(void)
{
    bool c;
    portENTER_CRITICAL(&s_mux);
    c = s_pub.connected;
    portEXIT_CRITICAL(&s_mux);
    return c;
}

void wifi_get_ip_str(char *buf, size_t len)
{
    if (!buf || len == 0) return;
    portENTER_CRITICAL(&s_mux);
    strlcpy(buf, s_pub.ip, len);
    portEXIT_CRITICAL(&s_mux);
}

int8_t wifi_get_rssi(void)
{
    int8_t r;
    portENTER_CRITICAL(&s_mux);
    r = s_pub.connected ? s_pub.rssi : 0;
    portEXIT_CRITICAL(&s_mux);
    return r;
}

void wifi_get_stats(wifi_stats_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_mux);
    *out = s_pub;
    portEXIT_CRITICAL(&s_mux);
}
