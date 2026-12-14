idf_component_register(SRCS "main.c" "phone.c" "steam_ble.c"
    EMBED_TXTFILES "controller.html" "vice-city.txt" "san-andreas.txt"
    PRIV_REQUIRES app_update bootloader_support bt esp_app_format esp_driver_gpio
    esp_driver_uart esp_event esp_hw_support esp_http_server esp_netif esp_wifi mdns nvs_flash)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    UARTSWITCHCON_LED_GPIO=2 UARTSWITCHCON_PHONE UARTSWITCHCON_PRO_CONTROLLER)
