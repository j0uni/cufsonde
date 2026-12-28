// SPDX-License-Identifier: GPL-2.0-or-later
// What a decoded frame looks like to the programs and files besides MQTT: the rdzSonde Android
// app, Chasemapper and the log on an SD card. The formats are those of rdz_ttgo_sonde; do not
// change them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "cuf/telemetry.hpp"

namespace cuf {

// All encoders write a NUL-terminated text into `out` and return its length without the
// terminator, or 0 when it does not fit or there is nothing to send.

// One line for the app (rdz "JSON-RDZ", TCP port 14570), with its '\n'. `old`: the sonde was
// heard, but not in the latest receive window. The app ends a message at the first '}', so
// that character is replaced wherever else it stands.
std::size_t encodeAppLine(std::span<char> out, const PacketFields &in, bool old);
// The same line while no sonde is heard: it keeps the connection and the app's status alive.
std::size_t encodeAppIdle(std::span<char> out);

// One UDP datagram for Chasemapper ("PAYLOAD_SUMMARY"). 0 without a serial or a position.
std::size_t encodeChasemapper(std::span<char> out, const SondeFix &fix, std::uint32_t frequencyHz);

// The log. A value that is not known is an empty column.
inline constexpr char kCsvHeader[] =
    "validID,ser,typestr,subtype,lat,lon,alt,vs,hs,dir,sats,validPos,time,frame,vframe,validTime\n";
inline constexpr char kOwnCsvHeader[] = "timestamp,lat,lon\n";
std::size_t encodeCsvRow(std::span<char> out, const SondeFix &fix, RxResult result);
std::size_t encodeOwnCsvRow(std::span<char> out, std::int64_t utcSeconds, double lat, double lon);

// The folder of a sonde's log, by month: "/2612"; "/nodate" when the frame has no time.
std::string logFolder(const SondeFix &fix);
// Its file name, "V1234567.csv". Only letters, digits, '-' and '_' of the serial are used.
std::string logName(const SondeFix &fix);

}  // namespace cuf
