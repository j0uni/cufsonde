// SPDX-License-Identifier: GPL-3.0-or-later
// RS92 decoder (cuf::Rs92Decoder) host test.
//  1. Equivalence: synthetic bit streams go through the old decoder (frame assembly,
//     Reed-Solomon and the copy into the sonde record are verbatim excerpts of
//     rdz-reference/RS92.cpp, see rs92_old.hpp; the old rs92gps.cpp, nav_gps_vel.cpp and rsc*.cpp
//     are compiled unmodified and linked in) and through the new one; every frame the old
//     code completes must be completed by the new one with the same values, as far as the
//     new decoder accepts the frame at all (it checks the block CRCs, the old one did not).
//  2. The Decoder contract through RxSession + FakeRadio: chunk sizes, bit offsets,
//     Reed-Solomon within and beyond its capacity, with and without ephemerides, a solver
//     result of all zeros, timeouts.
//  3. reset() and a change of frequency.
// There are no recorded RS92 signals in the repository. Constellation, RINEX text and frame
// contents come from the generator of cuf_gps_test.cpp, which is included as it is; this
// file adds Reed-Solomon parity and the line code (UART 8N1, Manchester).
// (its main() has no return statement, which only main() may do: silenced for the renamed copy)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#define main cuf_gps_test_main
#include "cuf_gps_test.cpp"  // NOLINT: the generator and the declarations of the old GPS code
#undef main
#pragma GCC diagnostic pop

#include <memory>

#include "cuf/decoders/rs92.hpp"
#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/vaisala.hpp"
#include "cuf/fake_clock.hpp"
#include "cuf/fake_radio.hpp"
#include "cuf/rx_session.hpp"

#include "rs92_old.hpp"

using cuf::FakeClock;
using cuf::FakeRadio;
using cuf::Rs92Decoder;
using cuf::RxResult;
using cuf::RxSession;
using cuf::SondeFix;

// ---------------------------------------------------------------------------------------
// Synthesiser: parity and line code

// Raw (line coded) bits as the radio delivers them, MSB first.
struct Bits {
    std::vector<uint8_t> bytes;
    unsigned fill = 0;
    void bit(unsigned b)
    {
        if (fill == 0) bytes.push_back(0);
        if (b) bytes.back() |= static_cast<uint8_t>(0x80u >> fill);
        fill = (fill + 1) % 8;
    }
    void noise(Rng &rng, unsigned nbits)
    {
        for (unsigned i = 0; i < nbits; i++) bit(rng.u8() & 1);
    }
    void finish(Rng &rng)
    {
        while (fill != 0) bit(rng.u8() & 1);
    }
    // one data bit as the sonde sends it: 0 -> 10, 1 -> 01
    void data_bit(unsigned b)
    {
        bit(b ^ 1);
        bit(b);
    }
    // bytes as an asynchronous serial line sends them: start bit, 8 bits LSB first, stop bit
    void uart(const uint8_t *d, size_t n)
    {
        for (size_t i = 0; i < n; i++) {
            data_bit(0);
            for (int k = 0; k < 8; k++) data_bit((d[i] >> k) & 1);
            data_bit(1);
        }
    }
};

// Reed-Solomon parity of a 240 byte frame (data 6..215, parity 216..239).
static void add_parity(uint8_t *f)
{
    uint8_t cw[255] = {};
    for (unsigned i = 0; i <= 209; i++) cw[230 - i] = f[i + 6];
    CHECK(cuf::dsp::kVaisalaRs.encode({cw, 231}, {cw + 231, 24}));
    for (unsigned i = 0; i <= 23; i++) f[216 + i] = cw[254 - i];
}

// `nerr` different bytes of f[lo..hi] get a wrong value.
static void damage(Rng &rng, uint8_t *f, int nerr, unsigned lo, unsigned hi)
{
    std::vector<unsigned> used;
    while (static_cast<int>(used.size()) < nerr) {
        const unsigned idx = lo + rng.below(hi - lo + 1);
        bool dup = false;
        for (unsigned u : used) dup |= u == idx;
        if (dup) continue;
        used.push_back(idx);
        uint8_t e;
        do { e = rng.u8(); } while (!e);
        f[idx] ^= e;
    }
}

static const int kWeek = 2400;
static const double kTlo = 300000, kThi = 310000;

static uint32_t expect_unix(double t) { return 315964800u + static_cast<uint32_t>(kWeek) * 604800u + static_cast<uint32_t>(t) - 18u; }

// ---------------------------------------------------------------------------------------
// 1. Old against new

struct StreamStats {
    long frames = 0, rs_ok = 0, rs_beyond = 0, sync_lost = 0, cut = 0, garbage = 0, bad_id = 0;
};

