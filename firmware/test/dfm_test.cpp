// SPDX-License-Identifier: GPL-3.0-or-later
// Host tests of cuf::DfmDecoder (firmware/components/decoders/src/dfm). Built and run by
// run-dfm-tests.sh, which also compiles the unmodified old rdz-reference/DFM.cpp next to the
// stand-in headers of dfm_shim/; "old" below is that compiled code, driven through its own
// DFM::setup() and DFM::receive().
//
// There are no recorded DFM signals in the repository. All input comes from the frame
// synthesiser below (CFG + DAT1 + DAT2 nibbles -> Hamming(8,4) -> interleave -> Manchester ->
// raw bits after the 32 bit sync pattern, either polarity, any bit offset, noise around).
// The synthesiser is the inverse of the decoding steps and of the field layout as the old
// code reads them; it is not checked against a real sonde.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "cuf/decoders/dfm.hpp"
#include "cuf/dsp/timeconv.hpp"
#include "cuf/fake_clock.hpp"
#include "cuf/fake_radio.hpp"
#include "cuf/rx_session.hpp"
#include "testutil.hpp"

// the old decoder
#include "DFM.h"
#include "Radio.h"
#include "Sonde.h"
extern DFM dfm;

namespace {
Checks checks;
unsigned long g_now = 0;
}  // namespace

// --- what the old DFM.cpp needs from Arduino and its base class --------------------------
unsigned long millis() { return g_now; }
void delay(unsigned long ms)
{
    if (radio.empty()) g_now += ms;  // time passes only while nothing is waiting
    radio.gate = true;               // the next byte has arrived
}
int DecoderBase::setup(decoderSetupCfg &, uint16_t, uint16_t) { return 0; }

namespace {

using cuf::DfmDecoder;
using cuf::FeedStatus;
using cuf::RxMeta;
using cuf::SondeFix;
using cuf::WindowEnd;

// --- frame synthesiser -------------------------------------------------------------------

constexpr std::uint32_t kSyncNormal = 0x9A995A55u;    // DFM09
constexpr std::uint32_t kSyncInverted = 0x6566A5AAu;  // DFM06, DFM17
constexpr int kFrameRawBits = 32 + 33 * 16;           // 560

struct Frame {
    std::uint8_t cfg[7];  // nibbles
    std::uint8_t d1[13];
    std::uint8_t d2[13];
};

Frame makeFrame(const std::uint8_t cfg[4], const std::uint8_t d1[7], const std::uint8_t d2[7])
{
    Frame f{};
    for (int i = 0; i < 3; i++) {
        f.cfg[2 * i] = cfg[i] >> 4;
        f.cfg[2 * i + 1] = cfg[i] & 0xF;
    }
    f.cfg[6] = cfg[3] & 0xF;
    for (int i = 0; i < 6; i++) {
        f.d1[2 * i] = d1[i] >> 4;
        f.d1[2 * i + 1] = d1[i] & 0xF;
        f.d2[2 * i] = d2[i] >> 4;
        f.d2[2 * i + 1] = d2[i] & 0xF;
    }
    f.d1[12] = d1[6] & 0xF;
    f.d2[12] = d2[6] & 0xF;
    return f;
}

// Extended Hamming(8,4): 4 data bits (MSB first) then 4 parity bits, parity check matrix H
// of DFM.h.
void hammingEncode(std::uint8_t nibble, std::uint8_t code[8])
{
    const std::uint8_t d0 = (nibble >> 3) & 1, d1 = (nibble >> 2) & 1, d2 = (nibble >> 1) & 1, d3 = nibble & 1;
    code[0] = d0;
    code[1] = d1;
    code[2] = d2;
    code[3] = d3;
    code[4] = d1 ^ d2 ^ d3;
    code[5] = d0 ^ d2 ^ d3;
    code[6] = d0 ^ d1 ^ d3;
    code[7] = d0 ^ d1 ^ d2;
}

constexpr int kBlockOffset[3] = {0, 56, 160};
constexpr int kBlockWords[3] = {7, 13, 13};

// Index of the raw bit (within the 560 of a frame) that carries bit j of code word i of
// block 0 (CFG), 1 (DAT1) or 2 (DAT2). Its Manchester partner is the next raw bit.
int rawIndex(int block, int i, int j) { return 32 + 2 * (kBlockOffset[block] + kBlockWords[block] * j + i); }

// The 560 raw bits of a frame as the radio delivers them.
std::array<std::uint8_t, kFrameRawBits> frameRawBits(const Frame &f, bool inverted)
{
    std::array<std::uint8_t, 264> data{};
    const std::uint8_t *nib[3] = {f.cfg, f.d1, f.d2};
    for (int b = 0; b < 3; b++) {
        const int L = kBlockWords[b];
        for (int i = 0; i < L; i++) {
            std::uint8_t code[8];
            hammingEncode(nib[b][i], code);
            for (int j = 0; j < 8; j++) data[static_cast<std::size_t>(kBlockOffset[b] + L * j + i)] = code[j] ? 0 : 1;
        }
    }
    std::array<std::uint8_t, kFrameRawBits> raw{};
    const std::uint32_t sync = inverted ? kSyncInverted : kSyncNormal;
    for (int i = 0; i < 32; i++) raw[static_cast<std::size_t>(i)] = (sync >> (31 - i)) & 1;
    for (int i = 0; i < 264; i++) {
        const std::uint8_t x = inverted ? (data[static_cast<std::size_t>(i)] ^ 1) : data[static_cast<std::size_t>(i)];
        raw[static_cast<std::size_t>(32 + 2 * i)] = x;
        raw[static_cast<std::size_t>(33 + 2 * i)] = x ^ 1;
    }
    return raw;
}

struct Stream {
    std::vector<std::uint8_t> bits;

    void noise(Rng &rng, std::size_t n)
    {
        for (std::size_t i = 0; i < n; i++) bits.push_back(rng.u8() & 1);
    }
    void zeros(std::size_t n) { bits.insert(bits.end(), n, 0); }
    void frame(const Frame &f, bool inverted, const std::vector<int> &flips = {})
    {
        auto raw = frameRawBits(f, inverted);
        for (int k : flips) raw[static_cast<std::size_t>(k)] ^= 1;
        bits.insert(bits.end(), raw.begin(), raw.end());
    }
    std::vector<std::uint8_t> bytes() const
    {
        std::vector<std::uint8_t> out((bits.size() + 7) / 8, 0);
        for (std::size_t i = 0; i < bits.size(); i++) {
            if (bits[i]) out[i / 8] |= static_cast<std::uint8_t>(0x80 >> (i % 8));
        }
        return out;
    }
};

// --- a simulated sonde ---------------------------------------------------------------------

using Pair = std::array<int, 2>;
// DAT block patterns seen on DFM sondes (comment at the top of the old DFM.cpp)
const std::vector<Pair> kPatternA = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {8, 0}};
const std::vector<Pair> kPatternB = {{1, 2}, {3, 4}, {5, 6}, {7, 8}};
const std::vector<Pair> kPatternC = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {8, 15}};
const std::vector<Pair> kPatternD = {{0, 1}, {2, 3}, {4, 5}, {6, 7}};  // no date block

struct SondeSim {
    bool inverted = false;
    int measChannels = 10;           // CFG channels 0..measChannels-1 carry measurements
    std::uint8_t serialChan = 0xA;   // channel that carries the serial number
    bool twoHalves = true;           // serial in two frames (16 bit each) or in one (6 digits)
    std::uint32_t serial = 0;
    std::uint8_t mode = 0;           // DAT0 byte 2: selects the layout of blocks 0..4
    std::uint32_t measVal[16] = {};  // 20 bit
    std::uint8_t measExp[16] = {};
    std::int32_t lat = 0, lon = 0;   // 1e-7 degrees
    std::uint32_t alt = 0;           // cm
    std::uint16_t hs = 0, dir = 0;   // cm/s, 0.01 degrees
    std::int16_t vv = 0;             // cm/s
    std::uint16_t msec = 0;
    std::uint8_t counter = 0;
    int year = 2026, month = 12, day = 27, hour = 11, minute = 30;
    std::uint8_t sats = 9;
    int cfgIdx = 0;
    int half = 0;
    bool moving = true;              // false: no GPS fix, position stays as it is

