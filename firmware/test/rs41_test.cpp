// SPDX-License-Identifier: GPL-3.0-or-later
// RS41 decoder (cuf::Rs41Decoder) host tests.
//
// There is no recorded RS41 signal in the repository, so the frames are synthesised here:
// sub-blocks with their CRCs, Reed-Solomon parity (kVaisalaRs.encode), whitening and bit
// order as on air. Three parts:
//   1. equivalence: the same radio bytes go through the unmodified old decoder
//      (rdz-reference/RS41.cpp compiled on the host, see rs41_old_glue.cpp) and through the new
//      one, and everything the old one stored is compared, bit for bit where it is a number;
//   2. the Decoder contract, through RxSession on a FakeRadio and by direct feed() calls;
//   3. the calibration cache over reset(), frequency changes, eviction and serial changes.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cuf/decoders/rs41.hpp"
#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/crc.hpp"
#include "cuf/dsp/vaisala.hpp"
#include "cuf/fake_clock.hpp"
#include "cuf/fake_radio.hpp"
#include "cuf/rx_session.hpp"
#include "rs41_old_glue.hpp"
#include "testutil.hpp"

using cuf::FeedStatus;
using cuf::Rs41Decoder;
using cuf::RxMeta;
using cuf::RxResult;
using cuf::SondeFix;
using cuf::WindowEnd;

static Checks checks;

