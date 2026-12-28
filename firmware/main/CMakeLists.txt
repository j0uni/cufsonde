# SPDX-License-Identifier: GPL-3.0-or-later
# The application: boot sequence and the glue between the components.
#   app_main.cpp        entry point
#   app.cpp             boot sequence, receiver observer            (cuf::app::App, app.hpp)
#   http_bridge.cpp     cuf::http::Provider                          "
#   mqtt_bridge.cpp     event task: MQTT telemetry, live events      "
#   ui_bridge.cpp       display and button callbacks                 "
#   board_detect.cpp    which board profile to use
#   chip_temp.cpp       temperature of the processor
# Free of ESP-IDF includes and compiled by scripts/cuf-test.sh as well:
#   state_hub.cpp       the snapshot behind /api/state, events and the display
#   command_route.cpp   HTTP / MQTT / button command -> receiver command
#   config_apply.cpp    PUT /api/config: merge, live vs restart
#   convert.cpp         settings -> receiver, decoder and API types
#   battery.cpp         charge and time left from the power controller's readings
#   channel_book.cpp    stored + found channels (import, sweep)
# and finding.cpp: App members that keep the channel book and run the SondeHub import.
idf_component_register(SRCS "app_main.cpp" "app.cpp" "http_bridge.cpp" "mqtt_bridge.cpp" "ui_bridge.cpp"
                            "board_detect.cpp" "state_hub.cpp" "command_route.cpp" "config_apply.cpp"
                            "convert.cpp" "channel_book.cpp" "finding.cpp" "battery.cpp"
                            "chip_temp.cpp" "board_choice.cpp" "aprs_bridge.cpp" "update_bridge.cpp" "app_position.cpp" "kml.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES core board gnss feeds orbits prediction config net radio decoders receiver ui http ota aprs
                                esp_app_format spi_flash esp_timer esp_netif esp_driver_i2c esp_driver_tsens esp_phy esp_system
                                littlefs
                       PRIV_REQUIRES esp_driver_gpio)
