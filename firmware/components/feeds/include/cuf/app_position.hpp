// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <optional>

namespace cuf {

struct AppPosition {
    double latitudeDeg;
    double longitudeDeg;
    std::optional<float> altitudeM;
    std::optional<float> speedMs;
    std::optional<float> courseDeg;
};

}  // namespace cuf
