// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/predict_api.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numbers>

namespace cuf::prediction {

namespace {

constexpr std::array<int, 17> kPressure{1000, 925, 850, 700, 600, 500, 400, 300, 250, 200, 150, 100, 70, 50, 30, 20, 10};
constexpr std::size_t kLongest = 64;  // of a key or a value; none that is used comes near it

float density(float h) {
    constexpr float kSea = 1.225F;
    if (h < 11000) return kSea * std::pow((288.15F - 0.0065F * h) / 288.15F, 4.2559F);
    if (h < 20000) return 0.36392F * std::exp(-(h - 11000) / 6341.6F);
    return 0.08803F * std::pow((216.65F + 0.001F * (h - 20000)) / 216.65F, -35.1632F);
}

std::string withPath(std::string_view base, std::string_view usual) {
    std::string url(base);
    const std::size_t host = url.find("://");
    const std::size_t slash = url.find('/', host == std::string::npos ? 0 : host + 3);
    if (slash == std::string::npos) url += usual;
    else if (slash + 1 == url.size()) url.replace(slash, 1, usual);
    return url;
}

// Seconds since 1970 of "2026-12-28T10:20:30Z", or -1.
std::int64_t readTime(std::string_view text) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(std::string(text).c_str(), "%4d-%2d-%2d%*1[Tt ]%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &s) != 6) return -1;
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31) return -1;
    // Days since 1970 with the year starting in March.
    y -= mo <= 2;
    const int era = y / 400, yoe = y - era * 400;
    const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t days = std::int64_t{era} * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + h * 3600 + mi * 60 + s;
}

std::string writeTime(std::int64_t utc) {
    const std::int64_t days = utc / 86400 + 719468;
    const int rest = static_cast<int>(utc % 86400);
    const int era = static_cast<int>(days / 146097), doe = static_cast<int>(days % 146097);
    const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int month = mp < 10 ? mp + 3 : mp - 9;
    std::array<char, 80> out;
    std::snprintf(out.data(), out.size(), "%04d-%02d-%02dT%02d:%02d:%02dZ", yoe + era * 400 + (month <= 2), month,
                  doy - (153 * mp + 2) / 5 + 1, rest / 3600, rest / 60 % 60, rest % 60);
    return out.data();
}

}  // namespace

float seaLevelSpeed(float speed, float h) { return speed * std::sqrt(density(h) / 1.225F); }

void Climb::add(float altitude, float vertical, std::uint32_t ms) {
    if (vertical < -0.5F) {
        if (++falls_ < kFalls) return;
        *this = Climb{};
        falls_ = kFalls;
        return;
    }
    falls_ = 0;
    if (started_) {
        const float dt = static_cast<float>(ms - ms_) / 1000;
        if (dt < 0.5F) return;
        // A step that no balloon makes is left out, and the next one is counted from its end.
        if (const float up = (altitude - altitude_) / dt; up >= -kClimbMost && up <= kClimbMost) {
            // A plain mean at first, later one that forgets.
            seconds_ += dt;
            mean_ += (up - mean_) * std::min(1.0F, dt / std::min(seconds_, kOverS));
        }
    }
    started_ = true;
    altitude_ = altitude;
    ms_ = ms;
}

std::string tawhiriUrl(std::string_view base, const Flight &f) {
    const float altitude = std::max(0.0F, f.altitude);
    // A sonde that is coming down "bursts" one metre above where it is.
    const float burst = f.rising() ? std::max(kBurstM, altitude + 1000) : altitude + 1;
    const float up = f.rising() ? f.vertical : kLandingMs;
    const float down = f.rising() ? kLandingMs : std::clamp(f.fall > 0 ? f.fall : seaLevelSpeed(-f.vertical, altitude), 1.5F, 25.0F);
    std::array<char, 320> query;
    std::snprintf(query.data(), query.size(),
                  "?profile=standard_profile&launch_latitude=%.5f&launch_longitude=%.5f&launch_datetime=%s"
                  "&launch_altitude=%.0f&ascent_rate=%.2f&burst_altitude=%.0f&descent_rate=%.2f",
                  f.lat, f.lon < 0 ? f.lon + 360 : f.lon, writeTime(f.utc).c_str(), std::floor(static_cast<double>(altitude)),
                  static_cast<double>(up), std::floor(static_cast<double>(burst)) + 1, static_cast<double>(down));
    return withPath(base, "/api/v1/") + query.data();
}

std::string openMeteoUrl(std::string_view base, double lat, double lon) {
    std::array<char, 80> text;
    std::snprintf(text.data(), text.size(), "?latitude=%.1f&longitude=%.1f", lat, lon);
    std::string url = withPath(base, "/v1/forecast") + text.data() + "&hourly=wind_speed_10m,wind_direction_10m";
    for (const int p : kPressure) {
        std::snprintf(text.data(), text.size(), ",wind_speed_%dhPa,wind_direction_%dhPa,", p, p);
        url += text.data();
        std::snprintf(text.data(), text.size(), "geopotential_height_%dhPa", p);
        url += text.data();
    }
    // The model the public server picks by itself has no winds between 20 and 29 km in Europe.
    // Somebody's own server may not have GFS.
    if (base.find("open-meteo.com") != std::string_view::npos) url += "&models=gfs_global";
    return url + "&wind_speed_unit=ms&timeformat=unixtime&forecast_hours=1";
}