namespace {

// --- frame synthesiser ----------------------------------------------------------------------

using Frame = std::array<std::uint8_t, 320>;
using Air = std::vector<std::uint8_t>;  // the 312 bytes the radio delivers after the sync word
using Calibration = std::array<std::uint8_t, 51 * 16>;

struct Block {
    std::uint8_t type = 0;
    std::vector<std::uint8_t> payload;
    bool badCrc = false;
};

void put16(std::vector<std::uint8_t> &v, std::size_t at, std::uint32_t x)
{
    v[at] = static_cast<std::uint8_t>(x);
    v[at + 1] = static_cast<std::uint8_t>(x >> 8);
}
void put24(std::vector<std::uint8_t> &v, std::size_t at, std::uint32_t x)
{
    put16(v, at, x);
    v[at + 2] = static_cast<std::uint8_t>(x >> 16);
}
void put32(std::vector<std::uint8_t> &v, std::size_t at, std::uint32_t x)
{
    put16(v, at, x);
    put16(v, at + 2, x >> 16);
}
std::vector<std::uint8_t> randomBytes(Rng &rng, std::size_t n)
{
    std::vector<std::uint8_t> v(n);
    for (auto &b : v) b = rng.u8();
    return v;
}

// Parity of the two interleaved code words, as reedsolomon41() lays them out.
void rsEncode(Frame &f)
{
    for (std::size_t cw = 0; cw < 2; cw++) {
        std::uint8_t b[255] = {};
        for (std::size_t i = 0; i <= 131; i++) b[230 - i] = f[i * 2 + 56 + cw];
        const bool ok = cuf::dsp::kVaisalaRs.encode({b, 231}, {b + 231, 24});
        CHECK(ok);
        for (std::size_t i = 0; i < 24; i++) f[i + 8 + 24 * cw] = b[254 - i];
    }
}

// A plain (not whitened) 320 byte frame: header, parity, frame type, the blocks, and
// "empty" 0x76 blocks up to the end.
Frame assemble(const std::vector<Block> &blocks)
{
    Frame f{};
    const std::uint8_t header[8] = {0x86, 0x35, 0xf4, 0x40, 0x93, 0xdf, 0x1a, 0x60};
    std::memcpy(f.data(), header, 8);
    f[56] = 0x0F;
    std::size_t p = 57;
    const auto add = [&](std::uint8_t type, const std::vector<std::uint8_t> &payload, bool bad) {
        CHECK(p + 4 + payload.size() <= f.size() && payload.size() <= 255);
        f[p++] = type;
        f[p++] = static_cast<std::uint8_t>(payload.size());
        std::memcpy(&f[p], payload.data(), payload.size());
        p += payload.size();
        std::uint16_t crc = cuf::dsp::crc16_ccitt_false(payload);
        if (bad) crc ^= 0x4004;
        f[p++] = static_cast<std::uint8_t>(crc & 0xFF);
        f[p++] = static_cast<std::uint8_t>(crc >> 8);
    };
    for (const Block &b : blocks) add(b.type, b.payload, b.badCrc);
    while (f.size() - p >= 4) {
        const std::size_t n = std::min<std::size_t>(f.size() - p - 4, 255);
        add(0x76, std::vector<std::uint8_t>(n, 0), false);
    }
    rsEncode(f);
    return f;
}

// Whitening and bit order: what the radio hands over for a plain frame.
Air onAir(const Frame &f)
{
    Air a(312);
    for (std::size_t i = 8; i < f.size(); i++) {
        a[i - 8] = cuf::dsp::reverse_bits(static_cast<std::uint8_t>(f[i] ^ cuf::dsp::kRs41Mask[i & 63]));
    }
    return a;
}

Block statusBlock(Rng &rng, const char serial[8], std::uint16_t frameNr, std::uint8_t battery,
                  std::uint8_t row, const std::uint8_t *rowBytes, std::size_t length = 40)
{
    Block b{0x79, randomBytes(rng, 40), false};
    put16(b.payload, 0, frameNr);
    std::memcpy(&b.payload[2], serial, 8);
    b.payload[10] = battery;
    b.payload[23] = row;
    std::memcpy(&b.payload[24], rowBytes, 16);
    b.payload.resize(length);
    return b;
}

struct Meas {
    std::uint32_t v[12];  // temp main/ref1/ref2, humidity, humidity temp, pressure
    std::int16_t ptraw;
};

Block measBlock(Rng &rng, const Meas &m, bool withPressure)
{
    Block b{static_cast<std::uint8_t>(withPressure ? 0x7A : 0x7F), randomBytes(rng, withPressure ? 42 : 28), false};
    for (std::size_t i = 0; i < (withPressure ? 12u : 9u); i++) put24(b.payload, 3 * i, m.v[i]);
    if (withPressure) put16(b.payload, 38, static_cast<std::uint16_t>(m.ptraw));
    return b;
}

Block timeBlock(Rng &rng, std::uint16_t week, std::uint32_t towMs)
{
    Block b{0x7C, randomBytes(rng, 30), false};
    put16(b.payload, 0, week);
    put32(b.payload, 2, towMs);
    return b;
}

struct Ecef {
    std::int32_t x, y, z;     // cm
    std::int16_t vx, vy, vz;  // cm/s
};

Ecef ecefOf(double latDeg, double lonDeg, double altM, Rng &rng)
{
    const double a = 6378137.0, e2 = 6.69437999014e-3;
    const double lat = latDeg * 3.14159265358979323846 / 180, lon = lonDeg * 3.14159265358979323846 / 180;
    const double n = a / std::sqrt(1 - e2 * std::sin(lat) * std::sin(lat));
    Ecef e;
    e.x = static_cast<std::int32_t>((n + altM) * std::cos(lat) * std::cos(lon) * 100);
    e.y = static_cast<std::int32_t>((n + altM) * std::cos(lat) * std::sin(lon) * 100);
    e.z = static_cast<std::int32_t>((n * (1 - e2) + altM) * std::sin(lat) * 100);
    e.vx = static_cast<std::int16_t>(rng.below(8000)) - 4000;
    e.vy = static_cast<std::int16_t>(rng.below(8000)) - 4000;
    e.vz = static_cast<std::int16_t>(rng.below(8000)) - 4000;
    return e;
}

void putEcef(std::vector<std::uint8_t> &v, const Ecef &e)
{
    put32(v, 0, static_cast<std::uint32_t>(e.x));
    put32(v, 4, static_cast<std::uint32_t>(e.y));
    put32(v, 8, static_cast<std::uint32_t>(e.z));
    put16(v, 12, static_cast<std::uint16_t>(e.vx));
    put16(v, 14, static_cast<std::uint16_t>(e.vy));
    put16(v, 16, static_cast<std::uint16_t>(e.vz));
}

Block positionBlock(Rng &rng, const Ecef &e, std::uint8_t sats)
{
    Block b{0x7B, randomBytes(rng, 21), false};
    putEcef(b.payload, e);
    b.payload[18] = sats;
    return b;
}

// The newer GNSS blocks: 0x82 position with UTC-style date, 0x83 satellite mask.
Block positionDateBlock(Rng &rng, const Ecef &e, int year, int mon, int day, int h, int mi, int s, std::uint8_t centi)
{
    Block b{0x82, randomBytes(rng, 28), false};
    putEcef(b.payload, e);
    put16(b.payload, 18, static_cast<std::uint32_t>(year));
    b.payload[20] = static_cast<std::uint8_t>(mon);
    b.payload[21] = static_cast<std::uint8_t>(day);
    b.payload[22] = static_cast<std::uint8_t>(h);
    b.payload[23] = static_cast<std::uint8_t>(mi);
    b.payload[24] = static_cast<std::uint8_t>(s);
    b.payload[25] = centi;
    return b;
}

Block satBlock(Rng &rng, std::uint32_t mask)
{
    Block b{0x83, randomBytes(rng, 30), false};
    put32(b.payload, 18, mask);
    return b;
}

// --- synthetic calibration ------------------------------------------------------------------

void putFloat(Calibration &c, std::size_t at, float f)
{
    std::memcpy(&c[at], &f, 4);  // hosts and targets are little endian
}

// A sub-frame with plausible coefficients (so that temperature, humidity and pressure come
// out as ordinary numbers), slightly different for every sonde, everything else random.
// `garbage`: all 816 bytes random, to reach the NaN and infinity paths.
Calibration makeCalibration(Rng &rng, std::string_view variant, bool garbage)
{
    Calibration c;
    for (auto &b : c) b = rng.u8();
    std::memset(&c[0x218], 0, 10);
    std::memcpy(&c[0x218], variant.data(), std::min<std::size_t>(variant.size(), 10));
    const char *boards[] = {"RSM412", "RSM421", "RSM4\"2", "RSM\\14", "RSM424xxxx", ""};
    const char *board = boards[rng.below(6)];
    std::memset(&c[0x222], 0, 10);
    std::memcpy(&c[0x222], board, std::strlen(board));
    if (garbage) return c;
    const auto j = [&](double v) { return static_cast<float>(v * rng.real(0.97, 1.03)); };
    putFloat(c, 0x03D, j(750));   // refResistorLow
    putFloat(c, 0x041, j(1100));  // refResistorHigh
    putFloat(c, 0x045, 0.0f);     // refCapLow
    putFloat(c, 0x049, j(47));    // refCapHigh
    const double taylor[3] = {-243.9108, 0.187654, 8.2e-06};
    for (std::size_t i = 0; i < 3; i++) {
        putFloat(c, 0x04D + 4 * i, j(taylor[i]));  // taylorT
        putFloat(c, 0x125 + 4 * i, j(taylor[i]));  // taylorTU
    }
    putFloat(c, 0x059, j(1.0));  // calT
    putFloat(c, 0x131, j(1.0));  // calTU
    const double poly[6] = {1.28, 0.064, 0.0038, 1e-6, 1e-9, 1e-12};
    for (std::size_t i = 0; i < 6; i++) {
        putFloat(c, 0x05D + 4 * i, j(poly[i]));   // polyT
        putFloat(c, 0x135 + 4 * i, j(poly[i]));   // polyTrh
    }
    putFloat(c, 0x075, j(45.0));  // calibU[0]
    putFloat(c, 0x079, j(5.0));   // calibU[1]
    for (std::size_t i = 0; i < 42; i++) putFloat(c, 0x07D + 4 * i, static_cast<float>(rng.real(-2, 2)));  // matrixU
    putFloat(c, 0x07D, j(30));
    putFloat(c, 0x07D + 4 * 6, j(40));
    for (std::size_t i = 0; i < 18; i++) putFloat(c, 0x25E + 4 * i, static_cast<float>(rng.real(-3, 3)));  // matrixP
    putFloat(c, 0x25E, j(500));
    for (std::size_t i = 0; i < 3; i++) putFloat(c, 0x2A6 + 4 * i, static_cast<float>(rng.real(0.05, 0.4)));   // vectorBp
    for (std::size_t i = 0; i < 12; i++) putFloat(c, 0x2BA + 4 * i, static_cast<float>(rng.real(-0.02, 0.02)));  // matrixBt
    return c;
}

// --- running the decoders -------------------------------------------------------------------

// One receive window fed by hand in chunks of the given sizes (the last size repeats).
RxResult feedFrame(Rs41Decoder &dec, const Air &air, std::uint32_t frequencyHz, Rng *rng, std::size_t chunk = 64)
{
    RxMeta meta;
    meta.frequencyHz = frequencyHz;
    dec.begin();
    std::size_t at = 0;
    bool ready = false;
    while (at < air.size()) {
        const std::size_t want = rng != nullptr ? 1 + rng->below(64) : chunk;
        const std::size_t n = std::min(want, air.size() - at);
        const FeedStatus st = dec.feed({air.data() + at, n}, meta);
        const bool last = at + n == air.size();
        CHECK(st == (last ? FeedStatus::FrameReady : at == 0 ? FeedStatus::Header : FeedStatus::More));
        ready = st == FeedStatus::FrameReady;
        at += n;
    }
    CHECK(ready);
    return dec.end(WindowEnd::FrameReady);
}

bool sameOpt(const std::optional<float> &now, float old)
{
    if (!std::isfinite(old)) return !now.has_value();
    return now.has_value() && same_bits(*now, old);
}

struct Tally {
    long frames = 0, ok = 0, noPosition = 0, error = 0, corrected = 0, uncorrectable = 0;
    long temperature = 0, humidity = 0, pressure = 0, nonFinite = 0, subtype = 0, fullCalibration = 0;
    long serialChanges = 0;
};

// Everything the old decoder stored against the new fix.
void compare(const OldRs41 &o, const Rs41Decoder &dec, RxResult result, Tally &t)
{
    const SondeFix &f = dec.fix();
    t.frames++;
    // result: the old RS41 decoder knew OK and ERROR; OK without a position of this frame
    // (validPos 0 or flagged old with 0x80) is NoPosition now.
    if (o.result == 0) {
        CHECK(result == (o.validPos == 0x7f ? RxResult::Ok : RxResult::NoPosition));
        (o.validPos == 0x7f ? t.ok : t.noPosition)++;
    } else {
        CHECK(o.result == 2 && result == RxResult::Error);
        t.error++;
    }
    CHECK(f.type == cuf::SondeType::Rs41);
    CHECK(f.id.view() == std::string_view(o.id));
    CHECK(f.serial.view() == std::string_view(o.ser));
    CHECK(o.validID == !f.serial.empty() || (o.validID && o.ser[0] == '\0'));

    const bool pos = (o.validPos & 0x03) == 0x03;
    CHECK(o.validPos == 0 || (o.validPos & 0x7f) == 0x7f);
    CHECK(f.hasPosition() == pos);
    CHECK(f.altitudeM.has_value() == pos && f.verticalMs.has_value() == pos &&
          f.horizontalMs.has_value() == pos && f.headingDeg.has_value() == pos);
    if (pos) {
        CHECK(same_bits(*f.latitudeDeg, static_cast<double>(o.lat)));
        CHECK(same_bits(*f.longitudeDeg, static_cast<double>(o.lon)));
        CHECK(same_bits(*f.altitudeM, o.alt));
        CHECK(same_bits(*f.verticalMs, o.vs));
        CHECK(same_bits(*f.horizontalMs, o.hs));
        CHECK(same_bits(*f.headingDeg, o.dir));
    }
    CHECK(f.satellites.value_or(0) == o.sats);
    CHECK(f.timeUtc.value_or(0) == o.time);
    CHECK(f.timeMs == o.msec);
    CHECK(!o.validTime || f.timeUtc.has_value());
    CHECK(f.frame.value_or(0) == o.frame);
    CHECK(f.virtualFrame.value_or(0) == o.vframe);
    CHECK(f.frame.has_value() == o.validID);
    CHECK(f.launchTimerS.value_or(0) == o.launchKT);
    CHECK(f.burstTimerS.value_or(0) == o.burstKT);
    CHECK(f.countdownS.value_or(0) == o.countKT);
    CHECK(f.countdownFrame.value_or(0) == o.crefKT);

    CHECK(sameOpt(f.temperatureC, o.temperature));
    CHECK(sameOpt(f.humiditySensorTempC, o.tempRHSensor));
    CHECK(sameOpt(f.humidityPct, o.relativeHumidity));
    CHECK(sameOpt(f.pressureHpa, o.pressure));
    CHECK(sameOpt(f.batteryV, o.batteryVoltage));
    if (f.temperatureC) t.temperature++;
    if (f.humidityPct) t.humidity++;
    if (f.pressureHpa) t.pressure++;
    if (!std::isnan(o.temperature) && !std::isfinite(o.temperature)) t.nonFinite++;
    if (std::isnan(o.pressure) && o.hasSubtype && o.subtype[7] == 'P') t.nonFinite++;

    CHECK(f.rs41.has_value() == (o.cufCalMask != 0));
    CHECK(o.cufCalMask == (o.hasCalibration ? o.calValid : 0));
    if (f.rs41) {
        const cuf::Rs41Calibration &c = *f.rs41;
        CHECK(c.rowMask == o.cufCalMask);
        CHECK(c.firmware == o.cufFw);
        CHECK(same_bits(c.txMHz, o.cufTxMHz));
        CHECK(c.board.view() == std::string_view(o.cufBoard));
        CHECK(c.cpuTempC == o.cufCpuTemp && c.radioTempC == o.cufRadioTemp);
        CHECK(c.subframeIndex == o.cufSubframeNr);
        CHECK(std::memcmp(c.subframe.data(), o.cufSubframe, 16) == 0);
        if (c.rowMask == (1ULL << 51) - 1) t.fullCalibration++;
    }
    CHECK(f.subtype.empty() == !o.hasSubtype);
    CHECK(f.subtype.view() == std::string_view(o.subtype));
    if (o.hasSubtype) t.subtype++;

    if (dec.lastCorrectedBytes().value_or(0) > 0) t.corrected++;
    if (dec.lastCorrectedBytes().value_or(0) < 0) t.uncorrectable++;
}

// --- 1. equivalence with the old decoder ------------------------------------------------------

struct Flight {
    char serial[8];
    Calibration cal;
    bool newGnss;       // 0x7F + 0x82 + 0x83 blocks instead of 0x7A + 0x7C + 0x7D + 0x7B
    bool garbage;
    std::uint16_t frameNr;
    std::uint8_t row;
    double lat, lon, alt;
    std::uint16_t week;
    std::uint32_t tow;
};

Flight makeFlight(Rng &rng, int index)
{
    Flight fl{};
    const char alnum[] = "ABCDEFGHJKLMNPRSTUVWXYZ0123456789";
    for (char &ch : fl.serial) ch = alnum[rng.below(sizeof alnum - 1)];
    if (index % 13 == 5) fl.serial[5] = '\0';  // a serial with a NUL inside: strncpy stops there
    fl.garbage = index % 9 == 4;
    fl.newGnss = index % 4 == 3;
    const char *variants[] = {"RS41-SG", "RS41-SGP", "RS41-SGM", "RS41-SGPXY", "RS41-D", ""};
    fl.cal = makeCalibration(rng, variants[rng.below(index % 11 == 7 ? 6 : 4)], fl.garbage);
    fl.frameNr = static_cast<std::uint16_t>(rng.below(60000));
    fl.row = static_cast<std::uint8_t>(rng.below(51));
    fl.lat = rng.real(5, 80) * (rng.below(2) ? 1 : -1);
    fl.lon = rng.real(5, 175) * (rng.below(2) ? 1 : -1);
    fl.alt = rng.real(0, 3000);
    fl.week = static_cast<std::uint16_t>(2300 + rng.below(300));
    fl.tow = rng.below(604800000);
    return fl;
}

Meas makeMeas(Rng &rng)
{
    Meas m{};
    const unsigned kind = rng.below(20);
    for (std::size_t g = 0; g < 4; g++) {
        const std::uint32_t ref1 = 120000 + rng.below(30000);
        const std::uint32_t ref2 = ref1 + 40000 + rng.below(40000);
        const double lo = g == 1 ? 0.88 : -0.05, hi = g == 1 ? 1.06 : 1.05;  // humidity near the upper reference
        m.v[3 * g] = static_cast<std::uint32_t>(ref1 + (ref2 - ref1) * rng.real(lo, hi));
        m.v[3 * g + 1] = ref1;
        m.v[3 * g + 2] = ref2;
    }
    m.ptraw = static_cast<std::int16_t>(rng.below(8000)) - 4000;
    if (kind == 0) {
        for (auto &x : m.v) x = rng.u32() & 0xFFFFFF;  // anything
    } else if (kind == 1) {
        m.v[9] = m.v[10];  // pressure: main == ref1, the old code returns NaN
    } else if (kind == 2) {
        m.v[2] = m.v[1];   // temperature references equal: division by zero
    } else if (kind == 3) {
        m.v[5] = m.v[4];   // humidity references equal
    }
    return m;
}

// The blocks of the next frame of a flight, with the occasional broken one.
Frame nextFrame(Rng &rng, Flight &fl)
{
    fl.frameNr = static_cast<std::uint16_t>(fl.frameNr + 1 + (rng.below(30) == 0 ? rng.below(500) : 0));
    fl.row = static_cast<std::uint8_t>((fl.row + 1) % 51);
    const std::uint8_t row = rng.below(25) == 0 ? rng.u8() : fl.row;  // also row numbers that do not exist
    fl.tow = (fl.tow + 1000) % 604800000;
    fl.alt += 5;
    fl.lat += 1e-5;
    const std::uint8_t battery = static_cast<std::uint8_t>(rng.below(40));
    const std::uint8_t *rowBytes = &fl.cal[16 * (row % 51)];

    std::vector<Block> blocks;
    blocks.push_back(statusBlock(rng, fl.serial, fl.frameNr, battery, row, rowBytes, rng.below(60) == 0 ? 39 : 40));
    Ecef e = ecefOf(fl.lat, fl.lon, fl.alt, rng);
    if (rng.below(12) == 0) e.x = e.y = e.z = 0;  // no GPS fix
    if (fl.newGnss) {
        blocks.push_back(measBlock(rng, makeMeas(rng), false));
        blocks.push_back(positionDateBlock(rng, e, 2024 + static_cast<int>(rng.below(4)), 1 + static_cast<int>(rng.below(12)),
                                           1 + static_cast<int>(rng.below(28)), static_cast<int>(rng.below(24)),
                                           static_cast<int>(rng.below(60)), static_cast<int>(rng.below(60)),
                                           static_cast<std::uint8_t>(rng.below(120))));
        blocks.push_back(satBlock(rng, rng.u32() & rng.u32()));
    } else {
        blocks.push_back(measBlock(rng, makeMeas(rng), true));
        blocks.push_back(timeBlock(rng, fl.week, fl.tow));
        blocks.push_back(Block{0x7D, randomBytes(rng, 89), false});
        blocks.push_back(positionBlock(rng, e, static_cast<std::uint8_t>(rng.below(13))));
    }
    if (rng.below(15) == 0) blocks[rng.below(static_cast<std::uint32_t>(blocks.size()))].badCrc = true;
    if (rng.below(40) == 0) blocks.erase(blocks.begin());  // a frame without status block
    return assemble(blocks);
}

long test_equivalence(Rng &rng, Tally &t)
{
    const long before = checks.count;
    old_rs41_forget();
    Rs41Decoder dec;
    const std::uint32_t hz = 403500000;
    CHECK(dec.fix().serial.empty() && !dec.fix().hasPosition() && !dec.fix().rs41 && !dec.lastCorrectedBytes());

    // The old decoder keeps one sonde record per channel for ever; the new one is not
    // reset() here either, so both see the same history: 90 sondes one after the other on
    // one frequency, each long enough to send all calibration rows at least once.
    for (int index = 0; index < 90; index++) {
        Flight fl = makeFlight(rng, index);
        t.serialChanges++;
        const int frames = 70 + static_cast<int>(rng.below(120));
        for (int n = 0; n < frames; n++) {
            Air air = onAir(nextFrame(rng, fl));
            // reception errors: none, a few bytes (within what Reed-Solomon corrects: 12 per
            // code word), or many
            const unsigned kind = rng.below(10);
            const unsigned errors = kind < 6 ? 0 : kind < 8 ? 1 + rng.below(12) : kind < 9 ? 13 + rng.below(20) : 40 + rng.below(100);
            for (unsigned i = 0; i < errors; i++) air[rng.below(312)] ^= static_cast<std::uint8_t>(1 + rng.below(255));
            const OldRs41 o = old_rs41_receive(air.data());
            const RxResult r = feedFrame(dec, air, hz, &rng);
            CHECK(dec.frameMeta().frequencyHz == hz);
            compare(o, dec, r, t);
        }
    }
    return checks.count - before;
}

// --- shared fixtures for parts 2 and 3 -------------------------------------------------------

struct Fixture {
    Rng rng{0x52533431};
    Flight fl;
    explicit Fixture(const char *serial = "T1234567", std::string_view variant = "RS41-SGP")
    {
        fl = makeFlight(rng, 0);
        std::memcpy(fl.serial, serial, 8);
        fl.cal = makeCalibration(rng, variant, false);
        fl.row = 50;  // the next frame carries row 0
        fl.frameNr = 100;
    }
    // A clean classic frame: status, measurement, GPS time, GPS raw, GPS position.
    std::vector<Block> blocks()
    {
        fl.frameNr++;
        fl.row = static_cast<std::uint8_t>((fl.row + 1) % 51);
        fl.tow += 1000;
        Meas m{};
        for (std::size_t g = 0; g < 4; g++) {
            m.v[3 * g + 1] = 130000;
            m.v[3 * g + 2] = 190000;
            m.v[3 * g] = g == 1 ? 185000 : 160000;
        }
        m.ptraw = 1234;
        return {statusBlock(rng, fl.serial, fl.frameNr, 27, fl.row, &fl.cal[16 * fl.row]), measBlock(rng, m, true),
                timeBlock(rng, fl.week, fl.tow), Block{0x7D, randomBytes(rng, 89), false},
                positionBlock(rng, ecefOf(fl.lat, fl.lon, fl.alt, rng), 9)};
    }
    Air air() { return onAir(assemble(blocks())); }
};

bool sameFix(const SondeFix &a, const SondeFix &b)
{
    const auto cal = [](const cuf::Rs41Calibration &x, const cuf::Rs41Calibration &y) {
        return x.rowMask == y.rowMask && x.firmware == y.firmware && same_bits(x.txMHz, y.txMHz) &&
               x.board.view() == y.board.view() && x.cpuTempC == y.cpuTempC && x.radioTempC == y.radioTempC &&
               x.subframeIndex == y.subframeIndex && x.subframe == y.subframe;
    };
    return a.type == b.type && a.subtype.view() == b.subtype.view() && a.id.view() == b.id.view() &&
           a.serial.view() == b.serial.view() && a.latitudeDeg == b.latitudeDeg && a.longitudeDeg == b.longitudeDeg &&
           a.altitudeM == b.altitudeM && a.verticalMs == b.verticalMs && a.horizontalMs == b.horizontalMs &&
           a.headingDeg == b.headingDeg && a.satellites == b.satellites && a.timeUtc == b.timeUtc &&
           a.timeMs == b.timeMs && a.frame == b.frame && a.virtualFrame == b.virtualFrame &&
           a.launchTimerS == b.launchTimerS && a.burstTimerS == b.burstTimerS && a.countdownS == b.countdownS &&
           a.countdownFrame == b.countdownFrame && a.temperatureC == b.temperatureC &&
           a.humiditySensorTempC == b.humiditySensorTempC && a.humidityPct == b.humidityPct &&
           a.pressureHpa == b.pressureHpa && a.batteryV == b.batteryV && a.rs41.has_value() == b.rs41.has_value() &&
           (!a.rs41 || cal(*a.rs41, *b.rs41));
}

// FakeRadio whose bytes arrive late: nothing for `silenceMs`, then `burst` bytes, nothing
// for `stallMs`, then the rest.
class SlowRadio : public cuf::FakeRadio {
public:
    cuf::FakeClock *clock = nullptr;
    std::uint32_t silenceMs = 0, stallMs = 0;
    std::size_t burst = 16;

