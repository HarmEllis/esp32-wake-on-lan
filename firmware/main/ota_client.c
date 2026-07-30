#include "ota_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

#include "mbedtls/sha256.h"
#include "mbedtls/pk.h"
#include "mbedtls/md.h"

static const char *TAG = "ota";

/* The ECDSA P-256 public key the release signatures are checked against, put
 * into the image at build time (see main/CMakeLists.txt). EMBED_TXTFILES
 * appends a NUL, which mbedtls_pk_parse_public_key() requires for PEM. */
extern const uint8_t ota_pubkey_start[] asm("_binary_ota_signing_pubkey_pem_start");
extern const uint8_t ota_pubkey_end[]   asm("_binary_ota_signing_pubkey_pem_end");

#define API_URL           "https://api.github.com/repos/" OTA_REPO_SLUG "/releases/latest"

#define HTTP_TIMEOUT_MS   15000
#define DOWNLOAD_TIMEOUT_MS 60000
#define MAX_REDIRECTS     5
#define CHUNK_SIZE        4096
#define MAX_SIG_LEN       128     /* a P-256 DER signature is ~72 bytes */
#define SHA256_LEN        32
#define REBOOT_DELAY_MS   3000
#define WORKER_STACK      8192
#define WORKER_PRIO       4

typedef enum { CMD_CHECK, CMD_UPDATE } ota_cmd_t;

static QueueHandle_t s_cmd_q;
static TaskHandle_t  s_task;
static portMUX_TYPE  s_mux = portMUX_INITIALIZER_UNLOCKED;

/* Written only by the worker, under s_mux, and copied out wholesale by
 * ota_client_get_status(). No formatting or allocation inside the lock. */
static ota_status_t s_status;

const char *ota_state_name(ota_state_t state)
{
    switch (state) {
    case OTA_IDLE:            return "idle";
    case OTA_CHECKING:        return "checking";
    case OTA_DOWNLOADING:     return "downloading";
    case OTA_VERIFYING:       return "verifying";
    case OTA_READY_TO_REBOOT: return "ready_to_reboot";
    case OTA_FAILED:          return "failed";
    default:                  return "unknown";
    }
}

/* ── Status publishing ───────────────────────────────────────── */

static void set_state(ota_state_t state, const char *message)
{
    char msg[OTA_MESSAGE_LEN];
    strlcpy(msg, message ? message : "", sizeof(msg));

    portENTER_CRITICAL(&s_mux);
    s_status.state = state;
    memcpy(s_status.message, msg, sizeof(s_status.message));
    portEXIT_CRITICAL(&s_mux);
}

static void set_progress(uint32_t downloaded, uint32_t total)
{
    uint8_t pct = total ? (uint8_t)((uint64_t)downloaded * 100u / total) : 0;

    portENTER_CRITICAL(&s_mux);
    s_status.downloaded = downloaded;
    s_status.image_size = total;
    s_status.progress_pct = pct;
    portEXIT_CRITICAL(&s_mux);
}

void ota_client_get_status(ota_status_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_mux);
}

bool ota_client_is_busy(void)
{
    portENTER_CRITICAL(&s_mux);
    ota_state_t st = s_status.state;
    portEXIT_CRITICAL(&s_mux);
    return st == OTA_CHECKING || st == OTA_DOWNLOADING ||
           st == OTA_VERIFYING || st == OTA_READY_TO_REBOOT;
}

/* ── HTTP streaming ──────────────────────────────────────────── */

/* Return ESP_OK to keep reading, ESP_ERR_NOT_FINISHED to stop early without
 * treating it as a failure, or any other error to abort. */
typedef esp_err_t (*sink_fn)(void *ctx, const char *data, int len);

/* esp_http_client_open() does not follow redirects the way perform() does, and
 * GitHub answers every release download with a 302 to a signed
 * objects.githubusercontent.com URL. Re-open explicitly, bounded. */