static std::vector<uint8_t> make_stream(Rng &rng, const ng::EphemerisTable &table, int nframes, int alt2d, StreamStats &st)
{
    Bits out;
    out.noise(rng, 500 + rng.below(20));
    char id[9] = "K1234567";
    int frnr = static_cast<int>(rng.below(60000));
    for (int i = 0; i < nframes; i++) {
        if (rng.below(40) == 0) {  // another sonde
            for (int k = 1; k < 8; k++) id[k] = static_cast<char>('0' + rng.below(10));
            frnr = static_cast<int>(rng.below(60000));
        }
        const uint32_t kind = rng.below(20);
        Scene sc = make_scene(rng, table, kTlo, kThi, false);
        if (kind == 12)
            while (std::fabs(sc.alt - alt2d) > 800) sc = make_scene(rng, table, kTlo, kThi, false);
        const int all = static_cast<int>(sc.sats.size());
        int nsat = all;
        if (kind == 10 || kind == 11) nsat = 4 + static_cast<int>(rng.below(static_cast<uint32_t>(all - 3)));
        if (kind == 12) nsat = 3;
        if (kind == 13) nsat = static_cast<int>(rng.below(3));
        uint8_t f[240];
        make_frame(rng, sc, nsat, frnr, id, f);
        frnr = (frnr + 1) & 0xFFFF;
        if (kind == 14) {  // a serial that is not text, with a wrong or a right block CRC
            f[0x0C + rng.below(8)] = 0x07;
            if (rng.below(2)) put_crc(f, 8, 32);
            st.bad_id++;
        }
        if (kind == 15) {  // anything in the frame; half of them with an intact configuration block
            const bool keep_cfg = rng.below(2) != 0;
            for (int k = keep_cfg ? 42 : 7; k < 216; k++) f[k] = rng.u8();
            st.garbage++;
        }
        add_parity(f);
        st.frames++;

        const uint32_t ev = rng.below(100);
        size_t send = 240;
        if (ev >= 60 && ev < 85) {
            damage(rng, f, 1 + static_cast<int>(rng.below(12)), 6, 239);
            st.rs_ok++;
        } else if (ev >= 85 && ev < 95) {
            damage(rng, f, 13 + static_cast<int>(rng.below(28)), 6, 239);
            st.rs_beyond++;
        } else if (ev >= 95 && ev < 97) {
            f[5] ^= static_cast<uint8_t>(1u << rng.below(8));  // the header is not recognised
            st.sync_lost++;
        } else if (ev >= 97) {
            send = 20 + rng.below(200);  // the transmission breaks off
            st.cut++;
        }
        out.uart(f, send);
        if (rng.below(10) < 3) out.noise(rng, rng.below(400));  // otherwise frame follows frame, as on air
    }
    out.noise(rng, 3000);
    out.finish(rng);
    return out.bytes;
}

struct OldFrame {
    old_rs92::SondeData d;
    gpx_t g;
    uint8_t f[240];  // the frame after the old Reed-Solomon step
    bool cfg_ok;
    bool gps_ok;
};

static std::vector<OldFrame> run_old(const std::vector<uint8_t> &stream)
{
    std::vector<OldFrame> out;
    for (const uint8_t b : stream) {
        old_rs92::rs92.process8N1data(b);
        if (!old_rs92::haveNewFrame) continue;
        old_rs92::haveNewFrame = 0;  // RS92::receive() returns RX_OK here, then:
        old_rs92::rs92.waitRXcomplete();
        OldFrame o;
        o.d = old_rs92::sonde.list[0].d;
        o.g = gpx;
        memcpy(o.f, old_rs92::lastFrame == 1 ? old_rs92::data1 : old_rs92::data2, 240);
        // what the old code never looked at: the block CRCs, with the old crc16() on the
        // frame print_frame() has just copied
        CHECK(memcmp(frame, o.f, 240) == 0);
        o.cfg_ok = o.f[6] == 0x65 && o.f[7] == 0x10 && crc16(8, 32) == (frame[40] | (frame[41] << 8));
        for (int i = 0; i < 8; i++)
            if (o.f[0x0C + i] < 0x20 || o.f[0x0C + i] > 0x7E) o.cfg_ok = false;
        o.gps_ok = o.f[0x46] == 0x67 && o.f[0x47] == 0x3D && crc16(72, 122) == (frame[194] | (frame[195] << 8));
        out.push_back(o);
    }
    return out;
}

struct NewFrame {
    RxResult r;
    SondeFix fix;
    Rs92Decoder::FrameInfo info;
};

// The Decoder interface driven directly, in pieces of `chunk` bytes.
static std::vector<NewFrame> run_new(Rs92Decoder &dec, const std::vector<uint8_t> &stream, std::size_t chunk, Rng *vary)
{
    std::vector<NewFrame> out;
    cuf::RxMeta meta;
    meta.frequencyHz = 402700000;
    dec.begin();
    for (std::size_t pos = 0; pos < stream.size();) {
        if (vary) chunk = 1 + vary->below(64);
        const std::size_t n = std::min(chunk, stream.size() - pos);
        const cuf::FeedStatus s = dec.feed({stream.data() + pos, n}, meta);
        pos += n;
        if (s == cuf::FeedStatus::FrameReady) {
            const RxResult r = dec.end(cuf::WindowEnd::FrameReady);
            out.push_back(NewFrame{r, dec.fix(), dec.frameInfo()});
            dec.begin();
        }
    }
    CHECK(dec.end(cuf::WindowEnd::Timeout) != RxResult::Ok);
    return out;
}

static long n_ok = 0, n_nopos = 0, n_error = 0, n_pos_vs_old = 0, n_3sat = 0, n_zero = 0, n_stale_old = 0;

// What the new decoder must hold after the frames so far, built from what the old code
// decoded (sonde record, gpx) and from the reference solver for the question "did this
// frame give a position" (cuf::gps::Rs92Gps, itself compared bit by bit with the old solver
// in cuf_gps_test.cpp).
struct Expect {
    std::unique_ptr<ng::Rs92Gps> ref = std::make_unique<ng::Rs92Gps>();
    SondeFix fix;
    Expect() { fix.type = cuf::SondeType::Rs92; }
};

