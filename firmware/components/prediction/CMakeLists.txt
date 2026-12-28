# SPDX-License-Identifier: GPL-3.0-or-later
# Asks the prediction server chosen in the settings where a sonde comes down. predict_api.cpp is
# free of ESP-IDF (host-tested, firmware/test/run-prediction-tests.sh).
idf_component_register(SRCS "src/predict_api.cpp" "src/predictor.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES config
                       PRIV_REQUIRES net esp_http_client mbedtls esp_app_format esp_timer log)
