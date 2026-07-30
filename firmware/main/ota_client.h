#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "ota_version.h"

/* Longest human-readable detail carried in the status, including the NUL. */
#define OTA_MESSAGE_LEN 80

typedef enum {
    OTA_IDLE = 0,
    OTA_CHECKING,        /* asking GitHub which release is current */
    OTA_DOWNLOADING,     /* streaming the image into the inactive slot */
    OTA_VERIFYING,       /* checking the signature and the app descriptor */
    OTA_READY_TO_REBOOT, /* boot partition switched; restarting shortly */
    OTA_FAILED,
} ota_state_t;

typedef struct {
    ota_state_t state;
    char     running_version[OTA_TAG_MAX_LEN];
    char     latest_version[OTA_TAG_MAX_LEN];   /* empty until a check succeeds */
    bool     update_available;
    bool     checked;                           /* a check has completed at least once */
    uint32_t downloaded;
    uint32_t image_size;                        /* 0 when the server sent no length */
    uint8_t  progress_pct;
    /* True while the running image is on probation: it was installed over OTA
     * and has not yet confirmed itself, so the bootloader would roll it back. */
    bool     pending_verify;
    bool     network_validated;                 /* services came up after this boot */
    char     message[OTA_MESSAGE_LEN];
} ota_status_t;

/* Starts the worker task. Safe to call once; repeat calls return
 * ESP_ERR_INVALID_STATE. */
esp_err_t ota_client_start(void);

/* Queue a release check or a full install. Both return immediately:
 *  - ESP_OK              accepted
 *  - ESP_ERR_INVALID_STATE  the worker is not running
 *  - ESP_ERR_NOT_FINISHED   an operation is already in progress
 *  - ESP_ERR_NOT_ALLOWED    (update only) no newer release has been confirmed
 */
esp_err_t ota_client_request_check(void);
esp_err_t ota_client_request_update(void);

/* Atomic snapshot of the worker's state. */
void ota_client_get_status(ota_status_t *out);

/* True while a check or install is running. Callers that would disturb an
 * install — changing WiFi credentials, rebooting — should refuse. */
bool ota_client_is_busy(void);

/* Confirm the running image so the bootloader stops planning a rollback.
 * Deliberately gated on local self-tests only: an image that boots during an
 * AP outage is still a healthy image, and rolling it back would be wrong. */
void ota_client_mark_image_valid(void);

/* Purely observational: records that the network services came up, so /health
 * can distinguish "validated locally" from "also proven on the network". */
void ota_client_note_network_up(void);

const char *ota_state_name(ota_state_t state);
