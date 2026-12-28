// SPDX-License-Identifier: GPL-3.0-or-later
// Host tests of cuf::M10M20Decoder (firmware/components/decoders/src/m10m20).
//
// There are no recorded M10/M20 signals in the repository, so the input comes from a frame
// synthesiser: frame bytes with correct checksums -> two raw bits per data bit -> a raw bit
// stream with the sync pattern, at any bit offset, between noise bits.
//
//  1. Equivalence with the old decoder. processM10data(), decodeframeM10() and
//     decodeframeM20() of rdz-reference/M10M20.cpp are compiled here unmodified (verbatim
//     excerpts made by tools/extract_old.py, see run-m10m20-tests.sh) around stand-ins for
//     the radio and the sonde record. Old and new get the same raw bytes; frame events,
//     results and every field are compared, floats bit for bit.
//  2. The Decoder contract, carried out by cuf::RxSession on cuf::FakeRadio.
//  3. What is remembered per frequency across reset().
#include <math.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

#include "cuf/decoders/m10m20.hpp"
#include "cuf/dsp/crc.hpp"
#include "cuf/fake_clock.hpp"
#include "cuf/fake_radio.hpp"
#include "cuf/rx_session.hpp"
#include "testutil.hpp"

using namespace cuf;

// ---------------------------------------------------------------------------------------
// The old decoder: verbatim excerpts between stand-ins.
namespace old {
typedef uint8_t byte;
#define TAG "M10M20"
#define LOG_D(...) ((void)0)
#define LOG_W(...) ((void)0)

// The fields of SondeData/SondeInfo (rdz-reference/Sonde.h) that M10M20.cpp writes, same types.
struct SondeData {
    char id[10];
    char ser[12];
    bool validID;
    char typestr[5];
    int8_t subtype;
    float lat;
    float lon;
    float alt;
    float vs;
    float hs;
    float dir;
    uint8_t sats;
    uint8_t validPos;
    uint32_t time;
    uint32_t vframe;
    bool validTime;
    float temperature;
    float relativeHumidity;
    float batteryVoltage = -1;
};
struct SondeInfo {
    int rssi;
    int32_t afc;
    SondeData d;
};
struct SondeShim {
    SondeInfo info{};
    SondeInfo *si() { return &info; }
};
static SondeShim sonde;

struct RadioShim {
    int rssi = 0, afc = 0;
    int getRSSI() { return rssi; }
    int getFEI() { return 0; }
    int getAFC() { return afc; }
};
static RadioShim radio;

struct M10M20 {
    void processM10data(uint8_t data);
    int decodeframeM10(uint8_t *data);
    int decodeframeM20(uint8_t *data);
};

#include "old_m10m20_decoder.inc"

static M10M20 decoder;

// Power-on state of the file-level statics.
static void restart()
{
    rxbitc = 0;
    rxbyte = 0;
    rxp = 0;
    haveNewFrame = 0;
    headerDetected = 0;
    rxdata = 0;
    rxsearching = true;
    isM20 = false;
    memset(fixcnt, 0, sizeof fixcnt);
    memset(fixbytes, 0, sizeof fixbytes);
    memset(data1, 0, sizeof data1);
    sonde = SondeShim{};
    radio = RadioShim{};
}
}  // namespace old

