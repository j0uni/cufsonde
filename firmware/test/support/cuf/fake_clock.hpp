// SPDX-License-Identifier: GPL-3.0-or-later
// Host-only test clock: time moves only when the code under test sleeps (or the test says so).
#pragma once

#include <cstdint>

#include "cuf/clock.hpp"

namespace cuf {

class FakeClock : public Clock {
public:
    std::uint32_t nowMs() override { return now_; }

    // A zero-length sleep still costs 1 ms so that a polling loop cannot spin forever.
    void sleepMs(std::uint32_t ms) override {
        now_ += ms ? ms : 1;
        ++sleeps_;
    }

    void advance(std::uint32_t ms) { now_ += ms; }
    void set(std::uint32_t ms) { now_ = ms; }
    std::uint32_t sleeps() const { return sleeps_; }

private:
    std::uint32_t now_ = 0;
    std::uint32_t sleeps_ = 0;
};

}  // namespace cuf