static esp_err_t open_following_redirects(esp_http_client_handle_t c,
                                          int *out_status, int64_t *out_len)
{
    for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
        esp_err_t err = esp_http_client_open(c, 0);
        if (err != ESP_OK) return err;

        int64_t len = esp_http_client_fetch_headers(c);
        if (len < 0) {
            esp_http_client_close(c);
            return ESP_FAIL;
        }

        int status = esp_http_client_get_status_code(c);
        if (status == 301 || status == 302 || status == 303 ||
            status == 307 || status == 308) {
            /* The Location header was captured while parsing; this points the
             * handle at it. Only after that may the connection be closed. */
            esp_http_client_set_redirection(c);
            esp_http_client_close(c);
            continue;
        }

        *out_status = status;
        *out_len = len;
        return ESP_OK;
    }

    ESP_LOGW(TAG, "Too many redirects");
    return ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t http_stream(const char *url, bool github_api,
                             sink_fn sink, void *ctx,
                             int timeout_ms, int64_t *out_len)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char ua[64];
    snprintf(ua, sizeof(ua), "esp32-wake-on-lan/%s",
             app && app->version[0] ? app->version : "unknown");

    /* The redirect target is a signed S3 URL whose path and query run to
     * roughly 900 bytes. That request line is built in the TX buffer, which
     * defaults to 512 and would overflow with a bare "out of buffer" error
     * before a single payload byte arrives. */
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_enable = true,
        .buffer_size = CHUNK_SIZE,
        .buffer_size_tx = 4096,
    };

    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_ERR_NO_MEM;

    /* GitHub rejects requests without a User-Agent. */
    esp_http_client_set_header(c, "User-Agent", ua);
    if (github_api) {
        esp_http_client_set_header(c, "Accept", "application/vnd.github+json");
        esp_http_client_set_header(c, "X-GitHub-Api-Version", "2022-11-28");
    }

    int status = 0;
    int64_t content_len = 0;
    esp_err_t err = open_following_redirects(c, &status, &content_len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open %s: %s", url, esp_err_to_name(err));
        esp_http_client_cleanup(c);
        return err;
    }

    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "HTTP %d for %s", status, url);
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        return status == 403 || status == 429 ? ESP_ERR_NOT_ALLOWED : ESP_FAIL;
    }

    if (out_len) *out_len = content_len;

    char *buf = malloc(CHUNK_SIZE);
    if (!buf) {
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        return ESP_ERR_NO_MEM;
    }

    err = ESP_OK;
    while (1) {
        int n = esp_http_client_read(c, buf, CHUNK_SIZE);
        if (n < 0) {
            ESP_LOGW(TAG, "read error");
            err = ESP_FAIL;
            break;
        }
        if (n == 0) {
            /* A length-delimited body that stopped short is a truncated
             * download, not a clean end of stream. */
            if (!esp_http_client_is_complete_data_received(c)) {
                ESP_LOGW(TAG, "Connection closed before the body was complete");
                err = ESP_ERR_INVALID_SIZE;
            }
            break;
        }

        esp_err_t serr = sink(ctx, buf, n);
        if (serr == ESP_ERR_NOT_FINISHED) break;   /* got what we came for */
        if (serr != ESP_OK) {
            err = serr;
            break;
        }
    }

    free(buf);
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return err;
}

/* ── Release check ───────────────────────────────────────────── */

static esp_err_t tag_sink(void *ctx, const char *data, int len)
{
    ota_tag_scanner_t *s = (ota_tag_scanner_t *)ctx;
    /* Stop as soon as the tag is in hand: there is no reason to pull the
     * remaining ~30 KB of release JSON over TLS. */
    return ota_tag_scanner_feed(s, data, (size_t)len) ? ESP_ERR_NOT_FINISHED
                                                      : ESP_OK;
}

/* Fetch the latest release tag. Fills `tag` on success. */
static esp_err_t fetch_latest_tag(char *tag, size_t tag_sz)
{
    ota_tag_scanner_t scanner;
    ota_tag_scanner_init(&scanner);

    esp_err_t err = http_stream(API_URL, true, tag_sink, &scanner,
                                HTTP_TIMEOUT_MS, NULL);
    if (err != ESP_OK) return err;

    const char *found = ota_tag_scanner_result(&scanner);
    if (!found) {
        ESP_LOGW(TAG, "No tag_name in the release response");
        return ESP_ERR_NOT_FOUND;
    }
    if (!ota_tag_is_valid(found)) {
        ESP_LOGW(TAG, "Release tag is not a canonical version: %s", found);
        return ESP_ERR_INVALID_VERSION;
    }

    strlcpy(tag, found, tag_sz);
    return ESP_OK;
}

/* Runs a check and publishes the result. On success `out_tag` holds the tag
 * and *out_newer says whether it is worth installing. */