namespace {

Checks checks;
#define CHECK(x) checks((x), #x, __FILE__, __LINE__)

constexpr std::uint32_t kFreqA = 403'000'000;
constexpr std::uint32_t kFreqB = 404'500'000;

// ---------------------------------------------------------------------------------------
// Frame synthesiser.

void putBe16(std::uint8_t *d, std::int32_t v)
{
    d[0] = static_cast<std::uint8_t>(v >> 8);
    d[1] = static_cast<std::uint8_t>(v);
}
void putBe24(std::uint8_t *d, std::uint32_t v)
{
    d[0] = static_cast<std::uint8_t>(v >> 16);
    d[1] = static_cast<std::uint8_t>(v >> 8);
    d[2] = static_cast<std::uint8_t>(v);
}
void putBe32(std::uint8_t *d, std::int64_t v)
{
    d[0] = static_cast<std::uint8_t>(v >> 24);
    d[1] = static_cast<std::uint8_t>(v >> 16);
    d[2] = static_cast<std::uint8_t>(v >> 8);
    d[3] = static_cast<std::uint8_t>(v);
}
void putLe16(std::uint8_t *d, std::uint32_t v)
{
    d[0] = static_cast<std::uint8_t>(v);
    d[1] = static_cast<std::uint8_t>(v >> 8);
}
void putLe24(std::uint8_t *d, std::uint32_t v)
{
    d[0] = static_cast<std::uint8_t>(v);
    d[1] = static_cast<std::uint8_t>(v >> 8);
    d[2] = static_cast<std::uint8_t>(v >> 16);
}

using Frame = std::vector<std::uint8_t>;

void sealM10(Frame &f)
{
    const std::uint16_t cs = dsp::m10_checksum(std::span<const std::uint8_t>(f.data(), 99));
    f[99] = static_cast<std::uint8_t>(cs >> 8);
    f[100] = static_cast<std::uint8_t>(cs);
}

// Block checksum (bytes 22, 23), then the frame checksum at the end of the frame whose
// length the first byte gives.
void sealM20(Frame &f)
{
    std::uint16_t cs = dsp::m10_checksum_update(0, 0x16);
    for (std::size_t i = 2; i < 22; i++) cs = dsp::m10_checksum_update(cs, f[i]);
    f[22] = static_cast<std::uint8_t>(cs >> 8);
    f[23] = static_cast<std::uint8_t>(cs);
    const std::size_t frl = dsp::m20_frame_length(f[0]);
    cs = dsp::m10_checksum(std::span<const std::uint8_t>(f.data(), frl - 2));
    f[frl - 2] = static_cast<std::uint8_t>(cs >> 8);
    f[frl - 1] = static_cast<std::uint8_t>(cs);
}

struct M10Values {
    double lat = 60.25, lon = 24.5, alt = 12345.678;
    double ve = 10.0, vn = 0.0, vu = 5.25;  // m/s
    std::uint32_t towMs = 345'600'000;
    std::uint16_t week = 2400;
    std::uint8_t sats = 9;
    std::uint8_t idA = 0xA5, idB = 2;  // bytes 95, 93
    std::uint16_t idC = 0x6123;        // bytes 96, 97 (low byte first)
    std::uint8_t sct = 1;              // temperature range
    std::uint16_t tempAdc = 2000;
    std::uint16_t battAdc = 700;
    std::uint32_t rhCount = 70'000, rhRef = 75'000;
    std::uint16_t rhTempAdc = 1500;
};

// Bytes without a known meaning are the same in every frame, as on a real sonde.
Frame m10Frame(const M10Values &v)
{
    Frame f(101);
    for (std::size_t i = 0; i < f.size(); i++) f[i] = static_cast<std::uint8_t>((i * 37 + 11) & 0x3F);
    f[0] = 0x64;
    f[1] = 0x9F;
    f[2] = 0x20;
    putBe16(&f[4], static_cast<std::int32_t>(std::lround(v.ve / 0.005)));
    putBe16(&f[6], static_cast<std::int32_t>(std::lround(v.vn / 0.005)));
    putBe16(&f[8], static_cast<std::int32_t>(std::lround(v.vu / 0.005)));
    putBe32(&f[10], v.towMs);
    putBe32(&f[14], std::llround(v.lat * 0xB60B60));
    putBe32(&f[18], std::llround(v.lon * 0xB60B60));
    putBe32(&f[22], std::llround(v.alt * 1000));
    f[30] = v.sats;
    putBe16(&f[32], v.week);
    putLe24(&f[0x32], v.rhRef);
    putLe24(&f[0x35], v.rhCount);
    f[62] = v.sct;
    putLe16(&f[63], v.tempAdc);
    putLe16(&f[0x45], v.battAdc);
    putLe16(&f[0x59], v.rhTempAdc);
    f[93] = v.idB;
    f[95] = v.idA;
    putLe16(&f[96], v.idC);
    sealM10(f);
    return f;
}

// Any payload behind a given header, checksum good.
Frame m10RandomFrame(Rng &rng, std::uint8_t b1 = 0x9F, std::uint8_t b2 = 0x20)
{
    Frame f(101);
    for (auto &b : f) b = rng.u8();
    f[0] = 0x64;
    f[1] = b1;
    f[2] = b2;
    // more often than chance: the special cases of the sensor formulas
    if (rng.below(4) == 0) f[62] = static_cast<std::uint8_t>(rng.below(4));
    if (rng.below(8) == 0) putLe16(&f[63], 0);
    if (rng.below(8) == 0) putLe24(&f[0x32], 0);
    if (rng.below(8) == 0) putLe24(&f[0x35], 0);
    if (rng.below(8) == 0) putLe16(&f[0x59], 0);
    sealM10(f);
    return f;
}

struct M20Values {
    double lat = 60.25, lon = 24.5, alt = 12345.67;
    double ve = 10.0, vn = 0.0, vu = 5.25;
    std::uint32_t tow = 345'600;
    std::uint16_t week = 2400;
    std::uint8_t idA = 0x95;     // byte 18
    std::uint16_t idB = 0x4384;  // bytes 19, 20 (low byte first): 4321 * 4
    std::uint8_t batt = 200;
};

// 88 bytes as the decoder collects them: a 70 byte frame and 18 bytes of what follows.
Frame m20Frame(const M20Values &v)
{
    Frame f(88);
    for (std::size_t i = 0; i < f.size(); i++) f[i] = static_cast<std::uint8_t>((i * 29 + 5) & 0x3F);
    f[0] = 0x45;
    f[1] = 0x20;
    f[2] = 0x7A;
    putBe24(&f[8], static_cast<std::uint32_t>(std::llround(v.alt * 100)));
    putBe16(&f[11], static_cast<std::int32_t>(std::lround(v.ve * 100)));
    putBe16(&f[13], static_cast<std::int32_t>(std::lround(v.vn * 100)));
    putBe24(&f[15], v.tow);
    f[18] = v.idA;
    putLe16(&f[19], v.idB);
    putBe16(&f[24], static_cast<std::int32_t>(std::lround(v.vu * 100)));
    putBe16(&f[26], v.week);
    putBe32(&f[28], std::llround(v.lat * 1e6));
    putBe32(&f[32], std::llround(v.lon * 1e6));
    f[0x26] = v.batt;
    sealM20(f);
    return f;
}

// Any payload; `plausible` keeps the position inside the limits of the decoder.
// `first` is the length byte (0x45 on a real sonde).
Frame m20RandomFrame(Rng &rng, bool plausible, std::uint8_t first = 0x45, std::uint8_t second = 0x20)
{
    Frame f(88);
    for (auto &b : f) b = rng.u8();
    f[0] = first;
    f[1] = second;
    if (plausible) {
        putBe24(&f[8], rng.below(5'000'001));
        putBe32(&f[28], static_cast<std::int64_t>(rng.below(180'000'001)) - 90'000'000);
        putBe32(&f[32], static_cast<std::int64_t>(rng.below(360'000'001)) - 180'000'000);
    }
    sealM20(f);
    return f;
}

// Raw bit stream as the radio delivers it.
struct Stream {
    std::vector<std::uint8_t> bits;

