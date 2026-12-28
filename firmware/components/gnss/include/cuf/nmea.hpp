// SPDX-License-Identifier: GPL-3.0-or-later
// Reads what a GPS module says (NMEA 0183: the RMC and GGA sentences of any satellite system).
// No ESP-IDF includes. Only sentences with a correct checksum count, and a value the module
// left empty stays unknown.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace cuf {

enum class GnssState : std::uint8_t {
    Absent,     // the board has none, or it is switched off in the settings
    NoData,     // nothing readable from the module
    Searching,  // the module talks but has no position now
    Fix,
};

struct GnssReading {
    GnssState state = GnssState::Absent;
    // The latest position since the start, also when the fix has been lost: fixMs tells its age.
    bool hasPosition = false;
    double latitudeDeg = 0;
    double longitudeDeg = 0;
    std::optional<float> altitudeM;  // above mean sea level
    std::uint32_t fixMs = 0;
    // These belong to the present moment and are unknown without a fix, except the satellites.
    std::optional<float> speedMs;
    std::optional<float> courseDeg;  // only while moving: a standing receiver's course is noise
    std::optional<float> hdop;
    std::optional<int> satellites;   // used for the position
    std::array<char, 20> utc{};      // "2026-12-28 10:15:00", empty when not known
};

class NmeaReader {
public:
    static constexpr std::uint32_t kFreshMs = 5000;
    static constexpr float kMovingMs = 0.5F;

    // One received byte. True when it completed a valid sentence (of any kind).
    bool feed(char c, std::uint32_t nowMs);

    GnssReading reading(std::uint32_t nowMs) const;

private:
    void sentence(std::string_view body, std::uint32_t nowMs);
    bool position(std::string_view lat, std::string_view ns, std::string_view lon, std::string_view ew,
                  std::uint32_t nowMs);

    std::array<char, 100> line_{};
    std::size_t length_ = 0;
    bool inside_ = false;
    bool heard_ = false;
    std::uint32_t heardMs_ = 0;
    GnssReading now_;
};

}  // namespace cuf