    void cfg(std::uint8_t b[4])
    {
        const int c = cfgIdx;
        cfgIdx = (cfgIdx + 1) % (measChannels + 1);
        if (c < measChannels) {
            b[0] = static_cast<std::uint8_t>((c << 4) | (measExp[c] & 0xF));
            b[1] = static_cast<std::uint8_t>(measVal[c] >> 12);
            b[2] = static_cast<std::uint8_t>(measVal[c] >> 4);
            b[3] = measVal[c] & 0xF;
        } else if (twoHalves) {
            const std::uint32_t word = half == 0 ? (serial >> 16) : (serial & 0xFFFF);
            b[0] = static_cast<std::uint8_t>((serialChan << 4) | 0xC);
            b[1] = static_cast<std::uint8_t>(word >> 8);
            b[2] = static_cast<std::uint8_t>(word);
            b[3] = static_cast<std::uint8_t>(half);
            half ^= 1;
        } else {
            b[0] = static_cast<std::uint8_t>((serialChan << 4) | ((serial >> 20) & 0xF));
            b[1] = static_cast<std::uint8_t>(serial >> 12);
            b[2] = static_cast<std::uint8_t>(serial >> 4);
            b[3] = serial & 0xF;
        }
    }

    bool newLayout() const { return mode >= 3 && mode <= 4; }

    static void put32(std::uint8_t *b, std::uint32_t v)
    {
        b[0] = static_cast<std::uint8_t>(v >> 24);
        b[1] = static_cast<std::uint8_t>(v >> 16);
        b[2] = static_cast<std::uint8_t>(v >> 8);
        b[3] = static_cast<std::uint8_t>(v);
    }
    static void put16(std::uint8_t *b, std::uint16_t v)
    {
        b[0] = static_cast<std::uint8_t>(v >> 8);
        b[1] = static_cast<std::uint8_t>(v);
    }

    void dat(int n, std::uint8_t b[7], Rng &rng)
    {
        for (int i = 0; i < 6; i++) b[i] = rng.u8();
        b[6] = static_cast<std::uint8_t>(n);
        switch (n) {
        case 0:
            b[2] = mode;
            b[3] = counter;
            if (newLayout()) {
                put16(b, msec);
                put16(b + 4, hs);
            }
            break;
        case 1:
            if (newLayout()) {
                put32(b, static_cast<std::uint32_t>(lat));
                put16(b + 4, dir);
            } else {
                put16(b + 4, msec);
            }
            break;
        case 2:
            if (newLayout()) {
                put32(b, static_cast<std::uint32_t>(lon));
                put16(b + 4, static_cast<std::uint16_t>(vv));
            } else {
                put32(b, static_cast<std::uint32_t>(lat));
                put16(b + 4, hs);
            }
            break;
        case 3:
            if (newLayout()) {
                put32(b, alt);
            } else {
                put32(b, static_cast<std::uint32_t>(lon));
                put16(b + 4, dir);
            }
            break;
        case 4:
            if (!newLayout()) {
                put32(b, alt);
                put16(b + 4, static_cast<std::uint16_t>(vv));
            }
            break;
        case 8:
            b[0] = static_cast<std::uint8_t>(year >> 4);
            b[1] = static_cast<std::uint8_t>(((year & 0xF) << 4) | month);
            b[2] = static_cast<std::uint8_t>((day << 3) | (hour >> 2));
            b[3] = static_cast<std::uint8_t>(((hour & 3) << 6) | minute);
            b[4] = sats;
            break;
        default:
            break;
        }
    }

    Frame frame(Pair p, Rng &rng)
    {
        std::uint8_t c[4], a[7], b[7];
        cfg(c);
        dat(p[0], a, rng);
        dat(p[1], b, rng);
        return makeFrame(c, a, b);
    }

    // one second later
    void advance()
    {
        counter++;
        msec = static_cast<std::uint16_t>(msec + 1000);
        if (msec >= 60000) {
            msec = static_cast<std::uint16_t>(msec - 60000);
            if (minute < 59) minute++;
        }
        if (moving) {
            lat += 137;
            lon -= 211;
            alt += 520;
        }
    }

    void cycle(Stream &s, const std::vector<Pair> &pattern, Rng &rng)
    {
        for (Pair p : pattern) s.frame(frame(p, rng), inverted);
        advance();
    }
};

// Measurement channels that give a temperature in range and a battery voltage.
void plausibleMeasurements(SondeSim &s)
{
    for (int c = 0; c < 16; c++) {
        s.measVal[c] = 0x10000u + static_cast<std::uint32_t>(c) * 0x1111u;
        s.measExp[c] = 0;
    }
    // T channel 0, reference channels 3 and 4: R = (f-f1)/(f2/Rf)
    s.measVal[0] = 9000;
    s.measVal[3] = 1000;
    s.measVal[4] = 400000;
    // with a pressure sensor the same on channels 1, 5, 6
    s.measVal[1] = 12000;
    s.measVal[5] = 2000;
    s.measVal[6] = 500000;
    s.measExp[6] = 1;  // 250000
}

SondeSim dfm09()
{
    SondeSim s;
    s.inverted = false;
    s.measChannels = 10;
    s.serialChan = 0xA;
    s.twoHalves = true;
    s.serial = 0x01175C29u;  // 18308137
    s.mode = 0;
    plausibleMeasurements(s);
    s.measVal[5] = 0x1450u << 4;  // battery 5.200 V on channel 5
    s.lat = 601234567;
    s.lon = 249876543;
    s.alt = 1234567;
    s.hs = 1234;
    s.dir = 27015;
    s.vv = -456;
    s.msec = 12345;
    s.counter = 77;
    return s;
}

SondeSim dfm17()
{
    SondeSim s;
    s.inverted = true;
    s.measChannels = 11;
    s.serialChan = 0xB;
    s.twoHalves = true;
    s.serial = 0x0142A7F3u;  // 21145587
    s.mode = 3;
    plausibleMeasurements(s);
    s.measVal[5] = 0x0CE4u << 4;  // battery 3.300 V
    s.lat = -337654321;
    s.lon = 1512345678;
    s.alt = 2876500;
    s.hs = 2511;
    s.dir = 4522;
    s.vv = 512;
    s.msec = 40000;
    s.counter = 200;
    return s;
}

SondeSim dfm06()
{
    SondeSim s;
    s.inverted = true;
    s.measChannels = 6;
    s.serialChan = 0x6;
    s.twoHalves = false;
    s.serial = 0x123456u;
    s.mode = 0;
    plausibleMeasurements(s);
    s.lat = 481234500;
    s.lon = 115432100;
    s.alt = 987600;
    s.hs = 800;
    s.dir = 9000;
    s.vv = 498;
    s.msec = 5000;
    return s;
}

// --- driving the old decoder ----------------------------------------------------------------

SondeData &oldData() { return sonde.si()->d; }

// Brings the old decoder to the state of a newly selected channel that has never received
// anything. Its bit search state is function-static and survives setup(): zeros until
// receive() times out finish any frame in progress.
void oldFresh()
{
    radio.fifo.assign(80, 0);
    radio.pos = 0;
    while (dfm.receive() != RX_TIMEOUT) {
    }
    radio.fifo.clear();
    radio.pos = 0;
    radio.rssiCalls = 0;
    sonde.info = SondeInfo{};
    oldData().temperature = NAN;  // "not known"; the old record has no such state
    dfm.setup(403000000.0f, 0);
}

struct OldWindow {
    int result = RX_TIMEOUT;
    std::size_t consumed = 0;  // bytes the old receive() read
    bool verdict = false;      // it returned before its 1300 ms were over
    long syncs = 0;            // sync patterns it found
    SondeData data{};
};

OldWindow oldReceive()
{
    OldWindow w;
    const std::size_t pos0 = radio.pos;
    const long rssi0 = radio.rssiCalls;
    const unsigned long t0 = g_now;
    w.result = dfm.receive();
    w.consumed = radio.pos - pos0;
    w.verdict = (g_now - t0) < 1300;
    w.syncs = radio.rssiCalls - rssi0;
    w.data = oldData();
    return w;
}

// What the new decoder has to report for an old window. The two documented differences:
// a complete cycle without position is NoPosition, and a time-out after a sync pattern is
// Error.
cuf::RxResult expectedResult(const OldWindow &w)
{
    switch (w.result) {
    case RX_OK: return (w.data.validPos & 0x03) == 0x03 ? cuf::RxResult::Ok : cuf::RxResult::NoPosition;
    case RX_ERROR: return cuf::RxResult::Error;
    default: return w.syncs > 0 ? cuf::RxResult::Error : cuf::RxResult::Timeout;
    }
}

// The "type" string of the old json.cpp getType(), except that an unknown channel count
// always gives DFMx<hex> (there: only for channels below 8, see dfm.cpp).
std::string expectedSubtype(std::int8_t subtype)
{
    if (subtype == 0) return "";
    const unsigned u = static_cast<std::uint8_t>(subtype);
    if ((u & 0xF) == DFM_UNK) {
        char buf[8];
        snprintf(buf, sizeof buf, "DFMx%X", u >> 4);
        return buf;
    }
    return dfmSubtypeLong[u & 0xF];
}

