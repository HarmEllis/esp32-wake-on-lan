#include "http_server.h"
#include "auth.h"
#include "storage.h"
#include "wifi.h"
#include "wol.h"
#include "led.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "cJSON.h"
#include <string.h>
#include <stdlib.h>
#include <limits.h>

static const char *TAG = "httpd";
static httpd_handle_t s_server = NULL;
static int64_t s_start_time = 0;

/* ── Helpers ────────────────────────────────────────────────── */

static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_sendstr(req, "ESP32 WoL API is running. Use /api/v1/health");
    return ESP_OK;
}

static esp_err_t send_json(httpd_req_t *req, int status, cJSON *json)
{
    char *str = cJSON_PrintUnformatted(json);
    httpd_resp_set_status(req, status == 200 ? "200 OK" :
                                status == 201 ? "201 Created" :
                                status == 400 ? "400 Bad Request" :
                                status == 401 ? "401 Unauthorized" :
                                status == 404 ? "404 Not Found" :
                                status == 429 ? "429 Too Many Requests" :
                                "500 Internal Server Error");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_sendstr(req, str);
    free(str);
    cJSON_Delete(json);
    return ESP_OK;
}

static esp_err_t send_error(httpd_req_t *req, int status, const char *msg)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "error", msg);
    return send_json(req, status, j);
}

/** Read the full POST body into a malloc'd buffer. Caller must free. */
static char *read_body(httpd_req_t *req)
{
    int len = req->content_len;
    if (len <= 0 || len > 1024) return NULL;

    char *buf = malloc(len + 1);
    if (!buf) return NULL;

    int received = 0;
    while (received < len) {
        int ret = httpd_req_recv(req, buf + received, len - received);
        if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (ret <= 0) {
            free(buf);
            return NULL;
        }
        received += ret;
    }

    buf[len] = '\0';
    return buf;
}

static bool parse_id_from_uri(httpd_req_t *req, const char *prefix, int *id_out)
{
    const char *uri = req->uri;
    size_t prefix_len = strlen(prefix);
    if (strncmp(uri, prefix, prefix_len) != 0) return false;

    const char *id_str = uri + prefix_len;
    if (*id_str == '\0' || *id_str == '?') return false;

    int id = 0;
    while (*id_str && *id_str != '?') {
        if (*id_str < '0' || *id_str > '9') return false;

        int digit = *id_str - '0';
        if (id > (INT_MAX - digit) / 10) return false;
        id = id * 10 + digit;
        id_str++;
    }

    *id_out = id;
    return true;
}

static bool uri_path_equals(const char *uri, const char *path)
{
    size_t path_len = strlen(path);
    return strncmp(uri, path, path_len) == 0 &&
           (uri[path_len] == '\0' || uri[path_len] == '?');
}

static bool uri_path_starts_with(const char *uri, const char *path_prefix)
{
    size_t prefix_len = strlen(path_prefix);
    return strncmp(uri, path_prefix, prefix_len) == 0;
}

static bool uri_is_targets_collection(const char *uri)
{
    return uri_path_equals(uri, "/api/v1/targets") || uri_path_equals(uri, "/api/v1/targets/");
}

static bool uri_is_wol_all(const char *uri)
{
    return uri_path_equals(uri, "/api/v1/wol/all");
}

static bool uri_is_target_item(const char *uri)
{
    return uri_path_starts_with(uri, "/api/v1/targets/");
}

static bool uri_is_wol_item(const char *uri)
{
    return uri_path_starts_with(uri, "/api/v1/wol/");
}

static esp_err_t validate_target_id(httpd_req_t *req, int *id_out, const char *prefix)
{
    if (!parse_id_from_uri(req, prefix, id_out)) {
        return send_error(req, 400, "Invalid target id");
    }
    return ESP_OK;
}

