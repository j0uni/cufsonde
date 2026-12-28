// SPDX-License-Identifier: GPL-3.0-or-later
// JSON payloads of the MQTT topics `<prefix>packet` and `<prefix>uptime`.
//
// This is a contract with the programs that read the packets: key names, key order, number formats and
// the spaces after the colons are those of rdz_ttgo_sonde's sonde2json() and
// MQTT::publishUptime(). Do not change them. See telemetry.cpp for the origin.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "cuf/sonde.hpp"

namespace cuf {

struct PacketFields {
    const SondeFix &fix;
    RxMeta rx;                    // "freq" (MHz, 2 decimals), "rssi" (dBm), "afc" (Hz)
    RxResult result;              // "res": result of the latest receive window
    std::string_view launchsite;  // from the channel list entry
    std::string_view user;        // MQTT user name of this station
};

// Writes the complete packet object, NUL-terminated, into `out`.
// Returns the length without the terminator, or 0 if it does not fit (out is then "").
//
// Always present, in this order: type, id, ser, frame, vframe, time, sats, freq, rssi, afc,
// launchKT, burstKT, countKT, crefKT, launchsite, res, ..., user. Integer keys whose value is
// unknown are sent as 0 (as rdz does). Before them, each only if known: lat, lon, alt, vs, hs,
// climb, speed, dir, temp, humidity, pressure. After "res", only if known: batt, the rs41*
// calibration keys.
std::size_t encodePacket(std::span<char> out, const PacketFields &in);

struct UptimeFields {
    std::uint64_t uptimeMs;            // "uptime": seconds with one decimal
    std::int64_t utcSeconds;           // "time": "YYYY-MM-DD HH:MM:SS" in UTC
    std::string_view user;
    std::optional<double> rxLatitudeDeg;   // "rxlat"/"rxlon" are sent only if both are set
    std::optional<double> rxLongitudeDeg;
    std::string_view software;         // "SW", e.g. "CUFSonde"
    std::string_view version;          // "VER", e.g. "0.2.0"
    // Battery of the receiver, each sent only when known.
    std::optional<float> batteryV{};        // "batt"
    std::optional<int> batteryPercent{};    // "batt_percent"
    std::optional<int> batteryMa{};         // "batt_ma", out of the battery negative
    std::optional<int> batteryMinutes{};    // "batt_min_left"
    std::optional<float> cpuC{};            // "cpu_temp"
    std::optional<float> powerChipC{};      // "power_temp"
};

// Same return convention as encodePacket().
std::size_t encodeUptime(std::span<char> out, const UptimeFields &in);

// Formats Unix seconds as "YYYY-MM-DD HH:MM:SS" (UTC, proleptic Gregorian). `out` needs 20
// bytes. Returns false if it does not fit.
bool formatUtc(std::span<char> out, std::int64_t utcSeconds);

}  // namespace cuf
