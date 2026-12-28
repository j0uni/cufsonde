// SPDX-License-Identifier: GPL-3.0-or-later
// RS92 GPS code (cuf/gps: nav_gps_vel, rinex, rs92gps, eph_source) against the old
// nav_gps_vel.cpp and rs92gps.cpp, which are compiled unmodified with stand-in headers and
// linked in, and against a synthetic GPS constellation with a known receiver position.
// Built twice: with the old rs92gps.cpp as it is, and (CUF_OLD_VEL) with a copy whose
// velocity option is switched on.
#include <stdint.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <LittleFS.h>  // stand-in: the "files" the old RINEX reader opens
#include <Sonde.h>     // stand-in: sonde.config.rs92.alt2d of the old code
#undef fprintf         // (the stand-in silences the printing of the old rs92gps.cpp)

// old code, global namespace
#include "nav_gps_vel.h"
#include "rs92gps.h"
void rotZ(double x1, double y1, double z1, double angle, double *x2, double *y2, double *z2);
int rotE(SAT_t sat, double *x, double *y, double *z);
double lorentz(double a[4], double b[4]);
int matrix_invert(double mat[4][4], double inv[4][4]);
int trace_invert(double mat[4][4], double trinv[4]);
double NAV_relVel(LOC_t loc, VEL_t vel);
int NAV_bancroft2(int N, SAT_t sats[], double pos_ecef[3], double *cc);
int NAV_bancroft3(int N, SAT_t sats[], double pos_ecef1[3], double *cc1, double pos_ecef2[3], double *cc2);
void Gps2Date(long GpsWeek, long GpsSeconds, int *Year, int *Month, int *Day);
int crc16(int start, int len);
extern uint8_t frame[240];
extern EPHEM_t *ephs;
extern int ephem;  // old rs92gps.cpp: set once an ephemeris file was read
uint8_t ephstate;  // geteph.h: defined in geteph.cpp, which is not part of this test

#include "cuf/dsp/crc.hpp"
#include "cuf/gps/eph_source.hpp"
#include "cuf/gps/nav_gps_vel.hpp"
#include "cuf/gps/rinex.hpp"
#include "cuf/gps/rs92gps.hpp"
#include "testutil.hpp"

namespace ng = cuf::gps;

static Checks checks;

static_assert(sizeof(EPHEM_t) == sizeof(ng::EPHEM_t) && sizeof(SAT_t) == sizeof(ng::SAT_t));

static const double kPi = 3.14159265358979323846;
static const double kC = 299792458.0;
static const double kOmegaE = 7.2921151467e-05;

static SAT_t to_old(const ng::SAT_t &s)
{
    SAT_t o;
    memcpy(&o, &s, sizeof o);
    return o;
}
static EPHEM_t to_old(const ng::EPHEM_t &e)
{
    EPHEM_t o;
    memcpy(&o, &e, sizeof o);
    return o;
}

static bool same3(const double *a, const double *b) { return same_bits(a[0], b[0]) && same_bits(a[1], b[1]) && same_bits(a[2], b[2]); }

static void geodetic_to_ecef(double lat_deg, double lon_deg, double h, double *p)
{
    const double a = 6378137.0, f = 1.0 / 298.257223563, e2 = f * (2 - f);
    const double lat = lat_deg * kPi / 180, lon = lon_deg * kPi / 180;
    const double N = a / std::sqrt(1 - e2 * std::sin(lat) * std::sin(lat));
    p[0] = (N + h) * std::cos(lat) * std::cos(lon);
    p[1] = (N + h) * std::cos(lat) * std::sin(lon);
    p[2] = (N * (1 - e2) + h) * std::sin(lat);
}

// ---------------------------------------------------------------------------------------
// A plausible GPS constellation: 32 satellites in 6 planes.
static std::vector<ng::EPHEM_t> make_constellation(Rng &rng, double toe, int gpsweek)
{
    std::vector<ng::EPHEM_t> v;
    for (int prn = 1; prn <= 32; prn++) {
        ng::EPHEM_t e = {};
        e.prn = static_cast<uint16_t>(prn);
        e.toe = toe;
        e.toc = toe;
        e.e = rng.real(0.001, 0.02);
        e.sqrta = 5153.65 + rng.real(-0.3, 0.3);
        e.i0 = (55.0 + rng.real(-1.0, 1.0)) * kPi / 180;
        e.Omega0 = ((prn % 6) * 60.0 + rng.real(-2, 2)) * kPi / 180 - kPi;
        e.w = rng.real(-kPi, kPi);
        e.M0 = rng.real(-kPi, kPi);
        e.delta_n = rng.real(3.5e-9, 5.5e-9);
        e.OmegaDot = rng.real(-8.6e-9, -7.6e-9);
        e.idot = rng.real(-5e-10, 5e-10);
        e.cuc = rng.real(-5e-6, 5e-6);
        e.cus = rng.real(-1e-5, 1e-5);
        e.crc = rng.real(150, 350);
        e.crs = rng.real(-100, 100);
        e.cic = rng.real(-2e-7, 2e-7);
        e.cis = rng.real(-2e-7, 2e-7);
        e.af0 = rng.real(-5e-4, 5e-4);
        e.af1 = rng.real(-5e-12, 5e-12);
        e.af2 = 0.0;
        e.tgd = rng.real(-2e-8, 2e-8);
        e.gpsweek = gpsweek;
        e.week = 1;
        e.health = 0;
        v.push_back(e);
    }
    return v;
}

static std::string d19(double v)
{
    char b[32];
    snprintf(b, sizeof b, "%19.12E", v);
    b[15] = 'D';
    return b;
}

// RINEX 2 navigation file text for the given records (in the given order).
static std::string make_rinex(const std::vector<ng::EPHEM_t> &ephs, bool header = true, bool short_last_line = false)
{
    std::string t;
    if (header) {
        t += "     2.10           N: GPS NAV DATA                         RINEX VERSION / TYPE\n";
        t += "CUFSonde test                                               PGM / RUN BY / DATE\n";
        t += "                                                            END OF HEADER\n";
    }
    for (const ng::EPHEM_t &e : ephs) {
        char b[64];
        const int sod = static_cast<int>(e.toe) % 86400;
        snprintf(b, sizeof b, "%2d %02d %2d %2d %2d %2d%5.1f", e.prn, 26, 1, 5, sod / 3600, (sod % 3600) / 60, 0.0);
        t += b;
        t += d19(e.af0) + d19(e.af1) + d19(e.af2) + "\n";
        t += "   " + d19(17.0) + d19(e.crs) + d19(e.delta_n) + d19(e.M0) + "\n";
        t += "   " + d19(e.cuc) + d19(e.e) + d19(e.cus) + d19(e.sqrta) + "\n";
        t += "   " + d19(e.toe) + d19(e.cic) + d19(e.Omega0) + d19(e.cis) + "\n";
        t += "   " + d19(e.i0) + d19(e.crc) + d19(e.w) + d19(e.OmegaDot) + "\n";
        t += "   " + d19(e.idot) + d19(1.0) + d19(e.gpsweek) + d19(0.0) + "\n";
        t += "   " + d19(2.0) + d19(e.health) + d19(e.tgd) + d19(17.0) + "\n";
        if (short_last_line) t += "   " + d19(e.toe - 60) + "\n";
        else t += "   " + d19(e.toe - 60) + d19(4.0) + d19(0.0) + d19(0.0) + "\n";
    }
    return t;
}

