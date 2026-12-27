idf_component_register(SRCS "parking_node.c" "pipeline.c" "spot_detect.c"
                            "bot.c" "telegram.c"
                       PRIV_REQUIRES esp_driver_i2c esp_driver_gpio esp_timer
                                     esp_wifi esp_event esp_netif nvs_flash
                                     esp_http_server esp_http_client mbedtls
                                     esp32-camera cjson
                       INCLUDE_DIRS "")