// ---- JSON ------------------------------------------------------------------------------------

// A member or element is over.
void JsonScan::end() {
    if (have_) value_(key_, text_, quoted_);
    have_ = quoted_ = false;
    text_.clear();
}

void JsonScan::feed(std::string_view text) {
    for (const char c : text) {
        if (string_) {
            if (escape_) escape_ = false;
            else if (c == '\\') escape_ = true;
            else if (c == '"') { string_ = false; continue; }
            if (text_.size() < kLongest) text_ += c;
            continue;
        }
        switch (c) {
            case ' ': case '\t': case '\r': case '\n': break;
            case '"': string_ = quoted_ = have_ = true; text_.clear(); break;
            case ':': key_ = text_; text_.clear(); have_ = quoted_ = false; break;
            case ',': end(); break;
            case '{': case '[': ++depth_; seen_ = true; break;
            case '}': case ']': end(); if (--depth_ < 0) broken_ = true; break;
            default: have_ = true; if (text_.size() < kLongest) text_ += c;
        }
    }
}

static bool number(std::string_view text, double &out) {
    const std::string copy(text);
    char *stop = nullptr;
    out = std::strtod(copy.c_str(), &stop);
    return !copy.empty() && *stop == '\0' && std::isfinite(out);
}

// ---- Tawhiri ----------------------------------------------------------------------------------

PathReader::PathReader() : scan_([this](std::string_view k, std::string_view v, bool q) { take(k, v, q); }) {}

void PathReader::take(std::string_view key, std::string_view value, bool quoted) {
    double n = 0;
    if (key == "latitude" && !quoted && number(value, n) && std::abs(n) <= 90) { at_.lat = n; have_ |= 1; }
    if (key == "longitude" && !quoted && number(value, n) && std::abs(n) <= 360) { at_.lon = n > 180 ? n - 360 : n; have_ |= 2; }
    if (key == "datetime" && quoted) {
        time_ = readTime(value);
        if (time_ >= 0) have_ |= 4;
    }
    if (have_ == 7) point();
}

void PathReader::point() {
    have_ = 0;
    if (count_ == 0) first_ = time_;
    last_ = time_;
    if (count_++ % every_ == 0) path_.push_back(at_);
    if (path_.size() < kMost) return;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < path_.size(); i += 2) path_[kept++] = path_[i];
    path_.resize(kept);
    every_ *= 2;
}

bool PathReader::finish() {
    if (!scan_.complete() || count_ < 2 || last_ < first_) return false;
    if ((count_ - 1) % every_ != 0) path_.push_back(at_);  // the landing itself
    return true;
}

// ---- Open-Meteo -------------------------------------------------------------------------------

WindReader::WindReader() : scan_([this](std::string_view k, std::string_view v, bool q) { take(k, v, q); }) {
    for (auto &row : level_) row.fill(std::numeric_limits<float>::quiet_NaN());
}

void WindReader::take(std::string_view key, std::string_view value, bool quoted) {
    double n = 0;
    if (quoted || !number(value, n)) return;  // the units are texts under the same names
    const auto v = static_cast<float>(n);
    if (key == "elevation") ground_ = std::max(0.0F, v);
    constexpr std::array<std::string_view, 3> kNames{"wind_speed_", "wind_direction_", "geopotential_height_"};
    for (std::size_t what = 0; what < kNames.size(); ++what) {
        if (!key.starts_with(kNames[what])) continue;
        const std::string_view level = key.substr(kNames[what].size());
        for (std::size_t i = 0; i <= kLevels; ++i) {
            const std::string name = i < kLevels ? std::to_string(kPressure[i]) + "hPa" : "10m";
            if (level == name && std::isnan(level_[i][what])) level_[i][what] = v;  // the first hour
        }
    }
}

bool WindReader::finish() {
    if (!scan_.complete()) return false;
    level_[kLevels][2] = ground_ + 10;
    for (std::size_t i = 0; i <= kLevels; ++i) {
        const auto [speed, from, height] = level_[i];
        if (std::isnan(speed) || std::isnan(from) || std::isnan(height)) continue;
        if (i < kLevels && height < ground_ + 50) continue;  // below the ground there
        const float angle = from * std::numbers::pi_v<float> / 180;
        winds_.push_back({height, -speed * std::sin(angle), -speed * std::cos(angle)});
    }
    std::sort(winds_.begin(), winds_.end(), [](const Wind &a, const Wind &b) { return a.height < b.height; });
    return winds_.size() >= 3;
}

}  // namespace cuf::prediction