static esp_err_t do_check(char *out_tag, size_t tag_sz, bool *out_newer)
{
    set_state(OTA_CHECKING, "contacting GitHub");

    char tag[OTA_TAG_MAX_LEN] = {0};
    esp_err_t err = fetch_latest_tag(tag, sizeof(tag));
    if (err != ESP_OK) {
        const char *why = err == ESP_ERR_NOT_ALLOWED ? "GitHub rate limit reached"
                                                     : "could not reach GitHub";
        set_state(OTA_FAILED, why);
        return err;
    }

    const esp_app_desc_t *app = esp_app_get_description();
    const char *running = app ? app->version : "";
    bool newer = ota_version_is_newer(tag, running);

    portENTER_CRITICAL(&s_mux);
    strlcpy(s_status.latest_version, tag, sizeof(s_status.latest_version));
    s_status.update_available = newer;
    s_status.checked = true;
    portEXIT_CRITICAL(&s_mux);

    ESP_LOGI(TAG, "Latest release %s, running %s (%s)", tag, running,
             newer ? "update available" : "up to date");

    if (out_tag) strlcpy(out_tag, tag, tag_sz);
    if (out_newer) *out_newer = newer;
    return ESP_OK;
}

/* ── Install ─────────────────────────────────────────────────── */

typedef struct {
    uint8_t buf[MAX_SIG_LEN];
    size_t  len;
    bool    overflow;
} sig_ctx_t;

static esp_err_t sig_sink(void *ctx, const char *data, int len)
{
    sig_ctx_t *s = (sig_ctx_t *)ctx;
    if (s->len + (size_t)len > sizeof(s->buf)) {
        s->overflow = true;
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(s->buf + s->len, data, (size_t)len);
    s->len += (size_t)len;
    return ESP_OK;
}

typedef struct {
    esp_ota_handle_t handle;
    mbedtls_sha256_context sha;
    uint32_t written;
    uint32_t limit;        /* partition size; a longer body is refused */
    uint32_t since_yield;
    /* http_stream() publishes the Content-Length here before the first chunk
     * arrives, so progress has a denominator from the very first callback. */
    const int64_t *content_len;
} image_ctx_t;

static esp_err_t image_sink(void *ctx, const char *data, int len)
{
    image_ctx_t *im = (image_ctx_t *)ctx;

    if (im->written + (uint32_t)len > im->limit) {
        ESP_LOGE(TAG, "Image exceeds the %u byte slot", (unsigned)im->limit);
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = esp_ota_write(im->handle, data, (size_t)len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
        return err;
    }

    /* Hash exactly the bytes that were written, so the signature covers the
     * image that landed in flash rather than whatever was advertised. */
    if (mbedtls_sha256_update(&im->sha, (const unsigned char *)data,
                              (size_t)len) != 0) {
        return ESP_FAIL;
    }

    im->written += (uint32_t)len;
    int64_t total = im->content_len ? *im->content_len : 0;
    set_progress(im->written, total > 0 ? (uint32_t)total : 0);

    /* Flash writes already block, but hand the scheduler an explicit slot every
     * 64 KiB so the idle task cannot starve while a multi-megabyte image
     * streams past the task watchdog. */
    im->since_yield += (uint32_t)len;
    if (im->since_yield >= 65536) {
        im->since_yield = 0;
        vTaskDelay(1);
    }
    return ESP_OK;
}

static esp_err_t verify_signature(const uint8_t *hash, const uint8_t *sig,
                                  size_t sig_len)
{
    size_t pem_len = (size_t)(ota_pubkey_end - ota_pubkey_start);
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);

    /* mbedtls wants the PEM length to include the terminating NUL that
     * EMBED_TXTFILES appended. */
    int rc = mbedtls_pk_parse_public_key(&pk, ota_pubkey_start, pem_len);
    if (rc != 0) {
        ESP_LOGE(TAG, "Embedded public key is unusable (-0x%04x)", -rc);
        mbedtls_pk_free(&pk);
        return ESP_ERR_INVALID_STATE;
    }

    rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, SHA256_LEN,
                           sig, sig_len);
    mbedtls_pk_free(&pk);

    if (rc != 0) {
        ESP_LOGE(TAG, "Signature verification failed (-0x%04x)", -rc);
        return ESP_ERR_INVALID_MAC;
    }
    return ESP_OK;
}

