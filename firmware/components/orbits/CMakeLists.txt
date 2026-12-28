# SPDX-License-Identifier: GPL-3.0-or-later
# The GPS orbit data an RS92 position needs: downloaded once a few hours while an RS92 is being
# listened for. gunzip.cpp is free of ESP-IDF (host-tested, firmware/test/run-orbits-tests.sh).
idf_component_register(SRCS "src/gunzip.cpp" "src/orbits.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES decoders
                       PRIV_REQUIRES net esp_http_client mbedtls esp_app_format esp_timer log)