static int parse_mac(const char *str, uint8_t mac[6])
{
    unsigned int m[6];
    if (sscanf(str, "%02x:%02x:%02x:%02x:%02x:%02x",
               &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6 &&
        sscanf(str, "%02X:%02X:%02X:%02X:%02X:%02X",
               &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
        return -1;
    }
    for (int i = 0; i < 6; i++) mac[i] = (uint8_t)m[i];
    return 0;
}

/* ── CORS preflight ─────────────────────────────────────────── */

static esp_err_t cors_handler(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type, Authorization");
    httpd_resp_set_hdr(req, "Access-Control-Max-Age", "86400");
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

/* ── Health ──────────────────────────────────────────────────── */

static esp_err_t health_handler(httpd_req_t *req)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "status", "ok");
    cJSON_AddNumberToObject(j, "uptime_s", (double)(esp_timer_get_time() - s_start_time) / 1000000.0);
    cJSON_AddNumberToObject(j, "rssi", wifi_get_rssi());
    cJSON_AddNumberToObject(j, "free_heap", (double)esp_get_free_heap_size());

    char ip[16];
    wifi_get_ip_str(ip, sizeof(ip));
    cJSON_AddStringToObject(j, "ip", ip);
    cJSON_AddBoolToObject(j, "psk_configured", storage_has_psk());

    return send_json(req, 200, j);
}

/* ── Auth ────────────────────────────────────────────────────── */

static esp_err_t challenge_handler(httpd_req_t *req)
{
    if (auth_is_locked_out()) {
        return send_error(req, 429, "Too many attempts, try again later");
    }

    char challenge[AUTH_CHALLENGE_LEN * 2 + 1];
    auth_create_challenge(challenge, sizeof(challenge));

    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "challenge", challenge);
    return send_json(req, 200, j);
}

static esp_err_t login_handler(httpd_req_t *req)
{
    if (auth_is_locked_out()) {
        return send_error(req, 429, "Too many attempts, try again later");
    }

    char *body = read_body(req);
    if (!body) return send_error(req, 400, "Invalid body");

    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_error(req, 400, "Invalid JSON");

    const char *challenge = cJSON_GetStringValue(cJSON_GetObjectItem(j, "challenge"));
    const char *response = cJSON_GetStringValue(cJSON_GetObjectItem(j, "response"));

    if (!challenge || !response) {
        cJSON_Delete(j);
        return send_error(req, 400, "Missing challenge or response");
    }

    char token[AUTH_TOKEN_LEN * 2 + 1];
    esp_err_t err = auth_login(challenge, response, token, sizeof(token));
    cJSON_Delete(j);

    if (err == ESP_ERR_INVALID_STATE) {
        return send_error(req, 429, "Too many attempts, try again later");
    }
    if (err != ESP_OK) {
        return send_error(req, 401, "Authentication failed");
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "token", token);
    return send_json(req, 200, resp);
}

/* ── Targets ─────────────────────────────────────────────────── */

static esp_err_t targets_get_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    wol_target_t targets[MAX_TARGETS];
    int count = 0;
    storage_get_targets(targets, &count);

    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        cJSON *t = cJSON_CreateObject();
        cJSON_AddNumberToObject(t, "id", i);
        cJSON_AddStringToObject(t, "name", targets[i].name);

        char mac_str[18];
        snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 targets[i].mac[0], targets[i].mac[1], targets[i].mac[2],
                 targets[i].mac[3], targets[i].mac[4], targets[i].mac[5]);
        cJSON_AddStringToObject(t, "mac", mac_str);
        cJSON_AddItemToArray(arr, t);
    }

    cJSON *j = cJSON_CreateObject();
    cJSON_AddItemToObject(j, "targets", arr);
    return send_json(req, 200, j);
}

static esp_err_t targets_post_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    char *body = read_body(req);
    if (!body) return send_error(req, 400, "Invalid body");

    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_error(req, 400, "Invalid JSON");

    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(j, "name"));
    const char *mac_str = cJSON_GetStringValue(cJSON_GetObjectItem(j, "mac"));

    if (!name || !mac_str) {
        cJSON_Delete(j);
        return send_error(req, 400, "Missing name or mac");
    }

    uint8_t mac[6];
    if (parse_mac(mac_str, mac) != 0) {
        cJSON_Delete(j);
        return send_error(req, 400, "Invalid MAC address format (use AA:BB:CC:DD:EE:FF)");
    }

    esp_err_t err = storage_add_target(name, mac);
    cJSON_Delete(j);

    if (err == ESP_ERR_NO_MEM) return send_error(req, 400, "Maximum targets reached");
    if (err != ESP_OK) return send_error(req, 500, "Failed to save target");

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "status", "created");
    return send_json(req, 201, resp);
}