// `sane`: false for junk text. There the old reader converts numbers that do not fit into an
// int, and what comes out depends on the compiler; those two fields are then not compared.
static bool eph_equal(const EPHEM_t &o, const ng::EPHEM_t &n, bool sane = true)
{
#ifdef __GLIBC__
    // In text that is not a file, a number can end in a bare "E+". The sscanf() of glibc then
    // reads nothing; those of the ESP32 and macOS, and strtod() in the new reader, take the
    // part before it.
    if (!sane) return o.prn == n.prn && o.week == n.week && memcmp(o.epoch, n.epoch, sizeof o.epoch) == 0;
#endif
    return o.prn == n.prn && o.week == n.week && o.toa == n.toa && memcmp(o.epoch, n.epoch, sizeof o.epoch) == 0 &&
           same_bits(o.toe, n.toe) && same_bits(o.toc, n.toc) && same_bits(o.e, n.e) && same_bits(o.delta_n, n.delta_n) &&
           same_bits(o.delta_i, n.delta_i) && same_bits(o.i0, n.i0) && same_bits(o.OmegaDot, n.OmegaDot) &&
           same_bits(o.sqrta, n.sqrta) && same_bits(o.Omega0, n.Omega0) && same_bits(o.w, n.w) && same_bits(o.M0, n.M0) &&
           same_bits(o.tgd, n.tgd) && same_bits(o.idot, n.idot) && same_bits(o.cuc, n.cuc) && same_bits(o.cus, n.cus) &&
           same_bits(o.crc, n.crc) && same_bits(o.crs, n.crs) && same_bits(o.cic, n.cic) && same_bits(o.cis, n.cis) &&
           same_bits(o.af0, n.af0) && same_bits(o.af1, n.af1) && same_bits(o.af2, n.af2) && (!sane || (o.gpsweek == n.gpsweek && o.health == n.health)) &&
           o.svn == n.svn && o.ura == n.ura && o.conf == n.conf;
}

// Whether the old reader, built with unsigned char as on the ESP32, would spin forever on
// this text: it does when one of its seven "skip the rest of the line" loops starts with
// no line feed left in the file (it compares an unsigned char with EOF). The walk below
// repeats the fixed field widths of the reader: 3+19+3*19, then six lines of 3+4*19, then
// 3+19 and the rest of the line.
static bool old_rinex_reader_hangs(const std::string &text)
{
    size_t pos = text.find("END OF HEADER");
    if (pos == std::string::npos) return false;
    pos = text.find('\n', pos);
    if (pos == std::string::npos) return false;
    pos++;
    if (pos >= text.size()) return false;
    for (;;) {
        for (int line = 0; line < 7; line++) {
            pos += 79;  // every field read needs all its bytes, otherwise the reader stops
            if (pos > text.size()) return false;
            const size_t lf = text.find('\n', pos);
            if (lf == std::string::npos) return true;
            pos = lf + 1;
        }
        pos += 22;
        if (pos > text.size()) return false;
        const size_t lf = text.find('\n', pos);
        if (lf == std::string::npos) return false;
        pos = lf + 1;
        if (pos >= text.size()) return false;
    }
}

// Old reader and new parser on the same text; returns whether a table came out.
static bool rinex_both(const std::string &text, ng::EphemerisTable &table, bool sane = true)
{
    LittleFS.files["/brdc"] = text;
    const EPHEM_t *old = read_RNXpephs("/brdc");
    const bool ok = ng::parse_rinex_nav(text, table);
    CHECK((old != nullptr) == ok);
    if (old) {
        for (int i = 0; i < 34; i++) { CHECK(eph_equal(old[i], table.eph[static_cast<size_t>(i)], sane)); }
    } else {
        for (const ng::EPHEM_t &e : table.eph) CHECK(e.prn == 0);
    }
    return ok;
}

static bool close_rel(double a, double b) { return std::fabs(a - b) <= 2e-12 * std::fabs(b) + 1e-300; }

