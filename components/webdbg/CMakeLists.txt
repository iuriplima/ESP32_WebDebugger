idf_component_register(
    SRCS "webdbg.c"
         "webdbg_sampler.c"
         "webdbg_points.c"
         "webdbg_wifi.c"
         "webdbg_server.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES esp_http_server esp_wifi esp_netif esp_event nvs_flash
    PRIV_REQUIRES json espcoredump esp_app_format spi_flash esp_timer freertos esp_system
    EMBED_TXTFILES "web/index.html"
)