    cuf::RadioStatus startReceive() override
    {
        start_ = clock->nowMs();
        given_ = 0;
        resume_ = 0;
        return FakeRadio::startReceive();
    }
    std::size_t read(std::span<std::uint8_t> out) override
    {
        const std::uint32_t now = clock->nowMs();
        if (now - start_ < silenceMs) return 0;
        if (given_ >= burst) {
            if (resume_ == 0) resume_ = now + stallMs;
            if (now < resume_) return 0;
        }
        const std::size_t n = FakeRadio::read(given_ < burst ? out.first(std::min(out.size(), burst - given_)) : out);
        given_ += n;
        return n;
    }

private:
    std::uint32_t start_ = 0, resume_ = 0;
    std::size_t given_ = 0;
};

// --- 2. the Decoder contract -------------------------------------------------------------------

long test_contract()
{
    const long before = checks.count;
    const std::uint32_t hz = 404200000;

    {  // plan: rs41SetupCfg of the old decoder in physical units, bandwidths from the constructor
        const cuf::ReceivePlan p = Rs41Decoder().plan();
        CHECK(p.profile.bitRate == 4800 && p.profile.rxBandwidthHz == 6300 && p.profile.afcBandwidthHz == 12500);
        CHECK((p.profile.sync == cuf::SyncWord{0x08, 0x6D, 0x53, 0x88, 0x44, 0x69, 0x48, 0x1F}));
        CHECK(p.profile.preamblePattern == cuf::PreamblePattern::OneZero && p.profile.preamble.enabled &&
              p.profile.preamble.lengthBits == 16 && p.profile.preamble.toleranceQuarterBits == 8);
        CHECK(p.profile.afc == cuf::AfcMode::Auto && p.profile.autoGain && p.profile.frameLength == 312 &&
              p.profile.rssiAverageSamples == 16 && !p.acquire && p.windowMs == 1000 && cuf::isValid(p.profile));
        const cuf::ReceivePlan q = Rs41Decoder(9600, 25000).plan();
        CHECK(q.profile.rxBandwidthHz == 9600 && q.profile.afcBandwidthHz == 25000);
        CHECK(Rs41Decoder().type() == cuf::SondeType::Rs41);
        // the sync word is the RS41 frame header as it is on air
        const std::uint8_t header[8] = {0x86, 0x35, 0xf4, 0x40, 0x93, 0xdf, 0x1a, 0x60};
        for (std::size_t i = 0; i < 8; i++)
            CHECK(p.profile.sync.bytes[i] == cuf::dsp::reverse_bits(static_cast<std::uint8_t>(header[i] ^ cuf::dsp::kRs41Mask[i])));
    }

    Fixture fx;
    const Air air = fx.air();
    Rs41Decoder ref;
    CHECK(feedFrame(ref, air, hz, nullptr, 312) == RxResult::Ok);
    {  // what a clean first frame gives, and what it cannot give yet
        const SondeFix &f = ref.fix();
        CHECK(f.serial.view() == "T1234567" && f.id.view() == "T1234567" && f.frame == 101u && f.virtualFrame == 101u);
        CHECK(f.hasPosition() && std::fabs(*f.latitudeDeg - fx.fl.lat) < 1e-4 && std::fabs(*f.longitudeDeg - fx.fl.lon) < 1e-4);
        CHECK(std::fabs(*f.altitudeM - static_cast<float>(fx.fl.alt)) < 1.0f && f.satellites == 9);
        CHECK(f.verticalMs && f.horizontalMs && f.headingDeg && *f.headingDeg >= 0 && *f.headingDeg < 360);
        CHECK(f.timeUtc == 315964800u + fx.fl.week * 604800u + fx.fl.tow / 1000 - 18 && f.timeMs == fx.fl.tow % 1000);
        CHECK(f.batteryV && std::fabs(*f.batteryV - 2.7f) < 1e-6f);
        CHECK(f.rs41 && f.rs41->rowMask == 1 && f.rs41->subframeIndex == 0);
        CHECK(!f.temperatureC && !f.humidityPct && !f.pressureHpa && !f.humiditySensorTempC && f.subtype.empty());
        CHECK(!f.launchTimerS && !f.burstTimerS && !f.countdownS && !f.countdownFrame);
        CHECK(ref.lastCorrectedBytes() == 0);
    }

    // chunk sizes 1..64 through RxSession on a FakeRadio, frame split wherever the chunks fall
    for (std::size_t chunk = 1; chunk <= 64; chunk++) {
        cuf::FakeRadio radio;
        cuf::FakeClock clock;
        Rs41Decoder dec;
        cuf::RxSession session(radio, dec, clock);
        radio.maxChunk = chunk;
        Air more = air;
        more.insert(more.end(), 50, 0xAA);  // the radio stops after 312 bytes
        radio.queueReception({.bytes = more, .rssiDbm = -77.5f, .afcHz = 1234});
        dec.reset();
        CHECK(session.open(hz) == RxResult::Ok);
        CHECK(radio.profile() == dec.plan().profile);
        CHECK(session.receive() == RxResult::Ok);
        CHECK(sameFix(dec.fix(), ref.fix()));
        CHECK(dec.frameMeta().frequencyHz == hz && dec.frameMeta().rssiDbm == -77.5f && dec.frameMeta().afcHz == 1234);
        CHECK(!radio.receiving());
        // nothing queued: silence
        CHECK(session.receive() == RxResult::Timeout);
        CHECK(sameFix(dec.fix(), ref.fix()));
        // a frame that stops early
        radio.queueBytes(Air(air.begin(), air.begin() + static_cast<std::ptrdiff_t>(chunk * 4)));
        CHECK(session.receive() == RxResult::Error);
        CHECK(sameFix(dec.fix(), ref.fix()));
    }

    {  // feed() results; a chunk that holds the end of the frame and bytes after it
        Rs41Decoder dec;
        RxMeta meta{.frequencyHz = hz, .rssiDbm = -60.0f, .afcHz = 7};
        RxMeta later{.frequencyHz = hz, .rssiDbm = -99.0f, .afcHz = 9};
        dec.begin();
        CHECK(dec.feed({}, meta) == FeedStatus::More);
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Timeout);
        dec.begin();
        CHECK(dec.feed({air.data(), 1}, meta) == FeedStatus::Header);
        CHECK(dec.feed({air.data() + 1, 301}, later) == FeedStatus::More);
        Air tail(air.begin() + 302, air.end());
        const Air next = fx.air();
        tail.insert(tail.end(), next.begin(), next.begin() + 30);  // the next frame's start
        CHECK(dec.feed(tail, later) == FeedStatus::FrameReady);
        CHECK(dec.feed({next.data() + 30, 60}, later) == FeedStatus::More);
        CHECK(dec.end(WindowEnd::FrameReady) == RxResult::Ok);
        CHECK(sameFix(dec.fix(), ref.fix()));
        CHECK(dec.frameMeta().rssiDbm == -60.0f && dec.frameMeta().afcHz == 7);  // meta of the header chunk
        // a second end() without a window has nothing
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Timeout);
        // the whole frame in one chunk: FrameReady outranks Header
        dec.begin();
        CHECK(dec.feed(next, later) == FeedStatus::FrameReady);
        CHECK(dec.end(WindowEnd::FrameReady) == RxResult::Ok);
        CHECK(dec.fix().frame == 102u && dec.fix().rs41->rowMask == 3);
        CHECK(dec.frameMeta().rssiDbm == -99.0f);
        // a window that times out inside a frame; the next window starts clean
        dec.begin();
        CHECK(dec.feed({air.data(), 200}, meta) == FeedStatus::Header);
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Error);
        CHECK(dec.fix().frame == 102u);
        const Air third = fx.air();
        CHECK(feedFrame(dec, third, hz, nullptr, 7) == RxResult::Ok);
        CHECK(dec.fix().frame == 103u && dec.fix().rs41->rowMask == 7);
        // reset() forgets the sonde
        dec.reset();
        CHECK(dec.fix().serial.empty() && !dec.fix().hasPosition() && !dec.fix().rs41 && !dec.fix().frame &&
              !dec.fix().batteryV && !dec.fix().timeUtc && dec.fix().type == cuf::SondeType::Rs41);
        CHECK(!dec.lastCorrectedBytes() && dec.end(WindowEnd::Timeout) == RxResult::Timeout);
    }

    {  // the window restarts at the header: 900 ms of silence, 16 bytes, 900 ms pause, the rest
        const auto run = [&](std::uint32_t silenceMs, std::uint32_t stallMs) {
            SlowRadio radio;
            cuf::FakeClock clock;
            Rs41Decoder dec;
            cuf::RxSession session(radio, dec, clock);
            radio.clock = &clock;
            radio.silenceMs = silenceMs;
            radio.stallMs = stallMs;
            radio.queueBytes(air);
            CHECK(session.open(hz) == RxResult::Ok);
            const RxResult r = session.receive();
            CHECK(r != RxResult::Ok || sameFix(dec.fix(), ref.fix()));
            return r;
        };
        CHECK(run(900, 900) == RxResult::Ok);        // 1800 ms in all, but never 1000 ms without a header
        CHECK(run(0, 990) == RxResult::Ok);
        CHECK(run(900, 1100) == RxResult::Error);    // header seen, frame not completed in time
        CHECK(run(1100, 0) == RxResult::Timeout);    // no header in the window
    }

    {  // bad block CRCs (in a frame that is a valid code word, so Reed-Solomon leaves them)
        for (std::size_t bad = 0; bad < 5; bad++) {
            Fixture g;
            std::vector<Block> blocks = g.blocks();
            blocks[bad].badCrc = true;
            Rs41Decoder dec;
            CHECK(feedFrame(dec, onAir(assemble(blocks)), hz, nullptr) == RxResult::Error);
            CHECK(dec.lastCorrectedBytes() == 0);
            const SondeFix &f = dec.fix();
            // the blocks with a good CRC are still taken, as in the old decoder
            CHECK(f.serial.empty() == (bad == 0) && f.frame.has_value() == (bad != 0) && f.rs41.has_value() == (bad != 0));
            CHECK(f.timeUtc.has_value() == (bad != 2));
            CHECK(f.hasPosition() == (bad != 4) && f.satellites.has_value() == (bad != 4));
        }
        // blocks too short for their fields are skipped
        Fixture g;
        std::vector<Block> blocks = g.blocks();
        blocks[0].payload.resize(39);
        blocks[1].payload.resize(39);
        blocks[2].payload.resize(5);
        blocks[4].payload.resize(18);
        Rs41Decoder dec;
        CHECK(feedFrame(dec, onAir(assemble(blocks)), hz, nullptr) == RxResult::Error);  // no status block
        CHECK(dec.fix().serial.empty() && !dec.fix().timeUtc && !dec.fix().hasPosition() && !dec.fix().satellites);
    }

    {  // bit errors within and beyond what Reed-Solomon corrects
        Rng rng(0x45525253);
        const auto damaged = [&](unsigned even, unsigned odd, std::size_t from, std::size_t to) {
            // `even`/`odd` wrong bytes in the code word of the even/odd frame indices, placed
            // in frame bytes from..to-1 (data area from 56, parity 8..55)
            Air a = air;
            for (unsigned cw = 0; cw < 2; cw++) {
                std::vector<std::size_t> used;
                for (unsigned i = 0; i < (cw == 0 ? even : odd);) {
                    std::size_t at = from + rng.below(static_cast<std::uint32_t>(to - from));
                    const bool evenWord = at >= 56 ? (at % 2 == 0) : at < 32;
                    if (evenWord != (cw == 0) || std::find(used.begin(), used.end(), at) != used.end()) continue;
                    used.push_back(at);
                    a[at - 8] ^= static_cast<std::uint8_t>(1 + rng.below(255));
                    i++;
                }
            }
            return a;
        };
        for (unsigned even = 0; even <= 12; even += 3) {
            for (unsigned odd = 0; odd <= 12; odd += 4) {
                Rs41Decoder dec;
                CHECK(feedFrame(dec, damaged(even, odd, 8, 320), hz, nullptr, 33) == RxResult::Ok);
                CHECK(dec.lastCorrectedBytes() == static_cast<std::int32_t>(even + odd));
                CHECK(sameFix(dec.fix(), ref.fix()));
            }
        }
        for (int n = 0; n < 20; n++) {  // 13 or more wrong bytes in one code word
            Rs41Decoder dec;
            const unsigned many = 13 + rng.below(30);
            // all of them in the status and measurement blocks (frame bytes 57..146)
            CHECK(feedFrame(dec, damaged(n % 2 ? many : 0, n % 2 ? 0 : many, 59, 147), hz, nullptr) == RxResult::Error);
            CHECK(dec.lastCorrectedBytes() == -1);
            CHECK(!dec.fix().temperatureC);
        }
        {  // too many errors, but only in the parity bytes: every block still has a good CRC
            Rs41Decoder dec;
            CHECK(feedFrame(dec, damaged(20, 20, 8, 56), hz, nullptr) == RxResult::Ok);
            CHECK(dec.lastCorrectedBytes() == -1);
            CHECK(sameFix(dec.fix(), ref.fix()));
        }
    }

    {  // positions that are not positions
        Fixture g;
        Rs41Decoder dec;
        std::vector<Block> blocks = g.blocks();
        blocks[4] = positionBlock(g.rng, Ecef{0, 0, 0, 100, 200, 300}, 0);
        CHECK(feedFrame(dec, onAir(assemble(blocks)), hz, nullptr) == RxResult::NoPosition);
        CHECK(!dec.fix().hasPosition() && !dec.fix().altitudeM && !dec.fix().verticalMs && dec.fix().satellites == 0);
        CHECK(feedFrame(dec, g.air(), hz, nullptr) == RxResult::Ok);
        const SondeFix good = dec.fix();
        // all zero again: the last position stays, the result says it is not new
        blocks = g.blocks();
        blocks[4] = positionBlock(g.rng, Ecef{0, 0, 0, 0, 0, 0}, 3);
        CHECK(feedFrame(dec, onAir(assemble(blocks)), hz, nullptr) == RxResult::NoPosition);
        CHECK(dec.fix().latitudeDeg == good.latitudeDeg && dec.fix().altitudeM == good.altitudeM && dec.fix().satellites == 3);
        // 0 N 0 E (the old decoder's "no position" test on latitude and longitude)
        blocks = g.blocks();
        blocks[4] = positionBlock(g.rng, Ecef{637813700, 0, 0, 0, 0, 0}, 5);
        CHECK(feedFrame(dec, onAir(assemble(blocks)), hz, nullptr) == RxResult::NoPosition);
        CHECK(dec.fix().latitudeDeg == good.latitudeDeg && dec.fix().longitudeDeg == good.longitudeDeg);
        // a frame without position block
        blocks = g.blocks();
        blocks.pop_back();
        CHECK(feedFrame(dec, onAir(assemble(blocks)), hz, nullptr) == RxResult::NoPosition);
        CHECK(dec.fix().latitudeDeg == good.latitudeDeg && dec.fix().frame == 105u);
        CHECK(feedFrame(dec, g.air(), hz, nullptr) == RxResult::Ok);
    }
    return checks.count - before;
}