static long test_rinex(Rng &rng, const std::vector<ng::EPHEM_t> &sats)
{
    const long before = checks.count;
    ng::EphemerisTable table;

    // the file as a server delivers it
    const std::string text = make_rinex(sats);
    CHECK(rinex_both(text, table));
    for (const ng::EPHEM_t &e : sats) {  // and the values are the ones written
        const ng::EPHEM_t &g = table.eph[e.prn];
        CHECK(g.prn == e.prn && g.week == 1 && g.gpsweek == e.gpsweek && g.health == e.health);
        CHECK(close_rel(g.toe, e.toe) && g.toc == g.toe && close_rel(g.e, e.e) && close_rel(g.sqrta, e.sqrta));
        CHECK(close_rel(g.i0, e.i0) && close_rel(g.Omega0, e.Omega0) && close_rel(g.w, e.w) && close_rel(g.M0, e.M0));
        CHECK(close_rel(g.delta_n, e.delta_n) && close_rel(g.OmegaDot, e.OmegaDot) && close_rel(g.idot, e.idot));
        CHECK(close_rel(g.cuc, e.cuc) && close_rel(g.cus, e.cus) && close_rel(g.crc, e.crc) && close_rel(g.crs, e.crs));
        CHECK(close_rel(g.cic, e.cic) && close_rel(g.cis, e.cis) && close_rel(g.af0, e.af0) && close_rel(g.af1, e.af1));
        CHECK(g.af2 == 0.0 && close_rel(g.tgd, e.tgd));
        CHECK(strncmp(g.epoch, "2026", 4) == 0 && strlen(g.epoch) == 16);
    }
    CHECK(table.eph[0].prn == 0 && table.eph[33].prn == 0);

    // short last line (spare fields missing), as some files have it
    CHECK(rinex_both(make_rinex(sats, true, true), table));
    CHECK(table.eph[32].prn == 32);

    // several records per satellite: the last one in the file wins
    {
        std::vector<ng::EPHEM_t> many = sats;
        for (int i = 0; i < 40; i++) {
            ng::EPHEM_t e = sats[rng.below(32)];
            e.toe += 7200;
            e.M0 += 0.1 * (i + 1);
            many.push_back(e);
        }
        CHECK(rinex_both(make_rinex(many), table));
        for (int prn = 1; prn <= 32; prn++) {
            const ng::EPHEM_t *last = nullptr;
            for (const ng::EPHEM_t &e : many)
                if (e.prn == prn) last = &e;
            CHECK(close_rel(table.eph[static_cast<size_t>(prn)].M0, last->M0));
        }
    }

    // satellites missing, numbers above 32, a record with a blank number
    {
        std::vector<ng::EPHEM_t> some;
        for (const ng::EPHEM_t &e : sats)
            if (e.prn % 5 != 0) some.push_back(e);
        ng::EPHEM_t odd = sats[3];
        odd.prn = 33;
        some.push_back(odd);
        odd.prn = 77;
        some.push_back(odd);
        std::string t = make_rinex(some);
        CHECK(rinex_both(t, table));
        CHECK(table.eph[5].prn == 0 && table.eph[4].prn == 4 && table.eph[33].prn == 0);
        const size_t rec = t.find("END OF HEADER") + 14 + 80 * 8 * 2;  // third record
        t[rec] = ' ';
        t[rec + 1] = ' ';  // no number: the previous one is used again
        CHECK(rinex_both(t, table));
    }

    // exponent written with E or e, a field that is not a number (the previous value stays)
    {
        std::string t = text;
        const size_t data = t.find("END OF HEADER") + 14;
        t[data + 3 + 19 + 15] = 'E';
        t[data + 3 + 19 + 19 + 15] = 'e';
        t.replace(data + 80 + 3 + 19, 19, "                   ");
        t.replace(data + 160 + 3, 19, "        xyz        ");
        CHECK(rinex_both(t, table));
        CHECK(table.eph[1].prn == 1);
    }

    // no header end, header only, empty: no table
    CHECK(!rinex_both(make_rinex(sats, false), table));
    CHECK(!rinex_both(text.substr(0, text.find("END OF HEADER") + 14), table));
    CHECK(!rinex_both("", table));
    CHECK(!rinex_both("\n\n", table));

    // cut off anywhere (a download that stopped). The old reader, built with unsigned char
    // as on the ESP32, does not return when the file ends at the end of the last numeric
    // field of one of the first seven lines of a record, i.e. just before the line feed; the
    // old code is not run for those lengths.
    const size_t data = text.find("END OF HEADER") + 14;
    long hang_cases = 0;
    for (int i = 0; i < 3000; i++) {
        const size_t cut = data + rng.below(static_cast<uint32_t>(text.size() - data));
        const size_t in_rec = (cut - data) % 640;
        const std::string part = text.substr(0, cut);
        CHECK(old_rinex_reader_hangs(part) == (in_rec % 80 == 79 && in_rec / 80 < 7));
        if (old_rinex_reader_hangs(part)) {
            hang_cases++;
            CHECK(ng::parse_rinex_nav(part, table));  // the new parser returns with the records before the cut
            const size_t complete = (cut - data) / 640;
            for (size_t k = 0; k < sats.size(); k++) CHECK((table.eph[sats[k].prn].prn != 0) == (k < complete));
            continue;
        }
        rinex_both(part, table);
    }
    CHECK(hang_cases > 0);

    // not a RINEX file at all
    long junk_hang_cases = 0;
    for (int i = 0; i < 300; i++) {
        std::string junk = "x END OF HEADER\n";
        const int n = static_cast<int>(rng.below(2000));
        for (int k = 0; k < n; k++) junk.push_back(" 0123456789.-+DE\n"[rng.below(17)]);
        junk.push_back('\n');
        if (old_rinex_reader_hangs(junk)) {  // the new parser must still return
            junk_hang_cases++;
            CHECK(ng::parse_rinex_nav(junk, table));
            continue;
        }
        rinex_both(junk, table, false);
    }
    CHECK(junk_hang_cases > 0);

    // ephemeris source helpers (geteph.cpp)
    char path[64];
    ng::eph_format_path(path, sizeof path, "gnss/data/daily/$Y/$D/$yn/brdc$D0.$yn.gz", 2026, 5, 26);
    CHECK(strcmp(path, "gnss/data/daily/2026/005/26n/brdc0050.26n.gz") == 0);
    ng::eph_format_path(path, 10, "$Y$Y$Y", 2026, 5, 26);
    CHECK(strcmp(path, "202620262") == 0);
    ng::eph_format_path(path, sizeof path, "a$xb$", 2026, 5, 26);
    CHECK(strcmp(path, "a$xb$") == 0);
    char now[12], stored[12];
    ng::eph_time_stamp(now, 2026, 361, 14);
    CHECK(strcmp(now, "202636114") == 0);
    ng::eph_time_stamp(stored, 2026, 361, 13);
    CHECK(!ng::eph_is_current(now, stored) && ng::eph_is_current(now, now) && ng::eph_is_current(stored, now));
    CHECK(!ng::eph_is_current(now, "2026361") && !ng::eph_is_current(now, ""));
    const uint8_t gz1[] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3, 0xAA};
    const uint8_t gz2[] = {0x1f, 0x8b, 8, 0x08, 0, 0, 0, 0, 0, 3, 'b', 'r', 'd', 'c', 0, 0xAA};
    const uint8_t gz3[] = {0x1f, 0x8b, 8, 0x18, 0, 0, 0, 0, 0, 3, 'b', 0, 'c', 'o', 0, 0xAA};
    const uint8_t gz4[] = {0x1f, 0x8b, 8, 0x08, 0, 0, 0, 0, 0, 3, 'b', 'r'};
    bool odd = true;
    CHECK(ng::gzip_header_length(gz1, &odd) == 10 && !odd);
    CHECK(ng::gzip_header_length(gz2) == 15 && ng::gzip_header_length(gz3) == 15 && ng::gzip_header_length(gz4) == 0);
    CHECK(ng::gzip_header_length({gz1, 9}) == 0);
    return checks.count - before;
}

// ---------------------------------------------------------------------------------------
static double max_e2e_lat = 0, max_e2e_alt = 0;

static long test_ecef2elli(Rng &rng)
{
    const long before = checks.count;
    for (int i = 0; i < 30000; i++) {
        double p[3], lat = 0, lon = 0, h = 0;
        if (i % 3 == 0) {
            p[0] = rng.real(-3e7, 3e7);
            p[1] = rng.real(-3e7, 3e7);
            p[2] = rng.real(-3e7, 3e7);
        } else {
            lat = rng.real(-89.99, 89.99);
            lon = rng.real(-180, 180);
            h = rng.real(-500, 40000);
            geodetic_to_ecef(lat, lon, h, p);
        }
        double a[3] = {1, 2, 3}, b[3] = {4, 5, 6};
        ecef2elli(p[0], p[1], p[2], &a[0], &a[1], &a[2]);
        ng::ecef2elli(p[0], p[1], p[2], &b[0], &b[1], &b[2]);
        CHECK(same3(a, b));
        if (i % 3 != 0) {
            if (std::fabs(b[0] - lat) > max_e2e_lat) max_e2e_lat = std::fabs(b[0] - lat);
            if (std::fabs(b[2] - h) > max_e2e_alt) max_e2e_alt = std::fabs(b[2] - h);
            CHECK(std::fabs(b[0] - lat) < 1e-9 && std::fabs(b[1] - lon) < 1e-9 && std::fabs(b[2] - h) < 1e-3);
        }
    }
    double la, lo, al;
    ng::ecef2elli(6378137.0, 0, 0, &la, &lo, &al);
    CHECK(la == 0.0 && lo == 0.0 && std::fabs(al) < 1e-8);
    ng::ecef2elli(0, 0, 6356752.31424518, &la, &lo, &al);
    CHECK(std::fabs(la - 90.0) < 1e-9);  // (the height formula p/cos(lat) - R is not usable on the axis)
    return checks.count - before;
}