static esp_err_t targets_put_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    int id = 0;
    esp_err_t id_err = validate_target_id(req, &id, "/api/v1/targets/");
    if (id_err != ESP_OK) return id_err;

    char *body = read_body(req);
    if (!body) return send_error(req, 400, "Invalid body");

    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_error(req, 400, "Invalid JSON");

    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(j, "name"));
    const char *mac_str = cJSON_GetStringValue(cJSON_GetObjectItem(j, "mac"));

    uint8_t mac[6];
    uint8_t *mac_ptr = NULL;
    if (mac_str && parse_mac(mac_str, mac) == 0) {
        mac_ptr = mac;
    }

    esp_err_t err = storage_update_target(id, name, mac_ptr);
    cJSON_Delete(j);

    if (err == ESP_ERR_INVALID_ARG) return send_error(req, 404, "Target not found");
    if (err != ESP_OK) return send_error(req, 500, "Failed to update target");

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "status", "updated");
    return send_json(req, 200, resp);
}

static esp_err_t targets_delete_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    int id = 0;
    esp_err_t id_err = validate_target_id(req, &id, "/api/v1/targets/");
    if (id_err != ESP_OK) return id_err;

    esp_err_t err = storage_delete_target(id);
    if (err == ESP_ERR_INVALID_ARG) return send_error(req, 404, "Target not found");
    if (err != ESP_OK) return send_error(req, 500, "Failed to delete target");

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "status", "deleted");
    return send_json(req, 200, resp);
}

/* ── WoL ─────────────────────────────────────────────────────── */

static esp_err_t wol_single_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    int id = 0;
    esp_err_t id_err = validate_target_id(req, &id, "/api/v1/wol/");
    if (id_err != ESP_OK) return id_err;

    wol_target_t targets[MAX_TARGETS];
    int count = 0;
    storage_get_targets(targets, &count);

    if (id < 0 || id >= count) return send_error(req, 404, "Target not found");

    esp_err_t err = wol_send(targets[id].mac);
    if (err != ESP_OK) return send_error(req, 500, "Failed to send WoL packet");

    led_set_state(LED_WOL_SENT);

    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "status", "sent");
    cJSON_AddStringToObject(j, "target", targets[id].name);
    return send_json(req, 200, j);
}

static esp_err_t wol_all_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    wol_target_t targets[MAX_TARGETS];
    int count = 0;
    storage_get_targets(targets, &count);

    int sent = 0;
    for (int i = 0; i < count; i++) {
        if (wol_send(targets[i].mac) == ESP_OK) sent++;
    }

    led_set_state(LED_WOL_SENT);

    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "status", "sent");
    cJSON_AddNumberToObject(j, "count", sent);
    return send_json(req, 200, j);
}

/* ── Settings ────────────────────────────────────────────────── */

static esp_err_t settings_get_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    char hostname[HOSTNAME_MAX_LEN];
    storage_get_hostname(hostname, sizeof(hostname));

    char ssid[WIFI_SSID_MAX_LEN] = {0};
    storage_get_wifi_ssid(ssid, sizeof(ssid));

    char ip[16];
    wifi_get_ip_str(ip, sizeof(ip));

    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "hostname", hostname);
    cJSON_AddStringToObject(j, "wifi_ssid", ssid);
    cJSON_AddStringToObject(j, "ip", ip);
    return send_json(req, 200, j);
}

static esp_err_t settings_wifi_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    char *body = read_body(req);
    if (!body) return send_error(req, 400, "Invalid body");

    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_error(req, 400, "Invalid JSON");

    const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItem(j, "ssid"));
    const char *pass = cJSON_GetStringValue(cJSON_GetObjectItem(j, "password"));
    if (!ssid) {
        cJSON_Delete(j);
        return send_error(req, 400, "Missing ssid");
    }

    storage_set_wifi_creds(ssid, pass ? pass : "");
    cJSON_Delete(j);

    /* Respond before reconnecting */
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "status", "reconnecting");
    send_json(req, 200, resp);

    /* Trigger reconnect in background */
    wifi_reconnect();
    return ESP_OK;
}

static esp_err_t settings_psk_handler(httpd_req_t *req)
{
    if (!auth_check_request(req)) return send_error(req, 401, "Unauthorized");

    char *body = read_body(req);
    if (!body) return send_error(req, 400, "Invalid body");

    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_error(req, 400, "Invalid JSON");

    const char *psk = cJSON_GetStringValue(cJSON_GetObjectItem(j, "psk"));
    if (!psk || strlen(psk) < 8) {
        cJSON_Delete(j);
        return send_error(req, 400, "PSK must be at least 8 characters");
    }

    storage_set_psk(psk);
    cJSON_Delete(j);
    auth_invalidate_all();

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "status", "updated");
    return send_json(req, 200, resp);
}

/* ── Wildcard router for targets and wol ──────────────────── */