static void compare(Expect &ex, const OldFrame &o, const NewFrame &n, bool eph, int alt2d)
{
    RxResult want = RxResult::Error;
    // the old firmware reports no motion for RS92
    CHECK(o.d.vs == 0 && o.d.hs == 0 && o.d.dir == 0 && o.d.validPos == 0x3f && o.d.validID && o.d.validTime);
    if (o.cfg_ok) {
        want = RxResult::NoPosition;
        ex.fix.id.assign(o.d.id);
        ex.fix.serial.assign(o.d.ser);
        ex.fix.frame = o.d.frame;
        ex.fix.virtualFrame = o.d.vframe;
        CHECK(o.d.frame == static_cast<uint32_t>(o.f[8] | (o.f[9] << 8)) && memcmp(o.d.id, o.f + 0x0C, 8) == 0);
        if (o.gps_ok) {
            const ng::Rs92Gps::Result r = ex.ref->process_frame(o.f, alt2d);
            CHECK(r.err == 0);
            if (eph) {
                CHECK(o.d.sats == r.k && o.g.week == kWeek && o.g.gpssec == ex.ref->gpx().gpssec);
                ex.fix.satellites = o.d.sats;
                // the time of this frame; the old record has the old formula, which divides
                // the seconds of the week by 1000 once more
                ex.fix.timeUtc = 315964800u + static_cast<uint32_t>(o.g.week) * 604800u + static_cast<uint32_t>(o.g.gpssec) - 18u;
                ex.fix.timeMs = static_cast<uint16_t>(cuf::dsp::le_u32(o.f + 0x48) % 1000u);
                CHECK(o.d.time == static_cast<uint32_t>(o.g.gpssec / 1000) + 86382u + static_cast<uint32_t>(o.g.week) * 604800u + 315878400u);
                const ng::Rs92Gpx &g = ex.ref->gpx();
                const bool zero = g.lat == 0 && g.lon == 0 && g.alt == 0;
                if (r.position() && zero) n_zero++;
                if (r.position() && !zero) {
                    want = RxResult::Ok;
                    ex.fix.latitudeDeg = g.lat;
                    ex.fix.longitudeDeg = g.lon;
                    ex.fix.altitudeM = static_cast<float>(g.alt);
                    if (r.k != 3) {
                        // the position the old firmware put into its record (as float)
                        CHECK(same_bits(static_cast<float>(g.lat), o.d.lat) && same_bits(static_cast<float>(g.lon), o.d.lon));
                        CHECK(same_bits(static_cast<float>(g.alt), o.d.alt));
                        n_pos_vs_old++;
                    } else {
                        n_3sat++;  // old: uninitialised fourth "satellite", see cuf_gps_test.cpp
                    }
                } else if (o.d.lat != 0 || o.d.lon != 0) {
                    n_stale_old++;  // the old record shows the position of an earlier frame as current
                }
            }
        }
    }
    CHECK(n.r == want);
    if (want == RxResult::Ok) n_ok++;
    else if (want == RxResult::NoPosition) n_nopos++;
    else n_error++;
    CHECK(n.info.configOk == o.cfg_ok && (!o.cfg_ok || n.info.gpsOk == o.gps_ok));

    const SondeFix &a = n.fix, &b = ex.fix;
    CHECK(a.type == cuf::SondeType::Rs92 && a.subtype.empty());
    CHECK(a.id.view() == b.id.view() && a.serial.view() == b.serial.view() && a.frame == b.frame && a.virtualFrame == b.virtualFrame);
    CHECK(a.satellites == b.satellites && a.timeUtc == b.timeUtc && a.timeMs == b.timeMs);
    CHECK(a.latitudeDeg.has_value() == b.latitudeDeg.has_value() && a.longitudeDeg.has_value() == b.longitudeDeg.has_value() &&
          a.altitudeM.has_value() == b.altitudeM.has_value());
    if (b.latitudeDeg) {
        CHECK(same_bits(*a.latitudeDeg, *b.latitudeDeg) && same_bits(*a.longitudeDeg, *b.longitudeDeg) && same_bits(*a.altitudeM, *b.altitudeM));
    }
    CHECK(!a.verticalMs && !a.horizontalMs && !a.headingDeg && !a.temperatureC && !a.humidityPct && !a.pressureHpa && !a.batteryV);
}

