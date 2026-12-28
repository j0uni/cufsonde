// SPDX-License-Identifier: GPL-3.0-or-later
// NMEA reader: positions, unknown values, damaged lines, loss of the fix.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "cuf/nmea.hpp"

using namespace cuf;

static int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

static std::string line(const std::string &body) {
    unsigned sum = 0;
    for (const char c : body) sum ^= static_cast<unsigned char>(c);
    char tail[8];
    std::snprintf(tail, sizeof tail, "*%02X\r\n", sum);
    return "$" + body + tail;
}
static int send(NmeaReader &r, const std::string &text, std::uint32_t now) {
    int good = 0;
    for (const char c : text) good += r.feed(c, now) ? 1 : 0;
    return good;
}
static bool near(double a, double b, double within = 1e-6) { return std::fabs(a - b) < within; }

int main() {
    {
        NmeaReader r;
        CHECK(r.reading(0).state == GnssState::NoData && !r.reading(0).hasPosition);
        // The checksums of these two are the well-known published ones, not computed here.
        CHECK(send(r, "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n", 1000) == 1);
        CHECK(send(r, "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n", 1010) == 1);
        const GnssReading g = r.reading(1500);
        CHECK(g.state == GnssState::Fix && g.hasPosition && near(g.latitudeDeg, 48.1173) && near(g.longitudeDeg, 11.516667));
        CHECK(near(*g.altitudeM, 545.4, 0.01) && *g.satellites == 8 && near(*g.hdop, 0.9, 0.001));
        CHECK(near(*g.speedMs, 11.5235, 0.001) && near(*g.courseDeg, 84.4, 0.01));
        CHECK(std::string(g.utc.data()) == "2094-03-23 12:35:19");

        // The module goes silent: the last position stays with its time, the rest is unknown.
        const GnssReading late = r.reading(1010 + NmeaReader::kFreshMs + 1);
        CHECK(late.state == GnssState::NoData && late.hasPosition && near(late.latitudeDeg, 48.1173) && late.fixMs == 1010);
        CHECK(!late.speedMs && !late.courseDeg && !late.satellites && !late.hdop && late.utc[0] == '\0');
    }
    {
        // Any satellite system, south and west, standing still: no course.
        NmeaReader r;
        CHECK(send(r, line("GNRMC,101500.00,A,3351.5000,S,15112.6000,W,0.3,211.0,281226,,,A"), 0) == 1);
        GnssReading g = r.reading(100);
        CHECK(g.state == GnssState::Fix && near(g.latitudeDeg, -33.858333) && near(g.longitudeDeg, -151.21));
        CHECK(near(*g.speedMs, 0.154, 0.001) && !g.courseDeg && !g.altitudeM && !g.satellites);
        CHECK(std::string(g.utc.data()) == "2026-12-28 10:15:00");
        // Empty speed and course are unknown, not zero.
        send(r, line("GNRMC,101501.00,A,3351.5000,S,15112.6000,W,,,281226,,,A"), 1000);
        CHECK(!r.reading(1000).speedMs && !r.reading(1000).courseDeg);
        // The fix is lost: at once "searching", position kept.
        send(r, line("GNRMC,101502.00,V,,,,,,,281226,,,N"), 2000);
        send(r, line("GNGGA,101502.00,,,,,0,03,99.99,,,,,,"), 2010);
        g = r.reading(2100);
        CHECK(g.state == GnssState::Searching && g.hasPosition && g.fixMs == 1000 && *g.satellites == 3 && !g.speedMs && !g.hdop);
    }
    {
        // Never a position from these.
        NmeaReader r;
        const std::string good = line("GPRMC,101500,A,6029.4000,N,02348.0000,E,1.0,10.0,281226,,,A");
        std::string bad = good;
        bad[12] = '9';
        CHECK(send(r, bad, 0) == 0);                                   // checksum
        CHECK(send(r, good.substr(0, 30) + "\r\n", 0) == 0);           // cut short
        CHECK(send(r, good.substr(5), 0) == 0);                        // began in the middle
        CHECK(send(r, "$" + std::string(300, 'A') + "\r\n", 0) == 0);  // endless
        CHECK(send(r, "\x80\xff$GP\x01RMC\r\n", 0) == 0);              // another speed
        CHECK(!r.reading(0).hasPosition && r.reading(0).state == GnssState::NoData);
        for (const char *body : {"GPRMC,101500,A,0000.0000,N,00000.0000,E,1.0,10.0,281226,,,A",
                                 "GPRMC,101500,A,9929.4000,N,02348.0000,E,1.0,10.0,281226,,,A",
                                 "GPRMC,101500,A,6075.0000,N,02348.0000,E,1.0,10.0,281226,,,A",
                                 "GPRMC,101500,A,6029.4000,X,02348.0000,E,1.0,10.0,281226,,,A",
                                 "GPRMC,101500,A,6029.4000,N,02348.0000,E,1.0,10.0,281226,,,E",
                                 "GPGGA,101500,6029.4000,N,02348.0000,E,6,05,1.0,100.0,M,,,,",
                                 "GPGGA,101500,6029.4000,N,02348.0000,E,8,05,1.0,100.0,M,,,,", "GPRMC,1", "GPRMC", "PUBX,00"}) {
            send(r, line(body), 0);
            CHECK(!r.reading(0).hasPosition);
        }
        CHECK(r.reading(0).state == GnssState::Searching);  // but the module was heard
        CHECK(send(r, good, 100) == 1 && near(r.reading(100).latitudeDeg, 60.49) && near(r.reading(100).longitudeDeg, 23.8));
    }
    std::printf("gnss_test: %d checks passed\n", checks);
}
