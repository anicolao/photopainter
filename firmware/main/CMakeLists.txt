idf_component_register(
    SRCS "main.c" "wifi_mgr.c" "netstore.c" "portal.c" "screens.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "www/index.html"
    PRIV_REQUIRES gfx epd pmic cloud esp_timer esp_wifi esp_netif esp_event nvs_flash esp_http_server lwip)