static esp_err_t do_update(void)
{
    char tag[OTA_TAG_MAX_LEN] = {0};
    bool newer = false;

    /* Always install against a freshly fetched tag rather than whatever a
     * previous check left behind. */
    esp_err_t err = do_check(tag, sizeof(tag), &newer);
    if (err != ESP_OK) return err;

    if (!newer) {
        set_state(OTA_IDLE, "already up to date");
        return ESP_OK;
    }

    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    if (!slot) {
        set_state(OTA_FAILED, "no OTA slot available");
        return ESP_ERR_NOT_FOUND;
    }

    char sig_url[OTA_URL_MAX_LEN];
    char img_url[OTA_URL_MAX_LEN];
    if (!ota_build_download_url(tag, OTA_SIG_NAME, sig_url, sizeof(sig_url)) ||
        !ota_build_download_url(tag, OTA_ASSET_NAME, img_url, sizeof(img_url))) {
        set_state(OTA_FAILED, "could not build the download URL");
        return ESP_ERR_INVALID_ARG;
    }

    /* Fetch the signature first. It is a few dozen bytes, and a release that
     * was published without one must not cost a full image download and an
     * erased slot before it is refused. */
    set_state(OTA_DOWNLOADING, "fetching signature");
    sig_ctx_t sig = {0};
    err = http_stream(sig_url, false, sig_sink, &sig, HTTP_TIMEOUT_MS, NULL);
    if (err != ESP_OK || sig.len == 0) {
        set_state(OTA_FAILED, "release has no usable signature");
        return err == ESP_OK ? ESP_ERR_NOT_FOUND : err;
    }

    ESP_LOGI(TAG, "Installing %s into %s", tag, slot->label);
    set_state(OTA_DOWNLOADING, "downloading firmware");
    set_progress(0, 0);

    int64_t content_len = 0;
    image_ctx_t im = {
        .limit = slot->size,
        .content_len = &content_len,
    };
    mbedtls_sha256_init(&im.sha);
    if (mbedtls_sha256_starts(&im.sha, 0) != 0) {
        mbedtls_sha256_free(&im.sha);
        set_state(OTA_FAILED, "hash init failed");
        return ESP_FAIL;
    }

    /* OTA_WITH_SEQUENTIAL_WRITES lets the driver erase as it goes, so a
     * mis-sized release does not blank the whole slot up front. */
    err = esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &im.handle);
    if (err != ESP_OK) {
        mbedtls_sha256_free(&im.sha);
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
        set_state(OTA_FAILED, "could not open the OTA slot");
        return err;
    }

    err = http_stream(img_url, false, image_sink, &im,
                      DOWNLOAD_TIMEOUT_MS, &content_len);
    if (err != ESP_OK) {
        /* Release the handle and leave the slot marked invalid rather than
         * half-written and bootable. */
        esp_ota_abort(im.handle);
        mbedtls_sha256_free(&im.sha);
        set_state(OTA_FAILED, "download failed");
        return err;
    }
    if (im.written == 0) {
        esp_ota_abort(im.handle);
        mbedtls_sha256_free(&im.sha);
        set_state(OTA_FAILED, "empty image");
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t hash[SHA256_LEN];
    int rc = mbedtls_sha256_finish(&im.sha, hash);
    mbedtls_sha256_free(&im.sha);
    if (rc != 0) {
        esp_ota_abort(im.handle);
        set_state(OTA_FAILED, "hashing failed");
        return ESP_FAIL;
    }

    set_state(OTA_VERIFYING, "verifying signature");

    /* esp_ota_end() validates the image header and finalises the write, but it
     * does NOT switch the boot partition — which is exactly why the raw OTA
     * API is used here instead of esp_https_ota(). Nothing becomes bootable
     * until the signature has been checked below. */
    err = esp_ota_end(im.handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err));
        set_state(OTA_FAILED, err == ESP_ERR_OTA_VALIDATE_FAILED ?
                              "image failed validation" : "could not finalise the write");
        return err;
    }

    err = verify_signature(hash, sig.buf, sig.len);
    if (err != ESP_OK) {
        set_state(OTA_FAILED, "signature does not match");
        return err;
    }

    /* The signature proves the bytes came from us; this proves they are the
     * release that was advertised, catching a stale or mismatched upload. */
    esp_app_desc_t desc;
    err = esp_ota_get_partition_description(slot, &desc);
    if (err != ESP_OK) {
        set_state(OTA_FAILED, "no app descriptor in the image");
        return err;
    }
    if (!ota_version_matches_tag(desc.version, tag)) {
        ESP_LOGE(TAG, "Image reports version %s, expected %s", desc.version, tag);
        set_state(OTA_FAILED, "image version does not match the release");
        return ESP_ERR_INVALID_VERSION;
    }

    err = esp_ota_set_boot_partition(slot);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
        set_state(OTA_FAILED, "could not switch the boot partition");
        return err;
    }

    ESP_LOGW(TAG, "Installed %s; restarting", tag);
    set_state(OTA_READY_TO_REBOOT, "restarting into the new firmware");
    vTaskDelay(pdMS_TO_TICKS(REBOOT_DELAY_MS));
    esp_restart();
    return ESP_OK;   /* not reached */
}

