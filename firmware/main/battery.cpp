// SPDX-License-Identifier: GPL-3.0-or-later
#include "battery.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace cuf::app {

namespace {
constexpr float kSmoothMs = 30 * 1000;
constexpr float kLongestStepMs = 60 * 1000;
constexpr float kCellOhm = 0.15F;     // of a used 18650 with its holder
constexpr float kLeastMilliamps = 5;  // below this there is no time to work out
constexpr int kLongestMinutes = 99 * 60;

void smooth(std::optional<float> &average, const std::optional<float> &value, float weight) {
    if (!value || !std::isfinite(*value)) average.reset();
    else if (!average) average = *value;
    else *average += (*value - *average) * weight;
}
}  // namespace

float restPercent(float volts) {
    struct Point {
        float volts, percent;
    };
    // Typical for a 4.2 V cell. Empty is where the 3.3 V supply of the board starts to sag, not
    // where the cell itself ends.
    static constexpr std::array<Point, 11> kCurve{{{3.30F, 0}, {3.60F, 7}, {3.68F, 15}, {3.73F, 25}, {3.77F, 40},
                                                   {3.81F, 50}, {3.87F, 60}, {3.94F, 70}, {4.01F, 80}, {4.08F, 90},
                                                   {4.17F, 100}}};
    if (!(volts > kCurve.front().volts)) return 0;
    for (std::size_t i = 1; i < kCurve.size(); ++i) {
        const Point &a = kCurve[i - 1];
        const Point &b = kCurve[i];
        if (volts < b.volts) return a.percent + (b.percent - a.percent) * (volts - a.volts) / (b.volts - a.volts);
    }
    return 100;
}

void BatteryMeter::restart(const BatteryReading &reading, std::uint32_t nowMs) {
    *this = BatteryMeter{};
    running_ = true;
    external_ = reading.external;
    sinceMs_ = lastMs_ = nowMs;
}

std::optional<int> BatteryMeter::minutesLeft(float percent, int capacityMah) const {
    const float rate = milliamps_ ? -*milliamps_ : 1;  // mA, or hours per hour
    if (milliamps_ && rate < kLeastMilliamps) return std::nullopt;
    float left = 0;  // in the unit of used_
    if (capacityMah > 0 && milliamps_) {
        left = static_cast<float>(capacityMah) * percent / 100;
    } else {
        const float drop = fromPercent_ ? *fromPercent_ - percent : 0;
        if (drop < kLearnPercent || used_ <= 0) return std::nullopt;
        left = used_ / drop * percent;
    }
    const float minutes = std::min(left / rate * 60, static_cast<float>(kLongestMinutes));
    // No more digits than it is worth.
    const int step = minutes >= 60 ? 10 : 5;
    return static_cast<int>(std::lround(minutes / static_cast<float>(step))) * step;
}

BatteryView BatteryMeter::update(const BatteryReading &reading, std::uint32_t nowMs, int capacityMah) {
    BatteryView view;
    view.measured = true;
    view.external = reading.external;
    if (!reading.present) {
        running_ = false;
        return view;
    }
    if (!running_ || external_ != reading.external) restart(reading, nowMs);
    const float stepMs = std::min(static_cast<float>(static_cast<std::uint32_t>(nowMs - lastMs_)), kLongestStepMs);
    lastMs_ = nowMs;
    const float weight = stepMs / (stepMs + kSmoothMs);
    smooth(volts_, reading.volts, weight);
    smooth(milliamps_, reading.milliamps, weight);

    view.present = true;
    view.charging = reading.charging;
    view.volts = volts_;
    if (milliamps_) view.milliamps = static_cast<int>(std::lround(*milliamps_));

    std::optional<float> percent;
    if (reading.percent) percent = static_cast<float>(std::clamp(*reading.percent, 0, 100));
    else if (volts_) percent = restPercent(*volts_ - milliamps_.value_or(0) / 1000 * kCellOhm);
    if (!percent) return view;
    // A value on the edge between two numbers must not make the display flicker.
    if (!shown_ || std::fabs(*percent - static_cast<float>(*shown_)) >= 0.8F) shown_ = static_cast<int>(std::lround(*percent));
    view.percent = shown_;

    if (reading.external) return view;
    if (static_cast<std::uint32_t>(nowMs - sinceMs_) >= kSettleMs) {
        if (!fromPercent_) fromPercent_ = percent;
        else used_ += stepMs / 3600000 * (milliamps_ ? std::max(0.0F, -*milliamps_) : 1);
    }
    view.minutesLeft = minutesLeft(*percent, capacityMah);
    return view;
}

}  // namespace cuf::app