// --- 3. calibration over frames, reset() and frequencies -----------------------------------------

long test_calibration()
{
    const long before = checks.count;
    const std::uint32_t f1 = 401100000, f2 = 402200000, f3 = 403300000, f4 = 404400000, f5 = 405500000;
    const std::uint64_t all = (1ULL << 51) - 1;

    Fixture a("A1111111", "RS41-SGP"), b("B2222222", "RS41-SG");
    // what the kill timer rows of sonde A say
    a.fl.cal[16 * 0x02 + 7] = 0x34; a.fl.cal[16 * 0x02 + 8] = 0x12;  // launch timer 0x1234
    a.fl.cal[16 * 0x31 + 6] = 0x78; a.fl.cal[16 * 0x31 + 7] = 0x56;  // burst timer 0x5678
    a.fl.cal[16 * 0x32 + 0] = 0xFF; a.fl.cal[16 * 0x32 + 1] = 0xFF;  // countdown inactive
    a.fl.cal[2] = 0x80; a.fl.cal[3] = 0x0C;                          // 400 + 0x0C80/6400 = 400.5 MHz
    a.fl.cal[0x15] = 0xF7; a.fl.cal[0x16] = 0x4E;                    // firmware 20215
    a.fl.cal[0x328] = 0x1E; a.fl.cal[0x329] = 0xF6;                  // CPU 30 C, radio -10 C
    std::memcpy(&a.fl.cal[0x222], "RSM412\0\0\0\0", 10);

    Rs41Decoder dec;       // hops between channels with reset() like the scanner does
    Rs41Decoder stay;      // never leaves f1: the reference for sonde A
    CHECK(dec.cachedSondes() == 0);

    // accumulation frame by frame on f1
    dec.reset();
    for (unsigned n = 0; n < 51; n++) {
        const Air air = a.air();
        CHECK(feedFrame(dec, air, f1, nullptr) == RxResult::Ok);
        CHECK(feedFrame(stay, air, f1, nullptr) == RxResult::Ok);
        const SondeFix &f = dec.fix();
        CHECK(f.rs41 && f.rs41->rowMask == (1ULL << (n + 1)) - 1 && f.rs41->subframeIndex == n);
        CHECK(std::memcmp(f.rs41->subframe.data(), &a.fl.cal[16 * n], 16) == 0);
        CHECK(f.subtype.empty() == (n < 0x22));
        CHECK(f.temperatureC.has_value() == (n >= 7));       // rows 3..7
        CHECK(f.humidityPct.has_value() == (n >= 46));       // rows 3..20, 33, 37..46
        CHECK(f.pressureHpa.has_value() == (n >= 42));       // rows 33, 37..42 and variant "...P"
        CHECK(f.launchTimerS.has_value() == (n >= 2) && f.burstTimerS.has_value() == (n >= 0x31) &&
              f.countdownS.has_value() == (n >= 0x32));
        CHECK(f.rs41->board.empty() == (n < 35));
    }
    {
        const SondeFix &f = dec.fix();
        CHECK(f.rs41->rowMask == all && f.subtype.view() == "RS41-SGP" && cuf::telemetryTypeName(f) == "RS41-SGP");
        CHECK(f.launchTimerS == 0x1234 && f.burstTimerS == 0x5678 && f.countdownS == 0xFFFF && f.countdownFrame == 151);
        CHECK(f.rs41->txMHz == 400.5f && f.rs41->firmware == 20215 && f.rs41->board.view() == "RSM412" &&
              f.rs41->cpuTempC == 30 && f.rs41->radioTempC == -10);
        CHECK(*f.temperatureC > -120 && *f.temperatureC < 60 && *f.humidityPct >= 0 && *f.humidityPct <= 100);
        CHECK(dec.cachedSondes() == 1 && dec.hasCached(f1) && !dec.hasCached(f2));
    }

    // hop: reset(), sonde B on f2 (no pressure sensor), reset(), back to A on f1
    dec.reset();
    CHECK(!dec.fix().rs41 && dec.fix().subtype.empty() && !dec.fix().launchTimerS && dec.cachedSondes() == 1);
    for (unsigned n = 0; n < 51; n++) CHECK(feedFrame(dec, b.air(), f2, nullptr) == RxResult::Ok);
    CHECK(dec.fix().serial.view() == "B2222222" && dec.fix().subtype.view() == "RS41-SG" && dec.fix().rs41->rowMask == all);
    CHECK(dec.fix().temperatureC && dec.fix().humidityPct && !dec.fix().pressureHpa);
    CHECK(dec.cachedSondes() == 2);

    dec.reset();
    {
        const Air air = a.air();  // row 0 again
        CHECK(feedFrame(dec, air, f1, nullptr) == RxResult::Ok);
        CHECK(feedFrame(stay, air, f1, nullptr) == RxResult::Ok);
        // one frame after coming back everything is there again, equal to never having left
        CHECK(dec.fix().rs41->rowMask == all && dec.fix().subtype.view() == "RS41-SGP");
        CHECK(dec.fix().temperatureC && dec.fix().humidityPct && dec.fix().pressureHpa);
        CHECK(sameFix(dec.fix(), stay.fix()));
    }
    // a frame with a bad status block after reset(): the cached rows are not used unconfirmed
    dec.reset();
    {
        std::vector<Block> blocks = a.blocks();
        blocks[0].badCrc = true;
        const Air air = onAir(assemble(blocks));
        CHECK(feedFrame(dec, air, f1, nullptr) == RxResult::Error);
        CHECK(feedFrame(stay, air, f1, nullptr) == RxResult::Error);
        CHECK(!dec.fix().temperatureC && !dec.fix().rs41 && dec.fix().hasPosition() && stay.fix().temperatureC);
        const Air good = a.air();
        CHECK(feedFrame(dec, good, f1, nullptr) == RxResult::Ok);
        CHECK(feedFrame(stay, good, f1, nullptr) == RxResult::Ok);
        CHECK(sameFix(dec.fix(), stay.fix()));
    }
    // the same frequency without reset() after a retune is treated like a new channel
    {
        CHECK(feedFrame(dec, b.air(), f2, nullptr) == RxResult::Ok);
        CHECK(dec.fix().serial.view() == "B2222222" && dec.fix().rs41->rowMask == all && !dec.fix().pressureHpa &&
              dec.fix().subtype.view() == "RS41-SG");
    }

    // eviction: four entries, the least recently used one goes
    Fixture c("C3333333"), d("D4444444"), e("E5555555");
    dec.reset();
    for (int n = 0; n < 3; n++) CHECK(feedFrame(dec, c.air(), f3, nullptr) == RxResult::Ok);
    dec.reset();
    for (int n = 0; n < 3; n++) CHECK(feedFrame(dec, d.air(), f4, nullptr) == RxResult::Ok);
    CHECK(dec.cachedSondes() == 4 && dec.hasCached(f1) && dec.hasCached(f2) && dec.hasCached(f3) && dec.hasCached(f4));
    dec.reset();
    CHECK(feedFrame(dec, a.air(), f1, nullptr) == RxResult::Ok);  // f1 used again: f2 is now the oldest
    CHECK(dec.fix().rs41->rowMask == all);
    dec.reset();
    CHECK(feedFrame(dec, e.air(), f5, nullptr) == RxResult::Ok);
    CHECK(dec.cachedSondes() == 4 && dec.hasCached(f5) && !dec.hasCached(f2) && dec.hasCached(f1) && dec.hasCached(f3) &&
          dec.hasCached(f4));
    dec.reset();
    CHECK(feedFrame(dec, b.air(), f2, nullptr) == RxResult::Ok);  // B starts from nothing; f3 goes
    CHECK(dec.fix().rs41->rowMask != all && std::popcount(dec.fix().rs41->rowMask) == 1 && dec.fix().subtype.empty());
    CHECK(!dec.hasCached(f3) && dec.hasCached(f2) && dec.cachedSondes() == 4);
    dec.reset();
    CHECK(feedFrame(dec, d.air(), f4, nullptr) == RxResult::Ok);
    CHECK(std::popcount(dec.fix().rs41->rowMask) == 4);  // rows of D from before are still there
    dec.reset();
    CHECK(feedFrame(dec, a.air(), f1, nullptr) == RxResult::Ok);
    CHECK(dec.fix().rs41->rowMask == all && dec.fix().launchTimerS == 0x1234 && dec.fix().countdownFrame == 151);

    // serial change on a frequency: after reset() ...
    Fixture z("Z9999999", "RS41-SGM");
    dec.reset();
    CHECK(feedFrame(dec, z.air(), f1, nullptr) == RxResult::Ok);
    CHECK(dec.fix().serial.view() == "Z9999999" && dec.fix().rs41->rowMask == 1 && dec.fix().subtype.empty() &&
          !dec.fix().launchTimerS && !dec.fix().burstTimerS && !dec.fix().countdownFrame && !dec.fix().temperatureC);
    CHECK(dec.cachedSondes() == 4);
    // ... and A does not come back with its old rows either
    dec.reset();
    CHECK(feedFrame(dec, a.air(), f1, nullptr) == RxResult::Ok);
    CHECK(std::popcount(dec.fix().rs41->rowMask) == 1 && !dec.fix().temperatureC && dec.fix().subtype.empty());
    // ... and while staying on the channel (everything of the old sonde goes, as in the old decoder)
    for (int n = 0; n < 50; n++) CHECK(feedFrame(dec, a.air(), f1, nullptr) == RxResult::Ok);
    CHECK(dec.fix().rs41->rowMask == all && dec.fix().temperatureC && dec.fix().subtype.view() == "RS41-SGP");
    {
        std::vector<Block> blocks = z.blocks();
        blocks.pop_back();  // no position block in the first frame of the new sonde
        CHECK(feedFrame(dec, onAir(assemble(blocks)), f1, nullptr) == RxResult::NoPosition);
        CHECK(dec.fix().serial.view() == "Z9999999" && std::popcount(dec.fix().rs41->rowMask) == 1 &&
              !dec.fix().temperatureC && !dec.fix().hasPosition() && !dec.fix().satellites && dec.fix().timeUtc);
    }

    // clearCache() forgets all of it
    dec.clearCache();
    CHECK(dec.cachedSondes() == 0 && dec.fix().serial.empty());
    CHECK(feedFrame(dec, d.air(), f4, nullptr) == RxResult::Ok);
    CHECK(std::popcount(dec.fix().rs41->rowMask) == 1 && dec.cachedSondes() == 1);
    return checks.count - before;
}

}  // namespace

