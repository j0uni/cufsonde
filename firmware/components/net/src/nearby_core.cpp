// SPDX-License-Identifier: GPL-3.0-or-later
// SondeHub import without the network: the stream parser for the answer of GET /sondes, the
// type mapping, the request URL, the "nearest 24" selection and the fetch schedule.
// No ESP-IDF includes; host-tested by firmware/test/net_nearby_test.cpp.
//
// Follows rdz_ttgo_sonde's SondeHub frequency import, RX_FSK/src/ShFreqImport.cpp and the
// import parts of RX_FSK/src/conn-sondehub.cpp (Hansi Reiser DL9RDZ and contributors,
// GPL-2.0-or-later): the query (lat, lon, distance in m, last in s), reading the answer
// character by character as "serial": { key: value, ... }, the fields taken, tx_frequency
// winning over frequency, and which SondeHub types map to which decoder. Written anew: this
// parser follows JSON strings, escapes and nesting (the original skips values by counting
// quotes), keeps no global state and does not touch the channel list.
#include "cuf/net_nearby.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace cuf::net {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kBandLowMHz = 400.0;
constexpr double kBandHighMHz = 406.0;

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

bool serial_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' ||
           c == '_' || c == '.';
}

// A complete JSON number (or the same in a string); anything else, "null" included, is NaN.
double to_number(const char *text) {
    char *end = nullptr;
    const double value = std::strtod(text, &end);
    return (end != text && *end == '\0' && std::isfinite(value)) ? value : kNaN;
}

int clamp_distance_km(int v) { return std::clamp(v, 1, 700); }
int clamp_max_age_h(int v) { return std::clamp(v, 1, 48); }
int clamp_interval_min(int v) { return std::clamp(v, 5, 1440); }

// Hundredths of a degree, the precision that leaves the device.
long centi(double degrees) { return std::lround(degrees * 100.0); }

}  // namespace

// The "type" strings of SondeHub (checked 2026-12-27):
//
//   "RS41"   Vaisala RS41                -> Rs41
//   "RS92"   Vaisala RS92                -> Rs92
//   "DFM"    Graw DFM06/09/17 (the model is in "subtype") -> Dfm
//   "M10"    Meteomodem M10              -> M10
//   "M20"    Meteomodem M20              -> M20
//   "MRZ"    Meteo-Radiy MRZ-N1 / MP3-H1 -> Mp3h
//   not decodable here: "RD94", "RD41", "PS-15", "LMS6-403", "LMS6-1680", "iMet-4", "iMet-1",
//   "iMet-5x" / "iMet-54" / "iMet-50", "iMS-100", "RS-11G", "MTS01", "WxR-301D",
//   "WxR-301D-5k", "CF-06", "GTH6", "SRS-C50"
//
// Sources:
// - what the main uploader writes into "type": radiosonde_auto_rx, telemetry_to_sondehub()
//   https://github.com/projecthorus/radiosonde_auto_rx/blob/master/auto_rx/autorx/sondehub.py
// - the documented enum of telemetry_format.type (RS41, DFM, M10, M20, iMet-4, ..., MRZ):
//   https://github.com/projecthorus/sondehub-infra/blob/main/swagger.yaml
// - what rdz_ttgo_sonde uploads (sondeTypeStrSH: DFM, RS41, RS92, Mxx, M10, M20, MRZ) and its
//   import mapping ShFreqImport::stringToStype(), RX_FSK/src/
// - a live answer of https://api.v2.sondehub.org/sondes?lat=63&lon=26&distance=700000 on
//   2026-12-27: "RS41" (subtype "RS41-SGP") and "M20"; trimmed in firmware/test/sondehub_sample.hpp
//
// RS41, RS92, DFM, M10 and M20 are matched as a prefix, as auto_rx itself does on its decoder
// names ("RS41-SGP", "DFM17", "M10-..."): an uploader that puts the model into "type" is
// still understood. "MRZ" has to match exactly.
std::optional<SondeType> sondehub_type(std::string_view type) {
    if (starts_with(type, "RS41")) return SondeType::Rs41;
    if (starts_with(type, "RS92")) return SondeType::Rs92;
    if (starts_with(type, "DFM")) return SondeType::Dfm;
    if (starts_with(type, "M10")) return SondeType::M10;
    if (starts_with(type, "M20")) return SondeType::M20;
    if (type == "MRZ") return SondeType::Mp3h;
    return std::nullopt;
}

