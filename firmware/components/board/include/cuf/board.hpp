// SPDX-License-Identifier: GPL-3.0-or-later
// Build-time board profile. Pin maps are added per board when its radio driver arrives.
#pragma once

#include <cstdint>
#include <string_view>

namespace cuf {

enum class RadioChip : std::uint8_t { Sx127x, Sx126x };

constexpr std::string_view to_string(RadioChip chip) {
    switch (chip) {
        case RadioChip::Sx127x: return "SX127x";
        case RadioChip::Sx126x: return "SX126x";
    }
    return "unknown";
}

struct BoardProfile {
    std::string_view target;  // name of the profile in firmware/targets
    RadioChip radio;
    std::uint8_t xtal_mhz;    // main crystal the firmware was built for
};

const BoardProfile& board_profile();

}  // namespace cuf