template <typename T, typename U>
void checkField(const std::optional<T> &now, bool valid, U old)
{
    CHECK(now.has_value() == valid);
    if (valid) {
        const T expect = static_cast<T>(old);
        CHECK(std::memcmp(&*now, &expect, sizeof expect) == 0);
    }
}

// Every result field of the new decoder against the record the old one wrote.
void compareWithOld(const SondeFix &f, const SondeData &o)
{
    CHECK(f.type == cuf::SondeType::Dfm);
    if (o.validID) {
        CHECK(f.id.view() == o.id);
        CHECK(f.serial.view() == o.ser);
    } else {
        CHECK(f.id.empty());
        CHECK(f.serial.empty());
    }
    CHECK(f.subtype.view() == expectedSubtype(o.subtype));
    checkField(f.latitudeDeg, o.validPos & 0x01, o.lat);
    checkField(f.longitudeDeg, o.validPos & 0x02, o.lon);
    checkField(f.altitudeM, o.validPos & 0x04, o.alt);
    checkField(f.verticalMs, o.validPos & 0x08, o.vs);
    checkField(f.horizontalMs, o.validPos & 0x10, o.hs);
    checkField(f.headingDeg, o.validPos & 0x20, o.dir);
    checkField(f.satellites, o.validPos & 0x40, o.sats);
    // the old record starts with 0 in these and cannot say "not yet"
    CHECK(f.timeUtc.value_or(0) == o.time);
    CHECK(f.virtualFrame.value_or(0) == o.vframe);
    CHECK(f.timeUtc.has_value() == f.virtualFrame.has_value());
    CHECK(f.frame.value_or(0) == o.frame);
    CHECK(f.timeMs == 0);
    // Not bit for bit: the old log() is the one for float or for double, depending on the compiler.
    CHECK(f.temperatureC.has_value() == !std::isnan(o.temperature));
    if (f.temperatureC) CHECK(std::fabs(*f.temperatureC - o.temperature) < 0.001f);
    checkField(f.batteryV, o.batteryVoltage >= 0, o.batteryVoltage);
    CHECK(!f.humidityPct && !f.pressureHpa && !f.humiditySensorTempC && !f.rs41);
    CHECK(!f.launchTimerS && !f.burstTimerS && !f.countdownS && !f.countdownFrame);
}

// --- driving the new decoder directly ------------------------------------------------------

RxMeta metaAt(std::uint32_t hz)
{
    RxMeta m;
    m.frequencyHz = hz;
    return m;
}

// All bytes as consecutive receive windows on one frequency.
std::vector<cuf::RxResult> receiveAll(DfmDecoder &dec, std::uint32_t hz, const std::vector<std::uint8_t> &bytes,
                                      std::size_t chunk = 16)
{
    std::vector<cuf::RxResult> results;
    const RxMeta meta = metaAt(hz);
    std::size_t pos = 0;
    while (pos < bytes.size()) {
        dec.begin();
        FeedStatus st = FeedStatus::More;
        while (pos < bytes.size() && st != FeedStatus::FrameReady) {
            const std::size_t n = std::min(chunk, bytes.size() - pos);
            st = dec.feed(std::span<const std::uint8_t>(bytes.data() + pos, n), meta);
            pos += n;
        }
        results.push_back(dec.end(st == FeedStatus::FrameReady ? WindowEnd::FrameReady : WindowEnd::Timeout));
    }
    return results;
}

std::vector<std::uint8_t> cycles(SondeSim &sim, int n, const std::vector<Pair> &pattern, Rng &rng,
                                 std::size_t leadNoiseBits = 37)
{
    Stream s;
    s.noise(rng, leadNoiseBits);
    for (int i = 0; i < n; i++) sim.cycle(s, pattern, rng);
    return s.bytes();
}

float scaled(std::int32_t raw, double factor)
{
    float v = static_cast<float>(raw);
    v = static_cast<float>(v * factor);
    return v;
}

// --- 1. equivalence with the compiled old decoder over random scenarios -------------------

struct Coverage {
    long windows = 0, ok = 0, nopos = 0, error = 0, timeout = 0, timeoutAfterSync = 0;
    long idWindows = 0, idLost = 0, temperature = 0, battery = 0, newLayout = 0, frames = 0;
    std::set<std::string> subtypes;
    std::set<std::string> ids;
};

SondeSim randomSonde(Rng &rng)
{
    struct Model {
        bool inverted;
        int measChannels;
        std::uint8_t serialChan;
        bool twoHalves;
    };
    static const Model models[] = {
        {true, 6, 0x6, false},    // DFM06
        {true, 7, 0x7, false},    // PS15 / DFM06P
        {true, 8, 0x8, false},
        {false, 10, 0xA, true},   // DFM09
        {true, 10, 0xA, true},    // DFM17 with the DFM09 channel count
        {true, 11, 0xB, true},    // DFM17
        {false, 12, 0xC, true},   // DFM09P
        {true, 12, 0xC, true},    // DFM17
        {true, 13, 0xD, true},    // DFM17P
        {false, 9, 0x9, true},    // unknown models
        {false, 14, 0xE, true},
        {true, 15, 0xF, false},
        {false, 5, 0x5, false},
        {false, 3, 0xA, true},    // short rotation: the serial comes round quickly
        {true, 2, 0x6, false},
        {true, 4, 0xC, true},
    };
    const Model &m = models[rng.below(std::size(models))];
    SondeSim s;
    s.inverted = rng.below(8) == 0 ? !m.inverted : m.inverted;
    s.measChannels = m.measChannels;
    s.serialChan = m.serialChan;
    s.twoHalves = m.twoHalves;
    if (m.twoHalves) {
        s.serial = rng.below(4) == 0 ? rng.u32() : (0x01000000u + rng.below(0x00FFFFFFu));
    } else {
        // six digits; now and then one that is not a decimal digit (rejected by the old code)
        s.serial = 0;
        for (int i = 0; i < 6; i++) s.serial = (s.serial << 4) | (rng.below(40) == 0 ? 0xB : rng.below(10));
    }
    static const std::uint8_t modes[] = {0, 0, 0, 1, 2, 3, 3, 4, 5, 0x40};
    s.mode = modes[rng.below(std::size(modes))];
    if (rng.below(3) == 0) {
        for (int c = 0; c < 16; c++) {
            s.measVal[c] = rng.u32() & 0xFFFFF;
            s.measExp[c] = static_cast<std::uint8_t>(rng.below(16));
        }
    } else {
        plausibleMeasurements(s);
        s.measVal[0] = 1500 + rng.below(300000);
        s.measVal[1] = 2500 + rng.below(300000);
        s.measVal[4] = 100000 + rng.below(900000);
        s.measVal[6] = 100000 + rng.below(900000);
        s.measExp[6] = static_cast<std::uint8_t>(rng.below(3));
        s.measVal[5] = (2000 + rng.below(5000)) << 4;
        s.measVal[7] = (2000 + rng.below(5000)) << 4;
    }
    if (rng.below(8) == 0) {
        s.moving = false;  // no GPS fix: zeros
    } else {
        s.lat = static_cast<std::int32_t>(rng.below(1700000000u)) - 850000000;
        s.lon = static_cast<std::int32_t>(rng.below(3600000000u) - 1800000000u);
        s.alt = rng.below(3500000);
        s.hs = static_cast<std::uint16_t>(rng.below(6000));
        s.dir = static_cast<std::uint16_t>(rng.below(36000));
        s.vv = static_cast<std::int16_t>(static_cast<int>(rng.below(4000)) - 2000);
    }
    s.msec = static_cast<std::uint16_t>(rng.below(60000));
    s.counter = rng.u8();
    s.year = 2019 + static_cast<int>(rng.below(12));
    s.month = 1 + static_cast<int>(rng.below(12));
    s.day = 1 + static_cast<int>(rng.below(28));
    s.hour = static_cast<int>(rng.below(24));
    s.minute = static_cast<int>(rng.below(50));
    s.sats = static_cast<std::uint8_t>(rng.below(13));
    s.cfgIdx = static_cast<int>(rng.below(static_cast<std::uint32_t>(s.measChannels + 1)));
    return s;
}

