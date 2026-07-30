#include "ota_version.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
} ota_semver_t;

/*
 * Parse one numeric component in place: one or more ASCII digits, no leading
 * zero unless the component is exactly "0". On success advances *p past the
 * digits and writes the value. Returns false on an empty component, a leading
 * zero, or a value that would overflow uint32_t.
 */
static bool parse_component(const char **p, uint32_t *out)
{
    const char *s = *p;
    if (*s < '0' || *s > '9') return false;
    /* Reject "00", "01", ... but accept a lone "0". */
    if (s[0] == '0' && s[1] >= '0' && s[1] <= '9') return false;

    uint32_t val = 0;
    while (*s >= '0' && *s <= '9') {
        uint32_t digit = (uint32_t)(*s - '0');
        if (val > (UINT32_MAX - digit) / 10u) return false;   /* overflow */
        val = val * 10u + digit;
        s++;
    }
    *p = s;
    *out = val;
    return true;
}

/*
 * Parse "vMAJOR.MINOR.PATCH" into `out`.
 *  - require_v: leading 'v' is mandatory (a release tag) rather than optional
 *    (the locally embedded running version).
 *  - allow_suffix: a trailing "-<suffix>" after PATCH is accepted, as produced
 *    by `git describe`.
 */
static bool parse_semver(const char *s, bool require_v, bool allow_suffix,
                         ota_semver_t *out)
{
    if (!s) return false;
    if (s[0] == 'v') {
        s++;
    } else if (require_v) {
        return false;
    }

    const char *p = s;
    if (!parse_component(&p, &out->major)) return false;
    if (*p != '.') return false;
    p++;
    if (!parse_component(&p, &out->minor)) return false;
    if (*p != '.') return false;
    p++;
    if (!parse_component(&p, &out->patch)) return false;

    if (*p == '\0') return true;
    if (allow_suffix && *p == '-') return true;
    return false;
}

bool ota_tag_is_valid(const char *tag)
{
    ota_semver_t v;
    if (!tag) return false;
    if (strlen(tag) >= OTA_TAG_MAX_LEN) return false;
    return parse_semver(tag, /*require_v=*/true, /*allow_suffix=*/false, &v);
}

bool ota_version_matches_tag(const char *desc_version, const char *tag)
{
    if (!desc_version || !ota_tag_is_valid(tag)) return false;

    /* The tag always carries the 'v'; the descriptor may not. Compare from the
     * first digit so both spellings are accepted. */
    const char *d = desc_version[0] == 'v' ? desc_version + 1 : desc_version;
    const char *t = tag + 1;

    size_t t_len = strlen(t);
    if (strncmp(d, t, t_len) != 0) return false;

    /* Only an exact match or a git-describe suffix may follow, so that tag
     * v0.1.0 does not accept an image built from v0.1.05. */
    return d[t_len] == '\0' || d[t_len] == '-';
}

bool ota_version_is_newer(const char *latest, const char *running)
{
    ota_semver_t l, r;
    /* `latest` must be strictly canonical; `running` may omit the 'v' and carry
     * a git-describe suffix. Either parse failure fails closed: no install. */
    if (!parse_semver(latest, /*require_v=*/true, /*allow_suffix=*/false, &l)) {
        return false;
    }
    if (!parse_semver(running, /*require_v=*/false, /*allow_suffix=*/true, &r)) {
        return false;
    }

    if (l.major != r.major) return l.major > r.major;
    if (l.minor != r.minor) return l.minor > r.minor;
    return l.patch > r.patch;
}

bool ota_build_download_url(const char *tag, const char *asset,
                            char *out, size_t out_sz)
{
    if (!out || out_sz == 0) return false;
    out[0] = '\0';
    if (!asset || !ota_tag_is_valid(tag)) return false;

    int n = snprintf(out, out_sz,
                     "https://github.com/%s/releases/download/%s/%s",
                     OTA_REPO_SLUG, tag, asset);
    if (n < 0 || (size_t)n >= out_sz) {
        out[0] = '\0';
        return false;
    }
    return true;
}

