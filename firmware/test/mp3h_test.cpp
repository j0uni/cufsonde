// SPDX-License-Identifier: GPL-3.0-or-later
// MP3-H1 decoder (cuf::Mp3hDecoder) host test.
//  1. Equivalence: one long synthetic bit stream goes through the old decoder
//     (rdz-reference/MP3H.cpp, verbatim excerpts from MP3H::receive() down, see mp3h_old.hpp)
//     and through the new one behind RxSession + FakeRadio; every receive window must end
//     the same way with the same decoded values.
//  2. The Decoder contract: chunk sizes, bit offsets, check failure, timeout, radio plan.
//  3. Identity/date words surviving reset() per frequency.
// There are no recorded MP3-H1 signals in the repository: all frames are synthesised here.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "cuf/decoders/mp3h.hpp"
#include "cuf/dsp/crc.hpp"
#include "cuf/dsp/timeconv.hpp"
#include "cuf/fake_clock.hpp"
#include "cuf/fake_radio.hpp"
#include "cuf/rx_session.hpp"
#include "testutil.hpp"

#include "mp3h_old.hpp"

using cuf::FakeClock;
using cuf::FakeRadio;
using cuf::Mp3hDecoder;
using cuf::RxResult;
using cuf::RxSession;
using cuf::SondeFix;

static Checks checks;

// ---------------------------------------------------------------------------------------
// Synthesiser

// Raw (line coded) bits as the radio delivers them, MSB first.
struct Bits {
    std::vector<uint8_t> bytes;
    unsigned fill = 0;  // bits used in the last byte
    void bit(unsigned b)
    {
        if (fill == 0) bytes.push_back(0);
        if (b) bytes.back() |= static_cast<uint8_t>(0x80u >> fill);
        fill = (fill + 1) % 8;
    }
    void raw32(uint32_t v)
    {
        for (int i = 31; i >= 0; i--) bit((v >> i) & 1);
    }
    void noise(Rng &rng, unsigned nbits)
    {
        for (unsigned i = 0; i < nbits; i++) bit(rng.u8() & 1);
    }
    void finish(Rng &rng)
    {
        while (fill != 0) bit(rng.u8() & 1);
    }
    // Manchester as the sonde sends it: 1 -> 10, 0 -> 01
    void data(const uint8_t *d, size_t n)
    {
        for (size_t i = 0; i < n; i++)
            for (int k = 7; k >= 0; k--) {
                const unsigned b = (d[i] >> k) & 1;
                bit(b);
                bit(b ^ 1);
            }
    }
};

static const uint32_t kSync = 0x9AAA5A66u;  // header bytes BF 35, Manchester coded

struct FrameSpec {
    uint8_t cnt = 0;
    uint8_t h = 0, m = 0, s = 0;
    int32_t x = 0, y = 0, z = 0;  // cm
    int16_t vx = 0, vy = 0, vz = 0;  // cm/s
    uint8_t sats = 0;
    uint32_t cfg = 0;
};

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

static void build_frame(Rng &rng, const FrameSpec &s, uint8_t f[49])
{
    for (int i = 0; i < 49; i++) f[i] = rng.u8();
    f[0] = static_cast<uint8_t>(0x80 | (s.cnt & 0x0F));
    f[1] = s.h;
    f[2] = s.m;
    f[3] = s.s;
    put32(f + 5, static_cast<uint32_t>(s.x));
    put32(f + 9, static_cast<uint32_t>(s.y));
    put32(f + 13, static_cast<uint32_t>(s.z));
    const int16_t v[3] = {s.vx, s.vy, s.vz};
    for (int i = 0; i < 3; i++) {
        f[17 + 2 * i] = static_cast<uint8_t>(v[i] & 0xFF);
        f[18 + 2 * i] = static_cast<uint8_t>((v[i] >> 8) & 0xFF);
    }
    f[23] = s.sats;
    put32(f + 41, s.cfg);
    const uint16_t crc = cuf::dsp::crc16_modbus({f, 45});
    f[45] = static_cast<uint8_t>(crc & 0xFF);
    f[46] = static_cast<uint8_t>(crc >> 8);
}

static void geodetic_to_ecef(double lat_deg, double lon_deg, double h, double *p)
{
    const double pi = 3.14159265358979323846;
    const double a = 6378137.0, fl = 1.0 / 298.257223563, e2 = fl * (2 - fl);
    const double lat = lat_deg * pi / 180, lon = lon_deg * pi / 180;
    const double N = a / std::sqrt(1 - e2 * std::sin(lat) * std::sin(lat));
    p[0] = (N + h) * std::cos(lat) * std::cos(lon);
    p[1] = (N + h) * std::cos(lat) * std::sin(lon);
    p[2] = (N * (1 - e2) + h) * std::sin(lat);
}