// CUF_RS41_DUMP=<file>: writes one clean frame (the 312 bytes after the sync word) of a sonde
// "T1234567" at 60.1234 N 24.5678 E 12345 m, and runs no tests. firmware/bench sends this
// frame from the board's own test transmitter (firmware/bench/main/rs41_frame.inc).
int dumpFrame(const char *path)
{
    Rng rng(0x42454e43);
    Flight fl = makeFlight(rng, 0);
    std::memcpy(fl.serial, "T1234567", 8);
    std::vector<Block> blocks;
    blocks.push_back(statusBlock(rng, fl.serial, 4321, 27, 0, &fl.cal[0]));
    blocks.push_back(measBlock(rng, makeMeas(rng), true));
    blocks.push_back(timeBlock(rng, 2400, 123456000));
    blocks.push_back(Block{0x7D, randomBytes(rng, 89), false});
    blocks.push_back(positionBlock(rng, ecefOf(60.1234, 24.5678, 12345.0, rng), 9));
    const Air air = onAir(assemble(blocks));
    FILE *f = std::fopen(path, "w");
    if (!f) return 1;
    for (std::size_t i = 0; i < air.size(); i++) std::fprintf(f, "0x%02X,%s", air[i], i % 16 == 15 ? "\n" : " ");
    std::fclose(f);
    return 0;
}