static long test_small(Rng &rng)
{
    const long before = checks.count;
    for (int i = 0; i < 5000; i++) {
        double m[4][4], mo[4][4], io[4][4] = {}, in[4][4] = {}, to[4] = {}, tn[4] = {};
        for (auto &r : m)
            for (double &x : r) x = rng.real(-10, 10);
        if (i % 50 == 0)
            for (int k = 0; k < 4; k++) m[3][k] = m[0][k];  // singular
        memcpy(mo, m, sizeof m);
        const int ro = matrix_invert(mo, io), rn = ng::matrix_invert(m, in);
        CHECK(ro == rn);
        if (rn == 0) {
            CHECK(memcmp(io, in, sizeof io) == 0);
            // it is an inverse
            double big = 0;
            for (auto &r : in)
                for (double x : r) big = std::fabs(x) > big ? std::fabs(x) : big;
            for (int r = 0; r < 4; r++)
                for (int c = 0; c < 4; c++) {
                    double sum = 0;
                    for (int k = 0; k < 4; k++) sum += m[r][k] * in[k][c];
                    CHECK(std::fabs(sum - (r == c ? 1.0 : 0.0)) < 1e-10 * (1 + big * 40));
                }
        }
        const int so = trace_invert(mo, to), sn = ng::trace_invert(m, tn);
        CHECK(so == sn);
        if (sn == 0) CHECK(memcmp(to, tn, sizeof to) == 0);

        double a[4], b[4];
        for (double &x : a) x = rng.real(-1e7, 1e7);
        for (double &x : b) x = rng.real(-1e7, 1e7);
        CHECK(same_bits(lorentz(a, b), ng::lorentz(a, b)));
        CHECK(same_bits(dist(a[0], a[1], a[2], b[0], b[1], b[2]), ng::dist(a[0], a[1], a[2], b[0], b[1], b[2])));
        double ro3[3], rn3[3];
        rotZ(a[0], a[1], a[2], b[3] * 1e-9, &ro3[0], &ro3[1], &ro3[2]);
        ng::rotZ(a[0], a[1], a[2], b[3] * 1e-9, &rn3[0], &rn3[1], &rn3[2]);
        CHECK(same3(ro3, rn3));
        LOC_t lo = {a[0], a[1], a[2]};
        VEL_t vo = {b[0], b[1], b[2], a[3] * 1e-4, b[3] * 1e-4, 77.0};
        ng::LOC_t ln = {a[0], a[1], a[2]};
        ng::VEL_t vn = {b[0], b[1], b[2], a[3] * 1e-4, b[3] * 1e-4, 77.0};
        CHECK(same_bits(NAV_relVel(lo, vo), ng::NAV_relVel(ln, vn)));

        long week = static_cast<long>(rng.below(4000)), sec = static_cast<long>(rng.below(700000));
        int yo, mo2, dyo, yn, mn, dn;
        Gps2Date(week, sec, &yo, &mo2, &dyo);
        ng::Gps2Date(week, sec, &yn, &mn, &dn);
        CHECK(yo == yn && mo2 == mn && dyo == dn);
    }
    int y, m, d;
    ng::Gps2Date(2400, 0, &y, &m, &d);
    CHECK(y == 2026 && m == 1 && d == 4);
    ng::Gps2Date(0, 0, &y, &m, &d);
    CHECK(y == 1980 && m == 1 && d == 6);
    ng::Gps2Date(2400, 6 * 86400 + 86399, &y, &m, &d);
    CHECK(y == 2026 && m == 1 && d == 10);
    return checks.count - before;
}

// ---------------------------------------------------------------------------------------
static long test_satellites(Rng &rng, const ng::EphemerisTable &table)
{
    const long before = checks.count;
    for (int i = 0; i < 4000; i++) {
        const ng::EPHEM_t &e = table.eph[1 + rng.below(32)];
        const unsigned short week = static_cast<unsigned short>(rng.below(3));
        const double t = rng.real(0, 604800);
        double co = 0, xo[3], cn = 0, xn[3];
        GPS_SatellitePosition_Ephem(week, t, to_old(e), &co, &xo[0], &xo[1], &xo[2]);
        ng::GPS_SatellitePosition_Ephem(week, t, e, &cn, &xn[0], &xn[1], &xn[2]);
        CHECK(same_bits(co, cn) && same3(xo, xn));
        double c2o = 0, d2o = 0, x2o[3], v2o[3], c2n = 0, d2n = 0, x2n[3], v2n[3];
        GPS_SatellitePositionVelocity_Ephem(week, t, to_old(e), &c2o, &d2o, &x2o[0], &x2o[1], &x2o[2], &v2o[0], &v2o[1], &v2o[2]);
        ng::GPS_SatellitePositionVelocity_Ephem(week, t, e, &c2n, &d2n, &x2n[0], &x2n[1], &x2n[2], &v2n[0], &v2n[1], &v2n[2]);
        CHECK(same_bits(c2o, c2n) && same_bits(d2o, d2n) && same3(x2o, x2n) && same3(v2o, v2n));
        CHECK(same_bits(cn, c2n) && same3(xn, x2n));  // both variants give the same position
        double clk_o = 0, clk_n = 0;
        GPS_SatelliteClockCorrection(week, t, e.week, e.toe, e.toc, e.af0, e.af1, e.af2, e.e, e.sqrta, e.delta_n, e.M0, e.tgd, &clk_o);
        ng::GPS_SatelliteClockCorrection(week, t, e.week, e.toe, e.toc, e.af0, e.af1, e.af2, e.e, e.sqrta, e.delta_n, e.M0, e.tgd, &clk_n);
        CHECK(same_bits(clk_o, clk_n));

        if (week == 1 && std::fabs(t - e.toe) < 4 * 3600) {  // within the validity of the ephemeris
            // a GPS orbit: about 26560 km from the Earth's centre, about 3.9 km/s inertial
            const double r = std::sqrt(xn[0] * xn[0] + xn[1] * xn[1] + xn[2] * xn[2]);
            CHECK(r > 25.9e6 && r < 27.2e6);
            // the velocity is the derivative of the position (central difference over 1 s)
            double ca, cb, pa[3], pb[3];
            ng::GPS_SatellitePosition_Ephem(week, t - 0.5, e, &ca, &pa[0], &pa[1], &pa[2]);
            ng::GPS_SatellitePosition_Ephem(week, t + 0.5, e, &cb, &pb[0], &pb[1], &pb[2]);
            for (int k = 0; k < 3; k++) CHECK(std::fabs((pb[k] - pa[k]) - v2n[k]) < 5e-3);
            // clock correction in metres: af0 dominates
            CHECK(std::fabs(cn - (e.af0 - e.tgd) * kC) < 60.0);
        }
    }
    return checks.count - before;
}

