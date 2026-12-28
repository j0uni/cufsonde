// SPDX-License-Identifier: GPL-3.0-or-later
// Position and time helpers (geodesy.hpp, timeconv.hpp) against verbatim excerpts of the
// old RS41.cpp (atang2, wgs84r, posrs41, rs41date) and MP3H.cpp (calcgps, getgpstime),
// against the C library (timegm) and against coordinates computed independently here.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>

#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/geodesy.hpp"
#include "cuf/dsp/timeconv.hpp"
#include "old_excerpts.hpp"
#include "testutil.hpp"

using namespace cuf::dsp;

static Checks checks;

static const double kPi = 3.14159265358979323846;

// WGS84 forward transformation (textbook formula, independent of the code under test).
static void geodetic_to_ecef(double lat, double lon, double h, double *x, double *y, double *z)
{
    const double a = 6378137.0, f = 1.0 / 298.257223563, e2 = f * (2 - f);
    const double N = a / std::sqrt(1 - e2 * std::sin(lat) * std::sin(lat));
    *x = (N + h) * std::cos(lat) * std::cos(lon);
    *y = (N + h) * std::cos(lat) * std::sin(lon);
    *z = (N * (1 - e2) + h) * std::sin(lat);
}

static void put_i32(uint8_t *p, int32_t v) { for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(static_cast<uint32_t>(v) >> (8 * i)); }
static void put_i16(uint8_t *p, int16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(static_cast<uint16_t>(v) >> 8); }

static double max_lat_err = 0, max_lon_err = 0, max_alt_err = 0;