// --- SondehubParser ---------------------------------------------------------------------

SondehubParser::SondehubParser(std::function<void(const NearbySonde &)> sink) : sink_(std::move(sink)) {}

std::size_t SondehubParser::count() const { return count_; }

bool SondehubParser::finish() { return done_ && !failed_ && !trailing_; }

void SondehubParser::feed(std::string_view chunk) {
    for (const char c : chunk) put(c);
}

void SondehubParser::put(char c) {
    if (failed_) return;
    if (in_string_) {
        if (escape_) {
            escape_ = false;
            // Only the escapes that stand for themselves are kept; a serial, key or type
            // with any other escape is not one this parser looks for.
            append((c == '"' || c == '\\' || c == '/') ? c : '\x01');
        } else if (c == '\\') {
            escape_ = true;
        } else if (c == '"') {
            in_string_ = false;
            end_string();
        } else {
            append(c);
        }
        return;
    }
    if (is_space(c)) return;
    if (done_) {
        trailing_ = true;
        return;
    }
    switch (c) {
    case '"':
        if (depth_ == 0) {
            failed_ = true;
            return;
        }
        in_string_ = true;
        begin_string();
        break;
    case '{':
    case '[': open(c); break;
    case '}':
    case ']': close(); break;
    case ',':
        if (depth_ == 0) {
            failed_ = true;
        } else if (depth_ == 2) {
            finish_value();
            expect_key_ = true;
        } else if (depth_ == 1) {
            expect_key_ = true;
        }
        break;
    case ':':
        if (depth_ == 0) {
            failed_ = true;
        } else if (depth_ <= 2) {
            expect_key_ = false;
        }
        break;
    default:
        // Part of a number or of true / false / null.
        if (depth_ == 0) {
            failed_ = true;
        } else if (depth_ == 2 && sonde_object_ && !expect_key_ && field_ != Field::None) {
            capture_ = Capture::Value;
            append(c);
        }
        break;
    }
}

void SondehubParser::open(char c) {
    if (depth_ == 0) {
        if (c != '{') {
            failed_ = true;
            return;
        }
    } else if (depth_ == 1) {
        // The value of a serial. Anything but an object is skipped.
        sonde_object_ = (c == '{') && !expect_key_;
    } else if (depth_ == 2) {
        field_ = Field::None;  // an object or array where a number was expected
    }
    ++depth_;
    expect_key_ = depth_ <= 2;
}

void SondehubParser::close() {
    if (depth_ == 0) {
        failed_ = true;
        return;
    }
    if (depth_ == 2) {
        finish_value();
        if (sonde_object_) emit();
        sonde_object_ = false;
    }
    --depth_;
    expect_key_ = false;  // a value has just ended
    if (depth_ == 0) done_ = true;
}

void SondehubParser::begin_string() {
    text_len_ = 0;
    text_overflow_ = false;
    capture_ = Capture::None;
    if (depth_ == 1 && expect_key_) {
        capture_ = Capture::Serial;
        // A new sonde starts here.
        serial_.clear();
        serial_ok_ = false;
        type_ok_ = false;
        lat_ = lon_ = alt_ = frequency_ = tx_frequency_ = kNaN;
        field_ = Field::None;
    } else if (depth_ == 2 && sonde_object_) {
        if (expect_key_) {
            capture_ = Capture::Key;
        } else if (field_ != Field::None) {
            capture_ = Capture::Value;
        }
    }
}

void SondehubParser::append(char c) {
    if (capture_ == Capture::None) return;
    if (text_len_ + 1U < text_.size()) {
        text_[text_len_++] = c;
    } else {
        text_overflow_ = true;
    }
}

void SondehubParser::end_string() {
    const std::string_view text(text_.data(), text_len_);
    switch (capture_) {
    case Capture::Serial:
        // Longer serials are cut to what Text<12> holds; other characters drop the sonde.
        serial_ok_ = !text.empty() && std::all_of(text.begin(), text.end(), serial_char);
        serial_.assign(text);
        break;
    case Capture::Key:
        field_ = Field::None;
        if (!text_overflow_) {
            if (text == "lat") field_ = Field::Lat;
            else if (text == "lon") field_ = Field::Lon;
            else if (text == "alt") field_ = Field::Alt;
            else if (text == "frequency") field_ = Field::Frequency;
            else if (text == "tx_frequency") field_ = Field::TxFrequency;
            else if (text == "type") field_ = Field::Type;
        }
        text_len_ = 0;
        text_overflow_ = false;
        break;
    case Capture::Value:
        // Kept in text_ until the ',' or '}' that ends the value (finish_value()).
        return;
    case Capture::None: break;
    }
    capture_ = Capture::None;
}

