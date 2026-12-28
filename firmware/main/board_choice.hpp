// SPDX-License-Identifier: GPL-3.0-or-later
// Selects profiles from the build defaults, settings and results of safe board probes.
#pragma once

#include <optional>

#include "cuf/board_radio.hpp"
#include "cuf/board_ui.hpp"
#include "cuf/config.hpp"

namespace cuf::app {

enum class PmuKind : std::uint8_t { None, Axp192, Axp2101 };

struct BoardProbes {
    PmuKind pmu = PmuKind::None;
    bool coreGray = false;
    bool core2 = false;
    bool oled = false;
    bool cydSt7789 = false;
    bool cydRadioOnTft = false;
};

struct BoardProfiles {
    const BoardUiProfile *ui = &board_ui::kNone;
    std::optional<RadioPins> radioPins;
    PmuKind pmu = PmuKind::None;
    bool detected = false;
};

bool probesDefaultBoard(const BoardProfiles &build);

// The custom profile is written into storage owned by the caller and must outlive the choice.
BoardProfiles chooseBoard(const config::Board &board, const BoardProfiles &build, const BoardProbes &probes,
                          BoardUiProfile &customUi);

enum class BootReset { Normal, Fault, Restart };

struct BoardBootAttempt {
    std::uint32_t record;  // zero when boot is complete; stored in retained memory
    bool useAuto;
};

BoardBootAttempt nextBoardBoot(std::uint32_t previous, BootReset reset);
std::uint32_t markBoardBootTimeout(std::uint32_t record);

constexpr config::BoardType boardTypeForBoot(config::BoardType requested, bool useAuto) {
    return useAuto ? config::BoardType::Auto : requested;
}

}  // namespace cuf::app
