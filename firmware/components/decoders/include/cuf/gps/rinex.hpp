/* SPDX-License-Identifier:        GPL-3.0
 * based on https://github.com/rs1729/RS/blob/master/rs92/nav_gps_vel.c
 *
 * Ported for CUFSonde 0.2 from read_RNXpephs() in RX_FSK/src/nav_gps_vel.cpp of
 * rdz_ttgo_sonde (Hansi Reiser, DL9RDZ; after rs1729/RS nav_gps_vel.c by Zilog80).
 * Changes: reads a memory buffer instead of a LittleFS file, fills a caller-owned table
 * instead of a global calloc'ed array. Field positions and the order of evaluation are
 * those of the original.
 */
#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

#include "cuf/gps/nav_gps_vel.hpp"

namespace cuf::gps {

/// Broadcast ephemerides indexed by PRN (1..32). Entry 0 is unused and entry 33 is the
/// end mark (prn == 0), as in the table read_RNXpephs() returned. An entry whose prn
/// field is 0 is empty.
struct EphemerisTable {
    std::array<EPHEM_t, 34> eph{};
};

/// Parses a RINEX 2 GPS navigation file ("brdc" file, uncompressed). For each PRN the last
/// record in the file wins. Returns false where read_RNXpephs() returned NULL (no
/// "END OF HEADER" line with data after it); `out` is then all empty.
bool parse_rinex_nav(std::string_view text, EphemerisTable &out);

/// Puts a record in its place unless the table has a later one (CUFSonde addition).
void keep_latest(EphemerisTable &table, const EPHEM_t &record);

/// Empties the entries whose reference time is before `gpsSeconds`, counted from the start of
/// GPS time (CUFSonde addition).
void drop_older(EphemerisTable &table, double gpsSeconds);

/// The same file a piece at a time, for a receiver that cannot hold it (CUFSonde addition).
/// Every complete record goes to `sink`, in the order of the file.
class RinexStream {
public:
    using Sink = std::function<void(const EPHEM_t &)>;
    explicit RinexStream(Sink sink) : sink_(std::move(sink)) {}

    void feed(std::string_view text);
    /// After the last piece: a last line without a line feed counts too.
    void finish();
    bool headerSeen() const { return header_done_; }

private:
    static constexpr std::size_t kMaxRecord = 1024;  // eight lines of 80 characters
    void line();

    Sink sink_;
    std::string text_;
    int lines_ = 0;
    bool header_done_ = false;
};

}  // namespace cuf::gps