void SondehubParser::finish_value() {
    if (capture_ == Capture::Value && field_ != Field::None && !text_overflow_) {
        text_[text_len_] = '\0';
        switch (field_) {
        case Field::Lat: lat_ = to_number(text_.data()); break;
        case Field::Lon: lon_ = to_number(text_.data()); break;
        case Field::Alt: alt_ = to_number(text_.data()); break;
        case Field::Frequency: frequency_ = to_number(text_.data()); break;
        case Field::TxFrequency: tx_frequency_ = to_number(text_.data()); break;
        case Field::Type: {
            const auto type = sondehub_type(std::string_view(text_.data(), text_len_));
            type_ok_ = type.has_value();
            if (type) type_ = *type;
            break;
        }
        case Field::None: break;
        }
    }
    capture_ = Capture::None;
    field_ = Field::None;
    text_len_ = 0;
    text_overflow_ = false;
}

void SondehubParser::emit() {
    if (!serial_ok_ || !type_ok_) return;
    // As rdz: the nominal transmit frequency if the uploader knows it, else the measured one.
    const double mhz = std::isnan(tx_frequency_) ? frequency_ : tx_frequency_;
    if (!(mhz >= kBandLowMHz && mhz <= kBandHighMHz)) return;
    NearbySonde sonde;
    sonde.serial = serial_;
    sonde.frequencyHz = static_cast<std::uint32_t>(std::llround(mhz * 1e6));
    sonde.type = type_;
    const bool position = std::fabs(lat_) <= 90.0 && std::fabs(lon_) <= 180.0;  // false with a NaN
    sonde.lat = position ? lat_ : kNaN;
    sonde.lon = position ? lon_ : kNaN;
    sonde.altM = static_cast<float>(alt_);
    ++count_;
    if (sink_) sink_(sonde);
}

// --- Request ----------------------------------------------------------------------------

bool nearby_position_valid(const NearbyImportConfig &config) {
    return std::fabs(config.lat) <= 90.0 && std::fabs(config.lon) <= 180.0;  // false with a NaN
}

std::size_t nearby_url(const NearbyImportConfig &config, std::span<char> out) {
    if (out.empty()) return 0;
    out[0] = '\0';
    if (!nearby_position_valid(config)) return 0;
    const long lat = centi(config.lat);
    const long lon = centi(config.lon);
    // Integers only, so the text does not depend on the C locale.
    const int n = std::snprintf(out.data(), out.size(),
                                "https://api.v2.sondehub.org/sondes?lat=%s%ld.%02ld&lon=%s%ld.%02ld"
                                "&distance=%d&last=%d",
                                lat < 0 ? "-" : "", std::labs(lat) / 100, std::labs(lat) % 100,
                                lon < 0 ? "-" : "", std::labs(lon) / 100, std::labs(lon) % 100,
                                clamp_distance_km(config.distanceKm) * 1000,
                                clamp_max_age_h(config.maxAgeH) * 3600);
    if (n <= 0 || static_cast<std::size_t>(n) >= out.size()) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<std::size_t>(n);
}

bool nearby_same_query(const NearbyImportConfig &a, const NearbyImportConfig &b) {
    const bool va = nearby_position_valid(a);
    const bool vb = nearby_position_valid(b);
    if (va != vb) return false;
    if (va && (centi(a.lat) != centi(b.lat) || centi(a.lon) != centi(b.lon))) return false;
    return clamp_distance_km(a.distanceKm) == clamp_distance_km(b.distanceKm) &&
           clamp_max_age_h(a.maxAgeH) == clamp_max_age_h(b.maxAgeH);
}

double nearby_distance_km(double lat1, double lon1, double lat2, double lon2) {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    constexpr double kEarthKm = 6371.0;
    const double sin_lat = std::sin((lat2 - lat1) * kRad / 2);
    const double sin_lon = std::sin((lon2 - lon1) * kRad / 2);
    const double a = sin_lat * sin_lat + std::cos(lat1 * kRad) * std::cos(lat2 * kRad) * sin_lon * sin_lon;
    return 2 * kEarthKm * std::asin(std::sqrt(std::min(1.0, a)));
}

