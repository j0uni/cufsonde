// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace cuf {

struct AprsStatus {
    enum class State : std::uint8_t { Off, Waiting, Connected, Rejected, Failed };
    State state = State::Off;
    bool operator==(const AprsStatus &) const = default;
};

}  // namespace cuf
