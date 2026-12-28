// Copyright (C) Hansi Reiser, DL9RDZ
// Based in part on dxlAPRS by Christian Rabler, OE5DXL.
// SPDX-License-Identifier: GPL-2.0-or-later
// Object format and coordinate arithmetic from RX_FSK/src/aprs.cpp (aprs_senddata).
#include "cuf/aprs_packet.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace cuf::aprs {
namespace {

class PacketWriter {
public:
    explicit PacketWriter(std::span<char> out) : out_(out) {}

    [[gnu::format(printf, 2, 3)]] void append(const char *format, ...) {
        if (failed_) return;
        if (out_.empty()) {
            failed_ = true;
            return;
        }
        std::va_list args;
        va_start(args, format);
        const auto n = std::vsnprintf(out_.data(), out_.size(), format, args);
        va_end(args);
        if (n < 0 || static_cast<std::size_t>(n) >= out_.size()) {
            failed_ = true;
            return;
        }
        size_ += static_cast<std::size_t>(n);
        out_ = out_.subspan(static_cast<std::size_t>(n));
    }

    std::size_t size() const { return failed_ ? 0 : size_; }

private:
    std::span<char> out_;
    std::size_t size_ = 0;
    bool failed_ = false;
};

bool printable(std::string_view text) {
    return std::ranges::all_of(text, [](char c) { return c >= ' ' && c <= '~'; });
}

bool callToken(std::string_view text) {
    return !text.empty() && text.size() <= 9 && std::ranges::all_of(text, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
}

struct Coordinate {
    int degrees;
    int centiminutes;
    int dao;
};

Coordinate coordinate(float value) {
    // rdz computes displayed minutes in float and the DAO extension in double.
    const double magnitude = std::fabs(static_cast<double>(value));
    const int degrees = static_cast<int>(magnitude);
    const double fraction = magnitude - degrees;
    const int remainder = static_cast<int>(fraction * 600'000) % 100;
    const int minutes = static_cast<int>((std::fabs(value) - static_cast<float>(degrees)) * 6000);
    return {degrees, minutes, 33 + (remainder * 20 + 11) / 22};
}

unsigned roundedField(float value) {
    return static_cast<unsigned>(std::clamp<double>(value, 0, 0xffff'ffffU));
}

bool known(std::optional<float> value) {
    return value && std::isfinite(*value);
}

}  // namespace

std::size_t encodePacket(std::span<char> out, const SondeFix &fix, const RxMeta &meta,
                         RxResult result, std::string_view call, std::string_view objectCall) {
    const auto source = objectCall.empty() ? call : objectCall;
    constexpr std::string_view types[] = {"DFM ", "RS41", "RS92", "Mxx ", "M10 ", "M20 ", "MP3H"};
    const auto typeIndex = static_cast<std::size_t>(fix.type);
    if (result != RxResult::Ok || !fix.hasPosition() || fix.id.empty() || fix.serial.empty() ||
        !callToken(source) || !printable(fix.id.view()) || !printable(fix.serial.view()) ||
        typeIndex >= std::size(types) || !std::isfinite(*fix.latitudeDeg) || !std::isfinite(*fix.longitudeDeg) ||
        std::abs(*fix.latitudeDeg) > 90 || std::abs(*fix.longitudeDeg) > 180) return 0;

    const auto latitude = static_cast<float>(*fix.latitudeDeg);
    const auto longitude = static_cast<float>(*fix.longitudeDeg);
    const auto lat = coordinate(latitude);
    const auto lon = coordinate(longitude);
    const auto seconds = static_cast<unsigned>(fix.timeUtc.value_or(0) % 86'400);
    PacketWriter packet(out.first(std::min(out.size(), kPacketSize)));
    packet.append("%.*s>APRRDZ:;%-9.9s*%02u%02u%02uh",
                  static_cast<int>(source.size()), source.data(), fix.id.c_str(),
                  seconds / 3600, seconds / 60 % 60, seconds % 60);
    packet.append("%02d%02d.%02d%c/%03d%02d.%02d%cO", lat.degrees, lat.centiminutes / 100,
                  lat.centiminutes % 100, latitude < 0 ? 'S' : 'N', lon.degrees,
                  lon.centiminutes / 100, lon.centiminutes % 100, longitude < 0 ? 'W' : 'E');
    if (known(fix.horizontalMs) && *fix.horizontalMs > 0.5f && known(fix.headingDeg)) {
        packet.append("%03u/%03u", roundedField(static_cast<float>(*fix.headingDeg + 1.5)),
                      roundedField(static_cast<float>(*fix.horizontalMs * 3.6 / 1.851984 + 0.5)));
    }
    if (known(fix.altitudeM) && *fix.altitudeM > 0.5f) {
        packet.append("/A=%06u", roundedField(static_cast<float>(*fix.altitudeM * (1.0 / 0.3048) + 0.5)));
    }
    packet.append("!w%c%c!", lat.dao, lon.dao);
    if (known(fix.verticalMs)) packet.append("Clb=%.1fm/s ", *fix.verticalMs);
    if (known(fix.pressureHpa)) packet.append("p=%.1fhPa ", *fix.pressureHpa);
    if (known(fix.temperatureC)) packet.append("t=%.1fC ", *fix.temperatureC);
    if (known(fix.humidityPct)) packet.append("h=%.1f%% ", *fix.humidityPct);
    const auto subtype = fix.subtype.view();
    const auto type = fix.type == SondeType::Rs41 && !subtype.empty() && printable(subtype)
                          ? subtype : types[typeIndex];
    const auto mhz = static_cast<float>(meta.frequencyHz / 1'000'000.0);
    packet.append("%.3fMHz Type=%.*s ", mhz, static_cast<int>(type.size()), type.data());
    if (fix.countdownS && *fix.countdownS != 0xffff && fix.virtualFrame && fix.countdownFrame &&
        *fix.virtualFrame - *fix.countdownFrame < 51) {
        packet.append("TxOff=%uh%02um ", static_cast<unsigned>(*fix.countdownS / 3600),
                      static_cast<unsigned>(*fix.countdownS / 60 % 60));
    }
    if (fix.type == SondeType::Dfm || isMeteomodem(fix.type)) packet.append("ser=%s ", fix.serial.c_str());
    packet.append("%s", "rdzTTGOsonde");
    return packet.size();
}

bool ReportRate::due(std::string_view serial, std::uint64_t nowMs) const {
    if (serial.empty() || serial.size() >= 12) return false;
    bool room = false;
    for (const auto &entry : entries_) {
        if (entry.serial.view() == serial) return nowMs >= entry.nextMs;
        room = room || nowMs >= entry.nextMs;
    }
    return room;
}

void ReportRate::sent(std::string_view serial, std::uint64_t nowMs) {
    auto entry = std::ranges::find_if(entries_, [serial](const Entry &e) { return e.serial.view() == serial; });
    if (entry == entries_.end()) entry = std::ranges::min_element(entries_, {}, &Entry::nextMs);
    if (entry->nextMs > nowMs) return;
    entry->serial.assign(serial);
    entry->nextMs = nowMs + kReportIntervalMs;
}

}  // namespace cuf::aprs
