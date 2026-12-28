# SPDX-License-Identifier: GPL-3.0-or-later
# HTTP API (docs/API.md) and static web UI files on esp_http_server.
# Talks to the rest of the firmware only through cuf::http::Provider.
# src/http_request.cpp has no ESP-IDF includes and is also built by the host test.
idf_component_register(SRCS "src/http_request.cpp" "src/http_server.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_http_server feeds
                       PRIV_REQUIRES esp_timer lwip)