static long test_geodesy(Rng &rng)
{
    const long before = checks.count;

    // atang2: old and new give the same bits
    const double special[] = {0.0, -0.0, 1.0, -1.0, 1e-300, -1e-300, 1e300, 6378137.0, -6378137.0};
    for (double x : special)
        for (double y : special) CHECK(same_bits(atang2(x, y), old_rs41::atang2(x, y)));
    for (int i = 0; i < 20000; i++) {
        const double x = rng.real(-7e6, 7e6), y = rng.real(-7e6, 7e6);
        CHECK(same_bits(atang2(x, y), old_rs41::atang2(x, y)));
    }

    for (int trial = 0; trial < 30000; trial++) {
        double x, y, z, lat = 0, lon = 0, h = 0;
        const int kind = trial % 4;
        if (kind == 3) {  // any vector, also far from the Earth
            x = rng.real(-3e7, 3e7);
            y = rng.real(-3e7, 3e7);
            z = rng.real(-3e7, 3e7);
            if (trial % 40 == 3) x = 0;
            if (trial % 80 == 3) y = 0;
        } else {  // where sondes fly
            lat = rng.real(-89.9, 89.9) * kPi / 180;
            lon = rng.real(-180, 180) * kPi / 180;
            h = rng.real(-500, 40000);
            geodetic_to_ecef(lat, lon, h, &x, &y, &z);
        }
        double olat = 1, olon = 2, oalt = 3;
        old_rs41::wgs84r(x, y, z, &olat, &olon, &oalt);
        const Geodetic g = wgs84r(x, y, z);
        CHECK(same_bits(g.lat, olat) && same_bits(g.lon, olon) && same_bits(g.alt, oalt));

        if (kind != 3) {  // accuracy against the forward formula
            double dlon = std::fabs(g.lon - lon);
            if (dlon > kPi) dlon = 2 * kPi - dlon;
            if (std::fabs(g.lat - lat) > max_lat_err) max_lat_err = std::fabs(g.lat - lat);
            if (dlon > max_lon_err) max_lon_err = dlon;
            if (std::fabs(g.alt - h) > max_alt_err) max_alt_err = std::fabs(g.alt - h);
            CHECK(std::fabs(g.lat - lat) < 2e-9);  // 2e-9 rad is 13 mm
            CHECK(dlon < 1e-7);                    // see the note printed by main()
            CHECK(std::fabs(g.alt - h) < 0.02);
        }

        // RS41 position block as posrs41() reads it: ECEF in cm, velocity in cm/s
        uint8_t blk[21] = {};
        const int32_t xi = static_cast<int32_t>(std::lround(x * 100 / (kind == 3 ? 4 : 1)));
        const int32_t yi = static_cast<int32_t>(std::lround(y * 100 / (kind == 3 ? 4 : 1)));
        const int32_t zi = static_cast<int32_t>(std::lround(z * 100 / (kind == 3 ? 4 : 1)));
        const int16_t vxi = static_cast<int16_t>(rng.u32()), vyi = static_cast<int16_t>(rng.u32()), vzi = static_cast<int16_t>(rng.u32());
        put_i32(blk, xi);
        put_i32(blk + 4, yi);
        put_i32(blk + 8, zi);
        put_i16(blk + 12, vxi);
        put_i16(blk + 14, vyi);
        put_i16(blk + 16, vzi);
        if (xi || yi || zi) {
            old_shim::SondeData &d = old_shim::sonde.si()->d;
            d = {};
            old_rs41::posrs41(blk, 21, 0);
            const EcefFix f = ecef_fix_rs41(le_i32(blk) * 0.01, le_i32(blk + 4) * 0.01, le_i32(blk + 8) * 0.01,
                                            le_i16(blk + 12) * 0.01, le_i16(blk + 14) * 0.01, le_i16(blk + 16) * 0.01);
            CHECK(same_bits(f.lat, d.lat) && same_bits(f.lon, d.lon) && same_bits(f.alt, d.alt));
            CHECK(same_bits(f.vs, d.vs) && same_bits(f.hs, d.hs) && same_bits(f.dir, d.dir));
            CHECK(f.dir >= 0.0f && f.dir <= 360.0f);

            // MP3-H1 frame as calcgps() reads it (position at byte 5, velocity at byte 17)
            uint8_t buf[49] = {};
            memcpy(buf + 5, blk, 18);
            buf[23] = 9;
            d = {};
            old_mp3h::calcgps(buf);
            if (d.validPos == 0x7f) {  // calcgps() ignores heights outside -1000..80000 m
                const EcefFix m = ecef_fix_mp3h(le_i32(buf + 5) * 0.01, le_i32(buf + 9) * 0.01, le_i32(buf + 13) * 0.01,
                                                le_i16(buf + 17) * 0.01, le_i16(buf + 19) * 0.01, le_i16(buf + 21) * 0.01);
                CHECK(same_bits(m.lat, d.lat) && same_bits(m.lon, d.lon) && same_bits(m.alt, d.alt));
                CHECK(same_bits(m.vs, d.vs) && same_bits(m.hs, d.hs) && same_bits(m.dir, d.dir));
                CHECK(!(m.alt_m < -1000 || m.alt_m > 80000));
            } else {
                const Geodetic gg = wgs84r(le_i32(buf + 5) * 0.01, le_i32(buf + 9) * 0.01, le_i32(buf + 13) * 0.01);
                CHECK(gg.alt < -1000 || gg.alt > 80000);
            }
        }
    }

    // known places
    {
        const Geodetic g = wgs84r(6378137.0, 0, 0);  // equator, Greenwich meridian, on the ellipsoid
        CHECK(g.lat == 0.0 && g.lon == 0.0 && std::fabs(g.alt) < 1e-6);
        const Geodetic pole = wgs84r(0, 0, 6356752.3142);  // on the axis the old code gives zeros
        CHECK(pole.lat == 0.0 && pole.lon == 0.0 && pole.alt == 0.0);
        double x, y, z;
        geodetic_to_ecef(60.1699 * kPi / 180, 24.9384 * kPi / 180, 12000.0, &x, &y, &z);  // above Helsinki
        const EcefFix f = ecef_fix_rs41(x, y, z, 0, 0, 0);
        CHECK(std::fabs(f.lat - 60.1699f) < 1e-5f && std::fabs(f.lon - 24.9384f) < 1e-5f && std::fabs(f.alt - 12000.0f) < 0.05f);
        const EcefFix m = ecef_fix_mp3h(x, y, z, 0, 0, 0);
        CHECK(std::fabs(m.lat - 60.1699f) < 1e-5f && std::fabs(m.lon - 24.9384f) < 1e-5f && std::fabs(m.alt - 12000.0f) < 0.05f);
        // 10 m/s to the east and 5 m/s up there, as an ECEF vector
        const double la = f.lat_rad, lo = f.lon_rad, ve = 10, vn = 0, vu = 5;
        const double vx = -ve * std::sin(lo) - vn * std::sin(la) * std::cos(lo) + vu * std::cos(la) * std::cos(lo);
        const double vy = ve * std::cos(lo) - vn * std::sin(la) * std::sin(lo) + vu * std::cos(la) * std::sin(lo);
        const double vz = vn * std::cos(la) + vu * std::sin(la);
        const LocalVelocity v = ecef_velocity_to_local(la, lo, vx, vy, vz);
        CHECK(std::fabs(v.east - 10) < 1e-9 && std::fabs(v.north) < 1e-9 && std::fabs(v.up - 5) < 1e-9);
        CHECK(std::fabs(v.horizontal() - 10) < 1e-9);
        const EcefFix fv = ecef_fix_rs41(x, y, z, vx, vy, vz);
        CHECK(std::fabs(fv.dir - 90.0f) < 1e-3f && std::fabs(fv.hs - 10.0f) < 1e-5f && std::fabs(fv.vs - 5.0f) < 1e-5f);
        // north-west at 20 m/s, sinking 3 m/s: heading 315
        const double ve2 = -20 / std::sqrt(2.0), vn2 = 20 / std::sqrt(2.0), vu2 = -3;
        const EcefFix fw = ecef_fix_mp3h(x, y, z,
                                         -ve2 * std::sin(lo) - vn2 * std::sin(la) * std::cos(lo) + vu2 * std::cos(la) * std::cos(lo),
                                         ve2 * std::cos(lo) - vn2 * std::sin(la) * std::sin(lo) + vu2 * std::cos(la) * std::sin(lo),
                                         vn2 * std::cos(la) + vu2 * std::sin(la));
        CHECK(std::fabs(fw.dir - 315.0f) < 1e-3f && std::fabs(fw.hs - 20.0f) < 1e-5f && std::fabs(fw.vs + 3.0f) < 1e-5f);
    }
    return checks.count - before;
}

