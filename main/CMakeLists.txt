idf_component_register(
    SRCS "app_main.c"
         "settings.c"
         "stations.c"
         "player.c"
         "wifi_setup.c"
         "ui.c"
         "fonts/font_cjk_16.c"
    INCLUDE_DIRS "."
    REQUIRES bsp esp_event esp_netif esp_wifi esp_http_server esp_timer nvs_flash lwip esp_hw_support
)
