# Status screens and buttons. canvas.cpp and screens.cpp stay free of ESP-IDF includes
# (host tests in firmware/test); the display backends and the task are ESP-IDF only.
idf_component_register(SRCS "src/canvas.cpp"
                            "src/screens.cpp"
                            "src/display_ssd1306.cpp"
                            "src/display_tft.cpp"
                            "src/ui_task.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES board freertos esp_driver_i2c esp_driver_spi
                       PRIV_REQUIRES esp_lcd esp_driver_gpio esp_timer)
