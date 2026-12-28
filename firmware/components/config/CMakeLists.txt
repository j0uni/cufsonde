# SPDX-License-Identifier: GPL-3.0-or-later
# Settings model, JSON form and NVS store. settings.cpp and json.cpp are free of ESP-IDF
# includes and are compiled on the host by scripts/cuf-test.sh.
idf_component_register(SRCS "src/json.cpp" "src/settings.cpp" "src/store.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES nvs_flash esp_hw_support log)
