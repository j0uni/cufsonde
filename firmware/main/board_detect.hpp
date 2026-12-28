// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "driver/i2c_master.h"
#include "driver/spi_master.h"

#include "battery.hpp"
#include "board_choice.hpp"

namespace cuf::app {

struct BoardChoice : BoardProfiles {
    BoardChoice() = default;
    BoardChoice(const BoardChoice &) = delete;
    BoardChoice &operator=(const BoardChoice &) = delete;

    BoardUiProfile customUi{};
    i2c_master_bus_handle_t i2c = nullptr;  // PMU bus, also used by the T-Beam OLED
    spi_host_device_t tftBus = SPI_HOST_MAX;  // prepared once before either SPI device joins
    bool recovered = false;
};

bool beginBoardBoot();  // true after three consecutive unfinished boots
void finishBoardBoot();

// Call once, before the radio and the display are brought up.
void detectBoard(BoardChoice &choice, const config::Board &board, bool gps, bool recovery);

// What the power controller says about the battery, always read from the same task.
std::optional<BatteryReading> readBattery(const BoardChoice &board);

}  // namespace cuf::app
