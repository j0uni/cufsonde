# SPDX-License-Identifier: GPL-3.0-or-later
# Decoded frames to the programs and files besides MQTT: the rdzSonde Android app (TCP server,
# found by mDNS), Chasemapper (UDP) and a log on an SD card. The texts are made in
# core/src/feed_text.cpp, which is host-tested; everything here needs the board.
idf_component_register(SRCS "src/feeds.cpp" "src/app_server.cpp" "src/app_position_input.cpp" "src/chasemapper.cpp" "src/sd_log.cpp" "src/sd_path.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES core
                       PRIV_REQUIRES config lwip esp_timer log fatfs sdmmc esp_driver_sdspi esp_driver_spi
                                     esp_driver_gpio mdns)
