# Compile the test runners together with the source under test. ota_version.c is
# deliberately free of esp_* dependencies, so it builds for the `linux` target
# with nothing but Unity. test_ota_signature.c additionally needs mbedtls: it
# pins down the openssl-to-mbedtls signature interop the OTA path depends on.
idf_component_register(
    SRCS
        "test_ota_version.c"
        "test_ota_signature.c"
        "${CMAKE_CURRENT_LIST_DIR}/../../main/ota_version.c"
    INCLUDE_DIRS
        "."
        "${CMAKE_CURRENT_LIST_DIR}/../../main"
    REQUIRES unity mbedtls
)