std::vector<int> randomErrors(Rng &rng)
{
    std::vector<int> flips;
    const std::uint32_t kind = rng.below(100);
    if (kind < 60) {
        // clean
    } else if (kind < 72) {
        // single errors in different code words: corrected
        const int n = 1 + static_cast<int>(rng.below(6));
        for (int k = 0; k < n; k++) {
            const int b = static_cast<int>(rng.below(3));
            flips.push_back(rawIndex(b, static_cast<int>(rng.below(static_cast<std::uint32_t>(kBlockWords[b]))),
                                     static_cast<int>(rng.below(8))));
        }
    } else if (kind < 80) {
        // two errors in one code word: not correctable
        const int b = static_cast<int>(rng.below(3));
        const int i = static_cast<int>(rng.below(static_cast<std::uint32_t>(kBlockWords[b])));
        const int j = static_cast<int>(rng.below(8));
        flips.push_back(rawIndex(b, i, j));
        flips.push_back(rawIndex(b, i, (j + 1 + static_cast<int>(rng.below(7))) % 8));
    } else if (kind < 86) {
        // five corrected errors in one DAT block: the old code drops the block
        const int b = 1 + static_cast<int>(rng.below(2));
        const int first = static_cast<int>(rng.below(8));
        for (int k = 0; k < 5; k++) flips.push_back(rawIndex(b, first + k, static_cast<int>(rng.below(8))));
    } else if (kind < 90) {
        flips.push_back(static_cast<int>(rng.below(32)));  // sync pattern damaged: frame not seen
    } else if (kind < 95) {
        const int n = 1 + static_cast<int>(rng.below(12));
        for (int k = 0; k < n; k++) flips.push_back(static_cast<int>(rng.below(kFrameRawBits)));
    } else {
        // only second halves of Manchester pairs: the decoder does not look at them
        const int n = 1 + static_cast<int>(rng.below(40));
        for (int k = 0; k < n; k++) flips.push_back(33 + 2 * static_cast<int>(rng.below(264)));
    }
    return flips;
}

std::vector<std::uint8_t> randomScenario(Rng &rng, Coverage &cov)
{
    Stream s;
    s.noise(rng, rng.below(200));
    SondeSim sim = randomSonde(rng);
    const int frames = 20 + static_cast<int>(rng.below(160));
    int made = 0;
    while (made < frames) {
        const std::uint32_t pick = rng.below(20);
        const std::vector<Pair> &pattern = pick < 9 ? kPatternC : pick < 14 ? kPatternA : pick < 17 ? kPatternB : kPatternD;
        for (Pair p : pattern) {
            Frame f = sim.frame(p, rng);
            if (rng.below(60) == 0) {
                // anything at all
                for (auto &n : f.cfg) n = rng.u8() & 0xF;
                for (auto &n : f.d1) n = rng.u8() & 0xF;
                for (auto &n : f.d2) n = rng.u8() & 0xF;
            }
            s.frame(f, sim.inverted, randomErrors(rng));
            made++;
            if (rng.below(50) == 0) s.noise(rng, 1 + rng.below(rng.below(3) == 0 ? 9000 : 300));
        }
        if (sim.newLayout()) cov.newLayout++;
        sim.advance();
        const std::uint32_t event = rng.below(100);
        if (event < 3) {
            sim = randomSonde(rng);  // another sonde takes over the frequency
        } else if (event < 6) {
            sim.minute += 1 + static_cast<int>(rng.below(8));  // date steps, forward within MAXIDAGE or ...
            if (sim.minute > 59) sim.minute = 59;
        } else if (event < 8) {
            sim.hour = (sim.hour + 1 + static_cast<int>(rng.below(5))) % 24;  // ... far away, also backwards
        } else if (event < 10) {
            sim.lat += (rng.below(2) ? 1 : -1) * static_cast<std::int32_t>(1000000 + rng.below(4000000));  // 0.1..0.5 degrees
        } else if (event < 12) {
            sim.lon += (rng.below(2) ? 1 : -1) * static_cast<std::int32_t>(1000000 + rng.below(4000000));
        } else if (event < 14) {
            const int c = static_cast<int>(rng.below(16));
            sim.measVal[c] = rng.u32() & 0xFFFFF;  // a measurement channel changes
        } else if (event < 15) {
            sim.serial ^= 1u << rng.below(16);  // the serial changes
        }
    }
    cov.frames += made;
    std::vector<std::uint8_t> bytes = s.bytes();
    if (rng.below(5) == 0) bytes.resize(bytes.size() - rng.below(static_cast<std::uint32_t>(bytes.size() / 2)));
    return bytes;
}

void testEquivalence()
{
    Rng rng(0xD0F1u);
    Coverage cov;
    DfmDecoder dec;
    const int scenarios = 1500;
    for (int sc = 0; sc < scenarios; sc++) {
        const std::vector<std::uint8_t> bytes = randomScenario(rng, cov);
        oldFresh();
        dec.reset();
        const RxMeta meta = metaAt(400000000u + static_cast<std::uint32_t>(sc) * 10000u);
        std::size_t given = 0;     // bytes handed to the old radio
        std::size_t consumed = 0;  // bytes the old decoder has read = bytes to feed
        bool hadId = false;
        while (given < bytes.size() || !radio.empty()) {
            if (rng.below(6) != 0 || radio.empty()) {
                const std::size_t n = std::min<std::size_t>(1 + rng.below(rng.below(4) == 0 ? 40 : 600), bytes.size() - given);
                radio.fifo.insert(radio.fifo.end(), bytes.begin() + static_cast<std::ptrdiff_t>(given),
                                  bytes.begin() + static_cast<std::ptrdiff_t>(given + n));
                given += n;
            }
            const OldWindow w = oldReceive();

            dec.begin();
            std::size_t left = w.consumed;
            bool sawHeader = false;
            FeedStatus st = FeedStatus::More;
            while (left > 0) {
                CHECK(st != FeedStatus::FrameReady);  // the window ends where the old one did
                const std::size_t n = std::min<std::size_t>(1 + rng.below(64), left);
                st = dec.feed(std::span<const std::uint8_t>(bytes.data() + consumed, n), meta);
                sawHeader = sawHeader || st != FeedStatus::More;
                consumed += n;
                left -= n;
            }
            CHECK((st == FeedStatus::FrameReady) == w.verdict);
            if (w.syncs > 0) CHECK(sawHeader);
            const cuf::RxResult r = dec.end(w.verdict ? WindowEnd::FrameReady : WindowEnd::Timeout);
            CHECK(r == expectedResult(w));
            compareWithOld(dec.fix(), w.data);

            cov.windows++;
            cov.ok += r == cuf::RxResult::Ok;
            cov.nopos += r == cuf::RxResult::NoPosition;
            cov.error += r == cuf::RxResult::Error;
            cov.timeout += r == cuf::RxResult::Timeout;
            cov.timeoutAfterSync += w.result == RX_TIMEOUT && w.syncs > 0;
            if (w.data.validID) {
                cov.idWindows++;
                cov.ids.insert(w.data.id);
            }
            cov.idLost += hadId && !w.data.validID;
            hadId = w.data.validID;
            cov.temperature += dec.fix().temperatureC.has_value();
            cov.battery += dec.fix().batteryV.has_value();
            cov.subtypes.insert(std::string(dec.fix().subtype.view()));
        }
        CHECK(consumed == bytes.size());
    }
    printf("dfm equivalence: %d scenarios, %ld frames, %ld windows (ok %ld, no position %ld, error %ld, timeout %ld, "
           "timeout after sync %ld), id known in %ld windows, %zu different ids, id dropped %ld times, %zu type names\n",
           scenarios, cov.frames, cov.windows, cov.ok, cov.nopos, cov.error, cov.timeout, cov.timeoutAfterSync,
           cov.idWindows, cov.ids.size(), cov.idLost, cov.subtypes.size());
    printf("  temperature in %ld windows, battery in %ld, new layout cycles %ld, type names:", cov.temperature, cov.battery, cov.newLayout);
    for (const std::string &n : cov.subtypes) printf(" '%s'", n.c_str());
    printf("\n");
    // the scenarios did reach what they are meant to compare
    CHECK(cov.ok > 2000 && cov.nopos > 100 && cov.error > 2000 && cov.timeout > 20 && cov.timeoutAfterSync > 20);
    CHECK(cov.idWindows > 2000 && cov.idLost > 100 && cov.ids.size() > 300);
    CHECK(cov.temperature > 500 && cov.battery > 500 && cov.newLayout > 500);
    for (const char *name : {"", "DFM06", "DFM06P", "DFM09", "DFM09P", "DFM17", "DFM17P", "DFMx9", "DFMxE"}) {
        CHECK(cov.subtypes.count(name) == 1);
    }

}

// --- 2. the Decoder contract through RxSession and FakeRadio -------------------------------

struct Reference {
    std::vector<OldWindow> windows;
};

// The old decoder over a whole stream: one receive() after the other until it is used up,
// then two more.
Reference oldOver(const std::vector<std::uint8_t> &bytes)
{
    Reference ref;
    oldFresh();
    radio.fifo = bytes;
    while (!radio.empty()) ref.windows.push_back(oldReceive());
    ref.windows.push_back(oldReceive());
    ref.windows.push_back(oldReceive());
    return ref;
}

