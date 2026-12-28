idf_component_register(SRCS "bench_main.cpp" "board_detect.cpp" "test_tx.cpp"
                       REQUIRES core board radio decoders receiver ui esp_timer esp_driver_i2c esp_driver_gpio esp_driver_spi esp_driver_i2s)
