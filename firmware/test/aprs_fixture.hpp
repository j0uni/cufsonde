// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cuf/sonde.hpp"

inline constexpr cuf::RxMeta kAprsMeta{.frequencyHz = 403'511'000};

inline cuf::SondeFix aprsFixture() {
    cuf::SondeFix fix;
    fix.id.assign("X0123456");
    fix.serial.assign(fix.id.view());
    fix.latitudeDeg = -12.3456789;
    fix.longitudeDeg = -156.789012;
    fix.altitudeM = 1200.5f;
    fix.verticalMs = -3.25f;
    fix.horizontalMs = 14.1f;
    fix.headingDeg = 284.2f;
    fix.timeUtc = 1'800'000'123;
    fix.frame = 210;
    fix.virtualFrame = 210;
    fix.countdownFrame = 160;
    fix.countdownS = 6600;
    fix.pressureHpa = 850.22f;
    fix.temperatureC = -14.13f;
    fix.humidityPct = 82.4f;
    return fix;
}
