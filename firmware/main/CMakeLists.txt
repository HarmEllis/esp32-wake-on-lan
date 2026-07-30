idf_component_register(
    SRCS "main.c" "storage.c" "led.c" "wol.c" "wifi.c" "improv.c" "auth.c" "http_server.c" "button.c" "ota_version.c" "ota_client.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_http_server esp_netif lwip mbedtls driver esp_timer esp_event esp_app_format app_update esp_http_client esp-tls
    # EMBED_TXTFILES appends a NUL byte, which mbedtls_pk_parse_public_key()
    # requires for PEM input. Release signatures are checked against this key.
    EMBED_TXTFILES "../ota_signing_pubkey.pem"
)