static long test_equivalence(Rng &rng, const ng::EphemerisTable &table, const std::string &rinex)
{
    const long before = checks.count;
    const int alt2d = 5000;
    initrsc();  // old Reed-Solomon tables (RS92::setup())
    sonde.config.rs92.alt2d = alt2d;
    ephem = 0;
    gpx = gpx_t{};

    // two receptions without ephemerides, then they arrive, then four more
    StreamStats st;
    std::vector<std::vector<uint8_t>> streams;
    std::vector<std::vector<OldFrame>> olds;
    const std::size_t first_with_eph = 2;
    std::size_t bytes = 0, frames = 0;
    for (std::size_t k = 0; k < 6; k++) {
        if (k == first_with_eph) {
            LittleFS.files["/brdc"] = rinex;
            get_eph("/brdc");
            CHECK(ephs != nullptr);
        }
        streams.push_back(make_stream(rng, table, 150, alt2d, st));
        olds.push_back(run_old(streams.back()));
        bytes += streams.back().size();
        frames += olds.back().size();
    }

    Rng vary(7);
    const std::size_t chunks[] = {1, 3, 16, 64, 0};
    for (const std::size_t chunk : chunks) {
        auto dec = std::make_unique<Rs92Decoder>();
        dec->setAlt2d(alt2d);
        Expect ex;
        for (std::size_t k = 0; k < streams.size(); k++) {
            const bool eph = k >= first_with_eph;
            if (k == first_with_eph) {
                dec->setEphemeris(&table);
                ex.ref->set_ephemeris(&table);
            }
            CHECK(dec->hasEphemeris() == eph);
            const std::vector<NewFrame> news = run_new(*dec, streams[k], chunk ? chunk : 1, chunk ? nullptr : &vary);
            CHECK(news.size() == olds[k].size());
            for (std::size_t i = 0; i < news.size(); i++) compare(ex, olds[k][i], news[i], eph, alt2d);
        }
    }
    printf("  6 receptions, %zu bytes, %ld frames sent (%ld with 1..12 byte errors, %ld with 13..40, %ld header damaged, "
           "%ld cut off, %ld random content, %ld serial not text); old decoder completed %zu frames\n",
           bytes, st.frames, st.rs_ok, st.rs_beyond, st.sync_lost, st.cut, st.garbage, st.bad_id, frames);
    printf("  compared over 5 chunkings: %ld Ok, %ld NoPosition, %ld Error; %ld positions bit-equal to the old record, "
           "%ld three-satellite fixes, %ld all-zero solutions refused; in %ld frames without a position the old record "
           "showed an earlier one as valid\n",
           n_ok, n_nopos, n_error, n_pos_vs_old, n_3sat, n_zero, n_stale_old);
    CHECK(n_ok > 1500 && n_nopos > 500 && n_error > 200 && n_pos_vs_old > 1500 && n_3sat > 20);
    return checks.count - before;
}

// ---------------------------------------------------------------------------------------
// 2. The contract, with known values

struct Rig {
    FakeRadio radio;
    FakeClock clock;
    std::unique_ptr<Rs92Decoder> dec = std::make_unique<Rs92Decoder>();
    RxSession session{radio, *dec, clock};
};

static std::vector<uint8_t> one_frame_stream(Rng &rng, const uint8_t *f, unsigned lead_bits, size_t nbytes = 240, unsigned tail_bits = 100)
{
    Bits out;
    out.noise(rng, lead_bits);
    out.uart(f, nbytes);
    out.noise(rng, tail_bits);
    out.finish(rng);
    return out.bytes;
}

static double max_h = 0, max_v = 0, max_vel = 0;
static long n_acc = 0, n_vel = 0;

static void check_position(const SondeFix &fx, const Scene &sc)
{
    double p[3], truth[3] = {sc.rx[0], sc.rx[1], sc.rx[2]};
    geodetic_to_ecef(*fx.latitudeDeg, *fx.longitudeDeg, sc.alt, p);
    const double eh = err3(p, truth), ev = std::fabs(*fx.altitudeM - sc.alt);
    if (eh > max_h) max_h = eh;
    if (ev > max_v) max_v = ev;
    n_acc++;
    CHECK(eh < 20.0 && ev < 30.0);
}

