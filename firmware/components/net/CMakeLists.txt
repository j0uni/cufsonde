# SPDX-License-Identifier: GPL-3.0-or-later
# Wi-Fi manager, MQTT, USB provisioning and the SondeHub import. wifi_fsm.cpp, control_gate.hpp,
# provision_core.cpp, provision_cuf2.cpp and nearby_core.cpp are free of ESP-IDF includes and are
# compiled on the host by scripts/cuf-test.sh.
idf_component_register(SRCS "src/wifi_fsm.cpp" "src/provision_core.cpp" "src/provision_cuf2.cpp"
                            "src/wifi.cpp" "src/mqtt.cpp" "src/net.cpp" "src/provision.cpp"
                            "src/nearby_core.cpp" "src/nearby_import.cpp" "src/errand.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES config core
                       PRIV_REQUIRES esp_wifi esp_netif esp_event esp_timer mqtt mbedtls nvs_flash log
                                     esp_http_client esp_app_format
                                     esp_driver_uart esp_driver_usb_serial_jtag)