// A sonde that sends frame after frame.
struct SondeSim {
    uint32_t id1 = 0, id2 = 0, date = 0;
    uint8_t cnt = 0;
    uint32_t sod = 0;
    int rep = 0;
    double lat = 0, lon = 0, alt = 0;

    void start(Rng &rng)
    {
        id1 = rng.below(5) == 0 ? rng.u32() : 1 + rng.below(999);  // mostly small, as on real sondes
        id2 = rng.below(5) == 0 ? rng.u32() : 1 + rng.below(99999);
        const uint32_t day = 1 + rng.below(28), month = 1 + rng.below(12), year = 20 + rng.below(18);
        date = day * 10000 + month * 100 + year;
        cnt = static_cast<uint8_t>(rng.below(16));
        sod = rng.below(4) == 0 ? 86390 + rng.below(10) : rng.below(86400);
        if (sod == 0) sod = 1;
        rep = 0;
        lat = rng.real(-85, 85);
        lon = rng.real(-180, 180);
        alt = rng.real(0, 35000);
    }
    FrameSpec next(Rng &rng)
    {
        FrameSpec s;
        s.cnt = cnt;
        s.h = static_cast<uint8_t>(sod / 3600);
        s.m = static_cast<uint8_t>((sod / 60) % 60);
        s.s = static_cast<uint8_t>(sod % 60);
        double p[3];
        geodetic_to_ecef(lat, lon, alt, p);
        s.x = static_cast<int32_t>(std::lround(p[0] * 100));
        s.y = static_cast<int32_t>(std::lround(p[1] * 100));
        s.z = static_cast<int32_t>(std::lround(p[2] * 100));
        s.vx = static_cast<int16_t>(static_cast<int>(rng.below(16001)) - 8000);
        s.vy = static_cast<int16_t>(static_cast<int>(rng.below(16001)) - 8000);
        s.vz = static_cast<int16_t>(static_cast<int>(rng.below(16001)) - 8000);
        s.sats = static_cast<uint8_t>(rng.below(13));
        s.cfg = cnt == 12 ? id1 : cnt == 13 ? id2 : cnt == 15 ? date : rng.u32();
        // the next frame: about three per second, the counter goes round
        cnt = static_cast<uint8_t>((cnt + 1) & 15);
        if (++rep >= 3 || rng.below(8) == 0) {
            rep = 0;
            sod = (sod + 1) % 86400;
        }
        lat += rng.real(-0.0003, 0.0003);
        lon += rng.real(-0.0003, 0.0003);
        alt += 1.7;
        return s;
    }
};

static void emit_frame(Bits &out, const uint8_t f[49])
{
    out.raw32(kSync);
    out.data(f, 49);
}

struct StreamStats {
    long frames = 0, bad_check = 0, zero_pos = 0, bad_alt = 0, lost_sync = 0, cut = 0, changes = 0, odd_date = 0;
};

// A long reception: frames back to back or with noise between them, and everything that
// goes wrong on air.
static std::vector<uint8_t> make_stream(Rng &rng, int nframes, StreamStats &st, bool end_bad)
{
    Bits out;
    SondeSim sim;
    sim.start(rng);
    out.noise(rng, 300 + rng.below(16));
    for (int i = 0; i < nframes; i++) {
        if (rng.below(150) == 0) {  // another sonde takes over, or only one of its words differs
            const uint32_t keep1 = sim.id1, keep2 = sim.id2;
            const uint32_t how = rng.below(4);
            sim.start(rng);
            if (how == 1) sim.id1 = keep1;
            if (how == 2) sim.id2 = keep2;
            st.changes++;
        }
        FrameSpec s = sim.next(rng);
        const uint32_t ev = rng.below(100);
        if (ev < 3) {
            s.x = s.y = s.z = 0;
            st.zero_pos++;
        } else if (ev < 5) {
            const double scale = rng.below(2) ? 1.05 : 0.99;  // far above / below the surface
            s.x = static_cast<int32_t>(s.x * scale);
            s.y = static_cast<int32_t>(s.y * scale);
            s.z = static_cast<int32_t>(s.z * scale);
            st.bad_alt++;
        } else if (ev < 6 && s.cnt == 15) {
            s.cfg = rng.below(2) ? 0 : rng.u32();  // no date / not a date
            st.odd_date++;
        }
        uint8_t f[49];
        build_frame(rng, s, f);
        st.frames++;
        if (ev >= 10 && ev < 13) {
            f[rng.below(47)] ^= static_cast<uint8_t>(1u << rng.below(8));
            st.bad_check++;
        }
        if (ev >= 13 && ev < 15) {
            out.raw32(kSync ^ (1u << rng.below(32)));
            out.data(f, 49);
            st.lost_sync++;
        } else if (ev >= 15 && ev < 17) {
            out.raw32(kSync);
            out.data(f, 1 + rng.below(48));  // the transmission breaks off
            st.cut++;
        } else {
            emit_frame(out, f);
        }
        const uint32_t gap = rng.below(10);
        if (gap < 3) out.noise(rng, rng.below(600));
        else if (gap < 6) out.noise(rng, rng.below(17));
    }
    if (end_bad) {
        uint8_t f[49];
        build_frame(rng, sim.next(rng), f);
        f[rng.below(47)] ^= 0x10;
        emit_frame(out, f);
        st.frames++;
        st.bad_check++;
    }
    out.noise(rng, 1200);  // the sonde is gone
    out.finish(rng);
    return out.bytes;
}

