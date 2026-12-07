idf_component_register(
    SRCS "main.c" "wifi_mgr.c" "netstore.c" "portal.c" "screens.c" "content.c" "png.c" "ota.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "www/index.html"
    PRIV_REQUIRES gfx epd pmic cloud esp_timer esp_wifi esp_netif esp_event nvs_flash esp_http_server esp_http_client esp_rom mbedtls espcoredump app_update esp_https_ota lwip)