void testPlan()
{
    DfmDecoder dec;
    CHECK(dec.type() == cuf::SondeType::Dfm);
    const cuf::ReceivePlan plan = dec.plan();
    CHECK(cuf::isValid(plan.profile));
    CHECK(plan.profile.bitRate == 2500);
    CHECK(plan.profile.rxBandwidthHz == 10400);
    CHECK(plan.profile.afcBandwidthHz == 20800);
    CHECK((plan.profile.sync == cuf::SyncWord{0xAA}));
    CHECK(plan.profile.preamblePattern == cuf::PreamblePattern::ZeroOne);
    CHECK(plan.profile.preamble.enabled && plan.profile.preamble.lengthBits == 16 &&
          plan.profile.preamble.toleranceQuarterBits == 8);
    CHECK(plan.profile.afc == cuf::AfcMode::Auto);
    CHECK(plan.profile.autoGain);
    CHECK(plan.profile.frameLength == 0);
    CHECK(!plan.acquire.has_value());
    CHECK(plan.windowMs == 1300);
    DfmDecoder narrow(6300, 12500);
    CHECK(narrow.plan().profile.rxBandwidthHz == 6300 && narrow.plan().profile.afcBandwidthHz == 12500);
    CHECK(dec.fix().type == cuf::SondeType::Dfm && dec.fix().id.empty() && !dec.fix().hasPosition());
}

void testSessionChunks()
{
    Rng rng(77);
    SondeSim sim = dfm09();
    Stream s;
    s.noise(rng, 203);  // not byte aligned
    for (int c = 0; c < 12; c++) {
        for (std::size_t k = 0; k < kPatternC.size(); k++) {
            std::vector<int> flips;
            if (c % 3 == 1) flips = {rawIndex(0, c % 7, k % 8), rawIndex(1, 3, 2), rawIndex(2, 12, 7)};  // corrected
            s.frame(sim.frame(kPatternC[k], rng), sim.inverted, flips);
        }
        sim.advance();
    }
    const std::vector<std::uint8_t> bytes = s.bytes();
    const Reference ref = oldOver(bytes);

    // what this stream must give: the first date block makes the old code forget everything
    // (its previous date is 0), so cycle 1 is incomplete; from then on every cycle is good
    CHECK(ref.windows.size() == 14);
    CHECK(ref.windows[0].result == RX_ERROR);
    for (int i = 1; i < 12; i++) CHECK(ref.windows[static_cast<std::size_t>(i)].result == RX_OK);
    CHECK(ref.windows[12].result == RX_TIMEOUT && ref.windows[13].result == RX_TIMEOUT);

    for (std::size_t chunk = 1; chunk <= 64; chunk++) {
        DfmDecoder dec;
        cuf::FakeRadio fake;
        cuf::FakeClock clock;
        fake.maxChunk = chunk;
        fake.queueReception(cuf::FakeRadio::Reception{.bytes = bytes, .rssiDbm = -83.5f, .afcHz = 1200});
        cuf::RxSession session(fake, dec, clock);
        CHECK(session.open(403500000) == cuf::RxResult::Ok);
        CHECK(fake.profile() == dec.plan().profile);
        for (std::size_t i = 0; i < ref.windows.size(); i++) {
            const std::uint32_t t0 = clock.nowMs();
            const cuf::RxResult r = session.receive();
            CHECK(r == expectedResult(ref.windows[i]));
            compareWithOld(dec.fix(), ref.windows[i].data);
            if (r == cuf::RxResult::Ok) {
                CHECK(clock.nowMs() == t0);  // ended by the decoder, not by the clock
                CHECK(dec.frameMeta().frequencyHz == 403500000);
                CHECK(dec.frameMeta().rssiDbm == -83.5f);
                CHECK(dec.frameMeta().afcHz == 1200);
            } else if (r == cuf::RxResult::Timeout) {
                CHECK(clock.nowMs() - t0 >= 1300);
            }
        }
        // the values themselves (the simulated sonde has advanced 11 times when the last
        // complete cycle is decoded)
        const SondeFix &f = dec.fix();
        CHECK(f.id.view() == "D18308137");
        CHECK(f.serial.view() == "18308137");
        CHECK(f.subtype.view() == "DFM09");
        CHECK(cuf::telemetryTypeName(f) == "DFM09");
        CHECK(!dec.inverted());
        CHECK(f.hasPosition());
        CHECK(*f.latitudeDeg == static_cast<double>(scaled(601234567 + 11 * 137, 0.0000001)));
        CHECK(*f.longitudeDeg == static_cast<double>(scaled(249876543 - 11 * 211, 0.0000001)));
        CHECK(std::fabs(*f.latitudeDeg - 60.1236074) < 1e-5 && std::fabs(*f.longitudeDeg - 24.9874222) < 1e-5);
        CHECK(*f.altitudeM == scaled(1234567 + 11 * 520, 0.01));
        CHECK(std::fabs(*f.altitudeM - 12402.87f) < 0.01f);
        CHECK(*f.horizontalMs == scaled(1234, 0.01));
        CHECK(*f.headingDeg == scaled(27015, 0.01));
        CHECK(*f.verticalMs == scaled(-456, 0.01));
        CHECK(*f.satellites == 9);
        // 2026-12-27 11:30 + 23.345 s
        const std::uint32_t minuteStart = static_cast<std::uint32_t>(cuf::dsp::utc_to_unix(2026, 12, 27, 11, 30, 0));
        CHECK(*f.timeUtc == minuteStart + 23);
        CHECK(*f.virtualFrame == minuteStart + 23 - 315964800u);
        CHECK(*f.frame == 77 + 11);
        CHECK(f.batteryV.has_value() && *f.batteryV == static_cast<float>(0x1450 / 1000.0));
        CHECK(f.temperatureC.has_value() && *f.temperatureC > -100.0f && *f.temperatureC < 50.0f);
    }
}

void testModels()
{
    Rng rng(5);
    {
        // DFM17: inverted signal, serial on channel B, position blocks in the new layout
        SondeSim sim = dfm17();
        DfmDecoder dec;
        const auto results = receiveAll(dec, 404000000, cycles(sim, 10, kPatternC, rng));
        CHECK(results.size() == 10 && results.front() == cuf::RxResult::Error && results.back() == cuf::RxResult::Ok);
        const SondeFix &f = dec.fix();
        CHECK(dec.inverted());
        CHECK(f.id.view() == "D21145587" && f.serial.view() == "21145587");
        CHECK(f.subtype.view() == "DFM17");
        CHECK(*f.latitudeDeg == static_cast<double>(scaled(-337654321 + 9 * 137, 0.0000001)));
        CHECK(*f.longitudeDeg == static_cast<double>(scaled(1512345678 - 9 * 211, 0.0000001)));
        CHECK(*f.altitudeM == scaled(2876500 + 9 * 520, 0.01));
        CHECK(*f.horizontalMs == scaled(2511, 0.01));
        CHECK(*f.headingDeg == scaled(4522, 0.01));
        CHECK(*f.verticalMs == scaled(512, 0.01));
        CHECK(*f.timeUtc == static_cast<std::uint32_t>(cuf::dsp::utc_to_unix(2026, 12, 27, 11, 30, 49)));
        CHECK(*f.frame == 209);
        CHECK(*f.batteryV == static_cast<float>(0x0CE4 / 1000.0));
        CHECK(f.temperatureC.has_value());
    }
    {
        // DFM06: inverted signal, six digit serial in one frame on channel 6
        SondeSim sim = dfm06();
        DfmDecoder dec;
        const auto results = receiveAll(dec, 402000000, cycles(sim, 10, kPatternC, rng));
        CHECK(results.back() == cuf::RxResult::Ok);
        const SondeFix &f = dec.fix();
        CHECK(dec.inverted());
        CHECK(f.id.view() == "D123456 " && f.serial.view() == "123456 ");  // the old "D%x " format
        CHECK(f.subtype.view() == "DFM06");
        CHECK(*f.latitudeDeg == static_cast<double>(scaled(481234500 + 9 * 137, 0.0000001)));
        CHECK(*f.verticalMs == scaled(498, 0.01));
        CHECK(!f.batteryV.has_value());  // only decoded for DFM09/DFM17
        CHECK(f.temperatureC.has_value());
    }
    {
        // before the serial is complete: position already there, no id, no model name
        SondeSim sim = dfm09();
        DfmDecoder dec;
        const auto results = receiveAll(dec, 403000000, cycles(sim, 3, kPatternC, rng));
        CHECK(results.size() == 3 && results.back() == cuf::RxResult::Ok);
        const SondeFix &f = dec.fix();
        CHECK(f.hasPosition() && f.id.empty() && f.serial.empty() && f.subtype.empty());
        CHECK(cuf::telemetryTypeName(f) == "DFM");
        CHECK(!f.temperatureC.has_value() && !f.batteryV.has_value());
    }
    {
        // a sonde without GPS fix sends zeros: complete cycles, but no position
        SondeSim sim = dfm09();
        sim.lat = sim.lon = 0;
        sim.alt = 0;
        sim.hs = sim.dir = 0;
        sim.vv = 0;
        sim.moving = false;
        Stream s;
        for (int c = 0; c < 4; c++) sim.cycle(s, kPatternC, rng);
        const std::vector<std::uint8_t> bytes = s.bytes();
        const Reference ref = oldOver(bytes);
        CHECK(ref.windows[1].result == RX_OK && ref.windows[1].data.validPos == 0x40);
        DfmDecoder dec;
        const auto results = receiveAll(dec, 403000000, bytes);
        CHECK(results.size() == 4 && results[0] == cuf::RxResult::Error);
        CHECK(results[1] == cuf::RxResult::NoPosition && results[3] == cuf::RxResult::NoPosition);
        const SondeFix &f = dec.fix();
        CHECK(!f.latitudeDeg && !f.longitudeDeg && !f.altitudeM && !f.verticalMs && !f.horizontalMs && !f.headingDeg);
        CHECK(f.satellites.has_value() && f.timeUtc.has_value() && f.frame.has_value());
    }
}

