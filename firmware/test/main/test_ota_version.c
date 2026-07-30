/*
 * Host unit tests for the OTA trust anchor in firmware/main/ota_version.c.
 * Built and run on the ESP-IDF `linux` target (see firmware/test/README.md) so
 * the parsing, comparison and scanning logic is exercised without hardware.
 */
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "ota_version.h"

/* Defined in test_ota_signature.c. */
void ota_signature_tests(void);

void setUp(void) {}
void tearDown(void) {}

/* ---- ota_version_is_newer ----------------------------------------------- */

static void test_version_accepts_strictly_newer(void)
{
    TEST_ASSERT_TRUE(ota_version_is_newer("v0.2.0", "v0.1.0"));
    TEST_ASSERT_TRUE(ota_version_is_newer("v1.0.0", "v0.99.99"));
    TEST_ASSERT_TRUE(ota_version_is_newer("v0.1.1", "v0.1.0"));
}

static void test_version_rejects_equal_and_older(void)
{
    TEST_ASSERT_FALSE(ota_version_is_newer("v0.1.0", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v0.1.0", "v0.2.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v0.9.9", "v1.0.0"));
}

/* A dev build ahead of its tag is not behind that tag. */
static void test_version_rejects_git_describe_equal_base(void)
{
    TEST_ASSERT_FALSE(ota_version_is_newer("v0.1.0", "v0.1.0-3-gabc1234"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v0.1.0", "v0.1.0-3-gabc1234-dirty"));
    TEST_ASSERT_TRUE(ota_version_is_newer("v0.2.0", "v0.1.0-3-gabc1234"));
}

static void test_version_compares_numerically_not_lexically(void)
{
    TEST_ASSERT_TRUE(ota_version_is_newer("v0.10.0", "v0.9.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v0.9.0", "v0.10.0"));
}

/* Only the locally embedded running version may omit the 'v'. */
static void test_version_tolerates_running_without_v(void)
{
    TEST_ASSERT_TRUE(ota_version_is_newer("v0.2.0", "0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("0.2.0", "v0.1.0"));
}

static void test_version_fails_closed_on_malformed_input(void)
{
    TEST_ASSERT_FALSE(ota_version_is_newer(NULL, "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v0.1.0", NULL));
    TEST_ASSERT_FALSE(ota_version_is_newer("", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v9", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v9.9", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v9.9.9.9", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("v9.9.9rc1", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_is_newer("latest", "v0.1.0"));
    /* Leading zeros are ambiguous, so they are refused outright. */
    TEST_ASSERT_FALSE(ota_version_is_newer("v01.0.0", "v0.1.0"));
    /* Would overflow uint32_t. */
    TEST_ASSERT_FALSE(ota_version_is_newer("v4294967296.0.0", "v0.1.0"));
}

/* ---- ota_tag_is_valid --------------------------------------------------- */

static void test_tag_validation(void)
{
    TEST_ASSERT_TRUE(ota_tag_is_valid("v0.1.0"));
    TEST_ASSERT_TRUE(ota_tag_is_valid("v10.20.30"));
    TEST_ASSERT_FALSE(ota_tag_is_valid("0.1.0"));
    TEST_ASSERT_FALSE(ota_tag_is_valid("v0.1.0-rc1"));
    TEST_ASSERT_FALSE(ota_tag_is_valid("v0.1"));
    TEST_ASSERT_FALSE(ota_tag_is_valid(""));
    TEST_ASSERT_FALSE(ota_tag_is_valid(NULL));
    /* No path traversal can reach the URL builder. */
    TEST_ASSERT_FALSE(ota_tag_is_valid("../../evil"));
    TEST_ASSERT_FALSE(ota_tag_is_valid("v0.1.0/../../evil"));
}

/* ---- ota_build_download_url / ota_download_url_is_canonical ------------- */

static const char *CANONICAL_BIN =
    "https://github.com/HarmEllis/esp32-wake-on-lan/releases/download/v0.1.0/firmware-esp32.bin";

static void test_build_url_produces_canonical_form(void)
{
    char url[OTA_URL_MAX_LEN];
    TEST_ASSERT_TRUE(ota_build_download_url("v0.1.0", OTA_ASSET_NAME,
                                            url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING(CANONICAL_BIN, url);
}

static void test_build_url_refuses_bad_tag_and_leaves_empty(void)
{
    char url[OTA_URL_MAX_LEN];
    memset(url, 'x', sizeof(url));
    TEST_ASSERT_FALSE(ota_build_download_url("../evil", OTA_ASSET_NAME,
                                             url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("", url);

    TEST_ASSERT_FALSE(ota_build_download_url(NULL, OTA_ASSET_NAME,
                                             url, sizeof(url)));
    TEST_ASSERT_FALSE(ota_build_download_url("v0.1.0", NULL,
                                             url, sizeof(url)));
}

/* A buffer too small must fail rather than emit a truncated URL. */
static void test_build_url_refuses_to_truncate(void)
{
    char small[32];
    TEST_ASSERT_FALSE(ota_build_download_url("v0.1.0", OTA_ASSET_NAME,
                                             small, sizeof(small)));
    TEST_ASSERT_EQUAL_STRING("", small);
}

static void test_canonical_url_accepts_only_the_exact_match(void)
{
    TEST_ASSERT_TRUE(ota_download_url_is_canonical(CANONICAL_BIN, "v0.1.0",
                                                   OTA_ASSET_NAME));

    /* Another repository, another asset, another version, plain HTTP. */
    TEST_ASSERT_FALSE(ota_download_url_is_canonical(
        "https://github.com/attacker/evil/releases/download/v0.1.0/firmware-esp32.bin",
        "v0.1.0", OTA_ASSET_NAME));
    TEST_ASSERT_FALSE(ota_download_url_is_canonical(CANONICAL_BIN, "v0.1.0",
                                                    OTA_SIG_NAME));
    TEST_ASSERT_FALSE(ota_download_url_is_canonical(CANONICAL_BIN, "v0.2.0",
                                                    OTA_ASSET_NAME));
    TEST_ASSERT_FALSE(ota_download_url_is_canonical(
        "http://github.com/HarmEllis/esp32-wake-on-lan/releases/download/v0.1.0/firmware-esp32.bin",
        "v0.1.0", OTA_ASSET_NAME));
    TEST_ASSERT_FALSE(ota_download_url_is_canonical(NULL, "v0.1.0",
                                                    OTA_ASSET_NAME));
}

/* ---- ota_version_matches_tag -------------------------------------------- */

static void test_image_version_must_match_the_tag(void)
{
    TEST_ASSERT_TRUE(ota_version_matches_tag("v0.1.0", "v0.1.0"));
    TEST_ASSERT_TRUE(ota_version_matches_tag("0.1.0", "v0.1.0"));
    TEST_ASSERT_TRUE(ota_version_matches_tag("v0.1.0-2-gdeadbee", "v0.1.0"));

    TEST_ASSERT_FALSE(ota_version_matches_tag("v0.1.1", "v0.1.0"));
    /* A prefix match must not be enough. */
    TEST_ASSERT_FALSE(ota_version_matches_tag("v0.1.05", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_matches_tag("", "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_matches_tag(NULL, "v0.1.0"));
    TEST_ASSERT_FALSE(ota_version_matches_tag("v0.1.0", "not-a-tag"));
}

/* ---- streaming tag_name scanner ----------------------------------------- */

static const char *scan_all(ota_tag_scanner_t *s, const char *json)
{
    ota_tag_scanner_init(s);
    ota_tag_scanner_feed(s, json, strlen(json));
    return ota_tag_scanner_result(s);
}

static void test_scanner_extracts_the_tag(void)
{
    ota_tag_scanner_t s;
    const char *got = scan_all(&s,
        "{\"url\":\"https://api.github.com/x\",\"tag_name\":\"v0.1.0\","
        "\"name\":\"Release\"}");
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_STRING("v0.1.0", got);
}

static void test_scanner_tolerates_whitespace(void)
{
    ota_tag_scanner_t s;
    const char *got = scan_all(&s, "{\n  \"tag_name\"  :\t \"v1.2.3\"\n}");
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_STRING("v1.2.3", got);
}

/* The value is delivered one byte at a time; state must survive the splits. */
static void test_scanner_handles_chunk_boundaries(void)
{
    static const char json[] = "{\"tag_name\":\"v0.4.2\"}";
    ota_tag_scanner_t s;
    ota_tag_scanner_init(&s);
    for (size_t i = 0; i < sizeof(json) - 1; i++) {
        ota_tag_scanner_feed(&s, &json[i], 1);
    }
    TEST_ASSERT_NOT_NULL(ota_tag_scanner_result(&s));
    TEST_ASSERT_EQUAL_STRING("v0.4.2", ota_tag_scanner_result(&s));
}

/* Release notes are attacker-adjacent free text: a literal "tag_name" inside a
 * string value must not be mistaken for the key. */
static void test_scanner_ignores_the_key_inside_a_string_value(void)
{
    ota_tag_scanner_t s;
    const char *got = scan_all(&s,
        "{\"body\":\"see \\\"tag_name\\\": \\\"v9.9.9\\\" below\","
        "\"tag_name\":\"v0.1.0\"}");
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_STRING("v0.1.0", got);
}

static void test_scanner_ignores_a_similar_key(void)
{
    ota_tag_scanner_t s;
    const char *got = scan_all(&s,
        "{\"tag_names\":\"v9.9.9\",\"xtag_name\":\"v8.8.8\","
        "\"tag_name\":\"v0.1.0\"}");
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_STRING("v0.1.0", got);
}

/* A non-string value is not a tag; keep scanning rather than latching onto it. */
static void test_scanner_skips_non_string_values(void)
{
    ota_tag_scanner_t s;
    const char *got = scan_all(&s,
        "{\"tag_name\":null,\"tag_name\":\"v0.1.0\"}");
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_STRING("v0.1.0", got);
}

static void test_scanner_rejects_an_overlong_value(void)
{
    ota_tag_scanner_t s;
    char json[512];
    char filler[OTA_TAG_MAX_LEN * 2];
    memset(filler, 'v', sizeof(filler) - 1);
    filler[sizeof(filler) - 1] = '\0';
    snprintf(json, sizeof(json), "{\"tag_name\":\"%s\"}", filler);

    /* Abandoned, not truncated — a truncated tag could still parse. */
    TEST_ASSERT_NULL(scan_all(&s, json));
}

static void test_scanner_reports_nothing_when_absent(void)
{
    ota_tag_scanner_t s;
    TEST_ASSERT_NULL(scan_all(&s, "{\"name\":\"Release\",\"draft\":false}"));
    TEST_ASSERT_NULL(scan_all(&s, ""));
    TEST_ASSERT_NULL(scan_all(&s, "not json at all"));
}

/* What the device actually does with the scanner's output. */
static void test_scanner_output_is_still_validated(void)
{
    ota_tag_scanner_t s;
    const char *got = scan_all(&s, "{\"tag_name\":\"nightly\"}");
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_STRING("nightly", got);
    TEST_ASSERT_FALSE(ota_tag_is_valid(got));
}

void app_main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_version_accepts_strictly_newer);
    RUN_TEST(test_version_rejects_equal_and_older);
    RUN_TEST(test_version_rejects_git_describe_equal_base);
    RUN_TEST(test_version_compares_numerically_not_lexically);
    RUN_TEST(test_version_tolerates_running_without_v);
    RUN_TEST(test_version_fails_closed_on_malformed_input);

    RUN_TEST(test_tag_validation);

    RUN_TEST(test_build_url_produces_canonical_form);
    RUN_TEST(test_build_url_refuses_bad_tag_and_leaves_empty);
    RUN_TEST(test_build_url_refuses_to_truncate);
    RUN_TEST(test_canonical_url_accepts_only_the_exact_match);

    RUN_TEST(test_image_version_must_match_the_tag);

    RUN_TEST(test_scanner_extracts_the_tag);
    RUN_TEST(test_scanner_tolerates_whitespace);
    RUN_TEST(test_scanner_handles_chunk_boundaries);
    RUN_TEST(test_scanner_ignores_the_key_inside_a_string_value);
    RUN_TEST(test_scanner_ignores_a_similar_key);
    RUN_TEST(test_scanner_skips_non_string_values);
    RUN_TEST(test_scanner_rejects_an_overlong_value);
    RUN_TEST(test_scanner_reports_nothing_when_absent);
    RUN_TEST(test_scanner_output_is_still_validated);

    ota_signature_tests();

    int failures = UNITY_END();
    /* Surface the result as a process exit code so the container command — and
     * CI — fails the build when a case regresses. */
    exit(failures == 0 ? 0 : 1);
}
