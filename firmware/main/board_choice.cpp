// SPDX-License-Identifier: GPL-3.0-or-later
#include "board_choice.hpp"

namespace cuf::app {

bool probesDefaultBoard(const BoardProfiles &build) {
    return build.ui == &board_ui::kTtgoLora32V21 && build.radioPins == kRadioPinsTtgo;
}

BoardProfiles chooseBoard(const config::Board &board, const BoardProfiles &build, const BoardProbes &probes,
                          BoardUiProfile &customUi) {
    using enum config::BoardType;
    if (!build.radioPins) return build;  // these pin settings describe SX127x boards

    switch (board.type) {
        case Auto:
            if (probesDefaultBoard(build)) {
                if (probes.core2) return {&board_ui::kM5Core2, kRadioPinsM5Core2, probes.pmu, true};
                if (probes.coreGray) return {&board_ui::kM5CoreGray, kRadioPinsM5CoreGray, PmuKind::None, true};
                if (probes.pmu != PmuKind::None)
                    return {&board_ui::kTBeam1x, kRadioPinsTtgo, probes.pmu, true};
                if (probes.oled) return {&board_ui::kTtgoLora32V21, kRadioPinsTtgo, PmuKind::None, true};
                return {&board_ui::kUnknown, std::nullopt};
            }
            if (build.ui == &board_ui::kM5Core2 && probes.core2)
                return {build.ui, build.radioPins, probes.pmu};
            if (build.ui == &board_ui::kTBeam1x && !probes.core2 && !probes.coreGray)
                return {build.ui, build.radioPins, probes.pmu};
            return build;
        case TBeam:
            return {&board_ui::kTBeam1x, kRadioPinsTtgo,
                    probes.core2 || probes.coreGray ? PmuKind::None : probes.pmu};
        case TBeam07: return {&board_ui::kTBeam07, kRadioPinsTtgo};
        case LoRa32V21: return {&board_ui::kTtgoLora32V21, kRadioPinsTtgo};
        case M5Core: return {&board_ui::kM5CoreGray, kRadioPinsM5CoreGray};
        case M5Core2:
            return {&board_ui::kM5Core2, kRadioPinsM5Core2, probes.core2 ? probes.pmu : PmuKind::None};
        case Cyd:
            return {probes.cydSt7789 ? &board_ui::kCydSt7789 : &board_ui::kCydIli9341,
                    probes.cydRadioOnTft ? kRadioPinsCydTftBus : kRadioPinsCydExternal};
        case Custom: {
            const auto &p = board.pins;  // validated when settings are loaded or saved
            customUi = {
                .name = "Custom",
                .display = p.oled_sda != kNoPin && p.oled_scl != kNoPin ? DisplayKind::Ssd1306I2c : DisplayKind::None,
                .oled_sda = static_cast<std::int8_t>(p.oled_sda),
                .oled_scl = static_cast<std::int8_t>(p.oled_scl),
                .oled_rst = static_cast<std::int8_t>(p.oled_reset),
                .button_gpio = {static_cast<std::int8_t>(p.button), kNoPin},
                .gps_rx = static_cast<std::int8_t>(p.gps_rx),
            };
            return {&customUi, RadioPins{"custom", static_cast<std::int8_t>(p.radio_sck),
                                        static_cast<std::int8_t>(p.radio_miso), static_cast<std::int8_t>(p.radio_mosi),
                                        static_cast<std::int8_t>(p.radio_cs), static_cast<std::int8_t>(p.radio_reset),
                                        RadioBusSharing::None}};
        }
    }
    return build;
}

namespace {

constexpr std::uint32_t kBootCookie = 0x43554600;
constexpr std::uint32_t kDeadline = 0x80;
constexpr std::uint32_t kFailuresMask = 0x7F;
constexpr std::uint32_t kRecoveryFailures = 3;

}  // namespace

BoardBootAttempt nextBoardBoot(std::uint32_t previous, BootReset reset) {
    const bool unfinished = (previous & ~std::uint32_t{0xFF}) == kBootCookie;
    const bool failed = reset == BootReset::Fault || (reset == BootReset::Restart && (previous & kDeadline));
    const std::uint32_t failures = previous & kFailuresMask;
    const std::uint32_t next = unfinished && failed ? (failures < kRecoveryFailures ? failures + 1 : kRecoveryFailures) : 0;
    return {kBootCookie | next, next == kRecoveryFailures};
}

std::uint32_t markBoardBootTimeout(std::uint32_t record) {
    return record | kDeadline;
}

}  // namespace cuf::app
