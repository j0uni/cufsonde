// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the battery estimate (firmware/main/battery.cpp).
#include <cmath>
#include <cstdio>

#include "battery.hpp"
#include "check.hpp"

using namespace cuf::app;

namespace {
BatteryReading onBattery(float volts, float milliamps) {
    BatteryReading r;
    r.present = true;
    r.volts = volts;
    r.milliamps = -milliamps;
    return r;
}
}  // namespace

int main() {
    // The curve: ends, a middle point, never falling.
    CHECK(restPercent(2.5F) == 0 && restPercent(3.3F) == 0 && restPercent(4.17F) == 100 && restPercent(4.3F) == 100);
    CHECK(std::fabs(restPercent(3.81F) - 50) < 0.1F && restPercent(NAN) == 0);
    for (float v = 3.2F; v < 4.25F; v += 0.001F) CHECK(restPercent(v + 0.001F) >= restPercent(v));

    {   // No battery: nothing is made up.
        BatteryMeter m;
        BatteryReading r;
        r.external = true;
        r.volts = 0.0F;
        const BatteryView v = m.update(r, 1000, 3000);
        CHECK(v.measured && v.external && !v.present && !v.percent && !v.volts && !v.milliamps && !v.minutesLeft);
    }
    {   // Known capacity: the time is there at once. 50 % of 3000 mAh at 125 mA is 12 h.
        BatteryMeter m;
        const BatteryView v = m.update(onBattery(3.81F - 0.125F * 0.15F, 125), 1000, 3000);
        CHECK(v.present && !v.external && !v.charging && v.percent == 50 && v.milliamps == -125);
        CHECK(v.minutesLeft == 720);
    }
    {   // On USB there is a charge but no time left.
        BatteryMeter m;
        BatteryReading r = onBattery(4.0F, -450);
        r.external = r.charging = true;
        const BatteryView v = m.update(r, 1000, 3000);
        CHECK(v.charging && v.external && v.milliamps == 450 && !v.minutesLeft);
        // The charger lifts the voltage: 4.00 V with 450 mA counts as 3.93 V.
        CHECK(v.percent && *v.percent < std::lround(restPercent(4.0F)) && *v.percent >= 67);
        // Unplugged: starts afresh, at once with the new current.
        CHECK(m.update(onBattery(3.9F, 130), 6000, 0).milliamps == -130);
    }
    {   // Unknown capacity: learned from a real 2000 mAh cell with 200 mA, 10 % an hour.
        BatteryMeter m;
        std::uint32_t now = 0xFFFF0000U;  // over the wrap of the clock
        BatteryView v;
        float charge = 90;
        const auto volts = [](float percent) {  // the curve backwards
            float lo = 3.3F, hi = 4.17F;
            for (int i = 0; i < 30; ++i) (restPercent((lo + hi) / 2) < percent ? lo : hi) = (lo + hi) / 2;
            return lo - 0.2F * 0.15F;
        };
        bool early = false;
        for (int s = 0; s < 2 * 3600; s += 5) {
            v = m.update(onBattery(volts(charge), 200), now, 0);
            if (s < 1800 && v.minutesLeft) early = true;
            now += 5000;
            charge -= 5.0F / 360;
        }
        CHECK(!early && v.percent == 70 && v.minutesLeft && std::abs(*v.minutesLeft - 420) <= 20);
    }
    {   // A controller with a gauge and no current: learned from the time alone.
        BatteryMeter m;
        BatteryReading r;
        r.present = true;
        r.volts = 3.9F;
        BatteryView v;
        for (int minute = 0; minute <= 125; ++minute) {
            r.percent = 80 - minute / 6;
            v = m.update(r, static_cast<std::uint32_t>(minute) * 60000U, 3000);
        }
        CHECK(v.percent == 60 && !v.milliamps && v.minutesLeft && std::abs(*v.minutesLeft - 360) <= 30);
        r.percent = 255;
        CHECK(m.update(r, 126 * 60000U, 0).percent == 100);
    }
    {   // On the edge between two numbers the shown one stays; a tiny current gives no time.
        BatteryMeter m;
        BatteryReading r = onBattery(3.81F, 0);
        CHECK(!m.update(r, 0, 3000).minutesLeft);
        int changes = 0, last = 50;
        for (int i = 1; i < 200; ++i) {
            r.volts = 3.81F + (i % 2 ? 0.003F : -0.003F);
            const BatteryView v = m.update(r, static_cast<std::uint32_t>(i) * 5000U, 3000);
            changes += *v.percent != last;
            last = *v.percent;
        }
        CHECK(changes == 0);
    }
    std::printf("CUFSonde battery: %d checks passed\n", g_checks);
}
