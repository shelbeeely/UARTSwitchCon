idf_component_register(SRCS "main.c" INCLUDE_DIRS "." REQUIRES bt nvs_flash esp_wifi esp_event esp_netif esp_http_server app_update esp_timer EMBED_TXTFILES "index.html")