/* ── Worker ──────────────────────────────────────────────────── */

static void ota_task(void *arg)
{
    ota_cmd_t cmd;
    while (1) {
        if (xQueueReceive(s_cmd_q, &cmd, portMAX_DELAY) != pdTRUE) continue;

        esp_err_t err = (cmd == CMD_UPDATE) ? do_update()
                                            : do_check(NULL, 0, NULL);
        if (err == ESP_OK) {
            /* do_update() either restarted or already published its outcome;
             * only a plain check has to fall back to idle. */
            portENTER_CRITICAL(&s_mux);
            bool still_working = s_status.state == OTA_CHECKING;
            portEXIT_CRITICAL(&s_mux);
            if (still_working) set_state(OTA_IDLE, "");
        }
    }
}

esp_err_t ota_client_start(void)
{
    if (s_task) return ESP_ERR_INVALID_STATE;

    s_cmd_q = xQueueCreate(1, sizeof(ota_cmd_t));
    if (!s_cmd_q) return ESP_ERR_NO_MEM;

    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    bool pending = running &&
                   esp_ota_get_state_partition(running, &state) == ESP_OK &&
                   state == ESP_OTA_IMG_PENDING_VERIFY;

    portENTER_CRITICAL(&s_mux);
    s_status.state = OTA_IDLE;
    s_status.pending_verify = pending;
    portEXIT_CRITICAL(&s_mux);

    /* strlcpy outside the lock; the field is only read via the snapshot. */
    strlcpy(s_status.running_version, app ? app->version : "unknown",
            sizeof(s_status.running_version));

    if (xTaskCreate(ota_task, "ota", WORKER_STACK, NULL, WORKER_PRIO,
                    &s_task) != pdPASS) {
        vQueueDelete(s_cmd_q);
        s_cmd_q = NULL;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "OTA client ready (running %s, slot %s%s)",
             s_status.running_version, running ? running->label : "?",
             pending ? ", pending verify" : "");
    return ESP_OK;
}

static esp_err_t enqueue(ota_cmd_t cmd)
{
    if (!s_cmd_q) return ESP_ERR_INVALID_STATE;
    if (ota_client_is_busy()) return ESP_ERR_NOT_FINISHED;

    /* Claim the busy state here rather than in the worker, so two requests
     * arriving back to back cannot both be accepted. */
    set_state(OTA_CHECKING, cmd == CMD_UPDATE ? "starting update"
                                              : "starting check");

    if (xQueueSend(s_cmd_q, &cmd, 0) != pdTRUE) {
        set_state(OTA_IDLE, "");
        return ESP_ERR_NOT_FINISHED;
    }
    return ESP_OK;
}

esp_err_t ota_client_request_check(void)  { return enqueue(CMD_CHECK); }
esp_err_t ota_client_request_update(void) { return enqueue(CMD_UPDATE); }

void ota_client_mark_image_valid(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running) return;

    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(running, &state) != ESP_OK) return;
    if (state != ESP_OTA_IMG_PENDING_VERIFY) return;

    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mark_app_valid: %s", esp_err_to_name(err));
        return;
    }

    ESP_LOGI(TAG, "Image confirmed; rollback cancelled");
    portENTER_CRITICAL(&s_mux);
    s_status.pending_verify = false;
    portEXIT_CRITICAL(&s_mux);
}

void ota_client_note_network_up(void)
{
    portENTER_CRITICAL(&s_mux);
    s_status.network_validated = true;
    portEXIT_CRITICAL(&s_mux);
}