    void noise(Rng &rng, std::size_t n)
    {
        for (std::size_t i = 0; i < n; i++) bits.push_back(rng.u8() & 1);
    }
    // Sync pattern (or its inverse) and the frame: a level change at the start of every data
    // bit, a second one in its middle for a 1. The decoder takes the XOR of the two halves.
    void frame(std::span<const std::uint8_t> bytes, bool inverted = false)
    {
        const std::uint32_t sync = inverted ? 0x333359b3u : 0xcccca64cu;
        for (int i = 31; i >= 0; i--) bits.push_back((sync >> i) & 1);
        std::uint8_t level = bits.back();
        for (const std::uint8_t b : bytes) {
            for (int i = 7; i >= 0; i--) {
                level ^= 1;
                bits.push_back(level);
                level ^= (b >> i) & 1;
                bits.push_back(level);
            }
        }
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

// One frame alone in a stream: `offset` noise bits (any alignment), the frame, noise.
std::vector<std::uint8_t> single(const Frame &f, Rng &rng, std::size_t offset = 37, bool inverted = false)
{
    Stream s;
    s.noise(rng, offset);
    s.frame(f, inverted);
    s.noise(rng, 64);
    return s.bytes();
}

RxMeta metaAt(std::uint32_t hz)
{
    RxMeta m;
    m.frequencyHz = hz;
    return m;
}

// Feeds a whole buffer in chunks, as RxSession would; returns the result of the first
// frame (the rest of its chunk is consumed, then feeding stops) or of the timeout.
RxResult receiveAll(M10M20Decoder &dec, std::span<const std::uint8_t> bytes, std::uint32_t hz, std::size_t chunk = 16)
{
    dec.begin();
    for (std::size_t i = 0; i < bytes.size(); i += chunk) {
        const std::size_t n = std::min(chunk, bytes.size() - i);
        if (dec.feed(bytes.subspan(i, n), metaAt(hz)) == FeedStatus::FrameReady) {
            return dec.end(WindowEnd::FrameReady);
        }
    }
    return dec.end(WindowEnd::Timeout);
}

bool same(float a, float b)
{
    return std::memcmp(&a, &b, sizeof a) == 0;
}

// ---------------------------------------------------------------------------------------
// 1. Equivalence with the old decoder.

struct Tally {
    long m10 = 0, m20 = 0, errors = 0, headers = 0, chunks = 0;
    long noTemp = 0, temp = 0, noHum = 0, hum = 0;
};

void compareFix(const SondeFix &fix, Tally &tally)
{
    const old::SondeData &o = old::sonde.info.d;
    CHECK(o.subtype == 1 || o.subtype == 2);
    CHECK(fix.type == (o.subtype == 1 ? SondeType::M10 : SondeType::M20));
    CHECK(std::string_view(o.typestr) == (o.subtype == 1 ? "M10 " : "M20 "));
    CHECK(fix.subtype.empty());
    CHECK(fix.id.view() == std::string_view(o.id));
    CHECK(fix.serial.view() == std::string_view(o.ser));
    CHECK(o.validID && o.validPos == 0x3f && o.validTime);
    CHECK(fix.latitudeDeg && *fix.latitudeDeg == static_cast<double>(o.lat));
    CHECK(fix.longitudeDeg && *fix.longitudeDeg == static_cast<double>(o.lon));
    CHECK(fix.altitudeM && same(*fix.altitudeM, o.alt));
    CHECK(fix.verticalMs && same(*fix.verticalMs, o.vs));
    CHECK(fix.horizontalMs && same(*fix.horizontalMs, o.hs));
    CHECK(fix.headingDeg && same(*fix.headingDeg, o.dir));
    CHECK(fix.timeUtc && *fix.timeUtc == o.time);
    CHECK(fix.virtualFrame && *fix.virtualFrame == o.vframe);
    CHECK(fix.batteryV && same(*fix.batteryV, o.batteryVoltage));
    CHECK(!fix.frame && fix.timeMs == 0 && !fix.pressureHpa && !fix.humiditySensorTempC && !fix.rs41);
    if (o.subtype == 1) {
        CHECK(fix.satellites && *fix.satellites == o.sats);
        if (std::isnan(o.temperature)) {
            CHECK(!fix.temperatureC);
            tally.noTemp++;
        } else {
            CHECK(fix.temperatureC && same(*fix.temperatureC, o.temperature));
            tally.temp++;
        }
        if (std::isnan(o.relativeHumidity)) {
            CHECK(!fix.humidityPct);
            tally.noHum++;
        } else {
            CHECK(fix.humidityPct && same(*fix.humidityPct, o.relativeHumidity));
            tally.hum++;
        }
    } else {
        // the old record keeps what an M10 left there; the new fix has no such values
        CHECK(!fix.satellites && !fix.temperatureC && !fix.humidityPct);
    }
}

// Runs the same raw bytes through both decoders in chunks of 1..64 bytes. After every
// chunk the old side is looked at the way M10M20::receive() does when the FIFO is empty.
void compareOnStream(M10M20Decoder &dec, std::span<const std::uint8_t> bytes, Rng &rng, Tally &tally)
{
    std::size_t pos = 0;
    dec.begin();
    while (pos < bytes.size()) {
        const std::size_t n = std::min<std::size_t>(1 + rng.below(64), bytes.size() - pos);
        tally.chunks++;
        RxMeta meta = metaAt(kFreqA);
        const int level = static_cast<int>(tally.chunks % 100000);
        meta.rssiDbm = static_cast<float>(level);
        meta.afcHz = 7 * level;
        old::radio.rssi = level;
        old::radio.afc = 7 * level;

        for (std::size_t i = 0; i < n; i++) old::decoder.processM10data(bytes[pos + i]);
        const int oldFrame = old::haveNewFrame;
        const int oldHeader = old::headerDetected;
        old::haveNewFrame = 0;
        old::headerDetected = 0;

        const FeedStatus st = dec.feed(bytes.subspan(pos, n), meta);
        pos += n;

        CHECK((st == FeedStatus::FrameReady) == (oldFrame != 0));
        if (st == FeedStatus::FrameReady) {
            const RxResult r = dec.end(WindowEnd::FrameReady);
            CHECK(r == (oldFrame == 1 ? RxResult::Ok : RxResult::Error));
            CHECK(dec.frameMeta().frequencyHz == kFreqA);
            if (!oldHeader) {  // else the old record already has the values of the next sync
                CHECK(dec.frameMeta().rssiDbm && *dec.frameMeta().rssiDbm == static_cast<float>(old::sonde.info.rssi));
                CHECK(dec.frameMeta().afcHz && *dec.frameMeta().afcHz == old::sonde.info.afc);
            }
            if (oldFrame == 1) {
                compareFix(dec.fix(), tally);
                (old::sonde.info.d.subtype == 1 ? tally.m10 : tally.m20)++;
            } else {
                tally.errors++;
                // a frame with errors can still have set type, id and serial (M20 with an
                // implausible position); nothing else may have changed
                const old::SondeData &o = old::sonde.info.d;
                if (o.subtype != 0) {
                    CHECK(dec.fix().type == (o.subtype == 1 ? SondeType::M10 : SondeType::M20));
                    CHECK(dec.fix().id.view() == std::string_view(o.id));
                    CHECK(dec.fix().serial.view() == std::string_view(o.ser));
                } else {
                    CHECK(dec.fix().id.empty() && dec.fix().type == SondeType::M10M20);
                }
            }
            dec.begin();
        } else {
            CHECK((st == FeedStatus::Header) == (oldHeader != 0));
            tally.headers += oldHeader;
        }
    }
}

// Damages 1..3 bytes. The first byte never becomes 0: with that length byte the old M20 code
// reads in front of its buffer (see repairM20()).
void corrupt(Frame &f, Rng &rng)
{
    const int n = 1 + static_cast<int>(rng.below(3));
    for (int k = 0; k < n; k++) {
        const std::size_t i = rng.below(static_cast<std::uint32_t>(f.size()));
        f[i] ^= static_cast<std::uint8_t>(1 + rng.below(255));
    }
    if (f[0] == 0) f[0] = 0x45;
}

void emit(Stream &s, const Frame &f, Rng &rng)
{
    s.noise(rng, 40 + rng.below(300));
    s.frame(f, rng.below(2) == 1);
}

void testEquivalence()
{
    Rng rng(0x4d31304d3230ULL);

    // A: M10 frames with arbitrary contents (all number paths, NaN cases, id digits)
    {
        old::restart();
        M10M20Decoder dec;
        Tally t;
        for (int block = 0; block < 100; block++) {
            Stream s;
            s.noise(rng, rng.below(8));
            for (int i = 0; i < 100; i++) emit(s, m10RandomFrame(rng), rng);
            s.noise(rng, 200);
            compareOnStream(dec, s.bytes(), rng, t);
        }
        CHECK(t.m10 == 10000 && t.m20 == 0 && t.errors == 0);
        CHECK(t.noTemp > 500 && t.temp > 500 && t.noHum > 100 && t.hum > 5000);
        std::printf("m10m20: A  %ld random M10 frames equal to the old decoder (%ld chunks)\n", t.m10, t.chunks);
    }

    // B: one M10 sonde over 700 frames (repair counters pass 255), a third of them damaged
    {
        old::restart();
        M10M20Decoder dec;
        Tally t;
        M10Values v;
        long damaged = 0;
        for (int block = 0; block < 7; block++) {
            Stream s;
            for (int i = 0; i < 100; i++) {
                v.towMs += 1000;
                v.alt += 5.1;
                v.lat += 0.0001;
                v.lon -= 0.0002;
                v.ve = 12.0 * std::sin(i * 0.1);
                v.vn = 9.0 * std::cos(i * 0.07);
                v.tempAdc = static_cast<std::uint16_t>(1000 + rng.below(2500));
                v.sats = static_cast<std::uint8_t>(4 + rng.below(8));
                Frame f = m10Frame(v);
                if (rng.below(3) == 0) {
                    corrupt(f, rng);
                    damaged++;
                }
                emit(s, f, rng);
            }
            s.noise(rng, 200);
            compareOnStream(dec, s.bytes(), rng, t);
        }
        CHECK(t.m10 + t.errors == 700);
        CHECK(t.m10 > 700 - damaged + 20);  // repairs happened
        CHECK(t.errors > 20);               // and not everything can be repaired
        std::printf("m10m20: B  M10 sonde: %ld frames ok, %ld of %ld damaged ones repaired, %ld errors\n", t.m10,
                    t.m10 - (700 - damaged), damaged, t.errors);
    }

    // B2: the repair counter of the old M10 code starts again from 0 after 255 equal bytes;
    // a damaged frame right after that point is lost
    {
        old::restart();
        M10M20Decoder dec;
        Tally t;
        M10Values v;
        Stream s;
        for (int i = 0; i < 300; i++) {
            v.towMs += 1000;
            Frame f = m10Frame(v);
            if (i >= 200 && i % 2 == 1) f[3] ^= 0x55;  // a constant byte
            emit(s, f, rng);
        }
        s.noise(rng, 200);
        compareOnStream(dec, s.bytes(), rng, t);
        CHECK(t.m10 + t.errors == 300);
        CHECK(t.errors == 1);  // the damaged frame right after the wrap
        std::printf("m10m20: B2 repair counter wrap: %ld frames lost, as in the old decoder\n", t.errors);
    }

    // C: M20 frames with arbitrary contents; half of them with a plausible position
    {
        old::restart();
        M10M20Decoder dec;
        Tally t;
        for (int block = 0; block < 100; block++) {
            Stream s;
            s.noise(rng, rng.below(8));
            for (int i = 0; i < 100; i++) emit(s, m20RandomFrame(rng, i % 2 == 0), rng);
            s.noise(rng, 200);
            compareOnStream(dec, s.bytes(), rng, t);
        }
        CHECK(t.m10 == 0 && t.m20 + t.errors == 10000);
        CHECK(t.m20 >= 5000 && t.errors > 4000);  // implausible positions are errors
        std::printf("m10m20: C  %ld random M20 frames equal, %ld rejected alike\n", t.m20, t.errors);
    }

    // D: one M20 sonde, a third of the frames damaged
    {
        old::restart();
        M10M20Decoder dec;
        Tally t;
        M20Values v;
        long damaged = 0;
        for (int block = 0; block < 7; block++) {
            Stream s;
            for (int i = 0; i < 100; i++) {
                v.tow += 1;
                v.alt += 5.1;
                v.lat -= 0.0001;
                v.lon += 0.0002;
                v.ve = -12.0 * std::sin(i * 0.1);
                v.vn = 9.0 * std::cos(i * 0.07);
                Frame f = m20Frame(v);
                if (rng.below(3) == 0) {
                    corrupt(f, rng);
                    damaged++;
                }
                emit(s, f, rng);
            }
            s.noise(rng, 200);
            compareOnStream(dec, s.bytes(), rng, t);
        }
        CHECK(t.m20 > 700 - damaged + 20);
        CHECK(t.errors > 20);
        std::printf("m10m20: D  M20 sonde: %ld frames ok, %ld of %ld damaged ones repaired, %ld errors\n", t.m20,
                    t.m20 - (700 - damaged), damaged, t.errors);
    }

    // E: everything mixed on one channel, as the old statics saw it: both types, ignored
    // M10 frame types, other M20 length bytes, damaged headers
    {
        old::restart();
        M10M20Decoder dec;
        Tally t;
        M10Values v10;
        M20Values v20;
        for (int block = 0; block < 200; block++) {
            Stream s;
            s.noise(rng, rng.below(8));
            for (int i = 0; i < 50; i++) {
                Frame f;
                switch (rng.below(8)) {
                case 0: f = m10RandomFrame(rng); break;
                case 1: f = m10RandomFrame(rng, 0x49, static_cast<std::uint8_t>(rng.below(16))); break;  // ignored type
                case 2: f = m10RandomFrame(rng, 0x9F, 0x21); break;  // M10 length, other type
                case 3: f = m20RandomFrame(rng, true); break;
                case 4:  // other length byte (taken as M20 only while M20 is the current type)
                    f = m20RandomFrame(rng, true, static_cast<std::uint8_t>(25 + rng.below(200)), static_cast<std::uint8_t>(rng.below(0x90)));
                    break;
                case 5:
                    v10.towMs += 1000;
                    f = m10Frame(v10);
                    break;
                default:
                    v20.tow += 1;
                    f = m20Frame(v20);
                    break;
                }
                if (rng.below(4) == 0) corrupt(f, rng);
                emit(s, f, rng);
            }
            s.noise(rng, 200);
            compareOnStream(dec, s.bytes(), rng, t);
        }
        CHECK(t.m10 > 1500 && t.m20 > 1500 && t.errors > 1000 && t.headers > 1000);
        std::printf("m10m20: E  mixed channel: %ld M10, %ld M20, %ld errors, all as the old decoder\n", t.m10, t.m20, t.errors);
    }
}

// Values worked out by hand, independent of the old code.
void testKnownAnswers()
{
    Rng rng(11);
    {
        M10M20Decoder dec;
        const auto bytes = single(m10Frame(M10Values{}), rng);
        CHECK(receiveAll(dec, bytes, kFreqA) == RxResult::Ok);
        const SondeFix &f = dec.fix();
        CHECK(f.type == SondeType::M10);
        CHECK(f.id.view() == "MEA526123");
        CHECK(f.serial.view() == "A05-2-30291");
        CHECK(std::fabs(*f.latitudeDeg - 60.25) < 1e-5 && std::fabs(*f.longitudeDeg - 24.5) < 1e-5);
        CHECK(std::fabs(*f.altitudeM - 12345.678f) < 0.01f);
        CHECK(std::fabs(*f.horizontalMs - 10.0f) < 1e-4f && std::fabs(*f.headingDeg - 90.0f) < 1e-3f);
        CHECK(std::fabs(*f.verticalMs - 5.25f) < 1e-4f);
        CHECK(*f.satellites == 9);
        CHECK(*f.timeUtc == 1767830382u);  // GPS week 2400 + 4 days - 18 s
        CHECK(*f.virtualFrame == 2400u * 604800u + 345600u);
        CHECK(std::fabs(*f.batteryV - 2.709f * 700 * 2.5f / 1023) < 1e-4f);
        CHECK(f.temperatureC && *f.temperatureC > -99 && *f.temperatureC < 50);
        CHECK(f.humidityPct && *f.humidityPct >= 0 && *f.humidityPct <= 100);
        CHECK(telemetryTypeName(f) == "M10");
    }
    {
        M10M20Decoder dec;
        const auto bytes = single(m20Frame(M20Values{}), rng);
        CHECK(receiveAll(dec, bytes, kFreqA) == RxResult::Ok);
        const SondeFix &f = dec.fix();
        CHECK(f.type == SondeType::M20);
        CHECK(f.id.view() == "ME9504321");
        CHECK(f.serial.view() == "110-2-04321");
        CHECK(std::fabs(*f.latitudeDeg - 60.25) < 1e-5 && std::fabs(*f.longitudeDeg - 24.5) < 1e-5);
        CHECK(std::fabs(*f.altitudeM - 12345.67f) < 0.01f);
        CHECK(std::fabs(*f.horizontalMs - 10.0f) < 1e-4f && std::fabs(*f.headingDeg - 90.0f) < 1e-3f);
        CHECK(std::fabs(*f.verticalMs - 5.25f) < 1e-4f);
        CHECK(*f.timeUtc == 1767830382u);
        CHECK(*f.virtualFrame == 2400u * 604800u + 345600u);
        CHECK(std::fabs(*f.batteryV - 200 * 3.3f / 255) < 1e-4f);
        CHECK(!f.satellites && !f.temperatureC && !f.humidityPct);
        CHECK(telemetryTypeName(f) == "M20");
    }
}

// ---------------------------------------------------------------------------------------
// 2. Decoder contract through RxSession.

RadioProfile expectedMain(std::uint32_t rx = 12500, std::uint32_t afc = 20800)
{
    return {.bitRate = 9600,
            .rxBandwidthHz = rx,
            .afcBandwidthHz = afc,
            .sync = {0x66},
            .preamblePattern = PreamblePattern::ZeroOne,
            .preamble = {},
            .afc = AfcMode::Hold,
            .autoGain = false,
            .frameLength = 0,
            .rssiAverageSamples = 8};
}

RadioProfile expectedAcquire(std::uint32_t rx = 12500, std::uint32_t afc = 20800)
{
    return {.bitRate = 4800,
            .rxBandwidthHz = rx,
            .afcBandwidthHz = afc,
            .sync = {0x66},
            .preamblePattern = PreamblePattern::ZeroOne,
            .preamble = {.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 10},
            .afc = AfcMode::Auto,
            .autoGain = true,
            .frameLength = 0,
            .rssiAverageSamples = 8};
}

void testPlan()
{
    for (const SondeType t : {SondeType::M10M20, SondeType::M10, SondeType::M20}) {
        const M10M20Decoder dec(t);
        CHECK(dec.type() == t);
        CHECK(dec.fix().type == t);
        CHECK(!dec.fix().hasPosition() && dec.fix().id.empty());
        const ReceivePlan p = dec.plan();
        CHECK(p.profile == expectedMain());
        CHECK(isValid(p.profile));
        CHECK(p.windowMs == 1100);
        CHECK(p.acquire.has_value());
        CHECK(p.acquire->profile == expectedAcquire());
        CHECK(isValid(p.acquire->profile));
        CHECK(p.acquire->timeoutMs == 1000);
    }
    const M10M20Decoder narrow(SondeType::M10, 9600, 15600);
    CHECK(narrow.plan().profile == expectedMain(9600, 15600));
    CHECK(narrow.plan().acquire->profile == expectedAcquire(9600, 15600));
    CHECK(M10M20Decoder(SondeType::Rs41).type() == SondeType::M10M20);
    CHECK(M10M20Decoder().type() == SondeType::M10M20);
}

using Op = FakeRadio::Op;

std::vector<Op> ops(const FakeRadio &r)
{
    std::vector<Op> out;
    for (const auto &c : r.calls) out.push_back(c.op);
    return out;
}

void testSession()
{
    Rng rng(22);
    const Frame f10 = m10Frame(M10Values{});
    const Frame f20 = m20Frame(M20Values{});

    // acquire step, AFC handed over and held, one M10 frame
    {
        FakeRadio radio;
        FakeClock clock;
        M10M20Decoder dec;
        RxSession session(radio, dec, clock);
        radio.queueReception({.bytes = {}, .preamble = true, .rssiDbm = -80.0f, .afcHz = -2750});
        radio.queueReception({.bytes = single(f10, rng), .preamble = false, .rssiDbm = -83.5f, .afcHz = -2750});
        CHECK(session.open(kFreqA) == RxResult::Ok);
        CHECK((ops(radio) == std::vector<Op>{Op::SetFrequency, Op::Configure, Op::StartReceive, Op::Standby,
                                             Op::Configure, Op::SetAfcOffset, Op::StartReceive}));
        CHECK(radio.calls[0].hz == kFreqA);
        CHECK(radio.profiles().size() == 2);
        CHECK(radio.profiles()[0] == expectedAcquire());
        CHECK(radio.profiles()[1] == expectedMain());
        CHECK(radio.profiles()[1].afc == AfcMode::Hold);
        CHECK(radio.calls[5].offsetHz == -2750 && radio.afcOffsetHz() == -2750);
        CHECK(clock.nowMs() < 5);  // preamble found at once

        CHECK(session.receive() == RxResult::Ok);
        CHECK(dec.fix().type == SondeType::M10 && dec.fix().serial.view() == "A05-2-30291");
        CHECK(dec.type() == SondeType::M10M20);
        CHECK(dec.frameMeta().frequencyHz == kFreqA);
        CHECK(dec.frameMeta().rssiDbm && *dec.frameMeta().rssiDbm == -83.5f);
        CHECK(dec.frameMeta().afcHz && *dec.frameMeta().afcHz == -2750);
        CHECK(radio.count(Op::Standby) == 1);  // the stream keeps running between windows

        // nothing more on air: the next window runs its 1100 ms and times out
        const std::uint32_t t0 = clock.nowMs();
        CHECK(session.receive() == RxResult::Timeout);
        CHECK(clock.nowMs() - t0 >= 1100 && clock.nowMs() - t0 < 1110);
        CHECK(dec.fix().serial.view() == "A05-2-30291");  // the fix stays
    }

    // acquire step sees no preamble: Timeout, no main reception, decoder not touched
    for (int variant = 0; variant < 2; variant++) {
        FakeRadio radio;
        FakeClock clock;
        M10M20Decoder dec;
        RxSession session(radio, dec, clock);
        if (variant == 1) radio.queueReception({.bytes = single(f10, rng), .preamble = false});
        CHECK(session.open(kFreqA) == RxResult::Timeout);
        CHECK((ops(radio) == std::vector<Op>{Op::SetFrequency, Op::Configure, Op::StartReceive, Op::Standby}));
        CHECK(radio.profiles()[0] == expectedAcquire());
        CHECK(clock.nowMs() >= 1000 && clock.nowMs() < 1010);
        CHECK(!session.isOpen());
        CHECK(session.receive() == RxResult::Error);  // not open
        CHECK(!dec.fix().hasPosition() && dec.frameMeta().frequencyHz == 0);
    }

    // radio without AFC (SX126x class): acquire step skipped, main profile with offset 0
    for (int variant = 0; variant < 4; variant++) {
        FakeRadio radio;
        radio.caps.automaticAfc = variant == 3;
        radio.caps.afcReadout = variant == 1 || variant == 2;
        radio.caps.preambleDetector = variant != 2;
        FakeClock clock;
        M10M20Decoder dec(SondeType::M20);
        RxSession session(radio, dec, clock);
        radio.queueReception({.bytes = single(f20, rng), .preamble = false, .rssiDbm = -101.0f});
        CHECK(session.open(kFreqB) == RxResult::Ok);
        CHECK((ops(radio) == std::vector<Op>{Op::SetFrequency, Op::Configure, Op::SetAfcOffset, Op::StartReceive}));
        CHECK(radio.profiles()[0] == expectedMain());
        CHECK(radio.calls[2].offsetHz == 0);
        CHECK(clock.nowMs() == 0);
        CHECK(session.receive() == RxResult::Ok);
        CHECK(dec.fix().type == SondeType::M20 && dec.type() == SondeType::M20);
        CHECK(dec.frameMeta().rssiDbm && *dec.frameMeta().rssiDbm == -101.0f);
        if (!radio.caps.afcReadout) CHECK(!dec.frameMeta().afcHz);
    }

    // every chunk size, every bit offset: M10 frame, M20 frame (inverted signal), silence
    long windows = 0;
    for (std::size_t chunk = 1; chunk <= 64; chunk++) {
        for (std::size_t offset = 0; offset < 8; offset++) {
            Stream s;
            s.noise(rng, 100 * 8 + offset);
            s.frame(f10);
            s.noise(rng, 300 + chunk);
            s.frame(f20, true);
            s.noise(rng, 500);
            FakeRadio radio;
            radio.maxChunk = chunk;
            FakeClock clock;
            M10M20Decoder dec;
            RxSession session(radio, dec, clock);
            radio.queueReception({.bytes = {}, .preamble = true, .afcHz = 900});
            radio.queueReception({.bytes = s.bytes(), .afcHz = 900});
            CHECK(session.open(kFreqA) == RxResult::Ok);
            CHECK(session.receive() == RxResult::Ok);
            CHECK(dec.fix().type == SondeType::M10 && dec.fix().serial.view() == "A05-2-30291");
            CHECK(*dec.fix().satellites == 9);
            CHECK(session.receive() == RxResult::Ok);
            CHECK(dec.fix().type == SondeType::M20 && dec.fix().serial.view() == "110-2-04321");
            CHECK(!dec.fix().satellites);
            CHECK(session.receive() == RxResult::Timeout);
            CHECK(dec.fix().type == SondeType::M20 && dec.fix().hasPosition());
            CHECK(session.overruns() == 0);
            windows += 3;
        }
    }
    std::printf("m10m20: session: %ld receive windows over chunk sizes 1..64 and 8 bit offsets\n", windows);

    // checksum failure, timeout, started frame
    {
        Frame bad = f10;
        bad[15] ^= 0x10;  // a position byte: never repaired
        Stream s;
        s.noise(rng, 333);
        s.frame(bad);
        s.noise(rng, 2000);
        FakeRadio radio;
        FakeClock clock;
        M10M20Decoder dec;
        RxSession session(radio, dec, clock);
        radio.queueReception({.bytes = {}, .preamble = true});
        radio.queueReception({.bytes = s.bytes()});
        CHECK(session.open(kFreqA) == RxResult::Ok);
        CHECK(session.receive() == RxResult::Error);
        CHECK(!dec.fix().hasPosition() && dec.fix().id.empty() && dec.fix().type == SondeType::M10M20);
        CHECK(dec.frameMeta().frequencyHz == kFreqA);  // radio values of the bad frame are reported
        std::uint32_t t0 = clock.nowMs();
        CHECK(session.receive() == RxResult::Timeout);
        CHECK(clock.nowMs() - t0 >= 1100);
    }
    {
        // header, then the signal ends: the window restarts at the header, runs out, Error
        Stream s;
        s.noise(rng, 801);
        s.frame(std::span<const std::uint8_t>(f10.data(), 40));
        FakeRadio radio;
        FakeClock clock;
        M10M20Decoder dec;
        RxSession session(radio, dec, clock);
        radio.queueReception({.bytes = {}, .preamble = true});
        radio.queueReception({.bytes = s.bytes()});
        CHECK(session.open(kFreqA) == RxResult::Ok);
        CHECK(session.receive() == RxResult::Error);
        CHECK(clock.nowMs() >= 1100);
        CHECK(session.receive() == RxResult::Timeout);  // no header in that window
    }
    {
        // an M10 frame of the ignored kind (64 49 ..): reception goes on, the next frame counts
        Stream s;
        s.noise(rng, 99);
        s.frame(m10RandomFrame(rng, 0x49, 0x02));
        s.noise(rng, 99);
        s.frame(f10);
        s.noise(rng, 600);
        s.frame(m10RandomFrame(rng, 0x49, 0x02));
        s.noise(rng, 99);
        FakeRadio radio;
        FakeClock clock;
        M10M20Decoder dec;
        RxSession session(radio, dec, clock);
        radio.queueReception({.bytes = {}, .preamble = true});
        radio.queueReception({.bytes = s.bytes()});
        CHECK(session.open(kFreqA) == RxResult::Ok);
        CHECK(session.receive() == RxResult::Ok);
        CHECK(dec.fix().serial.view() == "A05-2-30291");
        CHECK(session.receive() == RxResult::Error);  // header seen, nothing decodable
    }
}

// Decoder called directly: window and chunk rules that RxSession does not exercise.
void testDirect()
{
    Rng rng(33);
    const Frame f10 = m10Frame(M10Values{});
    const Frame f20 = m20Frame(M20Values{});

    // a frame that starts in one window and ends in the next
    {
        M10M20Decoder dec;
        const auto bytes = single(f10, rng, 21);
        const std::span<const std::uint8_t> all(bytes);
        dec.begin();
        CHECK(dec.feed(all.first(3), metaAt(kFreqA)) == FeedStatus::More);
        CHECK(dec.feed(all.subspan(3, 97), metaAt(kFreqA)) == FeedStatus::Header);
        CHECK(dec.feed(all.subspan(100, 20), metaAt(kFreqA)) == FeedStatus::More);
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Error);
        dec.begin();
        CHECK(dec.feed(all.subspan(120), metaAt(kFreqA)) == FeedStatus::FrameReady);
        CHECK(dec.end(WindowEnd::FrameReady) == RxResult::Ok);
        CHECK(dec.fix().serial.view() == "A05-2-30291");
        dec.begin();
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Timeout);
    }
    // the metadata of a frame is that of the chunk with its sync pattern
    {
        M10M20Decoder dec;
        const auto bytes = single(f20, rng, 16);
        const std::span<const std::uint8_t> all(bytes);
        RxMeta m = metaAt(kFreqA);
        dec.begin();
        m.rssiDbm = -70.0f;
        m.afcHz = 100;
        CHECK(dec.feed(all.first(20), m) == FeedStatus::Header);
        m.rssiDbm = -99.0f;
        m.afcHz = 555;
        CHECK(dec.feed(all.subspan(20), m) == FeedStatus::FrameReady);
        CHECK(dec.frameMeta().frequencyHz == 0);  // until end()
        CHECK(dec.end(WindowEnd::FrameReady) == RxResult::Ok);
        CHECK(*dec.frameMeta().rssiDbm == -70.0f && *dec.frameMeta().afcHz == 100);
    }
    // two frames in one chunk: the first is the one end() decodes; the second is dropped
    {
        M10M20Decoder dec;
        M10Values second;
        second.idC = 0x6124;
        Stream s;
        s.noise(rng, 50);
        s.frame(f10);
        s.noise(rng, 50);
        s.frame(m10Frame(second));
        s.noise(rng, 50);
        const auto bytes = s.bytes();
        dec.begin();
        CHECK(dec.feed(bytes, metaAt(kFreqA)) == FeedStatus::FrameReady);
        CHECK(dec.end(WindowEnd::FrameReady) == RxResult::Ok);
        CHECK(dec.fix().serial.view() == "A05-2-30291");
        dec.begin();
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Timeout);
    }
    // an M20 frame with an implausible position: Error, id and serial known, no position
    {
        M10M20Decoder dec;
        M20Values v;
        v.lat = 95.0;
        CHECK(receiveAll(dec, single(m20Frame(v), rng), kFreqA) == RxResult::Error);
        CHECK(dec.fix().type == SondeType::M20 && dec.fix().serial.view() == "110-2-04321");
        CHECK(!dec.fix().hasPosition() && !dec.fix().altitudeM && !dec.fix().timeUtc && !dec.fix().batteryV);
    }
    // a change of the frame type on a channel starts an empty fix
    {
        M10M20Decoder dec;
        CHECK(receiveAll(dec, single(f10, rng), kFreqA) == RxResult::Ok);
        CHECK(dec.fix().satellites && dec.fix().temperatureC);
        CHECK(receiveAll(dec, single(f20, rng), kFreqA) == RxResult::Ok);
        CHECK(dec.fix().type == SondeType::M20 && !dec.fix().satellites && !dec.fix().temperatureC && !dec.fix().humidityPct);
        // reset(): nothing left
        dec.reset();
        CHECK(dec.fix().type == SondeType::M10M20 && dec.fix().id.empty() && dec.fix().serial.empty());
        CHECK(!dec.fix().hasPosition() && !dec.fix().timeUtc && !dec.fix().batteryV);
        CHECK(dec.frameMeta().frequencyHz == 0);
        dec.begin();
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Timeout);
    }
    // reset() in the middle of a frame: the rest of the frame is not taken for one
    {
        M10M20Decoder dec;
        const auto bytes = single(f10, rng, 8);
        const std::span<const std::uint8_t> all(bytes);
        dec.begin();
        CHECK(dec.feed(all.first(100), metaAt(kFreqA)) == FeedStatus::Header);
        dec.reset();
        dec.begin();
        CHECK(dec.feed(all.subspan(100), metaAt(kFreqA)) == FeedStatus::More);
        CHECK(dec.end(WindowEnd::Timeout) == RxResult::Timeout);
    }
    // an M20 frame whose length byte is 0 has a bad checksum (the old code read outside its
    // buffer in this case)
    {
        M10M20Decoder dec;
        CHECK(receiveAll(dec, single(f20, rng), kFreqA) == RxResult::Ok);
        Frame zero = f20;
        zero[0] = 0;
        CHECK(receiveAll(dec, single(zero, rng), kFreqA) == RxResult::Error);
    }
}