// ---------------------------------------------------------------------------------------
// 1. Old against new

struct OldSnap {
    int result;
    old_mp3h::SondeData d;
    uint8_t idok;
    uint32_t gpsdate;
};

// The old decoder keeps its state (identity words, bit sync, the time stamp reported last)
// in file-scope variables that cannot be put back to their start values, so it runs once
// over all streams in order; the new decoder does the same with one object.
static std::vector<OldSnap> run_old(const std::vector<uint8_t> &stream)
{
    std::vector<OldSnap> out;
    old_mp3h::radio.stream = stream;
    old_mp3h::radio.pos = 0;
    old_mp3h::radio.phase = 0;
    while (!old_mp3h::radio.exhausted()) {
        const int r = old_mp3h::mp3h.receive();
        out.push_back(OldSnap{r, old_mp3h::sonde.si()->d, old_mp3h::mp3hstate.idok, old_mp3h::mp3hstate.gpsdate});
    }
    return out;
}

static long n_ok = 0, n_nopos = 0, n_error = 0, n_timeout = 0, n_with_id = 0, n_with_date = 0;

static void compare(const OldSnap &o, RxResult r, const SondeFix &f)
{
    if (o.result == old_mp3h::RX_TIMEOUT) {
        CHECK(r == RxResult::Timeout);
        n_timeout++;
        return;
    }
    if (o.result == old_mp3h::RX_ERROR) {
        CHECK(r == RxResult::Error);
        n_error++;
        return;
    }
    CHECK(o.result == old_mp3h::RX_OK);
    CHECK(r == RxResult::Ok || r == RxResult::NoPosition);
    CHECK(f.type == cuf::SondeType::Mp3h && !f.frame && f.subtype.empty());
    // position of this frame
    CHECK((r == RxResult::Ok) == (o.d.validPos == 0x7f));
    if (r == RxResult::Ok) n_ok++;
    else n_nopos++;
    if (f.latitudeDeg) {
        CHECK(o.d.validPos != 0);
        CHECK(f.longitudeDeg && f.altitudeM && f.verticalMs && f.horizontalMs && f.headingDeg && f.satellites);
        CHECK(same_bits(static_cast<float>(*f.latitudeDeg), o.d.lat) && same_bits(static_cast<float>(*f.longitudeDeg), o.d.lon));
        CHECK(same_bits(*f.altitudeM, o.d.alt) && same_bits(*f.verticalMs, o.d.vs) && same_bits(*f.horizontalMs, o.d.hs));
        CHECK(same_bits(*f.headingDeg, o.d.dir) && *f.satellites == o.d.sats);
    } else {
        CHECK(r == RxResult::NoPosition);
        CHECK(!f.longitudeDeg && !f.altitudeM && !f.verticalMs && !f.horizontalMs && !f.headingDeg && !f.satellites);
    }
    // identity: complete when both words are known; the old record keeps the id of the
    // previous sonde until then, the new one is empty
    if ((o.idok & 3) == 3) {
        CHECK(o.d.validID && f.id.view() == o.d.id && f.serial.view() == o.d.ser);
        n_with_id++;
    } else {
        CHECK(f.id.empty() && f.serial.empty());
    }
    // time: the old record holds the bare seconds of the day until the date is known
    if (o.gpsdate) {
        CHECK(f.timeUtc && *f.timeUtc == o.d.time && f.virtualFrame && *f.virtualFrame == o.d.vframe);
        n_with_date++;
    } else {
        CHECK(!f.timeUtc && !f.virtualFrame && o.d.time < 86400);
    }
}

static void run_new(const std::vector<std::vector<uint8_t>> &streams, const std::vector<std::vector<OldSnap>> &olds,
                    std::size_t chunk, Rng *vary)
{
    FakeRadio radio;
    FakeClock clock;
    Mp3hDecoder dec;
    RxSession session(radio, dec, clock);
    radio.maxChunk = chunk;
    for (std::size_t k = 0; k < streams.size(); k++) {
        radio.queueReception({.bytes = streams[k], .rssiDbm = -77.0f, .afcHz = 1200});
        CHECK(session.open(403500000) == RxResult::Ok);  // the same channel again: no reset()
        for (const OldSnap &o : olds[k]) {
            if (vary) radio.maxChunk = 1 + vary->below(64);
            const RxResult r = session.receive();
            compare(o, r, dec.fix());
            if (r == RxResult::Ok || r == RxResult::NoPosition) {
                CHECK(dec.frameMeta().frequencyHz == 403500000 && dec.frameMeta().rssiDbm == -77.0f && dec.frameMeta().afcHz == 1200);
            }
        }
        // nothing is left on air
        CHECK(session.receive() == RxResult::Timeout);
    }
}

