idf_component_register(SRCS "cloud.c" "owner.c" INCLUDE_DIRS "include"
    REQUIRES json
    PRIV_REQUIRES esp_http_client mbedtls esp_timer nvs_flash esp_netif)