// A receiver somewhere, and what it would measure.
struct Scene {
    double lat, lon, alt;  // degrees, m
    double rx[3];
    double vel[3];         // ECEF m/s
    double vH, vD, vU;
    double t;              // GPS time of week [s], whole milliseconds
    int week;              // week number the solver uses with the ephemeris (1 - rollover)
    double bias;           // receiver clock [m]
    double drift;          // receiver clock rate [m/s]
    std::vector<ng::SAT_t> sats;  // visible satellites with pseudorange and pseudorate
};

static Scene make_scene(Rng &rng, const ng::EphemerisTable &table, double t_lo, double t_hi, bool with_velocity)
{
    Scene sc;
    for (;;) {
        sc.sats.clear();
        sc.lat = rng.real(-80, 80);
        sc.lon = rng.real(-180, 180);
        sc.alt = rng.real(0, 35000);
        geodetic_to_ecef(sc.lat, sc.lon, sc.alt, sc.rx);
        sc.t = std::floor(rng.real(t_lo, t_hi) * 1000.0) / 1000.0;
        sc.bias = rng.real(-3e5, 3e5);
        sc.drift = rng.real(-50, 50);
        const double la = sc.lat * kPi / 180, lo = sc.lon * kPi / 180;
        sc.vH = rng.real(0, 80);
        sc.vD = rng.real(0, 360);
        sc.vU = rng.real(-15, 8);
        const double vn = sc.vH * std::cos(sc.vD * kPi / 180), ve = sc.vH * std::sin(sc.vD * kPi / 180), vu = sc.vU;
        sc.vel[0] = -ve * std::sin(lo) - vn * std::sin(la) * std::cos(lo) + vu * std::cos(la) * std::cos(lo);
        sc.vel[1] = ve * std::cos(lo) - vn * std::sin(la) * std::sin(lo) + vu * std::cos(la) * std::sin(lo);
        sc.vel[2] = vn * std::cos(la) + vu * std::sin(la);
        const double up[3] = {std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la)};
        for (int prn = 1; prn <= 32; prn++) {
            const ng::EPHEM_t &e = table.eph[static_cast<size_t>(prn)];
            int rollover = 0;  // as calc_satpos_rnx2()
            if (sc.t - e.toe > 604800 / 2) rollover = +1;
            else if (sc.t - e.toe < -604800 / 2) rollover = -1;
            sc.week = e.week - rollover;
            ng::SAT_t s = {};
            double cc = 0, cd = 0;
            if (with_velocity)
                ng::GPS_SatellitePositionVelocity_Ephem(static_cast<unsigned short>(sc.week), sc.t, e, &cc, &cd, &s.X, &s.Y, &s.Z, &s.vX, &s.vY, &s.vZ);
            else
                ng::GPS_SatellitePosition_Ephem(static_cast<unsigned short>(sc.week), sc.t, e, &cc, &s.X, &s.Y, &s.Z);
            const double d[3] = {s.X - sc.rx[0], s.Y - sc.rx[1], s.Z - sc.rx[2]};
            const double dn = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if ((d[0] * up[0] + d[1] * up[1] + d[2] * up[2]) / dn < std::sin(10 * kPi / 180)) continue;  // below 10 degrees
            // signal travel: the satellite as seen in the Earth frame of the reception time
            double r[3];
            ng::rotZ(s.X, s.Y, s.Z, kOmegaE * (dn / kC), &r[0], &r[1], &r[2]);
            const double rho = ng::dist(r[0], r[1], r[2], sc.rx[0], sc.rx[1], sc.rx[2]);
            s.clock_corr = cc;
            s.clock_drift = cd;
            s.pseudorange = rho + sc.bias - cc;
            s.PR = rho;
            s.pseudorate = ((s.vX - sc.vel[0]) * d[0] + (s.vY - sc.vel[1]) * d[1] + (s.vZ - sc.vel[2]) * d[2]) / dn + sc.drift;
            s.prn = prn;
            sc.sats.push_back(s);
        }
        // at most 12 as in an RS92 frame, in random order
        for (size_t i = sc.sats.size(); i > 1; i--) std::swap(sc.sats[i - 1], sc.sats[rng.below(static_cast<uint32_t>(i))]);
        if (sc.sats.size() > 12) sc.sats.resize(12);
        if (sc.sats.size() >= 6) return sc;
    }
}

static double err3(const double *a, const double *b) { return ng::dist(a[0], a[1], a[2], b[0], b[1], b[2]); }

static double max_closed = 0, max_bancroft = 0, max_linp = 0, max_linv = 0;

