// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/nmea.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace cuf {

namespace {

constexpr float kKnotMs = 0.514444F;

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

std::optional<double> number(std::string_view text) {
    char copy[24];
    if (text.empty() || text.size() >= sizeof copy) return {};
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (!((c >= '0' && c <= '9') || c == '.' || (c == '-' && i == 0))) return {};
        copy[i] = c;
    }
    copy[text.size()] = '\0';
    char *end = nullptr;
    const double value = std::strtod(copy, &end);
    if (end != copy + text.size() || !std::isfinite(value)) return {};
    return value;
}

std::optional<float> small(std::string_view text, float scale = 1.0F) {
    const auto value = number(text);
    if (!value) return {};
    return static_cast<float>(*value) * scale;
}

// "ddmm.mmmm" and its hemisphere letter to degrees.
std::optional<double> degrees(std::string_view text, std::string_view side, char plus, char minus, double limit) {
    const auto raw = number(text);
    if (!raw || *raw < 0 || side.size() != 1 || (side[0] != plus && side[0] != minus)) return {};
    const double whole = std::floor(*raw / 100.0);
    const double minutes = *raw - whole * 100.0;
    const double value = whole + minutes / 60.0;
    if (minutes >= 60.0 || value > limit) return {};
    return side[0] == minus ? -value : value;
}

bool digits(std::string_view text, std::size_t count) {
    if (text.size() < count) return false;
    for (std::size_t i = 0; i < count; ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
    }
    return true;
}

}  // namespace

bool NmeaReader::feed(char c, std::uint32_t nowMs) {
    if (c == '$') {
        inside_ = true;
        length_ = 0;
        return false;
    }
    if (!inside_) return false;
    if (c != '\r' && c != '\n') {
        if (c < ' ' || c > '~' || length_ == line_.size()) inside_ = false;  // not text, or too long
        else line_[length_++] = c;
        return false;
    }
    inside_ = false;
    // "GPRMC,...*hh": the checksum is the exclusive or of everything before the star.
    if (length_ < 9 || line_[length_ - 3] != '*') return false;
    const int high = hexDigit(line_[length_ - 2]);
    const int low = hexDigit(line_[length_ - 1]);
    unsigned sum = 0;
    for (std::size_t i = 0; i + 3 < length_; ++i) sum ^= static_cast<unsigned char>(line_[i]);
    if (high < 0 || low < 0 || sum != static_cast<unsigned>(high * 16 + low)) return false;
    heard_ = true;
    heardMs_ = nowMs;
    sentence(std::string_view(line_.data(), length_ - 3), nowMs);
    return true;
}

bool NmeaReader::position(std::string_view lat, std::string_view ns, std::string_view lon, std::string_view ew,
                          std::uint32_t nowMs) {
    const auto latitude = degrees(lat, ns, 'N', 'S', 90.0);
    const auto longitude = degrees(lon, ew, 'E', 'W', 180.0);
    if (!latitude || !longitude || (*latitude == 0.0 && *longitude == 0.0)) return false;
    now_.hasPosition = true;
    now_.latitudeDeg = *latitude;
    now_.longitudeDeg = *longitude;
    now_.fixMs = nowMs;
    now_.state = GnssState::Fix;
    return true;
}

void NmeaReader::sentence(std::string_view body, std::uint32_t nowMs) {
    std::array<std::string_view, 20> f{};
    std::size_t count = 0;
    while (count < f.size()) {
        const std::size_t comma = body.find(',');
        f[count++] = body.substr(0, comma);
        if (comma == std::string_view::npos) break;
        body.remove_prefix(comma + 1);
    }
    // Two letters name the satellite system (GP, GN, GL, ...), three the sentence.
    if (f[0].size() != 5) return;
    const std::string_view kind = f[0].substr(2);

    if (kind == "RMC" && count >= 10) {
        // time, status, lat, N/S, lon, E/W, knots, course, date, ... 12: mode
        const bool estimated = count >= 13 && (f[12] == "E" || f[12] == "N");
        if (f[2] != "A" || estimated || !position(f[3], f[4], f[5], f[6], nowMs)) {
            now_.state = GnssState::Searching;
            return;
        }
        now_.speedMs = small(f[7], kKnotMs);
        now_.courseDeg = small(f[8]);
        if (!now_.speedMs || *now_.speedMs < kMovingMs) now_.courseDeg.reset();
        if (digits(f[1], 6) && digits(f[9], 6)) {
            std::snprintf(now_.utc.data(), now_.utc.size(), "20%.2s-%.2s-%.2s %.2s:%.2s:%.2s", f[9].data() + 4,
                          f[9].data() + 2, f[9].data(), f[1].data(), f[1].data() + 2, f[1].data() + 4);
        }
    } else if (kind == "GGA" && count >= 10) {
        // time, lat, N/S, lon, E/W, quality, satellites, hdop, altitude, M
        if (const auto used = number(f[7]); used && *used >= 0 && *used < 100) now_.satellites = static_cast<int>(*used);
        // 0 = none, 6 = dead reckoning, 7 and 8 = typed in or simulated
        const bool good = f[6].size() == 1 && f[6][0] >= '1' && f[6][0] <= '5';
        if (!good || !position(f[2], f[3], f[4], f[5], nowMs)) {
            now_.state = GnssState::Searching;
            return;
        }
        now_.hdop = small(f[8]);
        now_.altitudeM = small(f[9]);
    }
}

GnssReading NmeaReader::reading(std::uint32_t nowMs) const {
    GnssReading out = now_;
    if (!heard_ || nowMs - heardMs_ > kFreshMs) {
        out.state = GnssState::NoData;
        out.satellites.reset();
    } else if (out.state != GnssState::Fix || nowMs - out.fixMs > kFreshMs) {
        out.state = GnssState::Searching;
    }
    if (out.state != GnssState::Fix) {
        out.speedMs.reset();
        out.courseDeg.reset();
        out.hdop.reset();
        out.utc = {};
    }
    return out;
}

}  // namespace cuf