static long test_contract(Rng &rng, const ng::EphemerisTable &table)
{
    const long before = checks.count;

    // what it asks of the radio
    {
        auto dec = std::make_unique<Rs92Decoder>();
        const cuf::ReceivePlan p = dec->plan();
        CHECK(dec->type() == cuf::SondeType::Rs92 && dec->fix().type == cuf::SondeType::Rs92);
        CHECK(cuf::isValid(p.profile) && !p.acquire && p.windowMs == 1000);
        CHECK(p.profile.bitRate == 4800 && p.profile.rxBandwidthHz == 12500 && p.profile.afcBandwidthHz == 12500);
        CHECK(p.profile.sync == cuf::SyncWord{0x66} && p.profile.preamblePattern == cuf::PreamblePattern::ZeroOne);
        CHECK(p.profile.preamble == (cuf::PreambleDetector{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 8}));
        CHECK(p.profile.afc == cuf::AfcMode::Auto && p.profile.autoGain && p.profile.frameLength == 0);
        const cuf::ReceivePlan q = Rs92Decoder(6300, 10400).plan();
        CHECK(q.profile.rxBandwidthHz == 6300 && q.profile.afcBandwidthHz == 10400);
        CHECK(!dec->hasEphemeris() && dec->alt2d() == 0 && dec->fix().id.empty() && !dec->fix().frame && !dec->fix().hasPosition());
    }

    // one clean frame: every chunk size, the bit offset going round
    for (std::size_t chunk = 1; chunk <= 64; chunk++) {
        for (unsigned rep = 0; rep < 5; rep++) {
            const unsigned offset = static_cast<unsigned>((chunk * 5 + rep) % 20);
            const Scene sc = make_scene(rng, table, kTlo, kThi, false);
            uint8_t f[240];
            const int frnr = static_cast<int>(rng.below(65536));
            make_frame(rng, sc, static_cast<int>(sc.sats.size()), frnr, "N2710815", f);
            add_parity(f);
            const std::vector<uint8_t> stream = one_frame_stream(rng, f, 300 + offset);

            // with ephemerides
            Rig rig;
            rig.dec->setEphemeris(&table);
            rig.radio.maxChunk = chunk;
            rig.radio.queueReception({.bytes = stream, .rssiDbm = -93.0f, .afcHz = 2100});
            CHECK(rig.session.open(402700000) == RxResult::Ok);
            CHECK(rig.radio.profile() == rig.dec->plan().profile && rig.radio.count(FakeRadio::Op::SetAfcOffset) == 0);
            const RxResult r = rig.session.receive();
            const SondeFix &fx = rig.dec->fix();
            const Rs92Decoder::FrameInfo &info = rig.dec->frameInfo();
            CHECK(r == RxResult::Ok || r == RxResult::NoPosition);
            CHECK(info.corrected == 0 && info.configOk && info.gpsOk && info.satellites == static_cast<int>(sc.sats.size()));
            CHECK(fx.id.view() == "N2710815" && fx.serial.view() == "N2710815");
            CHECK(fx.frame && *fx.frame == static_cast<uint32_t>(frnr) && fx.virtualFrame == fx.frame);
            CHECK(fx.timeUtc && *fx.timeUtc == expect_unix(sc.t) && fx.timeMs == std::lround((sc.t - std::floor(sc.t)) * 1000.0));
            CHECK(fx.satellites && *fx.satellites == sc.sats.size());
            CHECK((r == RxResult::Ok) == fx.hasPosition());
            if (r == RxResult::Ok && info.gdop > 0 && info.gdop < 6) check_position(fx, sc);
            CHECK(!fx.verticalMs && !fx.horizontalMs && !fx.headingDeg && !fx.temperatureC && !fx.batteryV && !fx.rs41);
            CHECK(rig.dec->frameMeta().frequencyHz == 402700000 && rig.dec->frameMeta().rssiDbm == -93.0f && rig.dec->frameMeta().afcHz == 2100);
            CHECK(rig.clock.nowMs() == 0);
            CHECK(rig.session.receive() == RxResult::Timeout && rig.clock.nowMs() >= 1000 && rig.clock.nowMs() < 1010);
            CHECK(rig.dec->fix().id.view() == "N2710815");

            // without: serial and frame number, no position, no time (the frame has no week), no satellite count
            Rig bare;
            bare.radio.maxChunk = chunk;
            bare.radio.queueBytes(stream);
            CHECK(bare.session.open(402700000) == RxResult::Ok && bare.session.receive() == RxResult::NoPosition);
            const SondeFix &bx = bare.dec->fix();
            CHECK(bx.id.view() == "N2710815" && bx.serial.view() == "N2710815" && *bx.frame == static_cast<uint32_t>(frnr));
            CHECK(!bx.hasPosition() && !bx.altitudeM && !bx.timeUtc && !bx.satellites && bx.timeMs == 0);
            CHECK(bare.dec->frameInfo().configOk && bare.dec->frameInfo().gpsOk);
        }
    }
    CHECK(n_acc > 200);

    // Reed-Solomon
    for (int trial = 0; trial < 400; trial++) {
        const Scene sc = make_scene(rng, table, kTlo, kThi, false);
        uint8_t clean[240], f[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 100 + trial, "K4930627", clean);
        add_parity(clean);
        auto run = [&](const uint8_t *frame_bytes, Rig &rig) {
            rig.dec->setEphemeris(&table);
            rig.radio.maxChunk = 1 + rng.below(64);
            rig.radio.queueBytes(one_frame_stream(rng, frame_bytes, 200 + rng.below(20)));
            CHECK(rig.session.open(402700000) == RxResult::Ok);
            return rig.session.receive();
        };
        Rig ref;
        const RxResult want = run(clean, ref);
        CHECK(want == RxResult::Ok || want == RxResult::NoPosition);

        // up to 12 wrong bytes anywhere after the start byte: as if nothing had happened
        const int nerr = 1 + static_cast<int>(rng.below(12));
        memcpy(f, clean, 240);
        damage(rng, f, nerr, 7, 239);
        {
            Rig rig;
            CHECK(run(f, rig) == want && rig.dec->frameInfo().corrected == nerr);
            const SondeFix &a = rig.dec->fix(), &b = ref.dec->fix();
            CHECK(a.id.view() == b.id.view() && a.frame == b.frame && a.timeUtc == b.timeUtc && a.satellites == b.satellites);
            CHECK(a.latitudeDeg == b.latitudeDeg && a.longitudeDeg == b.longitudeDeg && a.altitudeM == b.altitudeM);
        }
        // more than 12, the configuration block hit: nothing can be trusted
        memcpy(f, clean, 240);
        damage(rng, f, 1 + static_cast<int>(rng.below(4)), 8, 41);
        damage(rng, f, 12 + static_cast<int>(rng.below(20)), 42, 239);
        {
            Rig rig;
            CHECK(run(f, rig) == RxResult::Error && rig.dec->frameInfo().corrected == -1 && !rig.dec->frameInfo().configOk);
            CHECK(rig.dec->fix().id.empty() && !rig.dec->fix().frame && !rig.dec->fix().hasPosition() && !rig.dec->fix().timeUtc);
            CHECK(!rig.dec->frameMeta().rssiDbm);  // no decoded frame, no frame metadata
        }
        // more than 12, all in the GPS block: serial and frame number are still good
        memcpy(f, clean, 240);
        damage(rng, f, 13 + static_cast<int>(rng.below(30)), 0x48, 0xC3);
        {
            Rig rig;
            CHECK(run(f, rig) == RxResult::NoPosition && rig.dec->frameInfo().corrected == -1);
            CHECK(rig.dec->frameInfo().configOk && !rig.dec->frameInfo().gpsOk);
            CHECK(rig.dec->fix().id.view() == "K4930627" && *rig.dec->fix().frame == static_cast<uint32_t>(100 + trial));
            CHECK(!rig.dec->fix().hasPosition() && !rig.dec->fix().timeUtc && !rig.dec->fix().satellites);
        }
        // more than 12, all behind the GPS block (unused bytes and parity): both blocks pass
        // their CRC and are used
        memcpy(f, clean, 240);
        damage(rng, f, 13 + static_cast<int>(rng.below(20)), 196, 239);
        {
            Rig rig;
            CHECK(run(f, rig) == want && rig.dec->frameInfo().corrected == -1);
            CHECK(rig.dec->fix().latitudeDeg == ref.dec->fix().latitudeDeg && rig.dec->fix().timeUtc == ref.dec->fix().timeUtc);
        }
    }

    // fewer than three satellites: time and count, no position
    for (int nsat = 0; nsat < 3; nsat++) {
        const Scene sc = make_scene(rng, table, kTlo, kThi, false);
        uint8_t f[240];
        make_frame(rng, sc, nsat, 9, "K4930627", f);
        add_parity(f);
        Rig rig;
        rig.dec->setEphemeris(&table);
        rig.radio.queueBytes(one_frame_stream(rng, f, 64));
        CHECK(rig.session.open(402700000) == RxResult::Ok && rig.session.receive() == RxResult::NoPosition);
        CHECK(!rig.dec->fix().hasPosition() && *rig.dec->fix().satellites == nsat && *rig.dec->fix().timeUtc == expect_unix(sc.t));
    }

    // three satellites and the height setting
    {
        long fixes = 0, refused = 0;
        for (int trial = 0; trial < 300; trial++) {
            Scene sc = make_scene(rng, table, kTlo, kThi, false);
            const bool near = trial % 2 == 0;
            const int alt2d = near ? static_cast<int>(sc.alt) + static_cast<int>(rng.below(400)) - 200 : static_cast<int>(sc.alt) + 6000;
            uint8_t f[240];
            make_frame(rng, sc, 3, 9, "K4930627", f);
            add_parity(f);
            Rig rig;
            rig.dec->setEphemeris(&table);
            rig.dec->setAlt2d(alt2d);
            CHECK(rig.dec->alt2d() == alt2d);
            rig.radio.queueBytes(one_frame_stream(rng, f, 64));
            CHECK(rig.session.open(402700000) == RxResult::Ok);
            const RxResult r = rig.session.receive();
            auto ref = std::make_unique<ng::Rs92Gps>();
            ref->set_ephemeris(&table);
            const ng::Rs92Gps::Result rr = ref->process_frame(f, alt2d);
            CHECK(rr.k == 3 && (r == RxResult::Ok) == (rr.fix2d > 0));
            if (r == RxResult::Ok) {
                fixes++;
                CHECK(std::fabs(*rig.dec->fix().altitudeM - alt2d) <= 1000.0 && *rig.dec->fix().satellites == 3);
                CHECK(same_bits(*rig.dec->fix().latitudeDeg, ref->gpx().lat) && same_bits(*rig.dec->fix().longitudeDeg, ref->gpx().lon));
            } else {
                refused++;
                CHECK(r == RxResult::NoPosition && !rig.dec->fix().hasPosition());
            }
        }
        // (the 2D fix iterates until its height is the given one, so a wrong height setting
        // moves the position instead of failing; it is refused only when it does not converge)
        CHECK(fixes > 50 && fixes + refused == 300);
        printf("  three satellites: %ld fixes at the given height, %ld not converged and reported as NoPosition\n", fixes, refused);
    }

    // the solver finds four satellites but no acceptable combination and leaves 0/0/0: no position
    {
        auto ref = std::make_unique<ng::Rs92Gps>();
        ref->set_ephemeris(&table);
        long found = 0, tries = 0;
        while (found < 3 && tries < 200000) {
            tries++;
            const Scene sc = make_scene(rng, table, kTlo, kThi, false);
            uint8_t f[240];
            make_frame(rng, sc, 4, 77, "K4930627", f);
            const ng::Rs92Gps::Result rr = ref->process_frame(f, 0);
            const ng::Rs92Gpx &g = ref->gpx();
            if (!(rr.position() && g.lat == 0 && g.lon == 0 && g.alt == 0)) continue;
            found++;
            add_parity(f);
            Rig rig;
            rig.dec->setEphemeris(&table);
            rig.radio.queueBytes(one_frame_stream(rng, f, 64));
            CHECK(rig.session.open(402700000) == RxResult::Ok && rig.session.receive() == RxResult::NoPosition);
            const SondeFix &fx = rig.dec->fix();
            CHECK(!fx.hasPosition() && !fx.latitudeDeg && !fx.longitudeDeg && !fx.altitudeM);
            CHECK(fx.id.view() == "K4930627" && *fx.frame == 77 && *fx.satellites == 4 && *fx.timeUtc == expect_unix(sc.t));
        }
        CHECK(found == 3);
        printf("  all-zero solver result: 3 cases found in %ld four-satellite scenes, each reported as NoPosition\n", tries);
    }

    // a frame without position after one with: the last position stays in fix(), the result says NoPosition
    {
        const Scene sc = make_scene(rng, table, kTlo, kThi, false);
        uint8_t f[240], g[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 20, "K4930627", f);
        make_frame(rng, sc, 2, 21, "K4930627", g);
        add_parity(f);
        add_parity(g);
        Bits out;
        out.noise(rng, 99);
        out.uart(f, 240);
        out.uart(g, 240);
        out.noise(rng, 200);
        out.finish(rng);
        Rig rig;
        rig.dec->setEphemeris(&table);
        rig.radio.queueBytes(out.bytes);
        CHECK(rig.session.open(402700000) == RxResult::Ok);
        const RxResult first = rig.session.receive();
        const auto lat = rig.dec->fix().latitudeDeg;
        CHECK(rig.session.receive() == RxResult::NoPosition);
        CHECK(*rig.dec->fix().frame == 21 && *rig.dec->fix().satellites == 2 && rig.dec->fix().latitudeDeg == lat);
        CHECK(first == RxResult::Ok ? lat.has_value() : !lat.has_value());
    }

    // optional velocity from the Doppler values
    for (int trial = 0; trial < 150; trial++) {
        const Scene sc = make_scene(rng, table, kTlo, kThi, true);
        uint8_t f[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 5, "K4930627", f);
        add_parity(f);
        Rig rig;
        rig.dec->setEphemeris(&table);
        rig.dec->setDopplerVelocity(true);
        rig.radio.queueBytes(one_frame_stream(rng, f, 64));
        CHECK(rig.session.open(402700000) == RxResult::Ok);
        const RxResult r = rig.session.receive();
        const SondeFix &fx = rig.dec->fix();
        CHECK((r == RxResult::Ok) == (fx.verticalMs && fx.horizontalMs && fx.headingDeg));
        if (r == RxResult::Ok && rig.dec->frameInfo().gdop > 0 && rig.dec->frameInfo().gdop < 6) {
            double dd = std::fabs(*fx.headingDeg - sc.vD);
            if (dd > 180) dd = 360 - dd;
            const double e = std::fabs(*fx.horizontalMs - sc.vH) + std::fabs(*fx.verticalMs - sc.vU) + (sc.vH > 5 ? dd * kPi / 180 * sc.vH : 0);
            if (e > max_vel) max_vel = e;
            n_vel++;
            CHECK(e < 1.5 && *fx.headingDeg >= 0 && *fx.headingDeg < 360);
        }
    }
    CHECK(n_vel > 100);

    // silence and noise: Timeout after the window
    {
        Rig rig;
        CHECK(rig.session.open(402700000) == RxResult::Ok && rig.session.receive() == RxResult::Timeout);
        CHECK(rig.clock.nowMs() >= 1000 && rig.clock.nowMs() < 1010);
        Bits out;
        out.noise(rng, 8 * 5000);
        Rig noisy;
        noisy.radio.queueBytes(out.bytes);
        CHECK(noisy.session.open(402700000) == RxResult::Ok && noisy.session.receive() == RxResult::Timeout);
    }

    // a frame that ends with the reception: Error, 1000 ms after its header
    {
        const Scene sc = make_scene(rng, table, kTlo, kThi, false);
        uint8_t f[240];
        make_frame(rng, sc, 6, 1, "K4930627", f);
        add_parity(f);
        Rig rig;
        rig.radio.queueBytes(one_frame_stream(rng, f, 80, 150, 0));
        CHECK(rig.session.open(402700000) == RxResult::Ok && rig.session.receive() == RxResult::Error);
        CHECK(rig.clock.nowMs() >= 1000 && rig.dec->fix().id.empty());
    }

    // header, then not the start byte of a frame: Error for this window, and the decoder is
    // searching again: the frame that follows is decoded
    {
        const Scene sc = make_scene(rng, table, kTlo, kThi, false);
        uint8_t f[240], bad[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 31, "K4930627", f);
        add_parity(f);
        memcpy(bad, f, 240);
        bad[6] = 0x64;
        auto dec = std::make_unique<Rs92Decoder>();
        cuf::RxMeta meta;
        meta.frequencyHz = 402700000;
        const std::vector<uint8_t> s1 = one_frame_stream(rng, bad, 40, 7, 0);
        const std::vector<uint8_t> s2 = one_frame_stream(rng, f, 40);
        dec->begin();
        CHECK(dec->feed(s1, meta) == cuf::FeedStatus::Header && dec->end(cuf::WindowEnd::Timeout) == RxResult::Error);
        dec->begin();
        CHECK(dec->feed(s2, meta) == cuf::FeedStatus::FrameReady && dec->end(cuf::WindowEnd::FrameReady) == RxResult::NoPosition);
        CHECK(*dec->fix().frame == 31);
    }

    // a frame spread over two windows: Error for the first (started, not complete), the
    // stream goes on and the second window completes it
    {
        const Scene sc = make_scene(rng, table, kTlo, kThi, false);
        uint8_t f[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), 32, "K4930627", f);
        add_parity(f);
        const std::vector<uint8_t> s = one_frame_stream(rng, f, 123);
        auto dec = std::make_unique<Rs92Decoder>();
        dec->setEphemeris(&table);
        cuf::RxMeta m1, m2;
        m1.frequencyHz = m2.frequencyHz = 402700000;
        m1.rssiDbm = -70.0f;
        m2.rssiDbm = -99.0f;
        const std::size_t cut = 300;
        dec->begin();
        CHECK(dec->feed({s.data(), cut}, m1) == cuf::FeedStatus::Header && dec->end(cuf::WindowEnd::Timeout) == RxResult::Error);
        dec->begin();
        CHECK(dec->feed({s.data() + cut, 10}, m2) == cuf::FeedStatus::More);
        CHECK(dec->feed({s.data() + cut + 10, s.size() - cut - 10}, m2) == cuf::FeedStatus::FrameReady);
        const RxResult r = dec->end(cuf::WindowEnd::FrameReady);
        CHECK((r == RxResult::Ok || r == RxResult::NoPosition) && *dec->fix().frame == 32);
        CHECK(dec->frameMeta().rssiDbm == -70.0f);  // metadata of the chunk with the header
        // nothing fed: Timeout; end() without a frame after FrameReady was consumed: Timeout
        dec->begin();
        CHECK(dec->feed({}, m2) == cuf::FeedStatus::More && dec->end(cuf::WindowEnd::Timeout) == RxResult::Timeout);
    }
    return checks.count - before;
}

