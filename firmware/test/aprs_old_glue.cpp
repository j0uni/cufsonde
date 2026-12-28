// SPDX-License-Identifier: GPL-3.0-or-later
// Map CUFSonde test data to rdz types. Production code never links any of this.
#include <cstring>
#include <limits>

#include "aprs.h"
#include "aprs_old_glue.hpp"
#include "logger.h"
#include "RS41.h"

#define TAG "aprs-reference"
using byte = unsigned char;

Sonde sonde;
const char *version_name = "rdzTTGOsonde";

#include "old_aprs_rdz.inc"
#include "old_aprs_rs41.inc"

std::string_view oldAprsPacket(const cuf::SondeFix &fix, const cuf::RxMeta &meta,
                               const char *call, const char *objectCall) {
    SondeInfo old{};
    old.type = static_cast<SondeType>(fix.type);
    old.freq = static_cast<float>(meta.frequencyHz / 1'000'000.0);
    auto &data = old.d;
    if (fix.type == cuf::SondeType::M10 || fix.type == cuf::SondeType::M20) {
        old.type = STYPE_M10M20;
        data.subtype = fix.type == cuf::SondeType::M10 ? 1 : 2;
    }
    std::strcpy(data.id, fix.id.c_str());
    std::strcpy(data.ser, fix.serial.c_str());
    data.lat = static_cast<float>(*fix.latitudeDeg);
    data.lon = static_cast<float>(*fix.longitudeDeg);
    data.alt = fix.altitudeM.value_or(0);
    data.hs = fix.horizontalMs.value_or(0);
    data.dir = fix.headingDeg.value_or(0);
    data.vs = *fix.verticalMs;
    data.time = fix.timeUtc.value_or(0);
    data.frame = fix.frame.value_or(0);
    data.vframe = fix.virtualFrame.value_or(0);
    data.countKT = fix.countdownS.value_or(0xffff);
    data.crefKT = fix.countdownFrame.value_or(0);
    constexpr float unknown = std::numeric_limits<float>::quiet_NaN();
    data.pressure = fix.pressureHpa.value_or(unknown);
    data.temperature = fix.temperatureC.value_or(unknown);
    data.relativeHumidity = fix.humidityPct.value_or(unknown);
    subframeBuffer calibration{};
    if (!fix.subtype.empty()) {
        std::strncpy(calibration.value.names.variant, fix.subtype.c_str(), sizeof(calibration.value.names.variant));
        calibration.valid = 3ULL << 0x21;
        old.extra = &calibration;
    }
    return aprs_senddata(&old, call, objectCall, "/O");
}