static long test_solvers(Rng &rng, const ng::EphemerisTable &table)
{
    const long before = checks.count;
    for (int trial = 0; trial < 1500; trial++) {
        const Scene sc = make_scene(rng, table, 300000, 310000, true);
        const int N = static_cast<int>(sc.sats.size());
        ng::SAT_t sn[12];
        SAT_t so[12];
        for (int i = 0; i < N; i++) {
            sn[i] = sc.sats[static_cast<size_t>(i)];
            so[i] = to_old(sn[i]);
        }
        double truth[3] = {sc.rx[0], sc.rx[1], sc.rx[2]};

        // geometry
        double dop_o[4] = {}, dop_n[4] = {};
        const int rdo = calc_DOPn(N, so, truth, dop_o), rdn = ng::calc_DOPn(N, sn, truth, dop_n);
        CHECK(rdo == rdn && rdn == 0 && memcmp(dop_o, dop_n, sizeof dop_o) == 0);
        const double gdop = std::sqrt(dop_n[0] + dop_n[1] + dop_n[2] + dop_n[3]);
        CHECK(dop_n[0] > 0 && dop_n[1] > 0 && dop_n[2] > 0 && dop_n[3] > 0 && gdop > 1.0);
        CHECK(ng::calc_DOPn(13, sn, truth, dop_n) == -1);

        // all satellites: Bancroft, then linear corrections
        for (int n = N; n >= 4; n -= (n > 5 ? 3 : 1)) {
            double po[3] = {}, pn[3] = {}, cco = 0, ccn = 0;
            const int ro = NAV_bancroft1(n, so, po, &cco), rn = ng::NAV_bancroft1(n, sn, pn, &ccn);
            CHECK(ro == rn);
            if (rn == 0) CHECK(same3(po, pn) && same_bits(cco, ccn));
            double p2o[3] = {}, p2n[3] = {}, c2o = 0, c2n = 0;
            const int r2o = NAV_bancroft2(n, so, p2o, &c2o), r2n = ng::NAV_bancroft2(n, sn, p2n, &c2n);
            CHECK(r2o == r2n);
            if (r2n == 0) CHECK(same3(p2o, p2n) && same_bits(c2o, c2n));
            double a1o[3] = {}, a2o[3] = {}, a1n[3] = {}, a2n[3] = {}, e1o = 0, e2o = 0, e1n = 0, e2n = 0;
            const int r3o = NAV_bancroft3(n, so, a1o, &e1o, a2o, &e2o), r3n = ng::NAV_bancroft3(n, sn, a1n, &e1n, a2n, &e2n);
            CHECK(r3o == r3n);
            if (r3n == 0) CHECK(same3(a1o, a1n) && same3(a2o, a2n) && same_bits(e1o, e1n) && same_bits(e2o, e2n));

            if (rn != 0 || n != N || gdop > 8) continue;
            const double e0 = err3(pn, truth);
            if (e0 > max_bancroft) max_bancroft = e0;
            CHECK(e0 < 300.0);  // fixed 72 ms travel time in the Earth rotation term
            double dt = ccn;
            for (int it = 0; it < 4; it++) {
                double dpo[3], dpn[3], co = 0, cn = 0;
                const int lo = NAV_LinP(n, so, pn, dt, dpo, &co), ln = ng::NAV_LinP(n, sn, pn, dt, dpn, &cn);
                CHECK(lo == ln && ln == 0 && same3(dpo, dpn) && same_bits(co, cn));
                for (int k = 0; k < 3; k++) pn[k] += dpn[k];
                dt += cn;
            }
            const double e1 = err3(pn, truth);
            if (e1 > max_linp) max_linp = e1;
            CHECK(e1 < 1e-3);                        // converges to the receiver position ...
            CHECK(std::fabs(dt + sc.bias) < 1e-3);  // ... and to the clock offset (dt is its negative)

            // velocity from the range rates, two steps as get_GPSkoord() does
            double vo[3] = {0, 0, 0}, vn[3] = {0, 0, 0}, dvo[3], dvn[3], cvo = 0, cvn = 0;
            int ao = NAV_LinV(n, so, truth, vo, 0.0, dvo, &cvo), an = ng::NAV_LinV(n, sn, truth, vn, 0.0, dvn, &cvn);
            CHECK(ao == an && an == 0 && same3(dvo, dvn) && same_bits(cvo, cvn));
            for (int k = 0; k < 3; k++) { vo[k] += dvo[k]; vn[k] += dvn[k]; }
            ao = NAV_LinV(n, so, truth, vo, cvo, dvo, &cvo);
            an = ng::NAV_LinV(n, sn, truth, vn, cvn, dvn, &cvn);
            CHECK(ao == an && an == 0 && same3(dvo, dvn) && same_bits(cvo, cvn));
            for (int k = 0; k < 3; k++) vn[k] += dvn[k];
            const double ev = err3(vn, sc.vel);
            if (ev > max_linv) max_linv = ev;
            CHECK(ev < 0.5);
        }
        CHECK(ng::NAV_bancroft1(3, sn, truth, &dop_n[0]) == -1 && ng::NAV_bancroft1(13, sn, truth, &dop_n[0]) == -1);
        CHECK(ng::NAV_LinP(3, sn, truth, 0, dop_n, &dop_n[3]) == -1 && ng::NAV_LinP(13, sn, truth, 0, dop_n, &dop_n[3]) == -1);

        // four satellites: closed form, as the RS92 code uses it
        for (int rep = 0; rep < 6; rep++) {
            ng::SAT_t an[4];
            SAT_t ao[4];
            int idx[4];
            for (int k = 0; k < 4; k++) {
                bool dup;
                do {
                    idx[k] = static_cast<int>(rng.below(static_cast<uint32_t>(N)));
                    dup = false;
                    for (int q = 0; q < k; q++) dup |= idx[q] == idx[k];
                } while (dup);
                an[k] = sn[idx[k]];
                ao[k] = so[idx[k]];
            }
            double lo[4] = {}, ln[4] = {}, po[3] = {}, pn[3] = {};
            const int ro = NAV_ClosedFormSolution_FromPseudorange(ao, &lo[0], &lo[1], &lo[2], &lo[3], po);
            const int rn = ng::NAV_ClosedFormSolution_FromPseudorange(an, &ln[0], &ln[1], &ln[2], &ln[3], pn);
            CHECK(ro == rn);
            if (rn != -1) CHECK(memcmp(lo, ln, sizeof lo) == 0 && same3(po, pn));
            double xo[3], xn[3];
            rotE(ao[0], &xo[0], &xo[1], &xo[2]);
            ng::rotE(an[0], &xn[0], &xn[1], &xn[2]);
            CHECK(same3(xo, xn));
            double d4[4] = {};
            if (rn == 0 && ng::calc_DOPn(4, an, truth, d4) == 0 && std::sqrt(d4[0] + d4[1] + d4[2] + d4[3]) < 6) {
                const double e0 = err3(pn, truth);
                if (e0 > max_closed) max_closed = e0;
                CHECK(e0 < 300.0);
                double dt = ln[3];
                for (int it = 0; it < 4; it++) {
                    double dp[3], c = 0;
                    CHECK(ng::NAV_LinP(4, an, pn, dt, dp, &c) == 0);
                    for (int k = 0; k < 3; k++) pn[k] += dp[k];
                    dt += c;
                }
                CHECK(err3(pn, truth) < 1e-3);
            }
        }
    }
    return checks.count - before;
}

// ---------------------------------------------------------------------------------------
// RS92 frames
static const double kDf = 299792.458 / 1023.0 / 1024.0;
static const double kDl = 1575.42 / 1.023 / 4.0;

static void put_crc(uint8_t *f, int start, int len)
{
    const uint16_t crc = cuf::dsp::crc16_ccitt_false({f + start, static_cast<size_t>(len)});
    f[start + len] = crc & 0xFF;
    f[start + len + 1] = crc >> 8;
}