// --- 4. the extra fields of the frame and XDATA -------------------------------------------------

long test_extra()
{
    const long before = checks.count;
    const std::uint32_t hz = 403700000;
    Fixture fx;
    Rs41Decoder dec;

    {  // a classic frame: status bytes, raw measurements, GPS channels, GPS raw, accuracy, one XDATA block
        std::vector<Block> b = fx.blocks();
        const std::uint8_t status[11] = {0x34, 0x12, 2, 0xF6, 0x01, 0x80, 0x20, 0x03, 7, 50, fx.fl.row};
        std::memcpy(&b[0].payload[13], status, 11);
        std::memset(&b[2].payload[6], 0, 24);
        b[2].payload[6] = 5;
        b[2].payload[7] = 0xBF;   // quality 5, level 31
        b[2].payload[10] = 17;
        b[2].payload[11] = 0x40;  // quality 2, level 0
        b[2].payload[28] = 30;
        b[2].payload[29] = 0xEA;  // quality 7, level 10
        put32(b[3].payload, 0, 20123456);
        b[3].payload[4] = 0xC5;
        b[4].payload[19] = 12;
        b[4].payload[20] = 23;
        const std::string text = "0501A2B3";
        Block x{0x7E, std::vector<uint8_t>(1 + text.size(), 1), false};
        std::copy(text.begin(), text.end(), x.payload.begin() + 1);
        b.push_back(x);
        CHECK(feedFrame(dec, onAir(assemble(b)), hz, nullptr, 312) == RxResult::Ok);
        const SondeFix &f = dec.fix();
        CHECK(f.rs41x.has_value());
        const cuf::Rs41Extra &e = *f.rs41x;
        CHECK((e.has & cuf::Rs41Extra::kStatus) && e.flightMode == 0x1234 && e.cryptoMode == 2 && e.referenceTempC == -10);
        CHECK(e.errorFlags == 0x8001 && e.heaterPwm == 0x0320 && e.txPower == 7 && e.highestSubframe == 50 &&
              e.statusSubframe == fx.fl.row);
        CHECK((e.has & cuf::Rs41Extra::kMeasurement) && e.rawTemp[0] == 160000 && e.rawTemp[1] == 130000 && e.rawTemp[2] == 190000);
        CHECK(e.rawHumidity[0] == 185000 && e.rawHumidity[1] == 130000 && e.rawTempHumi[2] == 190000);
        CHECK((e.has & cuf::Rs41Extra::kPressure) && e.rawPressure[0] == 160000 && e.rawPressure[2] == 190000 && e.ptuRaw == 1234);
        CHECK(e.satelliteCount == 3 && e.satellites[0].prn == 5 && e.satellites[0].quality == 0xBF &&
              e.satellites[1].prn == 17 && e.satellites[2].prn == 30 && e.satellites[2].quality == 0xEA);
        CHECK((e.has & cuf::Rs41Extra::kGpsRaw) && e.gpsMinPr == 20123456u && e.gpsRawStatus == 0xC5);
        CHECK((e.has & cuf::Rs41Extra::kGpsAccuracy) && e.gpsSpeedAccuracy == 12 && e.gpsPdop == 23);
        CHECK(e.xdata.view() == "0501A2B3");
        // only row 0 is known: nothing from the later calibration rows yet
        CHECK(!(e.has & (cuf::Rs41Extra::kRow50 | cuf::Rs41Extra::kMainboardSerial | cuf::Rs41Extra::kPressureSerial)));
    }
    {  // the next frame without XDATA: nothing is carried over
        CHECK(feedFrame(dec, fx.air(), hz, nullptr, 312) == RxResult::Ok);
        CHECK(dec.fix().rs41x.has_value() && dec.fix().rs41x->xdata.empty());
    }
    {  // two XDATA blocks, the second not text: joined with '#', the second as hex of the whole block
        std::vector<Block> b = fx.blocks();
        b.push_back(Block{0x7E, {1, 'A', 'B', '1'}, false});
        b.push_back(Block{0x7E, {2, 0x00, 0xFF, '"'}, false});
        CHECK(feedFrame(dec, onAir(assemble(b)), hz, nullptr, 312) == RxResult::Ok);
        CHECK(dec.fix().rs41x->xdata.view() == "AB1#raw:0200ff22");
    }
    {  // a block longer than the field: cut, never past the buffer
        std::vector<Block> b = fx.blocks();
        b[3] = Block{0x7E, std::vector<std::uint8_t>(89, 0x01), false};
        CHECK(feedFrame(dec, onAir(assemble(b)), hz, nullptr, 312) == RxResult::Ok);
        const cuf::Rs41Extra &e = *dec.fix().rs41x;
        CHECK(e.xdata.view().size() == 95 && e.xdata.view().substr(0, 8) == "raw:0101");
        CHECK(!(e.has & cuf::Rs41Extra::kGpsRaw));
    }
    {  // a frame with a broken block gives no extra fields at all
        std::vector<Block> b = fx.blocks();
        b.push_back(Block{0x7E, {1, 'Z', 'Z'}, true});
        CHECK(feedFrame(dec, onAir(assemble(b)), hz, nullptr, 312) == RxResult::Error);
        CHECK(!dec.fix().rs41x.has_value());
    }
    {  // the satellite block of the newer GNSS frames: numbers from the bit field, status nibbles in order
        Rng r2(7);
        Block sat{0x83, std::vector<std::uint8_t>(41, 0), false};
        sat.payload[4] = 0x09;       // satellites 1 and 4
        sat.payload[4 + 3] = 0x80;   // 32
        sat.payload[4 + 4] = 0x01;   // 33: not a GPS number, left out, but it uses a status place
        sat.payload[4 + 20] = 0x80;  // 168
        sat.payload[25] = 0x0A;      // 1: status 10; 4: status 0 = not listed
        sat.payload[26] = 0x57;      // 32: status 7; 33: status 5
        sat.payload[27] = 0x03;      // 168: status 3
        std::vector<Block> b = {statusBlock(r2, fx.fl.serial, ++fx.fl.frameNr, 27, 3, &fx.fl.cal[48]),
                                positionDateBlock(r2, ecefOf(fx.fl.lat, fx.fl.lon, fx.fl.alt, r2), 2026, 12, 27, 12, 0, 0, 50), sat};
        CHECK(feedFrame(dec, onAir(assemble(b)), hz, nullptr, 312) == RxResult::Ok);
        const cuf::Rs41Extra &e = *dec.fix().rs41x;
        CHECK(e.satellitesGnss && e.satelliteCount == 2 && e.satellites[0].prn == 1 && e.satellites[0].quality == 10 &&
              e.satellites[1].prn == 32 && e.satellites[1].quality == 7);
        // the short block of the old test data: satellite count as before, no list
        b[2] = satBlock(r2, 0x0000000F);
        b[0] = statusBlock(r2, fx.fl.serial, ++fx.fl.frameNr, 27, 4, &fx.fl.cal[64]);
        CHECK(feedFrame(dec, onAir(assemble(b)), hz, nullptr, 312) == RxResult::Ok);
        CHECK(dec.fix().rs41x->satelliteCount == 0 && !dec.fix().rs41x->satellitesGnss && dec.fix().satellites == 4);
    }
    {  // after all 51 rows: serial numbers and the counters of row 50
        Rs41Decoder d2;
        Fixture f2("U7654321");
        std::memcpy(&f2.fl.cal[0x22C], "R1234567\0\0", 10);
        std::memcpy(&f2.fl.cal[0x243], "P7654321  ", 10);
        f2.fl.cal[0x02B] = 1;
        f2.fl.cal[0x320] = 0x10;
        f2.fl.cal[0x321] = 0x27;
        f2.fl.cal[0x322] = 0x7B;
        f2.fl.cal[0x323] = 0x00;
        f2.fl.cal[0x326] = 4;
        f2.fl.cal[0x327] = 2;
        f2.fl.cal[0x32C] = 9;
        f2.fl.cal[0x32D] = 3;
        for (int i = 0; i < 51; i++) CHECK(feedFrame(d2, f2.air(), hz, nullptr, 312) == RxResult::Ok);
        const cuf::Rs41Extra &e = *d2.fix().rs41x;
        CHECK((e.has & cuf::Rs41Extra::kMainboardSerial) && e.mainboardSerial.view() == "R1234567");
        CHECK((e.has & cuf::Rs41Extra::kPressureSerial) && e.pressureSensorSerial.view() == "P7654321");
        CHECK((e.has & cuf::Rs41Extra::kBurstkill) && e.burstkillStatus == 1);
        CHECK((e.has & cuf::Rs41Extra::kRow50) && e.framesUntilKill == 10000 && e.launchHeightM == 123 && e.powerLevel == 4 &&
              e.softwareResets == 2 && e.discardedGpsPackets == 9 && e.gpsPacketsMissing == 3);
    }
    return checks.count - before;
}

