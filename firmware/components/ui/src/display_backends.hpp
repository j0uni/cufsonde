// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>

#include "driver/spi_master.h"

#include "cuf/ui/display.hpp"

namespace cuf::ui::detail {

std::unique_ptr<Display> make_ssd1306(const BoardUiProfile& board, void* shared_i2c_bus);
std::unique_ptr<Display> make_tft(const BoardUiProfile& board, spi_host_device_t host, bool shared);

}  // namespace cuf::ui::detail
