idf_component_register(
    SRCS "main.c" "storage.c" "led.c" "wol.c" "wifi.c" "improv.c" "auth.c" "http_server.c" "button.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_http_server esp_netif lwip mbedtls driver esp_timer esp_event esp_app_format
)
