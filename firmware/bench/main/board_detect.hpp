// SPDX-License-Identifier: GPL-3.0-or-later
// Which board is this? Picks the display/button profile and the radio wiring at boot.
//
// The build names a board through Kconfig (CUF_UI_BOARD_*, CUF_RADIO_PINS_*). Detection only
// refines the default 40 MHz ESP32 build (TTGO LoRa32 v2.1 profile and pins), and only by
// asking chips on that profile's own I2C pins (SDA 21, SCL 22) who they are:
//
//   AXP192 / AXP2101 power controller answers with its chip id, no M5Stack marker chip
//       -> T-Beam 1.0/1.1/1.2: same OLED and radio pins, button on GPIO38, and the radio's
//          supply rail is switched on at the power controller if it is off.
//   anything else -> the build's profile, unchanged.
//
// Every other build (a profile chosen by hand, the 26 MHz target, ESP32-S3) is used as
// configured and nothing is probed. No pin of a board that was not identified is driven.
//
// What the old firmware did (RX_FSK/src/Startup.cpp detectBoard(), DL9RDZ and contributors)
// and what is left out here on purpose, because it cannot be told apart safely without the
// hardware on the bench:
//   - T-Beam 0.7 vs TTGO LoRa32 v2.1: the old code used the boot level of floating GPIOs
//     (its own comment: "not fully reliable"). The only difference for this firmware is the
//     button on GPIO39; on a LoRa32 that pin floats. Build with CUF_UI_BOARD_TBEAM_07.
//   - M5Stack Core Gray / Core2 and the CYD boards use other radio and display pins and are
//     selected in Kconfig only. If their marker chips answer on this build a warning is
//     logged and the build's profile stays.
#pragma once

#include "driver/i2c_master.h"

#include "cuf/board_radio.hpp"
#include "cuf/board_ui.hpp"

namespace cuf::app {

enum class PmuKind : std::uint8_t { None, Axp192, Axp2101 };

struct BoardChoice {
    const BoardUiProfile *ui = &board_ui::kNone;  // never nullptr
    const RadioPins *radioPins = nullptr;         // nullptr: build has no SX127x wiring table
    i2c_master_bus_handle_t i2c = nullptr;        // bus on the OLED pins, to share with the UI
    PmuKind pmu = PmuKind::None;
    bool oledAnswered = false;                    // only meaningful when `i2c` is set
    bool detected = false;                        // false: the build's Kconfig profile
};

// Call once, before the radio and the display are brought up.
BoardChoice detectBoard();

}  // namespace cuf::app
