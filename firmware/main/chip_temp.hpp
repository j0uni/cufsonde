// SPDX-License-Identifier: GPL-3.0-or-later
// Temperature inside the processor. It is warmer than the air around the board, and on the first
// ESP32 the sensor is not calibrated: it follows changes, but can be ten degrees off or more.
#pragma once

#include <optional>

namespace cuf::app {

// Degrees Celsius; nullopt when the chip gives no usable value. Always from the same task.
std::optional<float> readChipTemperature();

}  // namespace cuf::app