bool sameFix(const SondeFix &a, const SondeFix &b)
{
    return a.id.view() == b.id.view() && a.serial.view() == b.serial.view() && a.subtype.view() == b.subtype.view() &&
           a.latitudeDeg == b.latitudeDeg && a.longitudeDeg == b.longitudeDeg && a.altitudeM == b.altitudeM &&
           a.verticalMs == b.verticalMs && a.horizontalMs == b.horizontalMs && a.headingDeg == b.headingDeg &&
           a.satellites == b.satellites && a.timeUtc == b.timeUtc && a.frame == b.frame &&
           a.virtualFrame == b.virtualFrame && a.temperatureC == b.temperatureC && a.batteryV == b.batteryV;
}

void testErrorCorrection()
{
    Rng rng(11);
    // the same 8 cycles clean, and with one wrong bit in every CFG code word and in four
    // code words of each DAT block of every frame (the most the old code accepts)
    std::vector<std::uint8_t> clean, damaged;
    {
        SondeSim a = dfm09(), b = dfm09();
        Rng ra(3), rb(3);
        Stream sa, sb;
        sa.zeros(5);
        sb.zeros(5);
        for (int c = 0; c < 8; c++) {
            for (Pair p : kPatternC) {
                sa.frame(a.frame(p, ra), false);
                std::vector<int> flips;
                for (int i = 0; i < 7; i++) flips.push_back(rawIndex(0, i, static_cast<int>(rng.below(8))));
                for (int blk = 1; blk <= 2; blk++) {
                    const int first = static_cast<int>(rng.below(10));
                    for (int i = 0; i < 4; i++) flips.push_back(rawIndex(blk, first + i, static_cast<int>(rng.below(8))));
                }
                sb.frame(b.frame(p, rb), false, flips);
            }
            a.advance();
            b.advance();
        }
        clean = sa.bytes();
        damaged = sb.bytes();
    }
    CHECK(clean != damaged);
    DfmDecoder d1, d2;
    const auto r1 = receiveAll(d1, 403000000, clean);
    const auto r2 = receiveAll(d2, 403000000, damaged);
    CHECK(r1 == r2);
    CHECK(r1.size() == 8 && r1[7] == cuf::RxResult::Ok);
    CHECK(sameFix(d1.fix(), d2.fix()));
    CHECK(d1.fix().id.view() == "D18308137");

    // One cycle whose latitude block (DAT2 in the second frame, block 1 of the frame "2+3")
    // cannot be used: (a) two wrong bits in a code word, (b) five corrected code words.
    for (int variant = 0; variant < 2; variant++) {
        SondeSim sim = dfm09();
        Rng r(4);
        Stream s;
        std::int32_t latBefore = 0;
        for (int c = 0; c < 5; c++) {
            if (c == 3) latBefore = sim.lat - 137;  // what cycle 2 sent
            for (std::size_t k = 0; k < kPatternC.size(); k++) {
                std::vector<int> flips;
                if (c == 3 && k == 1) {
                    if (variant == 0) flips = {rawIndex(1, 2, 0), rawIndex(1, 2, 5)};
                    else flips = {rawIndex(1, 0, 1), rawIndex(1, 3, 2), rawIndex(1, 5, 3), rawIndex(1, 8, 4), rawIndex(1, 11, 5)};
                }
                s.frame(sim.frame(kPatternC[k], r), false, flips);
            }
            sim.advance();
        }
        const std::vector<std::uint8_t> bytes = s.bytes();
        const Reference ref = oldOver(bytes);
        DfmDecoder dec;
        cuf::FakeRadio fake;
        cuf::FakeClock clock;
        fake.queueBytes(bytes);
        cuf::RxSession session(fake, dec, clock);
        CHECK(session.open(403000000) == cuf::RxResult::Ok);
        CHECK(session.receive() == cuf::RxResult::Error);  // first date block
        CHECK(session.receive() == cuf::RxResult::Ok);
        CHECK(session.receive() == cuf::RxResult::Ok);
        // the cycle with the lost block: incomplete, latitude still the previous one, the
        // other blocks of the cycle are used (longitude is the new one)
        CHECK(session.receive() == cuf::RxResult::Error);
        CHECK(ref.windows[3].result == RX_ERROR);
        compareWithOld(dec.fix(), ref.windows[3].data);
        CHECK(*dec.fix().latitudeDeg == static_cast<double>(scaled(latBefore, 0.0000001)));
        CHECK(*dec.fix().longitudeDeg == static_cast<double>(scaled(249876543 - 3 * 211, 0.0000001)));
        CHECK(session.receive() == cuf::RxResult::Ok);
        CHECK(*dec.fix().latitudeDeg == static_cast<double>(scaled(601234567 + 4 * 137, 0.0000001)));
    }

    // an unusable CFG block does not hurt the cycle (the old code checks the three blocks
    // one by one), it only delays the serial
    {
        SondeSim sim = dfm09();
        Rng r(4);
        Stream s;
        for (int c = 0; c < 3; c++) {
            for (Pair p : kPatternC) s.frame(sim.frame(p, r), false, {rawIndex(0, 1, 0), rawIndex(0, 1, 1)});
            sim.advance();
        }
        DfmDecoder dec;
        const auto results = receiveAll(dec, 403000000, s.bytes());
        CHECK(results.size() == 3 && results[1] == cuf::RxResult::Ok && results[2] == cuf::RxResult::Ok);
    }
}

void testFeedStatusAndMeta()
{
    Rng rng(21);
    SondeSim sim = dfm09();
    Stream s;
    s.noise(rng, 16 * 8);  // 16 bytes of noise, then frames at byte 16, 86, 156, ...
    for (int c = 0; c < 2; c++) sim.cycle(s, kPatternC, rng);
    const std::vector<std::uint8_t> bytes = s.bytes();

    DfmDecoder dec;
    dec.begin();
    int headers = 0;
    std::size_t pos = 0;
    FeedStatus st = FeedStatus::More;
    std::vector<std::size_t> headerAt;
    for (; pos < bytes.size() && st != FeedStatus::FrameReady; pos++) {
        RxMeta m = metaAt(403000000);
        m.rssiDbm = -50.0f - static_cast<float>(pos);  // different for every byte
        m.afcHz = static_cast<std::int32_t>(pos);
        st = dec.feed(std::span<const std::uint8_t>(&bytes[pos], 1), m);
        if (st == FeedStatus::Header) {
            headers++;
            headerAt.push_back(pos);
        }
    }
    // the sync pattern is complete with the 4th byte of a frame; the 5th frame ends the window
    CHECK(headers == 5);
    for (std::size_t k = 0; k < 5; k++) CHECK(headerAt[k] == 16 + 70 * k + 3);
    CHECK(st == FeedStatus::FrameReady && pos == 16 + 5 * 70);
    CHECK(dec.end(WindowEnd::FrameReady) == cuf::RxResult::Error);  // first cycle, see above
    // metadata of the chunk in which the header of the last decoded frame was found
    CHECK(dec.frameMeta().frequencyHz == 403000000);
    CHECK(dec.frameMeta().afcHz == static_cast<std::int32_t>(16 + 70 * 4 + 3));
    CHECK(dec.frameMeta().rssiDbm == -50.0f - static_cast<float>(16 + 70 * 4 + 3));

    // feeding on after FrameReady keeps reporting it and does not change the result
    dec.begin();
    for (; pos < bytes.size(); pos++) {
        st = dec.feed(std::span<const std::uint8_t>(&bytes[pos], 1), metaAt(403000000));
        if (st == FeedStatus::FrameReady) break;
    }
    CHECK(st == FeedStatus::FrameReady && pos + 1 == bytes.size());
    CHECK(dec.feed(std::span<const std::uint8_t>(), metaAt(403000000)) == FeedStatus::FrameReady);
    CHECK(dec.end(WindowEnd::FrameReady) == cuf::RxResult::Ok);
    CHECK(dec.fix().hasPosition());
}