// --- NearestSet -------------------------------------------------------------------------

void NearestSet::add(const NearbySonde &sonde) {
    Rank rank{std::numeric_limits<float>::infinity(), seen_++};
    if (!std::isnan(sonde.lat) && !std::isnan(sonde.lon) && !std::isnan(lat_) && !std::isnan(lon_))
        rank.km = static_cast<float>(nearby_distance_km(lat_, lon_, sonde.lat, sonde.lon));
    std::size_t slot = size_;
    if (size_ < kNearbyMax) {
        ++size_;
    } else {
        // Full: the new one replaces the farthest, if it is nearer than that.
        slot = 0;
        for (std::size_t i = 1; i < size_; ++i) {
            if (before(ranks_[slot], ranks_[i])) slot = i;
        }
        if (!before(rank, ranks_[slot])) return;
    }
    sondes_[slot] = sonde;
    ranks_[slot] = rank;
}

std::span<const NearbySonde> NearestSet::sorted() {
    // Selection sort of at most 24 entries, two arrays in step.
    for (std::size_t i = 0; i + 1 < size_; ++i) {
        std::size_t best = i;
        for (std::size_t j = i + 1; j < size_; ++j) {
            if (before(ranks_[j], ranks_[best])) best = j;
        }
        if (best != i) {
            std::swap(ranks_[i], ranks_[best]);
            std::swap(sondes_[i], sondes_[best]);
        }
    }
    return {sondes_.data(), size_};
}

// --- ImportSchedule ---------------------------------------------------------------------

namespace {
// a is at or after b on a clock that wraps (the two are less than 24.8 days apart).
bool reached(std::uint32_t a, std::uint32_t b) { return static_cast<std::int32_t>(a - b) >= 0; }
}  // namespace

void ImportSchedule::configure(int intervalMin, bool queryChanged, std::uint32_t nowMs) {
    const std::uint32_t interval = static_cast<std::uint32_t>(clamp_interval_min(intervalMin)) * 60'000U;
    if (queryChanged || !scheduled_) {
        failures_ = 0;
        due_ms_ = nowMs + kNearbyFirstDelayMs;
        scheduled_ = true;
        report_ = true;
    } else if (reached(due_ms_, nowMs + interval)) {
        due_ms_ = nowMs + interval;  // a shorter interval does not wait out the old one
    }
    interval_ms_ = interval;
}

void ImportSchedule::link(bool up, std::uint32_t nowMs) {
    if (up && !up_) {
        // Not before the network has settled. A fetch that is not due yet stays where it is:
        // a link that comes and goes does not cause a request each time.
        const std::uint32_t earliest = nowMs + kNearbyFirstDelayMs;
        if (!scheduled_ || !reached(due_ms_, earliest)) due_ms_ = earliest;
        scheduled_ = true;
    }
    up_ = up;
}

void ImportSchedule::request_now() {
    now_ = true;
    report_ = true;
}

ImportSchedule::Step ImportSchedule::poll(bool hasPosition, std::uint32_t nowMs) {
    if (!up_) {
        // Nothing is remembered for later: the uplink coming up starts a fetch anyway.
        now_ = false;
        if (!report_) return Step::Idle;
        report_ = false;
        return Step::NoNetwork;
    }
    if (!now_ && !reached(nowMs, due_ms_)) return Step::Idle;
    now_ = false;
    report_ = false;
    if (!hasPosition) {
        due_ms_ = nowMs + interval_ms_;
        return Step::NoPosition;
    }
    return Step::Fetch;
}

std::uint32_t ImportSchedule::retry_ms() const {
    // 1, 2, 4, ... minutes, never longer than the interval.
    const std::uint32_t shift = std::min<std::uint32_t>(failures_, 11);
    return std::min(kNearbyRetryMs << shift, interval_ms_);
}

void ImportSchedule::done(bool ok, std::uint32_t nowMs) {
    if (ok) {
        failures_ = 0;
        due_ms_ = nowMs + interval_ms_;
    } else {
        due_ms_ = nowMs + retry_ms();
        ++failures_;
    }
}

}  // namespace cuf::net
