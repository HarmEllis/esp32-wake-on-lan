#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The OTA trust anchor, deliberately free of esp_* includes so firmware/test/
 * can compile and exercise it directly on the host.
 *
 * The device does not trust anything the network tells it about *where* to get
 * firmware. It reads one thing from the GitHub Releases API — the tag name —
 * and builds the download URL itself from the compiled-in repository slug and
 * asset name. Everything else (the signature, the version ordering) is checked
 * locally. A hostile or misconfigured response can therefore only ever name a
 * different tag of this repository, and an old tag is refused by the
 * upgrade-only comparison.
 */

/* Canonical firmware release source. Hard-coded on purpose: a fork, a proxy or
 * a tampered response cannot point the device at someone else's binaries. */
#define OTA_REPO_SLUG   "HarmEllis/esp32-wake-on-lan"
#define OTA_ASSET_NAME  "firmware-esp32.bin"
#define OTA_SIG_NAME    "firmware-esp32.sig"

/* Longest tag we accept, including 'v' and the NUL. "v" + 3 × 10 digits + 2
 * dots + NUL = 34; rounded up. */
#define OTA_TAG_MAX_LEN 40

/* Enough for https://github.com/<slug>/releases/download/<tag>/<asset>. */
#define OTA_URL_MAX_LEN 256

/*
 * True iff `latest` is a strictly newer release than `running` (upgrade-only).
 *
 *  - `latest` must be strictly canonical "vMAJOR.MINOR.PATCH": a required
 *    leading 'v', exactly three dot-separated components, each one or more
 *    ASCII digits with no leading zero (except a lone "0"), nothing trailing.
 *    The 'v' is mandatory because release tags carry it and the download URL
 *    embeds the tag verbatim.
 *  - `running` comes from esp_app_get_description()->version, which IDF fills
 *    from `git describe` — strings like "v0.3.1-2-gabc1234" or
 *    "v0.3.1-2-gabc1234-dirty". The same grammar applies, but the leading 'v'
 *    is optional (only this locally embedded value may omit it) and a trailing
 *    "-<suffix>" after PATCH is accepted.
 *
 * Components are bounded uint32_t with explicit overflow detection. Comparison
 * is numeric, so v0.9.0 < v0.10.0. A git-describe suffix on an equal base
 * (running v0.3.1-2-gabc vs latest v0.3.1) is NOT newer. Fails closed: any
 * parse failure or overflow returns false, meaning no install.
 */
bool ota_version_is_newer(const char *latest, const char *running);

/*
 * True iff `tag` is a strictly canonical release tag as described above. Used
 * to validate whatever the Releases API handed back before it is pasted into a
 * URL. Returns false on NULL.
 */
bool ota_tag_is_valid(const char *tag);

/*
 * True iff `desc_version` — an esp_app_desc_t.version read back out of a
 * downloaded image — is the build of `tag`. That means either exactly `tag`,
 * or `tag` followed by a `git describe` suffix, with or without the leading
 * 'v'. Used after the download to confirm that the asset behind a tag really
 * is that release, so a mismatched or stale upload is caught before the boot
 * partition is switched.
 */
bool ota_version_matches_tag(const char *desc_version, const char *tag);

/*
 * Write the canonical GitHub Releases download URL for `tag` and `asset` into
 * `out`:
 *
 *   https://github.com/<OTA_REPO_SLUG>/releases/download/<tag>/<asset>
 *
 * Returns false — leaving `out` an empty string when `out_sz` allows — on NULL
 * inputs, an invalid tag, or a result that would not fit. `asset` is expected
 * to be OTA_ASSET_NAME or OTA_SIG_NAME; it is not otherwise validated, so
 * never pass a caller-supplied string.
 */
bool ota_build_download_url(const char *tag, const char *asset,
                            char *out, size_t out_sz);

/*
 * True iff `url` is byte-for-byte the canonical download URL for `tag` and
 * `asset`. An exact string comparison, so it subsumes any "is this github.com
 * over https" check: the only URL it accepts already starts with
 * https://github.com/.
 */
bool ota_download_url_is_canonical(const char *url, const char *tag,
                                   const char *asset);

/*
 * Incremental scanner that pulls the first "tag_name" string value out of a
 * JSON document as it streams past, so the ~30 KB GitHub Releases response
 * never has to be buffered or fully parsed.
 *
 * It is a lexer, not a parser: it tracks JSON string boundaries (including
 * backslash escapes) so a literal "tag_name" occurring inside release notes or
 * any other string *value* cannot be mistaken for the key. A match requires a
 * complete string equal to tag_name, followed by optional whitespace, a colon,
 * optional whitespace and a string. The first such match wins.
 *
 * JSON escapes inside the value are not decoded; a value containing one is
 * abandoned and scanning continues, because a valid tag never contains one.
 * The result is validated with ota_tag_is_valid() before it is used anywhere.
 */
typedef struct {
    uint8_t state;
    uint8_t key_pos;                 /* how much of the key token matched */
    bool key_ok;                     /* the current string still can be the key */
    uint16_t value_len;
    bool done;
    bool overflow;                   /* value longer than the buffer */
    char value[OTA_TAG_MAX_LEN];
} ota_tag_scanner_t;

void ota_tag_scanner_init(ota_tag_scanner_t *s);

/* Feed the next `len` bytes. Safe to call after completion; further input is
 * ignored. Returns true once a complete value has been captured. */
bool ota_tag_scanner_feed(ota_tag_scanner_t *s, const char *data, size_t len);

/* The captured tag, or NULL if the scan never completed or overflowed. */
const char *ota_tag_scanner_result(const ota_tag_scanner_t *s);
