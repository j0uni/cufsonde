// SPDX-License-Identifier: GPL-3.0-or-later
#include "check.hpp"
#include "board_choice.hpp"

using namespace cuf;
using namespace cuf::app;
using config::BoardType;

namespace {

const BoardProfiles ttgo{&board_ui::kTtgoLora32V21, kRadioPinsTtgo};

void detectAutomatically() {
    BoardUiProfile custom;
    for (const auto pmu : {PmuKind::None, PmuKind::Axp192, PmuKind::Axp2101}) {
        for (const bool coreGray : {false, true}) {
            for (const bool core2 : {false, true}) {
                for (const bool oled : {false, true}) {
                    const auto choice = chooseBoard({}, ttgo, {pmu, coreGray, core2, oled}, custom);
                    CHECK(choice.detected == (core2 || coreGray || pmu != PmuKind::None || oled));
                    if (core2) {
                        CHECK(choice.ui == &board_ui::kM5Core2 && choice.radioPins == kRadioPinsM5Core2);
                        CHECK(choice.pmu == pmu);
                    } else if (coreGray) {
                        CHECK(choice.ui == &board_ui::kM5CoreGray && choice.radioPins == kRadioPinsM5CoreGray);
                        CHECK(choice.pmu == PmuKind::None);
                    } else if (pmu != PmuKind::None) {
                        CHECK(choice.ui == &board_ui::kTBeam1x && choice.radioPins == kRadioPinsTtgo);
                        CHECK(choice.pmu == pmu);
                    } else if (oled) {
                        CHECK(choice.ui == ttgo.ui && choice.radioPins == ttgo.radioPins);
                        CHECK(choice.pmu == PmuKind::None);
                    } else {
                        CHECK(choice.ui == &board_ui::kUnknown && !choice.radioPins);
                        CHECK(choice.pmu == PmuKind::None);
                    }
                }
            }
        }
    }
    const BoardProfiles heltec{&board_ui::kTtgoV1Heltec, kRadioPinsTtgo};
    const auto choice = chooseBoard({}, heltec, {PmuKind::Axp192, true, true, true}, custom);
    CHECK(choice.ui == heltec.ui && choice.radioPins == heltec.radioPins);
    CHECK(choice.pmu == PmuKind::None && !choice.detected);
    const BoardProfiles core2{&board_ui::kM5Core2, kRadioPinsM5Core2};
    CHECK(chooseBoard({}, core2, {.pmu = PmuKind::Axp192}, custom).pmu == PmuKind::None);
    CHECK(chooseBoard({}, core2, {.pmu = PmuKind::Axp192, .core2 = true}, custom).pmu == PmuKind::Axp192);
}

void selectBySettings() {
    using enum BoardType;
    BoardUiProfile custom;
    for (const auto type : {Auto, TBeam, TBeam07, LoRa32V21, M5Core, M5Core2, Cyd, Custom}) {
        const auto sx126x = chooseBoard({type, {}}, {}, {.pmu = PmuKind::Axp192, .core2 = true}, custom);
        CHECK(sx126x.ui == &board_ui::kNone && !sx126x.radioPins && sx126x.pmu == PmuKind::None);
    }
    const BoardProbes unrelated{PmuKind::Axp2101, true, true, true};
    const auto tbeam07 = chooseBoard({TBeam07, {}}, ttgo, unrelated, custom);
    CHECK(tbeam07.ui == &board_ui::kTBeam07 && tbeam07.radioPins == kRadioPinsTtgo);
    CHECK(tbeam07.ui->button_gpio[0] == 39 && tbeam07.ui->gps_rx == 12 && tbeam07.pmu == PmuKind::None);
    const auto lora32 = chooseBoard({LoRa32V21, {}}, ttgo, unrelated, custom);
    CHECK(lora32.ui == ttgo.ui && lora32.radioPins == ttgo.radioPins && lora32.pmu == PmuKind::None);
    const auto core = chooseBoard({M5Core, {}}, ttgo, unrelated, custom);
    CHECK(core.ui == &board_ui::kM5CoreGray && core.radioPins == kRadioPinsM5CoreGray && core.pmu == PmuKind::None);
    for (const auto pmu : {PmuKind::None, PmuKind::Axp192, PmuKind::Axp2101}) {
        for (const bool core2 : {false, true}) {
            for (const bool gray : {false, true}) {
                const BoardProbes probes{pmu, gray, core2};
                const auto tbeam = chooseBoard({TBeam, {}}, ttgo, probes, custom);
                CHECK(tbeam.ui == &board_ui::kTBeam1x && tbeam.radioPins == kRadioPinsTtgo && !tbeam.detected);
                CHECK(tbeam.pmu == (core2 || gray ? PmuKind::None : pmu));
                const auto m5 = chooseBoard({M5Core2, {}}, ttgo, probes, custom);
                CHECK(m5.ui == &board_ui::kM5Core2 && m5.radioPins == kRadioPinsM5Core2 && !m5.detected);
                CHECK(m5.pmu == (core2 ? pmu : PmuKind::None));
            }
        }
    }
    for (const bool st7789 : {false, true}) {
        for (const bool shared : {false, true}) {
            const auto cyd = chooseBoard({Cyd, {}}, ttgo, {.cydSt7789 = st7789, .cydRadioOnTft = shared}, custom);
            CHECK(cyd.ui == (st7789 ? &board_ui::kCydSt7789 : &board_ui::kCydIli9341));
            CHECK(cyd.radioPins == (shared ? kRadioPinsCydTftBus : kRadioPinsCydExternal));
            CHECK(!cyd.detected && cyd.pmu == PmuKind::None);
        }
    }

    config::Board board{Custom, {14, 39, 13, 27, 16, 21, 22, 23, 38, 35}};
    const auto choice = chooseBoard(board, ttgo, unrelated, custom);
    CHECK(choice.ui == &custom && choice.ui->display == DisplayKind::Ssd1306I2c);
    CHECK(choice.ui->oled_sda == 21 && choice.ui->oled_scl == 22 && choice.ui->oled_rst == 23);
    CHECK(choice.ui->button_gpio[0] == 38 && choice.ui->gps_rx == 35);
    CHECK(choice.pmu == PmuKind::None && !choice.detected);
    const RadioPins expected{"custom", 14, 39, 13, 27, 16, RadioBusSharing::None};
    CHECK(choice.radioPins == expected);
    board.pins.oled_scl = kNoPin;
    CHECK(chooseBoard(board, ttgo, {}, custom).ui->display == DisplayKind::None);
}

void recoverFromBootFailures() {
    using enum BootReset;
    const auto first = nextBoardBoot(0, Normal);
    CHECK(!first.useAuto && boardTypeForBoot(BoardType::Cyd, first.useAuto) == BoardType::Cyd);
    const auto afterCrash = nextBoardBoot(first.record, Fault);
    CHECK(!afterCrash.useAuto);
    const auto afterHang = nextBoardBoot(markBoardBootTimeout(afterCrash.record), Restart);
    CHECK(!afterHang.useAuto);
    const auto recovery = nextBoardBoot(afterHang.record, Fault);
    CHECK(recovery.useAuto);
    CHECK(boardTypeForBoot(BoardType::Cyd, recovery.useAuto) == BoardType::Auto);
    CHECK(nextBoardBoot(recovery.record, Fault).useAuto);
    CHECK(!nextBoardBoot(recovery.record, Normal).useAuto);
    CHECK(!nextBoardBoot(afterHang.record, Restart).useAuto);
    CHECK(!nextBoardBoot(0, Fault).useAuto);  // previous boot completed before crashing
    CHECK(!nextBoardBoot(0xFFFFFFFF, Fault).useAuto);  // retained RAM invalid
    const auto restarted = nextBoardBoot(afterHang.record, Restart);
    CHECK(!nextBoardBoot(nextBoardBoot(restarted.record, Fault).record, Fault).useAuto);
    const auto afterSuccess = nextBoardBoot(0, Restart);
    CHECK(boardTypeForBoot(BoardType::Cyd, afterSuccess.useAuto) == BoardType::Cyd);
}

}  // namespace

int main() {
    detectAutomatically();
    selectBySettings();
    recoverFromBootFailures();
    std::printf("CUFSonde board choice: %d checks passed\n", g_checks);
}
