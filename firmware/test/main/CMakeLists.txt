# Compile the test runner together with the source under test. ota_version.c is
# deliberately free of esp_* dependencies, so it builds for the `linux` target
# with nothing but Unity.
idf_component_register(
    SRCS
        "test_ota_version.c"
        "${CMAKE_CURRENT_LIST_DIR}/../../main/ota_version.c"
    INCLUDE_DIRS
        "."
        "${CMAKE_CURRENT_LIST_DIR}/../../main"
    REQUIRES unity
)
