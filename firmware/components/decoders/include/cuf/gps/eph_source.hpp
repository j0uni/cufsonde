/*
 * Where and when to get GPS broadcast ephemerides for the RS92 decoder.
 *
 * Copyright (C) Hansi Reiser, DL9RDZ, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/geteph.cpp of rdz_ttgo_sonde: eph_fmt_path(),
 * the "/brdc.time" freshness rule and the gzip header skip of geteph(). The FTP download,
 * the inflate step and the file handling are not here.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>

namespace cuf::gps {

/// Expands $Y (4 digit year), $D (3 digit day of year) and $y (2 digit year) of path_tmpl
/// into out (always terminated). Replaces eph_fmt_path().
inline void eph_format_path(char *out, std::size_t outsz, const char *path_tmpl, int year, int day, int yy)
{
    char y4[16], d3[16], y2[16];
    snprintf(y4, sizeof(y4), "%04d", year);
    snprintf(d3, sizeof(d3), "%03d", day);
    snprintf(y2, sizeof(y2), "%02d", yy);
    std::size_t n = 0;
    if (outsz == 0) return;
    outsz--;
    for (const char *p = path_tmpl; *p && n < outsz; p++) {
        if ((*p == '$') && p[1]) {
            char c = p[1];
            const char *sub = nullptr;
            if (c == 'Y') sub = y4;
            else if (c == 'D') sub = d3;
            else if (c == 'y') sub = y2;
            if (sub) {
                p++;
                while (*sub && n < outsz) out[n++] = *sub++;
                continue;
            }
        }
        out[n++] = *p;
    }
    out[n] = '\0';
}

/// Stamp "YYYYDDDHH" (year, day of year 1..366, hour) that geteph() stored in /brdc.time.
/// `out` needs 12 bytes.
inline void eph_time_stamp(char out[12], int year, int day_of_year, int hour)
{
    snprintf(out, 12, "%04d%03d%02d", year, day_of_year, hour);
}

/// True if the stored stamp says the local ephemeris file is current: it has at least 9
/// characters and is not older than `now_stamp`. Replaces the check in geteph().
inline bool eph_is_current(const char *now_stamp, const char *stored_stamp)
{
    if (!now_stamp || !stored_stamp || strlen(stored_stamp) < 9) return false;
    return strcmp(now_stamp, stored_stamp) <= 0;
}

/// Length of the gzip header in front of the deflate stream, as geteph() skips it: 10
/// fixed bytes, then the zero-terminated file name (flag 0x08) and comment (flag 0x10).
/// Returns 0 if `gz` ends inside the header. `unsupported_flags` is set when one of the
/// flags 0x01/0x02/0x04 is present, which geteph() only warns about.
inline std::size_t gzip_header_length(std::span<const std::uint8_t> gz, bool *unsupported_flags = nullptr)
{
    if (gz.size() < 10) return 0;
    const std::uint8_t flags = gz[3];
    if (unsupported_flags) *unsupported_flags = (flags & 0x07) != 0;
    std::size_t pos = 10;
    for (std::uint8_t bit : {std::uint8_t{0x08}, std::uint8_t{0x10}}) {
        if (flags & bit) {
            do {
                if (pos >= gz.size()) return 0;
            } while (gz[pos++]);
        }
    }
    return pos;
}

}  // namespace cuf::gps
