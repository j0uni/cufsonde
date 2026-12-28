// SPDX-License-Identifier: GPL-3.0-or-later
// The battery of the receiver, from the readings of its power controller: charge in percent,
// current, and how long it still lasts. No ESP-IDF includes (firmware/test/app_battery_test.cpp).
//
// Percent and time are estimates. An AXP192 measures voltage and current but does not know the
// charge, so the percentage comes from the voltage of a lithium cell at rest; an AXP2101 has a
// gauge of its own but does not measure the current.
#pragma once

#include <cstdint>
#include <optional>

namespace cuf::app {

// One reading of the power controller.
struct BatteryReading {
    bool present = false;   // a battery is connected
    bool external = false;  // USB (or the other supply input) has power
    bool charging = false;
    std::optional<float> volts;
    std::optional<float> milliamps;  // into the battery positive, out of it negative
    std::optional<int> percent;      // gauge of the controller
    std::optional<float> chipC;      // temperature of the controller itself
};

struct BatteryView {
    bool measured = false;  // this board has a power controller that answers
    bool present = false;
    bool external = false;
    bool charging = false;
    std::optional<float> volts;
    std::optional<int> milliamps;
    std::optional<int> percent;
    std::optional<int> minutesLeft;  // only while the receiver runs on the battery

    friend bool operator==(const BatteryView &, const BatteryView &) = default;
};

// Charge of a lithium-ion cell with this voltage at rest, 0 to 100.
float restPercent(float volts);

class BatteryMeter {
public:
    static constexpr std::uint32_t kSettleMs = 5 * 60 * 1000;  // the voltage sinks after unplugging
    static constexpr float kLearnPercent = 5;                  // drop that tells the consumption

    // `capacityMah`: what is printed on the battery, 0 = not known. Then the time left is worked
    // out from how fast the charge has gone down since the receiver was unplugged.
    BatteryView update(const BatteryReading &reading, std::uint32_t nowMs, int capacityMah);

private:
    void restart(const BatteryReading &reading, std::uint32_t nowMs);
    std::optional<int> minutesLeft(float percent, int capacityMah) const;

    bool running_ = false;
    bool external_ = false;
    std::uint32_t sinceMs_ = 0;  // external power came or went
    std::uint32_t lastMs_ = 0;
    std::optional<float> volts_;      // smoothed
    std::optional<float> milliamps_;  // smoothed
    std::optional<int> shown_;
    std::optional<float> fromPercent_;  // where the learning started
    float used_ = 0;                    // since then: mAh, or hours when the current is not known
};

}  // namespace cuf::app