// ---------------------------------------------------------------------------------------
// 3. Memory per frequency across reset().

// M20 frame with header byte 1 and a constant byte of the first block damaged: decodable
// only by a decoder that knows the channel carries M20 (frame length 88) and has seen the
// sonde's constant bytes often enough.
Frame damagedM20(const M20Values &v)
{
    Frame f = m20Frame(v);
    f[1] ^= 0x01;
    f[3] ^= 0x40;
    return f;
}

// M10 frame with header byte 1 damaged: repairable if the channel is known as M10; taken
// for an 88 byte M20 frame by a decoder that still believes in M20.
Frame damagedM10(const M10Values &v)
{
    Frame f = m10Frame(v);
    f[1] ^= 0x80;
    return f;
}

void learnM20(M10M20Decoder &dec, std::uint32_t hz, M20Values &v, Rng &rng, int frames = 20)
{
    for (int i = 0; i < frames; i++) {
        v.tow += 1;
        CHECK(receiveAll(dec, single(m20Frame(v), rng, 30 + i), hz) == RxResult::Ok);
    }
}

void learnM10(M10M20Decoder &dec, std::uint32_t hz, M10Values &v, Rng &rng, int frames = 20)
{
    for (int i = 0; i < frames; i++) {
        v.towMs += 1000;
        CHECK(receiveAll(dec, single(m10Frame(v), rng, 30 + i), hz) == RxResult::Ok);
    }
}