static long test_equivalence(Rng &rng)
{
    const long before = checks.count;
    StreamStats st;
    std::vector<std::vector<uint8_t>> streams;
    std::vector<std::vector<OldSnap>> olds;
    std::size_t bytes = 0, windows = 0;
    for (int k = 0; k < 120; k++) {
        // every third reception ends with a damaged frame, some hold nothing but noise
        const int nframes = k % 10 == 7 ? 0 : 1 + static_cast<int>(rng.below(200));
        streams.push_back(make_stream(rng, nframes, st, k % 3 == 1));
        olds.push_back(run_old(streams.back()));
        bytes += streams.back().size();
        windows += olds.back().size();
    }
    for (std::size_t chunk : {std::size_t{1}, std::size_t{2}, std::size_t{7}, std::size_t{16}, std::size_t{63}, std::size_t{64}})
        run_new(streams, olds, chunk, nullptr);
    Rng vary(99);
    run_new(streams, olds, 1, &vary);
    printf("  %zu receptions, %zu bytes, %ld frames sent (%ld bad check, %ld zero position, %ld impossible height, "
           "%ld sync lost, %ld cut off, %ld odd date words, %ld sonde changes); old decoder: %zu receive windows\n",
           streams.size(), bytes, st.frames, st.bad_check, st.zero_pos, st.bad_alt, st.lost_sync, st.cut, st.odd_date,
           st.changes, windows);
    printf("  compared over 7 chunkings: %ld Ok, %ld NoPosition, %ld Error, %ld Timeout windows; %ld with id, %ld with date\n",
           n_ok, n_nopos, n_error, n_timeout, n_with_id, n_with_date);
    CHECK(n_ok > 10000 && n_nopos > 500 && n_error > 100 && n_timeout > 100 && n_with_id > 10000 && n_with_date > 10000);
    return checks.count - before;
}

// ---------------------------------------------------------------------------------------
// 2. The contract, with known values

struct Rig {
    FakeRadio radio;
    FakeClock clock;
    Mp3hDecoder dec;
    RxSession session{radio, dec, clock};
};

static FrameSpec spec_at(double lat, double lon, double alt, uint8_t cnt, uint32_t sod, uint32_t cfg)
{
    FrameSpec s;
    double p[3];
    geodetic_to_ecef(lat, lon, alt, p);
    s.x = static_cast<int32_t>(std::lround(p[0] * 100));
    s.y = static_cast<int32_t>(std::lround(p[1] * 100));
    s.z = static_cast<int32_t>(std::lround(p[2] * 100));
    s.cnt = cnt;
    s.h = static_cast<uint8_t>(sod / 3600);
    s.m = static_cast<uint8_t>((sod / 60) % 60);
    s.s = static_cast<uint8_t>(sod % 60);
    s.sats = 9;
    s.cfg = cfg;
    return s;
}

static std::vector<uint8_t> one_frame_stream(Rng &rng, const uint8_t f[49], unsigned lead_bits, unsigned tail_bits = 64)
{
    Bits out;
    out.noise(rng, lead_bits);
    emit_frame(out, f);
    out.noise(rng, tail_bits);
    out.finish(rng);
    return out.bytes;
}

static double max_lat_err = 0, max_alt_err = 0;