// The frame an RS92 would send in this scene with the first `nsat` satellites.
static void make_frame(Rng &rng, const Scene &sc, int nsat, int frnr, const char *id, uint8_t *f)
{
    memset(f, 0, 240);
    for (int i = 0; i < 5; i++) f[i] = 0x2A;
    f[5] = 0x10;
    f[6] = 0x65;
    f[7] = 0x10;
    f[8] = frnr & 0xFF;
    f[9] = frnr >> 8;
    memcpy(f + 0x0C, id, 8);
    f[0x17] = static_cast<uint8_t>(frnr % 32);         // calibration frame counter
    f[0x1A] = 0x2C;                                     // 400000 + 10*300 kHz
    f[0x1B] = 0x01;
    put_crc(f, 8, 32);
    f[0x46] = 0x67;
    f[0x47] = 0x3D;
    const uint32_t tow = static_cast<uint32_t>(std::lround(sc.t * 1000.0));
    for (int i = 0; i < 4; i++) f[0x48 + i] = static_cast<uint8_t>(tow >> (8 * i));

    // slots: the satellites in random slots, the rest empty
    int slot_of[12];
    for (int i = 0; i < 12; i++) slot_of[i] = i;
    for (int i = 12; i > 1; i--) std::swap(slot_of[i - 1], slot_of[rng.below(static_cast<uint32_t>(i))]);
    double prmin = 1e300;
    for (int i = 0; i < nsat; i++) {
        const ng::SAT_t &s = sc.sats[static_cast<size_t>(i)];
        if (s.pseudorange < prmin) prmin = s.pseudorange;
    }
    uint16_t words[4] = {0, 0, 0, 0};
    for (int i = 0; i < nsat; i++) {
        const ng::SAT_t &s = sc.sats[static_cast<size_t>(i)];
        int slot = slot_of[i];
        if (s.prn == 32) {  // 5 bits cannot hold 32: it goes to a third column, with the overflow bit
            for (int k = 0; k < 12; k++)
                if (slot_of[k] % 3 == 2 && (k >= nsat || k == i)) { std::swap(slot_of[k], slot_of[i]); break; }
            slot = slot_of[i];
            if (slot % 3 != 2) {  // no free third column: swap with the satellite that has one
                for (int k = 0; k < nsat; k++)
                    if (slot_of[k] % 3 == 2) { std::swap(slot_of[k], slot_of[i]); break; }
                slot = slot_of[i];
            }
        }
    }
    for (int i = 0; i < nsat; i++) {
        const ng::SAT_t &s = sc.sats[static_cast<size_t>(i)];
        const int slot = slot_of[i];
        if (s.prn == 32) words[slot / 3] |= 0x8000;
        else words[slot / 3] |= static_cast<uint16_t>(s.prn << (5 * (slot % 3)));
        f[0x56 + slot] = 0x5F;
        // pseudorange = -chips*df, up to an offset common to all satellites
        const int32_t chips = static_cast<int32_t>(std::lround(-(s.pseudorange - prmin + 1000.0) / kDf));
        const uint32_t cb = static_cast<uint32_t>(chips);
        for (int k = 0; k < 4; k++) f[0x62 + 8 * slot + k] = static_cast<uint8_t>(cb >> (8 * k));
        // pseudorate = -deltachips*df/dl, 24 bit unsigned: a common offset keeps it positive
        const uint32_t dc = static_cast<uint32_t>(std::lround(-(s.pseudorate - 6000.0) * kDl / kDf));
        for (int k = 0; k < 3; k++) f[0x62 + 8 * slot + 4 + k] = static_cast<uint8_t>(dc >> (8 * k));
    }
    for (int i = 0; i < 4; i++) {
        f[0x4E + 2 * i] = words[i] & 0xFF;
        f[0x4E + 2 * i + 1] = words[i] >> 8;
    }
    put_crc(f, 0x48, 122);
}

static bool gpx_equal(const gpx_t &o, const ng::Rs92Gpx &n, bool position, bool velocity)
{
    bool ok = o.frnr == n.frnr && memcmp(o.id, n.id, sizeof o.id) == 0 && o.week == n.week && o.gpssec == n.gpssec &&
              o.wday == n.wday && o.std == n.std && o.min == n.min && same_bits(o.sek, n.sek) && o.k == n.k && o.freq == n.freq;
    if (position)
        ok = ok && same_bits(o.lat, n.lat) && same_bits(o.lon, n.lon) && same_bits(o.alt, n.alt) && same_bits(o.dop, n.dop) &&
             same_bits(o.diter, n.diter) && memcmp(o.sats, n.sats, sizeof o.sats) == 0;
    if (velocity) ok = ok && same_bits(o.vH, n.vH) && same_bits(o.vD, n.vD) && same_bits(o.vU, n.vU);
    return ok;
}

static double max_fix_h = 0, max_fix_v = 0, max_fix_vel = 0, max_2d = 0;
static long n_fix = 0, n_2d = 0, n_garbage_pos = 0, n_no_combination = 0;

