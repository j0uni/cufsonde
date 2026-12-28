# Decoder interface, receive session, decoder support (src/dsp, src/gps) and the sonde
# decoders. Must stay free of ESP-IDF includes (host tests). Every .cpp under src/ is built;
# after adding a file run a reconfigure (idf.py reconfigure, or delete the build directory).
file(GLOB_RECURSE cuf_decoder_srcs "${CMAKE_CURRENT_LIST_DIR}/src/*.cpp")
idf_component_register(SRCS ${cuf_decoder_srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES core radio)
