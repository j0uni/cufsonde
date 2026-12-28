// SPDX-License-Identifier: GPL-2.0-or-later
// Ported from rdz_ttgo_sonde (https://github.com/dl9rdz/rdz_ttgo_sonde): the app line from
// RX_FSK/RX_FSK.ino, the Chasemapper datagram from RX_FSK/src/conn-chasemapper.cpp, the CSV
// files from RX_FSK/src/conn-sdcard.cpp. Copyright (C) Hansi Reiser DL9RDZ and
// rdz_ttgo_sonde contributors, GPL-2.0-or-later.
//
// Changes for CUFSonde: reads cuf::SondeFix, unknown values are left out (JSON) or empty (CSV)
// instead of nan or 0.
#include "cuf/feed_text.hpp"

#include <cstdio>
#include <ctime>

#include "text_writer.hpp"

namespace cuf {
namespace {

using detail::Writer;

// rdz SondeData::validPos: lat, lon, alt, vs, hs, dir, sats from bit 0 on; bit 7: old.
unsigned positionBits(const SondeFix &f) {
    return (f.latitudeDeg ? 1U : 0U) | (f.longitudeDeg ? 2U : 0U) | (f.altitudeM ? 4U : 0U) |
           (f.verticalMs ? 8U : 0U) | (f.horizontalMs ? 16U : 0U) | (f.headingDeg ? 32U : 0U) |
           (f.satellites ? 64U : 0U);
}

bool utcOf(std::int64_t seconds, std::tm &out) {
    const auto clock = static_cast<std::time_t>(seconds);
    return gmtime_r(&clock, &out) != nullptr;
}

bool named(const SondeFix &fix) { return !fix.serial.empty() || !fix.id.empty(); }

template <typename T>
void column(Writer &w, const std::optional<T> &value, int decimals) {
    if (value) w.fmt("%.*f", decimals, static_cast<double>(*value));
    w.raw(",");
}

}  // namespace

std::size_t encodeAppLine(std::span<char> out, const PacketFields &in, bool old) {
    Writer w(out);
    w.raw("{");
    // The app shows -rssi/2: it expects the reading of the radio chip.
    detail::writePacketHead(w, in, -2.0 * static_cast<double>(in.rx.rssiDbm.value_or(0.0F)));
    unsigned bits = positionBits(in.fix);
    // Its map needs all three; with less it would stop at the missing altitude.
    if ((bits & 7U) != 7U) bits = 0;
    else if (old || in.result != RxResult::Ok) bits |= 0x80U;
    w.fmt(",\"active\":1,\"validId\":%d,\"validPos\":%u}\n", named(in.fix) ? 1 : 0, bits);
    const std::size_t length = w.finish();
    for (std::size_t i = 0; i + 2 < length; ++i) {
        if (out[i] == '}') out[i] = ')';
    }
    return length;
}

std::size_t encodeAppIdle(std::span<char> out) {
    Writer w(out);
    w.raw("{\"res\": 1,\"active\":1,\"validId\":0,\"validPos\":0}\n");
    return w.finish();
}

std::size_t encodeChasemapper(std::span<char> out, const SondeFix &f, std::uint32_t frequencyHz) {
    Writer w(out);
    if (f.serial.empty() || !f.hasPosition() || !f.altitudeM) return 0;
    const std::string_view model = telemetryName(f.type);
    w.raw("{\"type\": \"PAYLOAD_SUMMARY\",\"callsign\": \"");
    if (f.type != SondeType::Rs41) {
        w.raw(model);
        w.raw("-");
    }
    w.escaped(f.serial.view());
    w.fmt("\",\"latitude\": %.5f,\"longitude\": %.5f,\"altitude\": %d", *f.latitudeDeg, *f.longitudeDeg,
          static_cast<int>(*f.altitudeM));
    if (f.horizontalMs) w.fmt(",\"speed\": %d", static_cast<int>(static_cast<double>(*f.horizontalMs) * 1.9438445));
    if (f.headingDeg) w.fmt(",\"heading\": %d", static_cast<int>(*f.headingDeg));
    std::tm t{};
    if (f.timeUtc && utcOf(*f.timeUtc, t)) w.fmt(",\"time\": \"%02d:%02d:%02d\"", t.tm_hour, t.tm_min, t.tm_sec);
    w.raw(",\"model\": \"");
    w.raw(model);
    w.fmt("\",\"freq\": \"%.3f MHz\"", static_cast<double>(frequencyHz) / 1e6);
    if (f.temperatureC) w.fmt(", \"temp\": %.1f", static_cast<double>(*f.temperatureC));
    w.raw("}");
    return w.finish();
}

std::size_t encodeCsvRow(std::span<char> out, const SondeFix &f, RxResult result) {
    Writer w(out);
    const auto u = [](auto value) { return static_cast<unsigned>(value); };
    w.fmt("%d,", named(f) ? 1 : 0);
    w.raw(f.serial.empty() ? f.id.view() : f.serial.view());
    w.raw(",");
    w.raw(telemetryTypeName(f));
    w.raw(",,");  // rdz's internal number of the subtype; the name says it already
    column(w, f.latitudeDeg, 6);
    column(w, f.longitudeDeg, 6);
    column(w, f.altitudeM, 1);
    column(w, f.verticalMs, 2);
    column(w, f.horizontalMs, 2);
    column(w, f.headingDeg, 1);
    if (f.satellites) w.fmt("%u", u(*f.satellites));
    w.fmt(",%u,", positionBits(f) | (result == RxResult::Ok || !f.hasPosition() ? 0U : 0x80U));
    if (f.timeUtc) w.fmt("%u", u(*f.timeUtc));
    w.raw(",");
    if (f.frame) w.fmt("%u", u(*f.frame));
    w.raw(",");
    if (f.virtualFrame) w.fmt("%u", u(*f.virtualFrame));
    w.fmt(",%d\n", f.timeUtc ? 1 : 0);
    return w.finish();
}

std::size_t encodeOwnCsvRow(std::span<char> out, std::int64_t utcSeconds, double lat, double lon) {
    Writer w(out);
    std::tm t{};
    if (!utcOf(utcSeconds, t)) return 0;
    w.fmt("%04d-%02d-%02dT%02d:%02d:%02dZ,%.6f,%.6f\n", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour,
          t.tm_min, t.tm_sec, lat, lon);
    return w.finish();
}

std::string logFolder(const SondeFix &fix) {
    std::tm t{};
    if (!fix.timeUtc || !utcOf(*fix.timeUtc, t)) return "/nodate";
    char text[16];
    std::snprintf(text, sizeof text, "/%02d%02d", t.tm_year % 100, t.tm_mon + 1);
    return text;
}

std::string logName(const SondeFix &fix) {
    std::string name;
    for (const char c : fix.serial.empty() ? fix.id.view() : fix.serial.view()) {
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_';
        if (plain) name += c;
    }
    return (name.empty() ? std::string("noid") : name) + ".csv";
}

}  // namespace cuf
