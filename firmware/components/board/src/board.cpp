// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/board.hpp"
#include "cuf/board_radio.hpp"

#include "sdkconfig.h"

namespace cuf {

namespace {

constexpr BoardProfile kProfile{
    .target = CONFIG_CUF_TARGET_NAME,
#if CONFIG_CUF_RADIO_SX127X
    .radio = RadioChip::Sx127x,
#elif CONFIG_CUF_RADIO_SX126X
    .radio = RadioChip::Sx126x,
#else
#error "No radio chip selected: build through scripts/fw-build.sh"
#endif
    .xtal_mhz = CONFIG_XTAL_FREQ,
};

}  // namespace

const BoardProfile& board_profile() { return kProfile; }

const RadioPins &default_radio_pins() {
#if CONFIG_CUF_RADIO_PINS_M5_CORE2
    return kRadioPinsM5Core2;
#elif CONFIG_CUF_RADIO_PINS_M5_CORE_GRAY
    return kRadioPinsM5CoreGray;
#elif CONFIG_CUF_RADIO_PINS_CYD_TFT_BUS
    return kRadioPinsCydTftBus;
#elif CONFIG_CUF_RADIO_PINS_CYD_EXTERNAL
    return kRadioPinsCydExternal;
#else
    return kRadioPinsTtgo;
#endif
}

}  // namespace cuf
