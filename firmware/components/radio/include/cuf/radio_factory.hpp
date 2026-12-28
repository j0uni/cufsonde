// SPDX-License-Identifier: GPL-3.0-or-later
// The radio of the board this firmware was built for. ESP-IDF builds only.
#pragma once

#include <memory>

#include "cuf/radio.hpp"

namespace cuf {

// Creates the driver for the build's radio chip with the wiring and crystal correction chosen
// in Kconfig (CUF_RADIO_PINS_*, CUF_RADIO_FREQ_CORRECTION_HZ) and brings the chip up. Call
// once, from the task that will own the radio; blocks up to about 5 s if the chip does not
// answer.
//
// Returns nullptr when there is no usable radio: SPI set-up failed, the chip did not answer,
// or the build is for a chip without a driver yet (SX126x). The reason is logged.
//
// For other wiring (for example a board detected at run time) create the driver directly:
// cuf::Sx127x::create() in sx127x.hpp.
std::unique_ptr<Radio> makeBoardRadio();

}  // namespace cuf
