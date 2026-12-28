// SPDX-License-Identifier: GPL-3.0-or-later
// The orbit data download without the network: gunzip() on files made by gzip, whole and
// broken, and RinexStream against parse_rinex_nav().
//   orbits_test <file.gz> <the same file unpacked> ...    pairs; *.nav is also read as RINEX
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cuf/gps/rinex.hpp"
#include "cuf/gunzip.hpp"

#include "check.hpp"

using namespace cuf;

namespace {

std::string load(const char *path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Hands the input out in uneven pieces, as a network does.
GunzipResult unpack(const std::string &gz, std::string &text, std::size_t stopAfter = SIZE_MAX) {
    std::size_t pos = 0, turn = 0;
    text.clear();
    return gunzip(
        [&](std::span<std::uint8_t> out) {
            const std::size_t n = std::min({out.size(), gz.size() - pos, std::size_t{1} + (turn++ * 37) % 512});
            std::memcpy(out.data(), gz.data() + pos, n);
            pos += n;
            return n;
        },
        [&](std::string_view piece) {
            text += piece;
            return text.size() < stopAfter;
        });
}

bool same(const gps::EPHEM_t &a, const gps::EPHEM_t &b) {
    return a.prn == b.prn && a.toe == b.toe && a.M0 == b.M0 && a.e == b.e && a.sqrta == b.sqrta && a.i0 == b.i0 &&
           a.Omega0 == b.Omega0 && a.w == b.w && a.af0 == b.af0 && a.af1 == b.af1 && a.crc == b.crc && a.tgd == b.tgd &&
           a.gpsweek == b.gpsweek && a.health == b.health && std::strcmp(a.epoch, b.epoch) == 0;
}

void rinex(const std::string &text) {
    gps::EphemerisTable whole, streamed;
    CHECK(gps::parse_rinex_nav(text, whole));
    for (const std::size_t piece : {std::size_t{1}, std::size_t{80}, std::size_t{4096}}) {
        streamed = {};
        gps::RinexStream stream([&streamed](const gps::EPHEM_t &e) { streamed.eph[e.prn] = e; });
        for (std::size_t i = 0; i < text.size(); i += piece) stream.feed(std::string_view(text).substr(i, piece));
        stream.finish();
        CHECK(stream.headerSeen());
        int count = 0;
        for (std::size_t prn = 1; prn <= 32; ++prn) {
            CHECK(whole.eph[prn].prn == 0 ? streamed.eph[prn].prn == 0 : same(whole.eph[prn], streamed.eph[prn]));
            count += whole.eph[prn].prn != 0;
        }
        CHECK(count > 0);
        if (piece != 1) continue;
        // Brought up to date in place: the latest record stays, also when an older file follows.
        gps::EphemerisTable table;
        std::vector<gps::EPHEM_t> all;
        gps::RinexStream again([&all](const gps::EPHEM_t &e) { all.push_back(e); });
        again.feed(text);
        again.finish();
        const auto time = [](const gps::EPHEM_t &e) { return e.gpsweek * 604800.0 + e.toe; };
        std::array<double, 33> latest;
        latest.fill(-1e300);
        for (const auto &e : all) {
            gps::keep_latest(table, e);
            latest[e.prn] = std::max(latest[e.prn], time(e));
            CHECK(time(table.eph[e.prn]) == latest[e.prn]);
        }
        for (const auto &e : all) gps::keep_latest(table, e);
        double middle = 0;
        for (std::size_t prn = 1; prn <= 32; ++prn) {
            if (table.eph[prn].prn != 0) CHECK(time(table.eph[prn]) == latest[prn]);
            if (prn == 9) middle = latest[prn];
        }
        gps::EPHEM_t wrong = all.front();
        wrong.prn = 33;
        gps::keep_latest(table, wrong);
        CHECK(table.eph[33].prn == 0);
        const gps::EphemerisTable before = table;
        gps::drop_older(table, middle);
        for (std::size_t prn = 1; prn <= 32; ++prn) {
            const bool stays = before.eph[prn].prn != 0 && latest[prn] >= middle;
            CHECK((table.eph[prn].prn != 0) == stays);
        }
    }
}

}  // namespace

int main(int argc, char **argv) {
    CHECK(argc > 2 && argc % 2 == 1);
    std::string text;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string gz = load(argv[i]), plain = load(argv[i + 1]);
        CHECK(!gz.empty());
        CHECK(unpack(gz, text) == GunzipResult::Ok && text == plain);
        for (std::size_t cut = 0; cut < gz.size(); cut += 1 + gz.size() / 40) {
            const GunzipResult result = unpack(gz.substr(0, cut), text);
            CHECK(result == GunzipResult::NotGzip || result == GunzipResult::Damaged);
        }
        // One wrong bit behind the header is noticed, unless it is one of the few unused ones.
        for (std::size_t at = 40; at < gz.size(); at += 1 + gz.size() / 60) {
            std::string bad = gz;
            bad[at] = static_cast<char>(bad[at] ^ 0x10);
            CHECK(unpack(bad, text) != GunzipResult::Ok || text == plain);
        }
        if (plain.size() > 40000) CHECK(unpack(gz, text, 1) == GunzipResult::Stopped);
        if (std::string(argv[i + 1]).ends_with(".nav")) rinex(plain);
    }
    // Memory: satellite data fits in little of it, and a refusal ends it cleanly at any point.
    {
        const std::string gz = load(argv[1]);
        std::size_t most = 0, pos = 0, asked = 0;
        const auto run = [&](std::size_t refuseAt) {
            pos = most = asked = 0;
            return gunzip(
                [&](std::span<std::uint8_t> out) {
                    const std::size_t n = std::min(out.size(), gz.size() - pos);
                    std::memcpy(out.data(), gz.data() + pos, n);
                    pos += n;
                    return n;
                },
                [](std::string_view) { return true; }, [&](std::size_t size) { most += size; return ++asked != refuseAt; });
        };
        CHECK(run(0) == GunzipResult::Ok);
        CHECK(most < 22 * 1024);
        const std::size_t all = asked;
        CHECK(all > 60);
        for (std::size_t n = 1; n <= all; ++n) CHECK(run(n) == GunzipResult::NoMemory);
    }
    CHECK(unpack("<html>not found</html>", text) == GunzipResult::NotGzip);
    CHECK(unpack("", text) == GunzipResult::NotGzip);
    std::printf("orbit data: %d checks passed\n", g_checks);
}