static long test_contract(Rng &rng)
{
    const long before = checks.count;

    // what it asks of the radio
    {
        Mp3hDecoder dec;
        const cuf::ReceivePlan p = dec.plan();
        CHECK(dec.type() == cuf::SondeType::Mp3h && dec.fix().type == cuf::SondeType::Mp3h);
        CHECK(cuf::isValid(p.profile) && !p.acquire && p.windowMs == 1100);
        CHECK(p.profile.bitRate == 2400 && p.profile.rxBandwidthHz == 12500 && p.profile.afcBandwidthHz == 12500);
        CHECK(p.profile.sync == cuf::SyncWord{0x66} && p.profile.preamblePattern == cuf::PreamblePattern::ZeroOne);
        CHECK(!p.profile.preamble.enabled && p.profile.afc == cuf::AfcMode::Hold && !p.profile.autoGain && p.profile.frameLength == 0);
        const cuf::ReceivePlan q = Mp3hDecoder(6300, 20800).plan();
        CHECK(q.profile.rxBandwidthHz == 6300 && q.profile.afcBandwidthHz == 20800);
        CHECK(!dec.fix().hasPosition() && dec.fix().id.empty() && !dec.fix().timeUtc);
    }

    // one clean frame: every bit offset, every chunk size
    for (unsigned offset = 0; offset < 16; offset++) {
        for (std::size_t chunk = 1; chunk <= 64; chunk++) {
            const double lat = rng.real(-80, 80), lon = rng.real(-179, 179), alt = rng.real(0, 34000);
            const uint32_t sod = 1 + rng.below(86399);
            FrameSpec s = spec_at(lat, lon, alt, 3, sod, rng.u32());
            s.vx = s.vy = s.vz = 0;
            uint8_t f[49];
            build_frame(rng, s, f);
            Rig rig;
            rig.radio.maxChunk = chunk;
            rig.radio.queueReception({.bytes = one_frame_stream(rng, f, 200 + offset), .rssiDbm = -81.5f, .afcHz = -300});
            CHECK(rig.session.open(405100000) == RxResult::Ok);
            CHECK(rig.radio.profile() == rig.dec.plan().profile && rig.radio.afcOffsetHz() == 0);
            CHECK(rig.radio.count(FakeRadio::Op::SetAfcOffset) == 1);
            CHECK(rig.session.receive() == RxResult::Ok);
            const SondeFix &fx = rig.dec.fix();
            CHECK(fx.hasPosition() && fx.altitudeM && fx.satellites && *fx.satellites == 9);
            const double elat = std::fabs(*fx.latitudeDeg - lat), elon = std::fabs(*fx.longitudeDeg - lon) * std::cos(lat * 0.0174533);
            const double ealt = std::fabs(*fx.altitudeM - alt);
            if (elat > max_lat_err) max_lat_err = elat;
            if (elon > max_lat_err) max_lat_err = elon;
            if (ealt > max_alt_err) max_alt_err = ealt;
            CHECK(elat < 2e-4 && elon < 2e-4 && ealt < 30.0);
            CHECK(fx.horizontalMs && *fx.horizontalMs == 0.0f && fx.verticalMs && *fx.verticalMs == 0.0f);
            // no identity, date or frame counter in a single frame: unknown, not zero
            CHECK(fx.id.empty() && fx.serial.empty() && !fx.timeUtc && !fx.virtualFrame && !fx.frame);
            CHECK(!fx.temperatureC && !fx.humidityPct && !fx.pressureHpa && !fx.batteryV && !fx.rs41);
            CHECK(rig.dec.frameMeta().rssiDbm == -81.5f && rig.dec.frameMeta().afcHz == -300);
            CHECK(rig.dec.frameMeta().frequencyHz == 405100000);
            // the window ended with the frame, not with the clock
            CHECK(rig.clock.nowMs() == 0);
            // nothing more: time out after the window, the fix stays
            CHECK(rig.session.receive() == RxResult::Timeout && rig.clock.nowMs() >= 1100 && rig.clock.nowMs() < 1110);
            CHECK(rig.dec.fix().hasPosition());
            rig.dec.reset();
            CHECK(!rig.dec.fix().hasPosition() && !rig.dec.fix().altitudeM && rig.dec.fix().type == cuf::SondeType::Mp3h);
        }
    }

    // climb, speed and heading of a known motion: 10 m/s east, 5 m/s up at lat 0, lon 0
    {
        FrameSpec s = spec_at(0, 0, 10000, 1, 4000, 0);
        s.vx = 500;   // up at this place
        s.vy = 1000;  // east
        s.vz = 0;
        uint8_t f[49];
        build_frame(rng, s, f);
        Rig rig;
        rig.radio.queueBytes(one_frame_stream(rng, f, 77));
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::Ok);
        const SondeFix &fx = rig.dec.fix();
        CHECK(std::fabs(*fx.verticalMs - 5.0f) < 1e-3 && std::fabs(*fx.horizontalMs - 10.0f) < 1e-3 && std::fabs(*fx.headingDeg - 90.0f) < 1e-2);
    }

    // the stream inverted (other sideband): the second sync pattern is accepted as in the old
    // decoder, the bytes then fail the check
    {
        uint8_t f[49];
        build_frame(rng, spec_at(10, 10, 100, 1, 100, 0), f);
        std::vector<uint8_t> s = one_frame_stream(rng, f, 64);
        for (uint8_t &b : s) b = static_cast<uint8_t>(~b);
        Rig rig;
        rig.radio.queueBytes(s);
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::Error);
    }

    // check sum failure: Error, nothing decoded, and the window ran its full time after the header
    for (int i = 0; i < 300; i++) {
        uint8_t f[49];
        build_frame(rng, spec_at(50, 20, 5000, 12, 3000, 77), f);
        f[rng.below(47)] ^= static_cast<uint8_t>(1u << rng.below(8));
        Rig rig;
        rig.radio.maxChunk = 1 + rng.below(64);
        rig.radio.queueBytes(one_frame_stream(rng, f, 100 + rng.below(16)));
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::Error);
        CHECK(!rig.dec.fix().hasPosition() && rig.dec.fix().id.empty() && rig.dec.knownWords(403000000) == 0);
        CHECK(rig.clock.nowMs() >= 1100);
        CHECK(rig.session.receive() == RxResult::Timeout);  // the error is not carried into the next window
    }

    // silence, noise only, a frame cut off by the end of the reception
    {
        Rig rig;
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::Timeout);
        CHECK(rig.clock.nowMs() >= 1100 && rig.clock.nowMs() < 1110);
    }
    {
        Bits out;
        out.noise(rng, 8 * 4000);
        Rig rig;
        rig.radio.queueBytes(out.bytes);
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::Timeout);
    }
    {
        uint8_t f[49];
        build_frame(rng, spec_at(50, 20, 5000, 1, 3000, 0), f);
        Bits out;
        out.noise(rng, 99);
        out.raw32(kSync);
        out.data(f, 30);
        out.finish(rng);
        std::vector<uint8_t> first = out.bytes;
        Rig rig;
        rig.radio.queueBytes(first);
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::Error);
    }

    // zero position and impossible height: the frame is good, it has no position
    {
        FrameSpec s = spec_at(50, 20, 5000, 1, 3000, 0);
        s.x = s.y = s.z = 0;
        uint8_t f[49];
        build_frame(rng, s, f);
        Rig rig;
        rig.radio.queueBytes(one_frame_stream(rng, f, 50));
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::NoPosition);
        CHECK(!rig.dec.fix().hasPosition() && !rig.dec.fix().altitudeM && !rig.dec.fix().satellites);
    }
    {
        uint8_t f[49];
        build_frame(rng, spec_at(50, 20, 90000, 1, 3000, 0), f);
        Rig rig;
        rig.radio.queueBytes(one_frame_stream(rng, f, 50));
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::NoPosition);
        CHECK(!rig.dec.fix().hasPosition());
    }

    // repeated time stamp: the three frames of one second give one result; a later frame
    // without position keeps the position known so far and says NoPosition
    {
        Bits out;
        out.noise(rng, 123);
        uint8_t f[49];
        for (uint8_t cnt = 0; cnt < 3; cnt++) {
            build_frame(rng, spec_at(60.0, 25.0, 1000.0 + cnt, cnt, 43200, 0), f);
            emit_frame(out, f);
        }
        FrameSpec s = spec_at(60.0, 25.0, 2000, 3, 43201, 0);
        s.x = s.y = s.z = 0;
        build_frame(rng, s, f);
        emit_frame(out, f);
        out.noise(rng, 100);
        out.finish(rng);
        Rig rig;
        rig.radio.queueBytes(out.bytes);
        CHECK(rig.session.open(403000000) == RxResult::Ok && rig.session.receive() == RxResult::Ok);
        CHECK(std::fabs(*rig.dec.fix().altitudeM - 1000.0f) < 30);
        CHECK(rig.session.receive() == RxResult::NoPosition);
        // the two repeats were decoded on the way (the old code did the same)
        CHECK(rig.dec.fix().hasPosition() && std::fabs(*rig.dec.fix().altitudeM - 1002.0f) < 30);
        CHECK(*rig.dec.fix().altitudeM - 1000.0f > 1.0f);
        CHECK(rig.session.receive() == RxResult::Timeout);
    }

    // feed() directly with a whole reception in one piece: the first new frame is reported
    // and everything after it is consumed all the same
    {
        Bits out;
        uint8_t f[49];
        for (uint8_t cnt = 0; cnt < 16; cnt++) {
            const uint32_t cfg = cnt == 12 ? 123 : cnt == 13 ? 45678 : cnt == 15 ? 271226 : 0;
            build_frame(rng, spec_at(60.0, 25.0, 1000.0 + 100 * cnt, cnt, 50000 + cnt, cfg), f);
            emit_frame(out, f);
        }
        out.finish(rng);
        Mp3hDecoder dec;
        dec.begin();
        cuf::RxMeta meta;
        meta.frequencyHz = 404000000;
        CHECK(dec.feed(out.bytes, meta) == cuf::FeedStatus::FrameReady);
        CHECK(dec.end(cuf::WindowEnd::FrameReady) == RxResult::Ok);
        CHECK(std::fabs(*dec.fix().altitudeM - 2500.0f) < 30 && dec.knownWords(404000000) == 7);
        CHECK(dec.fix().id.view() == std::string("MRZBC614E") && dec.fix().serial.view() == "123-45678");
        // 2026-12-27, 50015 s into the day
        CHECK(*dec.fix().timeUtc == static_cast<uint32_t>(cuf::dsp::utc_to_unix(2026, 12, 27, 0, 0, 0) + 50015));
        CHECK(*dec.fix().virtualFrame == *dec.fix().timeUtc - 315964800u);
        // empty input and a window without input
        dec.begin();
        CHECK(dec.feed({}, meta) == cuf::FeedStatus::More && dec.end(cuf::WindowEnd::Timeout) == RxResult::Timeout);
    }
    return checks.count - before;
}