// A chunk that reaches beyond the frame that decides the window: what follows counts for
// the next window, and fix() is the state at the deciding frame.
void testOvershoot()
{
    Rng rng(31);
    SondeSim sim = dfm09();
    const std::vector<std::uint8_t> bytes = cycles(sim, 6, kPatternA, rng, 11);
    const Reference ref = oldOver(bytes);
    CHECK(ref.windows.size() >= 5);
    // window boundaries of the old decoder
    std::vector<std::size_t> endOf;
    std::size_t sum = 0;
    for (const OldWindow &w : ref.windows) endOf.push_back(sum += w.consumed);

    for (std::size_t extra : {std::size_t{1}, std::size_t{40}, std::size_t{75}, std::size_t{150}, std::size_t{215}}) {
        DfmDecoder dec;
        const RxMeta meta = metaAt(403000000);
        dec.begin();
        CHECK(dec.feed(std::span<const std::uint8_t>(bytes.data(), endOf[0] + extra), meta) == FeedStatus::FrameReady);
        CHECK(dec.end(WindowEnd::FrameReady) == expectedResult(ref.windows[0]));
        compareWithOld(dec.fix(), ref.windows[0].data);
        // the following windows end exactly where the old decoder's did
        std::size_t pos = endOf[0] + extra;
        for (std::size_t w = 1; w + 2 < ref.windows.size(); w++) {
            dec.begin();
            FeedStatus st = FeedStatus::More;
            while (st != FeedStatus::FrameReady && pos < bytes.size()) {
                st = dec.feed(std::span<const std::uint8_t>(&bytes[pos], 1), meta);
                pos++;
            }
            if (ref.windows[w].verdict) {
                CHECK(st == FeedStatus::FrameReady && pos == endOf[w]);
            }
            CHECK(dec.end(st == FeedStatus::FrameReady ? WindowEnd::FrameReady : WindowEnd::Timeout) ==
                  expectedResult(ref.windows[w]));
            compareWithOld(dec.fix(), ref.windows[w].data);
        }
    }

    // everything in one call: the first window's result first, then the rest as one window
    DfmDecoder dec;
    dec.begin();
    CHECK(dec.feed(bytes, metaAt(403000000)) == FeedStatus::FrameReady);
    CHECK(dec.end(WindowEnd::FrameReady) == expectedResult(ref.windows[0]));
    compareWithOld(dec.fix(), ref.windows[0].data);
    dec.begin();
    CHECK(dec.feed(std::span<const std::uint8_t>(), metaAt(403000000)) == FeedStatus::FrameReady);
    CHECK(dec.end(WindowEnd::FrameReady) != cuf::RxResult::Timeout);
    dec.begin();
    CHECK(dec.end(WindowEnd::Timeout) == cuf::RxResult::Timeout);
}

void testTimeouts()
{
    Rng rng(41);
    const auto run = [](const std::vector<std::vector<std::uint8_t>> &receptions, std::vector<cuf::RxResult> expect,
                        DfmDecoder &dec) {
        cuf::FakeRadio fake;
        cuf::FakeClock clock;
        for (const auto &r : receptions) fake.queueBytes(r);
        cuf::RxSession session(fake, dec, clock);
        CHECK(session.open(405100000) == cuf::RxResult::Ok);
        for (cuf::RxResult e : expect) {
            const std::uint32_t t0 = clock.nowMs();
            CHECK(session.receive() == e);
            CHECK(clock.nowMs() - t0 >= 1300);
            CHECK(clock.nowMs() - t0 < 1300 + 10);
        }
    };
    {
        // nothing at all
        DfmDecoder dec;
        run({}, {cuf::RxResult::Timeout, cuf::RxResult::Timeout}, dec);
        CHECK(dec.fix().id.empty() && !dec.fix().hasPosition() && dec.remembered() == 0);
    }
    {
        // noise only
        Stream s;
        s.noise(rng, 8 * 3000);
        DfmDecoder dec;
        run({s.bytes()}, {cuf::RxResult::Timeout, cuf::RxResult::Timeout}, dec);
        CHECK(dec.remembered() == 0);
    }
    {
        // a sync pattern and 20 of the 66 bytes of a frame, then silence: a frame was started
        // but not completed. (The old decoder calls this RX_TIMEOUT.)
        SondeSim sim = dfm09();
        Stream s;
        s.noise(rng, 100);
        s.frame(sim.frame(kPatternC[0], rng), false);
        s.bits.resize(100 + 32 + 20 * 8);
        const std::vector<std::uint8_t> bytes = s.bytes();
        const Reference ref = oldOver(bytes);
        CHECK(ref.windows[0].result == RX_TIMEOUT && ref.windows[0].syncs == 1);
        DfmDecoder dec;
        run({bytes}, {cuf::RxResult::Error, cuf::RxResult::Timeout}, dec);
        CHECK(dec.fix().id.empty() && !dec.fix().hasPosition());
    }
    {
        // two complete frames, then silence: Error as in the old decoder, and what the frames
        // carried is in fix()
        SondeSim sim = dfm09();
        Stream s;
        s.noise(rng, 100);
        s.frame(sim.frame(kPatternC[0], rng), false);
        s.frame(sim.frame(kPatternC[1], rng), false);
        const std::vector<std::uint8_t> bytes = s.bytes();
        const Reference ref = oldOver(bytes);
        CHECK(ref.windows[0].result == RX_ERROR && !ref.windows[0].verdict);
        DfmDecoder dec;
        run({bytes}, {cuf::RxResult::Error, cuf::RxResult::Timeout}, dec);
        compareWithOld(dec.fix(), ref.windows[0].data);
        CHECK(dec.fix().hasPosition() && !dec.fix().altitudeM.has_value() && !dec.fix().timeUtc.has_value());
    }
    {
        // a frame that straddles two windows is decoded in the second one
        SondeSim sim = dfm09();
        Stream s;
        s.frame(sim.frame(kPatternC[1], rng), false);
        const std::vector<std::uint8_t> bytes = s.bytes();
        DfmDecoder dec;
        const RxMeta meta = metaAt(403000000);
        dec.begin();
        CHECK(dec.feed(std::span<const std::uint8_t>(bytes.data(), 30), meta) == FeedStatus::Header);
        CHECK(dec.end(WindowEnd::Timeout) == cuf::RxResult::Error);
        CHECK(!dec.fix().hasPosition());
        dec.begin();
        CHECK(dec.feed(std::span<const std::uint8_t>(bytes.data() + 30, bytes.size() - 30), meta) == FeedStatus::More);
        CHECK(dec.end(WindowEnd::Timeout) == cuf::RxResult::Error);
        CHECK(dec.fix().hasPosition());
        dec.begin();
        CHECK(dec.end(WindowEnd::Timeout) == cuf::RxResult::Timeout);
        CHECK(dec.fix().hasPosition());  // a silent window does not forget the sonde
    }
}

// --- 3. state across reset(), frequencies, eviction, changed sonde -------------------------

