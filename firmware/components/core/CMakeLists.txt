# Platform-independent types and policy. Must stay free of ESP-IDF includes (host tests).
idf_component_register(SRCS "src/telemetry.cpp" "src/feed_text.cpp" "src/core_headers.cpp"
                       INCLUDE_DIRS "include")