// ---------------------------------------------------------------------------------------
// 3. Words collected over many frames, per frequency, across reset()

struct Station {
    uint32_t hz;
    uint32_t id1, id2, date;
    uint8_t cnt;
    uint32_t sod;
    std::string expect_id() const
    {
        char b[16];
        snprintf(b, sizeof b, "MRZ%06X", static_cast<unsigned>((id1 * 100000u + id2) & 0xFFFFFFu));
        return b;
    }
    std::string expect_ser() const
    {
        char b[32];
        snprintf(b, sizeof b, "%u-%u", static_cast<unsigned>(id1), static_cast<unsigned>(id2));
        return std::string(b).substr(0, 11);
    }
};

// One hop of a scanning receiver: reset, tune, one window with one frame of that sonde.
static RxResult hop(Rng &rng, Mp3hDecoder &dec, Station &st)
{
    FakeRadio radio;
    FakeClock clock;
    RxSession session(radio, dec, clock);
    const uint32_t cfg = st.cnt == 12 ? st.id1 : st.cnt == 13 ? st.id2 : st.cnt == 15 ? st.date : rng.u32();
    uint8_t f[49];
    build_frame(rng, spec_at(60.5, 23.7, 12000, st.cnt, st.sod, cfg), f);
    st.cnt = static_cast<uint8_t>((st.cnt + 1) & 15);
    st.sod++;
    radio.maxChunk = 1 + rng.below(64);
    radio.queueBytes(one_frame_stream(rng, f, 60 + rng.below(40)));
    dec.reset();
    CHECK(dec.fix().id.empty() && !dec.fix().hasPosition() && !dec.fix().timeUtc);
    CHECK(session.open(st.hz) == RxResult::Ok);
    return session.receive();
}