static esp_err_t targets_wildcard_handler(httpd_req_t *req)
{
    const char *uri = req->uri;

    if (req->method == HTTP_OPTIONS) return cors_handler(req);

    /* POST /api/v1/targets (no trailing ID) */
    if (uri_is_targets_collection(uri)) {
        if (req->method == HTTP_GET) return targets_get_handler(req);
        if (req->method == HTTP_POST) return targets_post_handler(req);
        return send_error(req, 400, "Method not allowed");
    }

    /* /api/v1/targets/:id */
    if (uri_is_target_item(uri)) {
        if (req->method == HTTP_PUT) return targets_put_handler(req);
        if (req->method == HTTP_DELETE) return targets_delete_handler(req);
    }

    return send_error(req, 404, "Not found");
}

static esp_err_t wol_wildcard_handler(httpd_req_t *req)
{
    const char *uri = req->uri;

    if (req->method == HTTP_OPTIONS) return cors_handler(req);

    if (uri_is_wol_all(uri)) {
        return wol_all_handler(req);
    }

    /* /api/v1/wol/:id */
    if (uri_is_wol_item(uri)) {
        return wol_single_handler(req);
    }
    return send_error(req, 404, "Not found");
}

/* ── Server setup ────────────────────────────────────────────── */

esp_err_t http_server_start(void)
{
    s_start_time = esp_timer_get_time();

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 16;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.stack_size = 8192;

    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server: %s", esp_err_to_name(err));
        return err;
    }

    /* CORS preflight for all API routes */
    httpd_uri_t cors_uri = {
        .uri = "/api/v1/*",
        .method = HTTP_OPTIONS,
        .handler = cors_handler,
    };
    httpd_register_uri_handler(s_server, &cors_uri);

    /* Basic root endpoint for quick connectivity checks */
    httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = root_handler };
    httpd_register_uri_handler(s_server, &root);

    /* Health (no auth) */
    httpd_uri_t health = { .uri = "/api/v1/health", .method = HTTP_GET, .handler = health_handler };
    httpd_register_uri_handler(s_server, &health);
    httpd_uri_t health_short = { .uri = "/health", .method = HTTP_GET, .handler = health_handler };
    httpd_register_uri_handler(s_server, &health_short);

    /* Auth (no auth) */
    httpd_uri_t challenge = { .uri = "/api/v1/auth/challenge", .method = HTTP_POST, .handler = challenge_handler };
    httpd_uri_t login = { .uri = "/api/v1/auth/login", .method = HTTP_POST, .handler = login_handler };
    httpd_register_uri_handler(s_server, &challenge);
    httpd_register_uri_handler(s_server, &login);

    /* Targets — wildcard handles GET list, POST create, PUT/DELETE by ID */
    httpd_uri_t targets_w = { .uri = "/api/v1/targets*", .method = HTTP_GET, .handler = targets_wildcard_handler };
    httpd_register_uri_handler(s_server, &targets_w);
    httpd_uri_t targets_post = { .uri = "/api/v1/targets", .method = HTTP_POST, .handler = targets_post_handler };
    httpd_register_uri_handler(s_server, &targets_post);
    httpd_uri_t targets_put = { .uri = "/api/v1/targets/*", .method = HTTP_PUT, .handler = targets_put_handler };
    httpd_register_uri_handler(s_server, &targets_put);
    httpd_uri_t targets_del = { .uri = "/api/v1/targets/*", .method = HTTP_DELETE, .handler = targets_delete_handler };
    httpd_register_uri_handler(s_server, &targets_del);

    /* WoL */
    httpd_uri_t wol_w = { .uri = "/api/v1/wol/*", .method = HTTP_POST, .handler = wol_wildcard_handler };
    httpd_register_uri_handler(s_server, &wol_w);

    /* Settings */
    httpd_uri_t settings_get = { .uri = "/api/v1/settings", .method = HTTP_GET, .handler = settings_get_handler };
    httpd_register_uri_handler(s_server, &settings_get);
    httpd_uri_t settings_wifi = { .uri = "/api/v1/settings/wifi", .method = HTTP_PUT, .handler = settings_wifi_handler };
    httpd_register_uri_handler(s_server, &settings_wifi);
    httpd_uri_t settings_psk = { .uri = "/api/v1/settings/psk", .method = HTTP_PUT, .handler = settings_psk_handler };
    httpd_register_uri_handler(s_server, &settings_psk);

    ESP_LOGI(TAG, "HTTP server started on port 80");
    return ESP_OK;
}

esp_err_t http_server_stop(void)
{
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    return ESP_OK;
}

bool http_server_is_running(void)
{
    return s_server != NULL;
}