// ---------------------------------------------------------------------------------------
// 3. reset() and another frequency. The old decoder collects nothing over several frames
// (no calibration data), so nothing has to be remembered per frequency: every frame carries
// serial, frame number and its GPS measurements.
static long test_reset(Rng &rng, const ng::EphemerisTable &table)
{
    const long before = checks.count;
    auto dec = std::make_unique<Rs92Decoder>();
    dec->setEphemeris(&table);
    dec->setAlt2d(120);
    struct Ch {
        uint32_t hz;
        const char *id;
        int frnr;
    } ch[2] = {{402700000, "K4930627", 500}, {405100000, "N2710815", 9000}};
    for (int hopn = 0; hopn < 40; hopn++) {
        Ch &c = ch[hopn % 2];
        const Scene sc = make_scene(rng, table, kTlo, kThi, false);
        uint8_t f[240];
        make_frame(rng, sc, static_cast<int>(sc.sats.size()), c.frnr, c.id, f);
        add_parity(f);
        FakeRadio radio;
        FakeClock clock;
        RxSession session(radio, *dec, clock);
        radio.maxChunk = 1 + rng.below(64);
        // the previous channel was left in the middle of a frame
        if (hopn > 0) {
            cuf::RxMeta m;
            dec->begin();
            CHECK(dec->feed(one_frame_stream(rng, f, 10, 100, 0), m) == cuf::FeedStatus::Header);
            CHECK(dec->end(cuf::WindowEnd::Timeout) == RxResult::Error);
        }
        dec->reset();
        CHECK(dec->fix().id.empty() && !dec->fix().frame && !dec->fix().hasPosition() && !dec->fix().timeUtc && !dec->fix().satellites);
        CHECK(dec->fix().type == cuf::SondeType::Rs92 && dec->hasEphemeris() && dec->alt2d() == 120);
        radio.queueBytes(one_frame_stream(rng, f, 50 + rng.below(40)));
        CHECK(session.open(c.hz) == RxResult::Ok);
        const RxResult r = session.receive();
        CHECK(r == RxResult::Ok || r == RxResult::NoPosition);
        const SondeFix &fx = dec->fix();
        CHECK(fx.id.view() == c.id && *fx.frame == static_cast<uint32_t>(c.frnr) && *fx.timeUtc == expect_unix(sc.t));
        CHECK(dec->frameMeta().frequencyHz == c.hz);
        if (r == RxResult::Ok && dec->frameInfo().gdop > 0 && dec->frameInfo().gdop < 6) check_position(fx, sc);
        c.frnr++;
    }
    // the ephemerides are taken away again
    dec->setEphemeris(nullptr);
    CHECK(!dec->hasEphemeris());
    return checks.count - before;
}

int main()
{
    Rng rng(0x52533932);
    const std::vector<ng::EPHEM_t> sats = make_constellation(rng, 302400.0, kWeek);
    const std::string rinex = make_rinex(sats);
    auto table = std::make_unique<ng::EphemerisTable>();
    CHECK(ng::parse_rinex_nav(rinex, *table));

    printf("CUFSonde RS92 decoder (object size %zu bytes, of which GPS solver %zu; ephemeris table %zu)\n",
           sizeof(Rs92Decoder), sizeof(ng::Rs92Gps), sizeof(ng::EphemerisTable));
    const long n_eq = test_equivalence(rng, *table, rinex);
    const long n_con = test_contract(rng, *table);
    const long n_res = test_reset(rng, *table);
    printf("  %ld positions with GDOP < 6: horizontal within %.2f m, height within %.2f m of the synthetic receiver; "
           "%ld Doppler velocities within %.2f m/s\n",
           n_acc, max_h, max_v, n_vel, max_vel);
    printf("CUFSonde RS92 decoder: all %ld checks passed (old decoder equivalence: %ld, contract: %ld, reset: %ld)\n",
           checks.count, n_eq, n_con, n_res);
}
