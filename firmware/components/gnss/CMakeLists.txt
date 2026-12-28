# The receiver's own GPS module, on boards that have one.
#   nmea.*   reads the module's text (NMEA 0183), free of ESP-IDF (host-tested)
#   gnss.*   the task that listens to the serial line and finds its speed
idf_component_register(SRCS "src/nmea.cpp" "src/gnss.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_uart esp_timer log)
