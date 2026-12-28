// SPDX-License-Identifier: GPL-2.0-or-later
// MQTT telemetry JSON encoder.
//
// Ported from rdz_ttgo_sonde (https://github.com/dl9rdz/rdz_ttgo_sonde), RX_FSK/src/json.cpp
// (sonde2json, getType, JSON string escaping) and RX_FSK/src/conn-mqtt.cpp (publishPacket,
// publishUptime), Copyright (C) Hansi Reiser DL9RDZ and rdz_ttgo_sonde contributors,
// GPL-2.0-or-later. The rs41* calibration keys were added by CUFSonde.
//
// Changes for CUFSonde 0.2: reads cuf::SondeFix instead of the global SondeInfo, writes to a
// caller-supplied buffer, RSSI comes in as dBm, strings are JSON-escaped. The output text for
// the same values is unchanged.
#include "cuf/telemetry.hpp"

#include <bit>
#include <cstdio>

#include "text_writer.hpp"

namespace cuf {
namespace {

using detail::Writer;

constexpr std::int64_t kSecondsPerDay = 86400;

}  // namespace

bool formatUtc(std::span<char> out, std::int64_t utcSeconds) {
    std::int64_t days = utcSeconds / kSecondsPerDay;
    std::int64_t rem = utcSeconds % kSecondsPerDay;
    if (rem < 0) {
        rem += kSecondsPerDay;
        --days;
    }
    // Civil date from day count (Howard Hinnant's days_from_civil inverse, public domain).
    const std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const int day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    const int month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    const long long year = static_cast<long long>(yoe + era * 400 + (month <= 2 ? 1 : 0));
    const int n = std::snprintf(out.data(), out.size(), "%04lld-%02d-%02d %02d:%02d:%02d", year,
                                month, day, static_cast<int>(rem / 3600),
                                static_cast<int>(rem % 3600 / 60), static_cast<int>(rem % 60));
    return n > 0 && static_cast<std::size_t>(n) < out.size();
}

// The extra RS41 keys (docs/API.md, "MQTT packet: RS41 extra keys"), each group only when the frame gave it; plus "xdata".
template <typename W>
void rs41Extra(W &w, const Rs41Extra &x) {
    const auto u = [](auto v) { return static_cast<unsigned>(v); };
    if (x.has & Rs41Extra::kStatus) {
        w.fmt(",\"flight_mode\":%u,\"crypto_mode\":%u,\"reference_temp_c\":%d,\"error_flags\":%u",
              u(x.flightMode), u(x.cryptoMode), static_cast<int>(x.referenceTempC), u(x.errorFlags));
        w.fmt(",\"heater_pwm\":%u,\"tx_power\":%u,\"highest_subframe\":%u,\"status_subframe\":%u",
              u(x.heaterPwm), u(x.txPower), u(x.highestSubframe), u(x.statusSubframe));
    }
    if (x.has & Rs41Extra::kMeasurement) {
        w.fmt(",\"raw_temp_main\":%u,\"raw_temp_ref1\":%u,\"raw_temp_ref2\":%u", u(x.rawTemp[0]),
              u(x.rawTemp[1]), u(x.rawTemp[2]));
        w.fmt(",\"raw_humidity_main\":%u,\"raw_humidity_ref1\":%u,\"raw_humidity_ref2\":%u",
              u(x.rawHumidity[0]), u(x.rawHumidity[1]), u(x.rawHumidity[2]));
        w.fmt(",\"raw_temp_humi_main\":%u,\"raw_temp_humi_ref1\":%u,\"raw_temp_humi_ref2\":%u",
              u(x.rawTempHumi[0]), u(x.rawTempHumi[1]), u(x.rawTempHumi[2]));
    }
    if (x.has & Rs41Extra::kPressure) {
        w.fmt(",\"raw_pressure_main\":%u,\"raw_pressure_ref1\":%u,\"raw_pressure_ref2\":%u,\"ptu_raw\":%d",
              u(x.rawPressure[0]), u(x.rawPressure[1]), u(x.rawPressure[2]), static_cast<int>(x.ptuRaw));
    }
    if (x.has & Rs41Extra::kGpsRaw) {
        // The packed status byte is not confirmed to be u-blox jamInd/agcCnt; gps_jam and
        // gps_agc are only names for its two parts.
        w.fmt(",\"gps_min_pr\":%u,\"gps_raw_status\":%u,\"gps_status_hi2\":%u,\"gps_agc_6bit\":%u",
              u(x.gpsMinPr), u(x.gpsRawStatus), u(x.gpsRawStatus >> 6), u(x.gpsRawStatus & 0x3f));
        w.fmt(",\"gps_jam\":%u,\"gps_agc\":%u", u(x.gpsRawStatus >> 6), u(x.gpsRawStatus & 0x3f));
    }
    if (x.has & Rs41Extra::kGpsAccuracy) {
        w.fmt(",\"gps_pdop_tenths\":%u,\"gps_speed_acc_tenths_mps\":%u", u(x.gpsPdop), u(x.gpsSpeedAccuracy));
    }
    if (x.has & Rs41Extra::kMainboardSerial) {
        w.raw(",\"mainboard_serial\":\"");
        w.escaped(x.mainboardSerial.view());
        w.raw("\"");
    }
    if (x.has & Rs41Extra::kPressureSerial) {
        w.raw(",\"pressure_sensor_serial\":\"");
        w.escaped(x.pressureSensorSerial.view());
        w.raw("\"");
    }
    if (x.has & Rs41Extra::kRow50) {
        w.fmt(",\"launch_height_m\":%u,\"frames_until_kill\":%u,\"discarded_gps_packets\":%u",
              u(x.launchHeightM), u(x.framesUntilKill), u(x.discardedGpsPackets));
        w.fmt(",\"gps_packets_missing\":%u,\"software_resets\":%u,\"power_level\":%u",
              u(x.gpsPacketsMissing), u(x.softwareResets), u(x.powerLevel));
    }
    if (x.has & Rs41Extra::kBurstkill) {
        w.fmt(",\"burstkill_status\":%u", u(x.burstkillStatus));
    }
    if (x.satelliteCount > 0) {
        w.raw(",\"satellite_info\":[");
        for (std::size_t i = 0; i < x.satelliteCount && i < x.satellites.size(); ++i) {
            const unsigned quality = x.satellites[i].quality;
            const unsigned level = quality & 0x1f;
            // The newer GNSS block has only a 4-bit status; it is mapped to a
            // display range (status * 3 + 15), which is not a measured C/N0.
            const unsigned mesQi = x.satellitesGnss ? 0U : (quality >> 5) & 7;
            const unsigned cno = x.satellitesGnss ? (quality & 15) * 3U + 15U
                                 : level == 0 ? 0U : level == 31 ? 51U : level + 20U;
            w.fmt("%s{\"prn\":%u,\"quality\":%u,\"mes_qi\":%u,\"cno\":%u}", i ? "," : "",
                  u(x.satellites[i].prn), quality, mesQi, cno);
        }
        w.raw("]");
    }
    if (!x.xdata.empty()) {
        w.raw(",\"xdata\":\"");
        w.escaped(x.xdata.view());
        w.raw("\"");
    }
}

namespace detail {

void writePacketHead(Writer &w, const PacketFields &in, double rssi) {
    const SondeFix &s = in.fix;
    w.optionalNumber("lat", 5, s.latitudeDeg);
    w.optionalNumber("lon", 5, s.longitudeDeg);
    w.optionalNumber("alt", 1, s.altitudeM);
    w.optionalNumber("vs", 1, s.verticalMs);
    w.optionalNumber("hs", 1, s.horizontalMs);
    w.optionalNumber("climb", 1, s.verticalMs);    // duplicate of vs, kept for consumers
    w.optionalNumber("speed", 1, s.horizontalMs);  // duplicate of hs, kept for consumers
    w.optionalNumber("dir", 1, s.headingDeg);
    w.optionalNumber("temp", 1, s.temperatureC);
    w.optionalNumber("humidity", 1, s.humidityPct);
    w.optionalNumber("pressure", 1, s.pressureHpa);

    w.raw("\"type\":\"");
    w.escaped(telemetryTypeName(s));
    w.raw("\",\"id\": \"");
    w.escaped(s.id.view());
    w.raw("\",\"ser\": \"");
    w.escaped(s.serial.view());
    w.fmt("\",\"frame\": %u,\"vframe\": %d,\"time\": %u,\"sats\": %d,",
          static_cast<unsigned>(s.frame.value_or(0)),
          static_cast<int>(s.virtualFrame.value_or(0)),
          static_cast<unsigned>(s.timeUtc.value_or(0)),
          static_cast<int>(s.satellites.value_or(0)));
    w.fmt("\"freq\": %.2f,\"rssi\": %.1f,\"afc\": %d,",
          static_cast<double>(in.rx.frequencyHz) / 1e6,
          rssi,
          static_cast<int>(in.rx.afcHz.value_or(0)));
    w.fmt("\"launchKT\": %d,\"burstKT\": %d,\"countKT\": %d,\"crefKT\": %d,",
          static_cast<int>(s.launchTimerS.value_or(0)),
          static_cast<int>(s.burstTimerS.value_or(0)),
          static_cast<int>(s.countdownS.value_or(0)),
          static_cast<int>(s.countdownFrame.value_or(0)));
    w.raw("\"launchsite\": \"");
    w.escaped(in.launchsite);
    w.fmt("\",\"res\": %d", static_cast<int>(in.result));

    if (s.batteryV && *s.batteryV > 0) {
        w.fmt(",\"batt\": %.1f", static_cast<double>(*s.batteryV));
    }
}

}  // namespace detail

std::size_t encodePacket(std::span<char> out, const PacketFields &in) {
    const SondeFix &s = in.fix;
    Writer w(out);

    w.raw("{");
    detail::writePacketHead(w, in, static_cast<double>(in.rx.rssiDbm.value_or(0.0f)));
    if (s.type == SondeType::Rs41 && s.rs41 && s.rs41->rowMask != 0) {
        const Rs41Calibration &c = *s.rs41;
        w.fmt(",\"rs41CalibrationRows\":%u,\"rs41SubframeIndex\":%u,\"rs41SubframeHex\":\"",
              static_cast<unsigned>(std::popcount(c.rowMask)),
              static_cast<unsigned>(c.subframeIndex));
        for (const std::uint8_t b : c.subframe) {
            w.fmt("%02x", static_cast<unsigned>(b));
        }
        w.fmt("\",\"rs41CalibrationMask\":\"%013llx\"",
              static_cast<unsigned long long>(c.rowMask));
        if (c.rowMask & 1ULL) {
            w.fmt(",\"rs41TxMHz\":%.5f", static_cast<double>(c.txMHz));
        }
        if (c.rowMask & 2ULL) {
            w.fmt(",\"rs41Firmware\":%u", static_cast<unsigned>(c.firmware));
        }
        if (!c.board.empty()) {
            w.raw(",\"rs41Board\":\"");
            w.escaped(c.board.view());
            w.raw("\"");
        }
        if (c.rowMask & (1ULL << 50)) {
            w.fmt(",\"rs41CpuC\":%d,\"rs41RadioC\":%d", static_cast<int>(c.cpuTempC),
                  static_cast<int>(c.radioTempC));
        }
    }

    if (s.type == SondeType::Rs41) {
        if (s.timeUtc) {
            w.fmt(",\"time_ms\":%u", static_cast<unsigned>(s.timeMs));
        }
        if (s.humiditySensorTempC) {
            w.fmt(",\"humidity_sensor_temp_c\":%.1f", static_cast<double>(*s.humiditySensorTempC));
        }
        if (s.rs41x) {
            rs41Extra(w, *s.rs41x);
        }
    }

    w.raw(",\"user\":\"");
    w.escaped(in.user);
    w.raw("\"}");
    return w.finish();
}

std::size_t encodeUptime(std::span<char> out, const UptimeFields &in) {
    char time[24];
    if (!formatUtc(time, in.utcSeconds)) {
        if (!out.empty()) {
            out[0] = '\0';
        }
        return 0;
    }
    Writer w(out);
    w.fmt("{\"uptime\": %.1f, \"user\": \"", static_cast<double>(in.uptimeMs) / 1000.0);
    w.escaped(in.user);
    w.fmt("\", \"time\": \"%s\",", time);
    if (in.rxLatitudeDeg && in.rxLongitudeDeg) {
        w.fmt(" \"rxlat\": %.5f, \"rxlon\": %.5f,", *in.rxLatitudeDeg, *in.rxLongitudeDeg);
    }
    w.raw(" \"SW\": \"");
    w.escaped(in.software);
    w.raw("\", \"VER\": \"");
    w.escaped(in.version);
    w.raw("\"");
    if (in.batteryV) w.fmt(", \"batt\": %.2f", static_cast<double>(*in.batteryV));
    if (in.batteryPercent) w.fmt(", \"batt_percent\": %d", *in.batteryPercent);
    if (in.batteryMa) w.fmt(", \"batt_ma\": %d", *in.batteryMa);
    if (in.batteryMinutes) w.fmt(", \"batt_min_left\": %d", *in.batteryMinutes);
    if (in.cpuC) w.fmt(", \"cpu_temp\": %.1f", static_cast<double>(*in.cpuC));
    if (in.powerChipC) w.fmt(", \"power_temp\": %.1f", static_cast<double>(*in.powerChipC));
    w.raw("}");
    return w.finish();
}

}  // namespace cuf
