# Radio interface and drivers.
#   include/cuf/radio.hpp        the interface (header only)
#   sx127x_core.*                register-level SX127x driver, free of ESP-IDF (host-tested)
#   sx127x.*                     the same on the ESP-IDF SPI master driver
#   radio_factory.*              makeBoardRadio() for the chip and wiring chosen in Kconfig
# The SX127x sources are built only for targets with that chip; there is no
# SX126x driver yet. The host-only FakeRadio lives in firmware/test/support.
set(srcs "src/radio_factory.cpp")
if(CONFIG_CUF_RADIO_SX127X)
    list(APPEND srcs "src/sx127x_core.cpp" "src/sx127x.cpp")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES board
                       PRIV_REQUIRES esp_driver_spi esp_driver_gpio esp_timer log)