int main()
{
    old_rs41_init();
    if (const char *path = std::getenv("CUF_RS41_DUMP")) return dumpFrame(path);
    Rng rng(0x52533431);
    Tally t;
    const long ne = test_equivalence(rng, t);
    // the random frames must have reached the interesting cases
    CHECK(t.ok > 2000 && t.noPosition > 300 && t.error > 1000 && t.corrected > 1000 && t.uncorrectable > 500);
    CHECK(t.temperature > 2000 && t.humidity > 500 && t.pressure > 300 && t.nonFinite > 20 && t.subtype > 2000 &&
          t.fullCalibration > 500);
    const long nc = test_contract();
    const long nk = test_calibration();
    const long nx = test_extra();
    printf("CUFSonde RS41 decoder: all %ld checks passed (old decoder, compiled: %ld checks on %ld frames of %ld sondes - "
           "%ld ok, %ld no position, %ld error, %ld corrected, %ld beyond correction, %ld with temperature, "
           "%ld humidity, %ld pressure, %ld full calibration; contract: %ld; calibration cache: %ld; extra fields: %ld)\n",
           checks.count, ne, t.frames, t.serialChanges, t.ok, t.noPosition, t.error, t.corrected, t.uncorrectable,
           t.temperature, t.humidity, t.pressure, t.fullCalibration, nc, nk, nx);
}
