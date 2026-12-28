/*
 * Time stamp conversions used by the sonde decoders.
 *
 * Copyright (C) Hansi Reiser, DL9RDZ, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from rdz_ttgo_sonde: the `si->time` expressions of
 * RX_FSK/src/RS41.cpp (decode41, rs41date), M10M20.cpp (decodeframeM10, decodeframeM20),
 * the date arithmetic of DFM.cpp (decodeDAT, MON[]) and MP3H.cpp (getmp3htime).
 * The results are 32 bit Unix time stamps exactly as the old code computed them, including
 * the fixed 18 s GPS-UTC offset. days_from_civil()/utc_to_unix() are new.
 */
#pragma once

#include <cstdint>

namespace cuf::dsp {

inline constexpr std::uint32_t kGpsEpochUnix = 315964800u;  ///< 1980-01-06 00:00:00 UTC
inline constexpr std::uint32_t kGpsUtcOffset = 18u;         ///< leap seconds assumed by the old code

/// RS41 ('|' block) and M10: GPS week and time of week in ms to Unix time.
/// Replaces `(gpstime/1000) + 86382 + gpsweek*604800 + 315878400UL`.
constexpr std::uint32_t gps_week_ms_to_unix(std::uint16_t gpsweek, std::uint32_t tow_ms)
{
    // UTC is GPSTIME - 18s (24*60*60-18 = 86382); 315878400 = GPS epoch - 86400
    return (tow_ms / 1000u) + 86382u + static_cast<std::uint32_t>(gpsweek) * 604800u + 315878400u;
}

/// M20: GPS week and time of week in s to Unix time.
/// Replaces `(tow+week*604800+315964800)-18`.
constexpr std::uint32_t gps_week_s_to_unix(std::uint16_t week, std::uint32_t tow_s)
{
    return (tow_s + static_cast<std::uint32_t>(week) * 604800u + 315964800u) - 18u;
}

/// "Virtual frame number" of M10/M20: seconds of GPS time. Replaces `time - 315964800 + 18`.
constexpr std::uint32_t unix_to_gps_seconds(std::uint32_t unix_time) { return unix_time - 315964800u + 18u; }

/// Days from 1970-01-01 to the first day of the given month as DFM.cpp/MP3H.cpp compute
/// them: leap years are years divisible by 4 (right for 1970..2099); a month above 12 is
/// treated as January. Replaces `(y-1970)*365 + (y-1969)/4 + MON[m] (+1)`.
constexpr int sonde_days_before_month(int year, int month)
{
    constexpr std::uint16_t MON[] = {0, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    int tt = (year - 1970) * 365 + (year - 1969) / 4;  // days since 1970
    if (month >= 0 && month <= 12) {
        tt += MON[month];
        if ((year % 4) == 0 && month > 2) tt++;
    }
    return tt;
}

/// DFM DAT8 date and time (minute resolution) to Unix time. Replaces the `tt` computation
/// of DFM::decodeDAT().
constexpr int dfm_date_to_unix(int y, int m, int d, int h, int mi)
{
    int tt = sonde_days_before_month(y, m);
    tt = (tt + d - 1) * (60 * 60 * 24) + h * 3600 + mi * 60;
    return tt;
}

/// MP3-H1 time stamp. gpsdate: decimal DDMMYY from configuration frame 15, or 0 if not yet
/// received (then only the time of day is returned); gpstime: seconds of the day of this
/// frame; date_gpstime: seconds of the day when the date was received. Replaces the `tt`
/// computation of getmp3htime().
constexpr int mp3h_time_to_unix(std::uint32_t gpsdate, std::uint32_t gpstime, std::uint32_t date_gpstime)
{
    int tt = 0;
    if (gpsdate) {
        std::uint16_t year = static_cast<std::uint16_t>((gpsdate % 100) + 2000);
        gpsdate /= 100;
        std::uint8_t month = static_cast<std::uint8_t>(gpsdate % 100);
        gpsdate /= 100;
        std::uint8_t day = static_cast<std::uint8_t>(gpsdate % 100);
        // year-month-day to unix time
        tt = sonde_days_before_month(year, month);
        tt = (tt + day - 1) * (60 * 60 * 24);
        if (gpstime < date_gpstime) tt += 60 * 60 * 24;  // time wrapped since last date tx
    }
    tt += gpstime;
    return tt;
}

/// MP3-H1 seconds of the day from the three time bytes. Replaces getgpstime().
constexpr std::uint32_t mp3h_seconds_of_day(std::uint8_t h, std::uint8_t m, std::uint8_t s)
{
    return h * 60 * 60 + m * 60 + s;
}

/// Days from 1970-01-01 in the proleptic Gregorian calendar (new code).
constexpr std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

/// UTC calendar time to Unix time (new code). The old rs41date() used mktime(), which is
/// the same on a device whose time zone is UTC.
constexpr std::int64_t utc_to_unix(int year, int month, int day, int hour, int min, int sec)
{
    return days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day)) * 86400 + hour * 3600 +
           min * 60 + sec;
}

/// RS41 GNSS block date (7 bytes: year lo, year hi, month, day, hour, minute, second;
/// GPS time scale) to Unix time. Replaces `rs41date(f) - 18`.
constexpr std::uint32_t rs41_date_to_unix(const std::uint8_t *f)
{
    return static_cast<std::uint32_t>(utc_to_unix(f[0] + (f[1] << 8), f[2], f[3], f[4], f[5], f[6])) - 18u;
}

}  // namespace cuf::dsp