void testResetAndCache()
{
    Rng rng(51);
    const std::uint32_t fA = 403000000, fB = 405700000;
    SondeSim a = dfm09();
    SondeSim b = dfm17();
    DfmDecoder dec;

    // 6 cycles on A: the serial needs both halves, which come every 11 frames
    auto r = receiveAll(dec, fA, cycles(a, 6, kPatternC, rng));
    CHECK(r.size() == 6 && r[5] == cuf::RxResult::Ok);
    CHECK(dec.fix().id.view() == "D18308137" && dec.fix().subtype.view() == "DFM09");
    const SondeFix lastA = dec.fix();

    // reset(): fix and frame state gone, the record of the frequency stays
    dec.reset();
    CHECK(dec.fix().type == cuf::SondeType::Dfm);
    CHECK(dec.fix().id.empty() && dec.fix().serial.empty() && dec.fix().subtype.empty());
    CHECK(!dec.fix().hasPosition() && !dec.fix().altitudeM && !dec.fix().timeUtc && !dec.fix().frame &&
          !dec.fix().temperatureC && !dec.fix().batteryV && !dec.fix().satellites);
    CHECK(dec.frameMeta().frequencyHz == 0 && !dec.frameMeta().rssiDbm);
    CHECK(!dec.inverted());
    CHECK(dec.remembers(fA) && dec.remembered() == 1);
    dec.begin();
    CHECK(dec.end(WindowEnd::Timeout) == cuf::RxResult::Timeout);
    CHECK(dec.fix().id.empty());

    // another sonde on another frequency does not see A's state
    r = receiveAll(dec, fB, cycles(b, 2, kPatternC, rng));
    CHECK(r.size() == 2 && r[1] == cuf::RxResult::Ok);
    CHECK(dec.fix().id.empty() && dec.fix().subtype.empty() && dec.inverted());
    CHECK(*dec.fix().latitudeDeg < 0);
    CHECK(dec.remembered() == 2);

    // back on A for a single cycle (the scanner's dwell): id and model are there at once,
    // and after a window with noise only
    dec.reset();
    {
        Stream noise;
        noise.noise(rng, 8 * 200);
        r = receiveAll(dec, fA, noise.bytes(), 400);
        CHECK(r.size() == 1 && r[0] == cuf::RxResult::Timeout);
        CHECK(sameFix(dec.fix(), lastA));
    }
    r = receiveAll(dec, fA, cycles(a, 1, kPatternC, rng));
    CHECK(r.size() == 1 && r[0] == cuf::RxResult::Ok);
    CHECK(dec.fix().id.view() == "D18308137" && dec.fix().subtype.view() == "DFM09");
    CHECK(*dec.fix().frame == 77 + 6);
    CHECK(dec.fix().batteryV.has_value() && dec.fix().temperatureC.has_value());
    {
        // the same bytes in a decoder that knows nothing: no id, and not even a good cycle
        SondeSim a2 = dfm09();
        for (int i = 0; i < 6; i++) a2.advance();
        a2.cfgIdx = (6 * 5) % 11;
        a2.half = 0;
        Rng r2(1);
        DfmDecoder fresh;
        const auto rf = receiveAll(fresh, fA, cycles(a2, 1, kPatternC, r2));
        CHECK(rf.size() == 1 && rf[0] == cuf::RxResult::Error && fresh.fix().id.empty());
    }

    // and B continues to its own serial: 2 cycles before + 5 now
    dec.reset();
    r = receiveAll(dec, fB, cycles(b, 5, kPatternC, rng));
    CHECK(r.back() == cuf::RxResult::Ok);
    CHECK(dec.fix().id.view() == "D21145587" && dec.fix().subtype.view() == "DFM17");

    // a frequency change without reset() is handled like one with
    r = receiveAll(dec, fA, cycles(a, 1, kPatternC, rng));
    CHECK(r.size() == 1 && r[0] == cuf::RxResult::Ok && dec.fix().id.view() == "D18308137" && !dec.inverted());
    CHECK(*dec.fix().latitudeDeg > 0);
    CHECK(dec.remembered() == 2);
}

void testEviction()
{
    Rng rng(61);
    DfmDecoder dec;
    const auto visit = [&](std::uint32_t hz, bool signal) {
        dec.reset();
        Stream s;
        s.noise(rng, 300);
        if (signal) {
            SondeSim sim = dfm09();
            s.frame(sim.frame(kPatternC[1], rng), false);
        }
        receiveAll(dec, hz, s.bytes());
    };
    visit(401000000, true);
    visit(402000000, true);
    visit(403000000, true);
    visit(404000000, true);
    CHECK(dec.remembered() == 4);
    // frequencies without a DFM signal do not take records
    for (std::uint32_t hz = 410000000; hz < 410100000; hz += 10000) visit(hz, false);
    CHECK(dec.remembered() == 4 && dec.remembers(401000000) && !dec.remembers(410000000));
    // 401 is used again, so 402 is the least recently used one when a fifth comes
    visit(401000000, false);
    visit(405000000, true);
    CHECK(dec.remembered() == 4);
    CHECK(dec.remembers(401000000) && !dec.remembers(402000000) && dec.remembers(403000000) &&
          dec.remembers(404000000) && dec.remembers(405000000));
    visit(406000000, true);
    CHECK(!dec.remembers(403000000) && dec.remembers(401000000) && dec.remembers(406000000));
    // a frequency that was dropped starts from nothing
    dec.reset();
    SondeSim sim = dfm09();
    const auto r = receiveAll(dec, 402000000, cycles(sim, 1, kPatternC, rng));
    CHECK(r.size() == 1 && r[0] == cuf::RxResult::Error && !dec.remembers(404000000));

    // an evicted record is empty when it is reused: learn a sonde, push it out, come back
    DfmDecoder d2;
    SondeSim a = dfm09();
    receiveAll(d2, 403000000, cycles(a, 6, kPatternC, rng));
    CHECK(d2.fix().id.view() == "D18308137");
    for (std::uint32_t hz = 420000000; hz < 420040000; hz += 10000) {
        d2.reset();
        SondeSim other = dfm17();
        receiveAll(d2, hz, cycles(other, 1, kPatternC, rng));
    }
    CHECK(!d2.remembers(403000000));
    d2.reset();
    const auto r2 = receiveAll(d2, 403000000, cycles(a, 1, kPatternC, rng));
    CHECK(r2[0] == cuf::RxResult::Error && d2.fix().id.empty() && d2.fix().subtype.empty());
}

// The rule of the old killid(): a date more than 1800 s later than the last one, or
// earlier, or a position jump of more than 0.25 degrees, means another sonde.
void testChangedSonde()
{
    Rng rng(71);
    const std::uint32_t hz = 403000000;
    const auto learned = [&](DfmDecoder &dec, SondeSim &a) {
        const auto r = receiveAll(dec, hz, cycles(a, 6, kPatternC, rng));
        CHECK(r.back() == cuf::RxResult::Ok && dec.fix().id.view() == "D18308137");
        dec.reset();
    };
    {
        // the same sonde 29 minutes later: still known
        DfmDecoder dec;
        SondeSim a = dfm09();
        learned(dec, a);
        a.minute += 29;
        const auto r = receiveAll(dec, hz, cycles(a, 1, kPatternC, rng));
        CHECK(r[0] == cuf::RxResult::Ok && dec.fix().id.view() == "D18308137" && dec.fix().subtype.view() == "DFM09");
    }
    {
        // another sonde 31 minutes later on the frequency: the old serial is dropped with the
        // first date block, the new one is found from scratch
        DfmDecoder dec;
        SondeSim a = dfm09();
        learned(dec, a);
        SondeSim c = dfm09();
        c.serial = 0x01180002u;  // 18350082
        c.hour = a.hour + 1;
        c.minute = a.minute + 1 - 30;
        auto r = receiveAll(dec, hz, cycles(c, 1, kPatternC, rng));
        CHECK(r.size() == 1 && r[0] == cuf::RxResult::Error);  // the cycle is not complete after the drop
        CHECK(dec.fix().id.empty() && dec.fix().serial.empty());
        r = receiveAll(dec, hz, cycles(c, 6, kPatternC, rng));
        CHECK(r.back() == cuf::RxResult::Ok && dec.fix().id.view() == "D18350082");
    }
    {
        // a date before the remembered one
        DfmDecoder dec;
        SondeSim a = dfm09();
        learned(dec, a);
        a.minute -= 1;
        const auto r = receiveAll(dec, hz, cycles(a, 1, kPatternC, rng));
        CHECK(r[0] == cuf::RxResult::Error && dec.fix().id.empty());
    }
    {
        // latitude 0.3 degrees away, date unchanged
        DfmDecoder dec;
        SondeSim a = dfm09();
        learned(dec, a);
        a.lat += 3000000;
        const auto r = receiveAll(dec, hz, cycles(a, 1, kPatternC, rng));
        CHECK(r[0] == cuf::RxResult::Error && dec.fix().id.empty());
        CHECK(std::fabs(*dec.fix().latitudeDeg - 60.4236) < 1e-3);
    }
    {
        // longitude 0.2 degrees away: within the limit
        DfmDecoder dec;
        SondeSim a = dfm09();
        learned(dec, a);
        a.lon += 2000000;
        const auto r = receiveAll(dec, hz, cycles(a, 1, kPatternC, rng));
        CHECK(r[0] == cuf::RxResult::Ok && dec.fix().id.view() == "D18308137");
    }
}

}  // namespace

int main()
{
    testPlan();
    testEquivalence();
    testSessionChunks();
    testModels();
    testErrorCorrection();
    testFeedStatusAndMeta();
    testOvershoot();
    testTimeouts();
    testResetAndCache();
    testEviction();
    testChangedSonde();
    printf("dfm_test: %ld checks passed\n", checks.count);
    return 0;
}
