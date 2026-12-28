# Receiver controller: scan / receive / spectrum on one radio. receiver.cpp and spectrum.cpp
# must stay free of ESP-IDF includes (host tests); receiver_task.cpp is the FreeRTOS wrapper
# and is built for the target only.
idf_component_register(SRCS "src/receiver.cpp" "src/spectrum.cpp" "src/receiver_task.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES core radio decoders
                       PRIV_REQUIRES esp_timer)