static long test_rs92(Rng &rng, const std::string &rinex, double t_lo, double t_hi, int expect_week)
{
    const long before = checks.count;
#ifdef CUF_OLD_VEL
    const bool velocity = true;
#else
    const bool velocity = false;
#endif
    ng::EphemerisTable table;
    CHECK(ng::parse_rinex_nav(rinex, table));
    LittleFS.files["/brdc"] = rinex;

    ng::Rs92Gps solver;
    if (velocity) solver.set_velocity(ng::Rs92Velocity::Doppler);

    // without ephemerides: identity and time only (the old globals are put back to their
    // start state, as this function runs once per ephemeris file)
    {
        ephem = 0;
        gpx = gpx_t{};
        const Scene sc = make_scene(rng, table, t_lo, t_hi, velocity);
        uint8_t f[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 4711, "K1234567", f);
        print_frame(f, 240);
        const ng::Rs92Gps::Result r = solver.process_frame(f, 0);
        CHECK(r.err == 0 && r.k == 0 && r.n == 0 && !r.position());
        CHECK(gpx_equal(gpx, solver.gpx(), true, true));
        CHECK(solver.gpx().frnr == 4711 && strcmp(solver.gpx().id, "K1234567") == 0);
    }

    get_eph("/brdc");  // old: reads the file through the stand-in LittleFS
    CHECK(ephs != nullptr);
    solver.set_ephemeris(&table);
    CHECK(solver.has_ephemeris());

    for (int trial = 0; trial < 700; trial++) {
        const Scene sc = make_scene(rng, table, t_lo, t_hi, velocity);
        const int all = static_cast<int>(sc.sats.size());
        uint8_t f[240];
        const int kind = trial % 10;
        int nsat = all;
        if (kind == 6) nsat = 4 + static_cast<int>(rng.below(static_cast<uint32_t>(all - 3)));
        if (kind == 7) nsat = 3;
        if (kind == 8) nsat = static_cast<int>(rng.below(3));
        const int frnr = 1000 + trial;
        make_frame(rng, sc, nsat, frnr, "K1234567", f);
        if (kind == 9) {  // anything in the frame; half of them with a readable id
            for (int i = 6; i < 240; i++) f[i] = rng.u8();
            if (trial % 20 == 9) memcpy(f + 0x0C, "N7654321", 8);
        }
        if (kind == 5) f[0x0C + rng.below(8)] = 0x07;  // id not printable: the frame is not used

        const int alt2d = static_cast<int>(sc.alt);
        sonde.config.rs92.alt2d = alt2d;
        print_frame(f, 240);
        const ng::Rs92Gps::Result r = solver.process_frame(f, alt2d);
        const ng::Rs92Gpx &g = solver.gpx();

        // The old three-satellite fix reads an uninitialised clock correction (Sat_A[3]),
        // so its position cannot be compared; the old record is brought in line afterwards.
        const bool pos_comparable = !(r.err == 0 && r.k == 3);
        CHECK(gpx_equal(gpx, g, pos_comparable, velocity));
        if (!pos_comparable) {
            gpx.lat = g.lat;
            gpx.lon = g.lon;
            gpx.alt = g.alt;
            gpx.dop = g.dop;
        }

        // block CRC of the new code against the old crc16() on the same frame
        const int crc_frame = frame[72 + 122] | (frame[72 + 122 + 1] << 8);
        CHECK(cuf::dsp::rs92_block_crc_ok({f, 240}, 72, 122) == (crc16(72, 122) == crc_frame));
        CHECK(cuf::dsp::rs92_block_crc_ok({f, 240}, 8, 32) == (crc16(8, 32) == (frame[40] | (frame[41] << 8))));
        CHECK(!cuf::dsp::rs92_block_crc_ok({f, 240}, 200, 40) && crc16(200, 40) == -1);

        if (kind == 5) CHECK(r.err != 0 && !r.position());
        if (kind <= 8 && kind != 5) {
            CHECK(r.err == 0 && r.k == nsat && g.frnr == frnr && strcmp(g.id, "K1234567") == 0);
            CHECK(g.week == expect_week && g.gpssec == static_cast<int>(sc.t));
            CHECK(g.wday == (static_cast<int>(sc.t) / 86400) % 7 && g.std == (static_cast<int>(sc.t) % 86400) / 3600);
            CHECK(cuf::dsp::rs92_block_crc_ok({f, 240}, 72, 122) && cuf::dsp::rs92_block_crc_ok({f, 240}, 8, 32));
            if (frnr % 32 == 0) CHECK(g.freq == 403000);
        }
        if (kind <= 6 && kind != 5) {  // four or more satellites: the receiver position comes out
            CHECK(r.n > 0 && r.position());
            // When no combination of four satellites has a GDOP below the limit, the solver
            // (old and new) sets lat/lon/alt to 0 and leaves dop and diter of the previous
            // frame in place; such frames carry no position.
            const bool no_combination = g.lat == 0 && g.lon == 0 && g.alt == 0;
            if (no_combination) n_no_combination++;
            if (!no_combination && g.dop > 0 && g.dop < 6) {
                double p[3], truth[3] = {sc.rx[0], sc.rx[1], sc.rx[2]};
                geodetic_to_ecef(g.lat, g.lon, sc.alt, p);  // horizontal error
                const double eh = err3(p, truth), ev = std::fabs(g.alt - sc.alt);
                if (eh > max_fix_h) max_fix_h = eh;
                if (ev > max_fix_v) max_fix_v = ev;
                n_fix++;
                CHECK(eh < 20.0 && ev < 30.0);
                if (velocity) {
                    double dd = std::fabs(g.vD - sc.vD);
                    if (dd > 180) dd = 360 - dd;
                    const double e = std::fabs(g.vH - sc.vH) + std::fabs(g.vU - sc.vU) + (sc.vH > 5 ? dd * kPi / 180 * sc.vH : 0);
                    if (e > max_fix_vel) max_fix_vel = e;
                    CHECK(e < 1.5);
                }
            }
        }
        if (kind == 7 && r.fix2d > 0 && g.dop > 0 && g.dop < 6) {  // three satellites and the height
            double p[3], truth[3] = {sc.rx[0], sc.rx[1], sc.rx[2]};
            geodetic_to_ecef(g.lat, g.lon, g.alt, p);
            const double e = err3(p, truth);
            if (e > max_2d) max_2d = e;
            n_2d++;
            CHECK(std::fabs(g.alt - alt2d) <= 1000.0);
        }
        if (kind == 9 && r.position()) n_garbage_pos++;
    }

    // optional block CRC check (off in the old firmware): a damaged GPS block is refused
    {
        const Scene sc = make_scene(rng, table, t_lo, t_hi, velocity);
        uint8_t f[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 7, "K1234567", f);
        ng::Rs92Gps strict;
        strict.set_ephemeris(&table);
        strict.set_check_crc(true);
        CHECK(strict.process_frame(f, 0).position());
        f[0x62 + 3] ^= 0x40;
        CHECK(strict.process_frame(f, 0).err == -2);
        // a satellite without orbits does not hide the ones after it (it did in the original)
        int first = 1;
        while (std::any_of(sc.sats.begin(), sc.sats.end(), [&](const auto &sat) { return static_cast<int>(sat.prn) == first; })) first++;
        ng::EphemerisTable gap = table;
        gap.eph[static_cast<std::size_t>(first)] = {};
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 7, "K1234567", f);
        std::mutex mutex;
        ng::Rs92Gps with_gap;
        with_gap.set_ephemeris(&gap, &mutex);
        ng::Rs92Gps without_gap;
        without_gap.set_ephemeris(&table);
        const ng::Rs92Gps::Result g1 = with_gap.process_frame(f, 0), g2 = without_gap.process_frame(f, 0);
        CHECK(g1.position() && g1.k == g2.k && g1.n == g2.n);
        CHECK(with_gap.gpx().lat == without_gap.gpx().lat && with_gap.gpx().alt == without_gap.gpx().alt);
        // a short frame is padded with zeros as print_frame() does: without the CRC check
        // it reads as time 0, with the check the zero blocks are refused
        ng::Rs92Gps lax;
        lax.set_ephemeris(&table);
        CHECK(lax.process_frame({f, 20}, 0).err == 0 && lax.gpx().gpssec == 0);
        CHECK(strict.process_frame({f, 20}, 0).err != 0);
    }
    return checks.count - before;
}

int main()
{
    Rng rng(0x47505331);
    const std::vector<ng::EPHEM_t> sats = make_constellation(rng, 302400.0, 2400);
    const std::string rinex = make_rinex(sats);
    ng::EphemerisTable table;
    CHECK(ng::parse_rinex_nav(rinex, table));

    const long n_small = test_small(rng);
    const long n_elli = test_ecef2elli(rng);
    const long n_sat = test_satellites(rng, table);
    const long n_solv = test_solvers(rng, table);
    const long n_rnx = test_rinex(rng, sats);
    long n_rs92 = test_rs92(rng, rinex, 300000, 310000, 2400);
    // ephemeris from the end of the previous week: the week roll-over branch
    const std::string rinex_late = make_rinex(make_constellation(rng, 590400.0, 2400));
    n_rs92 += test_rs92(rng, rinex_late, 3600, 12000, 2401);
    CHECK(n_fix > 500 && n_2d > 20);

#ifdef CUF_OLD_VEL
    const char *variant = "old rs92gps.cpp with option_vel = 4";
#else
    const char *variant = "old rs92gps.cpp as it is";
#endif
    printf("CUFSonde RS92 GPS (%s): all %ld checks passed (matrix/date helpers: %ld, ecef2elli: %ld, satellite "
           "positions: %ld, solvers: %ld, RINEX: %ld, RS92 frames: %ld)\n",
           variant, checks.count, n_small, n_elli, n_sat, n_solv, n_rnx, n_rs92);
    printf("  synthetic receiver: closed form within %.1f m, Bancroft within %.1f m, after linear steps %.1e m, "
           "velocity %.3f m/s; ecef2elli within %.1e deg / %.1e m\n",
           max_closed, max_bancroft, max_linp, max_linv, max_e2e_lat, max_e2e_alt);
    printf("  RS92 frames: %ld fixes with GDOP < 6: horizontal within %.2f m, height within %.2f m", n_fix, max_fix_h, max_fix_v);
#ifdef CUF_OLD_VEL
    printf(", velocity within %.2f m/s", max_fix_vel);
#endif
    printf("; %ld three-satellite fixes within %.0f m; %ld frames without a usable satellite combination; %ld random "
           "frames gave a position\n", n_2d, max_2d, n_no_combination, n_garbage_pos);
}