bool ota_download_url_is_canonical(const char *url, const char *tag,
                                   const char *asset)
{
    char expected[OTA_URL_MAX_LEN];
    if (!url) return false;
    if (!ota_build_download_url(tag, asset, expected, sizeof(expected))) {
        return false;
    }
    return strcmp(url, expected) == 0;
}

/* ── Streaming tag_name scanner ───────────────────────────────── */

static const char KEY[] = "tag_name";
#define KEY_LEN (sizeof(KEY) - 1)

enum {
    SC_OUT = 0,      /* between tokens */
    SC_STR,          /* inside a string, still deciding whether it is the key */
    SC_STR_ESC,      /* the previous byte inside that string was a backslash */
    SC_WANT_COLON,   /* the key matched; skipping whitespace before ':' */
    SC_WANT_VALUE,   /* saw ':'; skipping whitespace before the value string */
    SC_VALUE,        /* inside the value string, accumulating */
};

static bool is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void ota_tag_scanner_init(ota_tag_scanner_t *s)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->state = SC_OUT;
}

/* Begin tracking a fresh string that may turn out to be the key. */
static void begin_string(ota_tag_scanner_t *s)
{
    s->state = SC_STR;
    s->key_pos = 0;
    s->key_ok = true;
}

bool ota_tag_scanner_feed(ota_tag_scanner_t *s, const char *data, size_t len)
{
    if (!s || s->done) return s && s->done;
    if (!data) return false;

    for (size_t i = 0; i < len; i++) {
        char c = data[i];

        switch (s->state) {
        case SC_OUT:
            if (c == '"') begin_string(s);
            break;

        case SC_STR:
            if (c == '\\') {
                /* An escape can never be part of the literal key token. */
                s->key_ok = false;
                s->state = SC_STR_ESC;
            } else if (c == '"') {
                if (s->key_ok && s->key_pos == KEY_LEN) {
                    s->state = SC_WANT_COLON;
                } else {
                    s->state = SC_OUT;
                }
            } else if (s->key_ok && s->key_pos < KEY_LEN && c == KEY[s->key_pos]) {
                s->key_pos++;
            } else {
                s->key_ok = false;
            }
            break;

        case SC_STR_ESC:
            /* Consume one escaped byte. \uXXXX's four hex digits are ordinary
             * characters here, which is fine: they cannot close the string and
             * key_ok is already false. */
            s->state = SC_STR;
            break;

        case SC_WANT_COLON:
            if (is_ws(c)) break;
            if (c == ':') {
                s->state = SC_WANT_VALUE;
            } else {
                /* Not a key after all. Re-examine this byte as ordinary
                 * output, so a string starting right here is not missed. */
                s->state = SC_OUT;
                if (c == '"') begin_string(s);
            }
            break;

        case SC_WANT_VALUE:
            if (is_ws(c)) break;
            if (c == '"') {
                s->state = SC_VALUE;
                s->value_len = 0;
                s->value[0] = '\0';
            } else {
                /* null, a number, an object — not a tag. Keep scanning. */
                s->state = SC_OUT;
            }
            break;

        case SC_VALUE:
            if (c == '\\') {
                /* A tag never contains an escape. Abandon this match rather
                 * than half-decoding it, and keep scanning from inside the
                 * string so its closing quote is consumed correctly. */
                s->overflow = false;
                s->value_len = 0;
                s->value[0] = '\0';
                s->key_ok = false;
                s->state = SC_STR_ESC;
            } else if (c == '"') {
                s->state = SC_OUT;
                if (!s->overflow) {
                    s->done = true;
                    return true;
                }
                /* Too long to be a tag; reset and keep looking. */
                s->overflow = false;
                s->value_len = 0;
                s->value[0] = '\0';
            } else if (s->value_len + 1 < sizeof(s->value)) {
                s->value[s->value_len++] = c;
                s->value[s->value_len] = '\0';
            } else {
                s->overflow = true;
            }
            break;

        default:
            s->state = SC_OUT;
            break;
        }
    }

    return s->done;
}

const char *ota_tag_scanner_result(const ota_tag_scanner_t *s)
{
    if (!s || !s->done) return NULL;
    return s->value;
}
