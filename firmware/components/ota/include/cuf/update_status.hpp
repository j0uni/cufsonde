// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace cuf {

struct UpdateStatus {
    enum class State : std::uint8_t { Idle, Checking, Available, Downloading, Installing, Waiting, Failed };
    bool supported = false;
    State state = State::Idle;
    bool noRelease = false;
    bool pagesPending = false;
    std::string available;  // version, empty when unknown
    std::optional<int> progress;  // percent
    std::string error;  // empty when there is no error
    std::optional<std::uint32_t> checkedAge;  // seconds since the last check
    std::optional<std::uint32_t> nextCheck;   // seconds until the next check
    bool operator==(const UpdateStatus &) const = default;
};

}  // namespace cuf