static long test_time(Rng &rng)
{
    const long before = checks.count;
    static const uint16_t MON[] = {0, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};

    // GPS week 2400 began on 2026-01-04 00:00:00 GPS time, 18 s ahead of UTC
    CHECK(gps_week_ms_to_unix(2400, 0) == static_cast<uint32_t>(utc_to_unix(2026, 1, 4, 0, 0, 0) - 18));
    CHECK(gps_week_ms_to_unix(2400, 86400000u + 1999u) == static_cast<uint32_t>(utc_to_unix(2026, 1, 5, 0, 0, 1) - 18));
    CHECK(gps_week_s_to_unix(2400, 3600) == static_cast<uint32_t>(utc_to_unix(2026, 1, 4, 1, 0, 0) - 18));
    CHECK(utc_to_unix(1970, 1, 1, 0, 0, 0) == 0 && utc_to_unix(1980, 1, 6, 0, 0, 0) == kGpsEpochUnix);
    CHECK(utc_to_unix(2000, 2, 29, 12, 0, 0) == 951825600 && utc_to_unix(2100, 3, 1, 0, 0, 0) == 4107542400LL);
    CHECK(unix_to_gps_seconds(gps_week_s_to_unix(2400, 5)) == 2400u * 604800u + 5u);

    setenv("TZ", "UTC", 1);
    tzset();
    for (int trial = 0; trial < 20000; trial++) {
        // the old expressions, transcribed with their types (RS41 '|' block, M10; M20)
        {
            uint32_t gpstime = rng.u32();
            uint16_t gpsweek = static_cast<uint16_t>(rng.below(3500));
            uint32_t time = (gpstime / 1000) + 86382 + gpsweek * 604800 + 315878400UL;
            CHECK(gps_week_ms_to_unix(gpsweek, gpstime) == time);
            uint32_t vframe = time - 315964800 + 18;
            CHECK(unix_to_gps_seconds(time) == vframe);
            uint32_t tow = rng.below(1u << 24);
            uint16_t week = gpsweek;
            uint32_t time20 = (tow + week * 604800 + 315964800) - 18;
            CHECK(gps_week_s_to_unix(week, tow) == time20);
        }

        // calendar dates against the C library
        const int y = 1970 + static_cast<int>(rng.below(130)), mo = 1 + static_cast<int>(rng.below(12));
        const int dim[] = {31, (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        const int d = 1 + static_cast<int>(rng.below(static_cast<uint32_t>(dim[mo - 1])));
        const int h = static_cast<int>(rng.below(24)), mi = static_cast<int>(rng.below(60)), s = static_cast<int>(rng.below(60));
        struct tm tmv = {};
        tmv.tm_year = y - 1900;
        tmv.tm_mon = mo - 1;
        tmv.tm_mday = d;
        tmv.tm_hour = h;
        tmv.tm_min = mi;
        tmv.tm_sec = s;
        const int64_t ref = static_cast<int64_t>(timegm(&tmv));
        CHECK(utc_to_unix(y, mo, d, h, mi, s) == ref);

        // RS41 date field against the old rs41date() (mktime, time zone UTC as on the device)
        if (y < 2038) {
            const uint8_t f[7] = {static_cast<uint8_t>(y & 0xFF), static_cast<uint8_t>(y >> 8), static_cast<uint8_t>(mo),
                                  static_cast<uint8_t>(d), static_cast<uint8_t>(h), static_cast<uint8_t>(mi), static_cast<uint8_t>(s)};
            CHECK(rs41_date_to_unix(f) == old_rs41::rs41date(f) - 18);
        }

        // DFM date, transcribed from DFM::decodeDAT(); also months 0 and 13..15, which a
        // damaged frame can contain
        {
            const int m = (trial % 16 == 0) ? static_cast<int>(rng.below(16)) : mo;
            int tt = (y - 1970) * 365 + (y - 1969) / 4;  // days since 1970
            if (m <= 12) { tt += MON[m]; if ((y % 4) == 0 && m > 2) tt++; }
            tt = (tt + d - 1) * (60 * 60 * 24) + h * 3600 + mi * 60;
            CHECK(dfm_date_to_unix(y, m, d, h, mi) == tt);
            if (m == mo && y <= 2037) CHECK(tt == ref - s);  // and it is the right date
        }

        // MP3-H1 time, transcribed from getmp3htime(); date as decimal DDMMYY
        if (y >= 2000 && y <= 2037) {
            uint32_t gpsdate = (trial % 9 == 0) ? 0 : static_cast<uint32_t>(d * 10000 + mo * 100 + (y - 2000));
            const uint32_t date_in = gpsdate;
            uint8_t buf[8] = {0, static_cast<uint8_t>(h), static_cast<uint8_t>(mi), static_cast<uint8_t>(s)};
            const uint32_t gpstime = old_mp3h::getgpstime(buf);
            CHECK(mp3h_seconds_of_day(buf[1], buf[2], buf[3]) == gpstime);
            const uint32_t gpsdatetime = rng.below(86400);
            int tt = 0;
            if (gpsdate) {
                uint16_t year = (gpsdate % 100) + 2000;
                gpsdate /= 100;
                uint8_t month = gpsdate % 100;
                gpsdate /= 100;
                uint8_t day = gpsdate % 100;
                // year-month-day to unix time
                tt = (year - 1970) * 365 + (year - 1969) / 4;  // days since 1970
                if (month <= 12) { tt += MON[month]; if ((year % 4) == 0 && month > 2) tt++; }
                tt = (tt + day - 1) * (60 * 60 * 24);
                if (gpstime < gpsdatetime) tt += 60 * 60 * 24;  // time wrapped since last date tx
            }
            tt += gpstime;
            CHECK(mp3h_time_to_unix(date_in, gpstime, gpsdatetime) == tt);
            if (date_in && gpstime >= gpsdatetime) CHECK(tt == ref);
        }
    }
    return checks.count - before;
}

int main()
{
    Rng rng(0x47454F31);
    const long ng = test_geodesy(rng);
    const long nt = test_time(rng);
    printf("CUFSonde position and time helpers: all %ld checks passed (geodesy: %ld, time: %ld)\n", checks.count, ng, nt);
    printf("  wgs84r against the WGS84 forward formula, -500..40000 m: latitude within %.1e rad, longitude within %.1e rad "
           "(%.2f m at the equator), height within %.1e m\n",
           max_lat_err, max_lon_err, max_lon_err * 6378137.0, max_alt_err);
}
