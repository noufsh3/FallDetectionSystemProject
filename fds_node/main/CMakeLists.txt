# esp-mqtt comes from the component registry (see idf_component.yml); it is no
# longer bundled with ESP-IDF 6.x.
idf_component_register(SRCS "main.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES esp_driver_uart esp_driver_gpio esp_wifi esp_event esp_netif
                                nvs_flash esp_timer esp_http_server)