static long test_memory(Rng &rng)
{
    const long before = checks.count;
    Mp3hDecoder dec;
    Station a{403000000, 17, 4711, 271226, 14, 30000};
    Station b{405300000, 255, 99999, 10127, 3, 86000};

    // two sondes, the receiver hops between them after every frame
    int a_id_at = -1, b_id_at = -1, a_time_at = -1, b_time_at = -1;
    for (int i = 0; i < 20; i++) {
        CHECK(hop(rng, dec, a) == RxResult::Ok);
        CHECK(dec.fix().id.empty() || (dec.fix().id.view() == a.expect_id() && dec.fix().serial.view() == a.expect_ser()));
        if (!dec.fix().id.empty() && a_id_at < 0) a_id_at = i;
        if (dec.fix().timeUtc && a_time_at < 0) a_time_at = i;
        if (a_id_at >= 0) CHECK(!dec.fix().id.empty());  // once complete, known in every later window
        if (a_time_at >= 0) CHECK(*dec.fix().timeUtc == static_cast<uint32_t>(cuf::dsp::utc_to_unix(2026, 12, 27, 0, 0, 0) + a.sod - 1));

        CHECK(hop(rng, dec, b) == RxResult::Ok);
        CHECK(dec.fix().id.empty() || (dec.fix().id.view() == b.expect_id() && dec.fix().serial.view() == b.expect_ser()));
        if (!dec.fix().id.empty() && b_id_at < 0) b_id_at = i;
        if (dec.fix().timeUtc && b_time_at < 0) b_time_at = i;
        if (b_id_at >= 0) CHECK(!dec.fix().id.empty());
    }
    // a: counter starts at 14 -> date in the 2nd frame, id complete with word 13 in the 16th
    CHECK(a_time_at == 1 && a_id_at == 15);
    // b: counter starts at 3 -> id complete in the 11th frame, date in the 13th
    CHECK(b_id_at == 10 && b_time_at == 12);
    CHECK(a.expect_id() == "MRZ1A0307" && a.expect_ser() == "17-4711");
    CHECK(dec.knownWords(a.hz) == 7 && dec.knownWords(b.hz) == 7 && dec.knownWords(404000000) == 0);
    // b's day wrapped after its date word (86000 s + 12 frames, then past midnight): next day
    {
        Station late = b;
        late.sod = 5;
        late.cnt = 0;
        CHECK(hop(rng, dec, late) == RxResult::Ok);
        // date word 010127 = 2027-01-01, received on that day; time now is on 2027-01-02
        CHECK(*dec.fix().timeUtc == static_cast<uint32_t>(cuf::dsp::utc_to_unix(2027, 1, 2, 0, 0, 5)));
        CHECK(dec.fix().id.view() == b.expect_id());
    }

    // another sonde comes up on a's frequency: the old identity goes with the first word
    // that differs, and no mixture of old and new words is ever reported
    Station c{a.hz, 18, 4712, 281226, 0, 100};
    bool gone = false;
    int c_id_at = -1;
    for (int i = 0; i < 16; i++) {
        const uint8_t cnt = c.cnt;
        CHECK(hop(rng, dec, c) == RxResult::Ok);
        if (cnt < 12) {
            CHECK(dec.fix().id.view() == a.expect_id());  // nothing has told them apart yet
        } else {
            CHECK(dec.fix().id.empty() || dec.fix().id.view() == c.expect_id());
            if (dec.fix().id.empty()) gone = true;
            if (!dec.fix().id.empty() && c_id_at < 0) c_id_at = i;
        }
        if (cnt >= 12 && cnt < 15) CHECK(!dec.fix().timeUtc);  // a's date went with a's identity
        if (cnt == 15) CHECK(*dec.fix().timeUtc == static_cast<uint32_t>(cuf::dsp::utc_to_unix(2026, 12, 28, 0, 0, 115)));
    }
    CHECK(gone && c_id_at == 13);
    CHECK(dec.knownWords(b.hz) == 7);  // the other frequency is untouched
    CHECK(hop(rng, dec, b) == RxResult::Ok && dec.fix().id.view() == b.expect_id());

    // only the second word differs
    {
        Station d = c;
        d.id2 = 4713;
        d.cnt = 13;
        CHECK(hop(rng, dec, d) == RxResult::Ok && dec.fix().id.empty() && dec.knownWords(c.hz) == 2);
        d.cnt = 12;
        CHECK(hop(rng, dec, d) == RxResult::Ok && dec.fix().id.view() == d.expect_id());
    }

    // four frequencies are remembered; a fifth replaces the one used longest ago
    {
        Mp3hDecoder lru;
        Station s[5];
        for (uint32_t k = 0; k < 5; k++) s[k] = Station{403000000 + k * 100000, 100 + k, 200 + k, 271226, 12, 1000};
        for (uint32_t k = 0; k < 4; k++) {
            CHECK(hop(rng, lru, s[k]) == RxResult::Ok && lru.fix().id.empty());
            CHECK(hop(rng, lru, s[k]) == RxResult::Ok && lru.fix().id.view() == s[k].expect_id());
        }
        s[0].cnt = 0;
        CHECK(hop(rng, lru, s[0]) == RxResult::Ok && lru.fix().id.view() == s[0].expect_id());  // 0 is fresh again
        CHECK(hop(rng, lru, s[4]) == RxResult::Ok && lru.fix().id.empty());                     // takes the place of 1
        CHECK(lru.knownWords(s[0].hz) == 3 && lru.knownWords(s[1].hz) == 0 && lru.knownWords(s[2].hz) == 3);
        CHECK(lru.knownWords(s[3].hz) == 3 && lru.knownWords(s[4].hz) == 1);
        s[2].cnt = 0;
        CHECK(hop(rng, lru, s[2]) == RxResult::Ok && lru.fix().id.view() == s[2].expect_id());
        lru.forgetAll();
        for (uint32_t k = 0; k < 5; k++) CHECK(lru.knownWords(s[k].hz) == 0);
        s[2].cnt = 0;
        CHECK(hop(rng, lru, s[2]) == RxResult::Ok && lru.fix().id.empty());
    }

    // a frame with a bad check sum teaches nothing
    {
        Mp3hDecoder fresh;
        FakeRadio radio;
        FakeClock clock;
        RxSession session(radio, fresh, clock);
        uint8_t f[49];
        build_frame(rng, spec_at(1, 2, 3, 12, 5, 4242), f);
        f[20] ^= 4;
        radio.queueBytes(one_frame_stream(rng, f, 33));
        CHECK(session.open(403000000) == RxResult::Ok && session.receive() == RxResult::Error && fresh.knownWords(403000000) == 0);
    }
    return checks.count - before;
}

int main()
{
    Rng rng(0x4D503348);
    printf("CUFSonde MP3-H1 decoder\n");
    const long n_eq = test_equivalence(rng);
    const long n_con = test_contract(rng);
    const long n_mem = test_memory(rng);
    printf("  clean frames: position within %.1e deg and %.1f m of the synthesised one\n", max_lat_err, max_alt_err);
    printf("CUFSonde MP3-H1 decoder: all %ld checks passed (old decoder equivalence: %ld, contract: %ld, "
           "memory across reset: %ld)\n",
           checks.count, n_eq, n_con, n_mem);
}