void testChannelMemory()
{
    Rng rng(44);
    M20Values v20;
    M10Values v10;

    // without history the damaged frames are not decodable
    {
        M10M20Decoder dec;
        CHECK(receiveAll(dec, single(damagedM20(v20), rng), kFreqA) == RxResult::Error);
        M10M20Decoder dec2;
        CHECK(receiveAll(dec2, single(damagedM10(v10), rng), kFreqB) == RxResult::Error);
    }

    // scanning between an M20 channel and an M10 channel, reset() on every hop
    {
        M10M20Decoder dec;
        dec.reset();
        learnM20(dec, kFreqA, v20, rng);
        CHECK(dec.fix().type == SondeType::M20);
        dec.reset();
        CHECK(dec.fix().type == SondeType::M10M20 && !dec.fix().hasPosition());
        learnM10(dec, kFreqB, v10, rng);
        CHECK(dec.fix().type == SondeType::M10);

        for (int round = 0; round < 5; round++) {
            dec.reset();
            v20.tow += 1;
            v20.lat += 0.001;
            // (with the single flag and repair memory of the old statics this frame would be
            // collected with the M10 length and lost)
            CHECK(receiveAll(dec, single(damagedM20(v20), rng), kFreqA) == RxResult::Ok);
            CHECK(dec.fix().type == SondeType::M20 && dec.fix().serial.view() == "110-2-04321");
            CHECK(std::fabs(*dec.fix().latitudeDeg - v20.lat) < 1e-5);

            dec.reset();
            v10.towMs += 1000;
            v10.lat -= 0.001;
            CHECK(receiveAll(dec, single(damagedM10(v10), rng), kFreqB) == RxResult::Ok);
            CHECK(dec.fix().type == SondeType::M10 && dec.fix().serial.view() == "A05-2-30291");
            CHECK(std::fabs(*dec.fix().latitudeDeg - v10.lat) < 1e-5);
        }

        // a frequency never seen starts without history, also right after a known one
        dec.reset();
        CHECK(receiveAll(dec, single(damagedM20(v20), rng), 405'100'000) == RxResult::Error);
        dec.reset();
        CHECK(receiveAll(dec, single(damagedM20(v20), rng), kFreqA) == RxResult::Ok);
    }

    // four frequencies are remembered, the least recently used one is given up
    {
        M10M20Decoder dec;
        CHECK(M10M20Decoder::kChannels == 4);
        const std::uint32_t f[5] = {400'100'000, 400'200'000, 400'300'000, 400'400'000, 400'500'000};
        for (int i = 0; i < 4; i++) {
            dec.reset();
            learnM20(dec, f[i], v20, rng);
        }
        dec.reset();  // use f[0] again: f[1] is now the oldest
        CHECK(receiveAll(dec, single(damagedM20(v20), rng), f[0]) == RxResult::Ok);
        dec.reset();
        learnM20(dec, f[4], v20, rng);  // takes the place of f[1]
        for (int i : {0, 2, 3, 4}) {
            dec.reset();
            CHECK(receiveAll(dec, single(damagedM20(v20), rng), f[i]) == RxResult::Ok);
        }
        dec.reset();
        CHECK(receiveAll(dec, single(damagedM20(v20), rng), f[1]) == RxResult::Error);
    }

    // configured type M20: M20 is the first guess where nothing is known yet
    {
        Frame f = m20Frame(v20);
        f[1] ^= 0x01;  // no valid type information
        Stream s;
        s.noise(rng, 20);
        s.frame(f);  // exactly 88 bytes follow the sync pattern
        const auto bytes = s.bytes();
        M10M20Decoder asM20(SondeType::M20);
        asM20.begin();
        CHECK(asM20.feed(bytes, metaAt(kFreqA)) == FeedStatus::FrameReady);
        CHECK(asM20.end(WindowEnd::FrameReady) == RxResult::Error);
        for (const SondeType t : {SondeType::M10M20, SondeType::M10}) {
            M10M20Decoder other(t);
            other.begin();
            CHECK(other.feed(bytes, metaAt(kFreqA)) == FeedStatus::Header);  // waits for 101 bytes
            CHECK(other.end(WindowEnd::Timeout) == RxResult::Error);
        }
        // the configured type does not stop the other frame type from being decoded
        M10M20Decoder asM10(SondeType::M10);
        CHECK(receiveAll(asM10, single(m20Frame(v20), rng), kFreqA) == RxResult::Ok);
        CHECK(asM10.fix().type == SondeType::M20 && asM10.type() == SondeType::M10);
        CHECK(receiveAll(asM20, single(m10Frame(v10), rng), kFreqA) == RxResult::Ok);
        CHECK(asM20.fix().type == SondeType::M10 && asM20.type() == SondeType::M20);
    }
}

}  // namespace

int main()
{
    testPlan();
    testKnownAnswers();
    testEquivalence();
    testSession();
    testDirect();
    testChannelMemory();
    std::printf("m10m20: %ld checks passed\n", checks.count);
    return 0;
}
