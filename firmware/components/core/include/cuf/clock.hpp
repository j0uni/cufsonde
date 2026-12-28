// SPDX-License-Identifier: GPL-3.0-or-later
// Time source for code that waits (receive windows, timeouts), so it runs on the host too.
#pragma once

#include <cstdint>

namespace cuf {

class Clock {
public:
    virtual ~Clock() = default;

    // Free-running milliseconds; wraps after about 49 days. Compare with unsigned subtraction.
    virtual std::uint32_t nowMs() = 0;

    // Gives up the CPU for about `ms` milliseconds (0 = just yield).
    virtual void sleepMs(std::uint32_t ms) = 0;
};

}  // namespace cuf
