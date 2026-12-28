/*
 * MP3-H1 (Meteo-Radiy) radiosonde decoder
 * Copyright (C) 2021 Hansi Reiser, dl9rdz
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/MP3H.cpp of rdz_ttgo_sonde: decodeframeMP3H(),
 * calcgps(), getmp3htime(), resetmp3h() and the frame handling of processMP3Hdata() and
 * MP3H::receive(). See cuf/decoders/mp3h.hpp for what changed.
 */
#include "cuf/decoders/mp3h.hpp"

#include <cstdio>

#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/geodesy.hpp"
#include "cuf/dsp/timeconv.hpp"

namespace cuf {

namespace {

// offsets from zilog
// https://github.com/rs1729/RS/blob/master/demod/mod/mp3h1mod.c
// (there relative to the three sync bytes, which are not part of the 49 bytes kept here)
constexpr int OFS = -3;
constexpr int pos_CNT1 = (OFS + 3);       //   1 nibble (0x80..0x8F ?)
constexpr int pos_TIME = (OFS + 4);       // 3*1 byte
constexpr int pos_GPSecefX = (OFS + 8);   //   4 byte
constexpr int pos_GPSecefY = (OFS + 12);  //   4 byte
constexpr int pos_GPSecefZ = (OFS + 16);  //   4 byte
constexpr int pos_GPSecefV = (OFS + 20);  // 3*2 byte
constexpr int pos_GPSnSats = (OFS + 26);  //   1 byte (num Sats ?)
constexpr int pos_CFG = (OFS + 44);       // 2/4 byte

constexpr char hex(std::uint32_t n)
{
    n = n % 16;
    return static_cast<char>((n < 10) ? (n + '0') : (n - 10 + 'A'));
}

}  // namespace

Mp3hDecoder::Mp3hDecoder(std::uint32_t rxBandwidthHz, std::uint32_t afcBandwidthHz)
    : rxBandwidthHz_(rxBandwidthHz), afcBandwidthHz_(afcBandwidthHz)
{
    reset();
}

ReceivePlan Mp3hDecoder::plan() const
{
    // mp3hSetupCfg: 2400 bit/s, no preamble detector, AFC and AGC not triggered, one sync
    // byte 0x66 after a 0x55 preamble, endless reception.
    ReceivePlan p;
    p.profile.bitRate = 2400;
    p.profile.rxBandwidthHz = rxBandwidthHz_;
    p.profile.afcBandwidthHz = afcBandwidthHz_;
    p.profile.sync = SyncWord{0x66};
    p.profile.preamblePattern = PreamblePattern::ZeroOne;
    p.profile.preamble.enabled = false;
    p.profile.afc = AfcMode::Hold;
    p.profile.autoGain = false;
    p.profile.frameLength = 0;
    p.windowMs = kWindowMs;
    return p;
}

void Mp3hDecoder::reset()
{
    fix_ = SondeFix{};
    fix_.type = SondeType::Mp3h;
    deframer_ = dsp::BitDeframer(dsp::BitDeframer::mp3h());
    rxp_ = 0;
    pendingValid_ = false;
    positionValid_ = false;
    ready_ = false;
    checkFailed_ = false;
    lastTime_.reset();
    headerMeta_ = RxMeta{};
    frameMeta_ = RxMeta{};
}

void Mp3hDecoder::forgetAll()
{
    reset();
    memory_ = {};
    tick_ = 0;
}

std::uint8_t Mp3hDecoder::knownWords(std::uint32_t frequencyHz) const
{
    for (const Memory &m : memory_) {
        if (m.used && m.frequencyHz == frequencyHz) {
            return static_cast<std::uint8_t>((m.idok & 3) | (m.gpsdate ? 4 : 0));
        }
    }
    return 0;
}

void Mp3hDecoder::begin()
{
    ready_ = false;
    checkFailed_ = false;
}

Mp3hDecoder::Memory &Mp3hDecoder::memoryFor(std::uint32_t frequencyHz)
{
    ++tick_;
    Memory *victim = &memory_[0];
    for (Memory &m : memory_) {
        if (m.used && m.frequencyHz == frequencyHz) {
            m.lastUse = tick_;
            return m;
        }
        // an empty slot first, else the one used longest ago
        if (victim->used && (!m.used || m.lastUse < victim->lastUse)) {
            victim = &m;
        }
    }
    *victim = Memory{};
    victim->used = true;
    victim->frequencyHz = frequencyHz;
    victim->lastUse = tick_;
    return *victim;
}

// resetmp3h(): an identity word differs from the one received before, so this is another
// sonde. The old code left the previous id and position in the sonde record until the new
// id was complete; here they go at once.
void Mp3hDecoder::forgetSonde(Memory &m)
{
    m.id1 = m.id2 = 0;
    m.idok = 0;
    m.gpsdate = 0;
    m.dateok = false;
    fix_ = SondeFix{};
    fix_.type = SondeType::Mp3h;
    positionValid_ = false;
}

// calcgps(). Returns false where the old code marked the position as old.
bool Mp3hDecoder::decodePosition(const std::uint8_t *buf)
{
    double wx = dsp::le_i32(buf + pos_GPSecefX) * 0.01;
    double wy = dsp::le_i32(buf + pos_GPSecefY) * 0.01;
    double wz = dsp::le_i32(buf + pos_GPSecefZ) * 0.01;
    double vx = dsp::le_i16(buf + pos_GPSecefV) * 0.01;
    double vy = dsp::le_i16(buf + pos_GPSecefV + 2) * 0.01;
    double vz = dsp::le_i16(buf + pos_GPSecefV + 4) * 0.01;
    if (wx == 0 && wy == 0 && wz == 0) {
        return false;
    }
    const dsp::EcefFix f = dsp::ecef_fix_mp3h(wx, wy, wz, vx, vy, vz);
    if (f.alt_m < -1000 || f.alt_m > 80000) {
        return false;
    }
    fix_.latitudeDeg = f.lat;
    fix_.longitudeDeg = f.lon;
    fix_.altitudeM = f.alt;
    fix_.headingDeg = f.dir;
    fix_.verticalMs = f.vs;
    fix_.horizontalMs = f.hs;
    fix_.satellites = buf[pos_GPSnSats];
    return true;
}

// A 49 byte frame is complete: decodeframeMP3H() without the position, which waits for
// end(), and the "good and new frame" rule of MP3H::receive().
FeedStatus Mp3hDecoder::frameComplete()
{
    if (!dsp::mp3h_frame_ok(frame_)) {
        // maybe add repairing frames later...
        checkFailed_ = true;
        return FeedStatus::More;
    }
    // data is a frame with correct CRC
    if (pendingValid_) {
        // a repeated frame was not asked for by end(): keep the order of the old code
        positionValid_ = decodePosition(pending_.data());
    }
    pending_ = frame_;
    pendingValid_ = true;
    frameMeta_ = headerMeta_;

    const std::uint8_t *data = pending_.data();
    Memory &m = memoryFor(headerMeta_.frequencyHz);
    const std::uint8_t cnt = data[pos_CNT1] & 0x0F;
    const std::uint32_t cfg = dsp::le_u32(data + pos_CFG);
    const std::uint32_t gpstime = dsp::mp3h_seconds_of_day(data[pos_TIME], data[pos_TIME + 1], data[pos_TIME + 2]);
    if (cnt == 15) {
        // date
        m.gpsdate = cfg;
        m.gpsdatetime = gpstime;
        m.dateok = true;
    } else if (cnt == 13) {
        // id2
        if (m.id2 > 0 && m.id2 != cfg) {
            forgetSonde(m);
        }
        m.id2 = cfg;
        m.idok |= 2;
    } else if (cnt == 12) {
        // id1
        if (m.id1 > 0 && m.id1 != cfg) {
            forgetSonde(m);
        }
        m.id1 = cfg;
        m.idok |= 1;
    }
    // get id
    if ((m.idok & 3) == 3) {
        const std::uint32_t n = m.id1 * 100000 + m.id2;
        const char id[10] = {'M',            'R',           'Z',          hex(n / 0x100000), hex(n / 0x10000),
                             hex(n / 0x1000), hex(n / 0x100), hex(n / 0x10), hex(n),           0};
        fix_.id.assign(id);
        char ser[24];
        std::snprintf(ser, sizeof ser, "%u-%u", static_cast<unsigned>(m.id1), static_cast<unsigned>(m.id2));
        fix_.serial.assign(ser);  // cut to 11 characters as the old 12 byte snprintf did
    }

    // time (getmp3htime): a Unix time stamp only once the date word has been received;
    // before that the old code reported the bare seconds of the day
    const std::uint32_t tt = static_cast<std::uint32_t>(dsp::mp3h_time_to_unix(m.gpsdate, gpstime, m.gpsdatetime));
    if (m.gpsdate) {
        fix_.timeUtc = tt;
        fix_.virtualFrame = tt - 315964800u;
    } else {
        fix_.timeUtc.reset();
        fix_.virtualFrame.reset();
    }

    // The sonde sends about three frames per second and the time stamp has a resolution of
    // one second: a frame with the time stamp of the frame reported last is not reported.
    if (lastTime_ && *lastTime_ == tt) {
        return FeedStatus::More;
    }
    lastTime_ = tt;
    ready_ = true;
    return FeedStatus::FrameReady;
}

FeedStatus Mp3hDecoder::feed(std::span<const std::uint8_t> bytes, const RxMeta &meta)
{
    FeedStatus status = FeedStatus::More;
    for (const std::uint8_t b : bytes) {
        deframer_.push(
            b,
            [&](std::uint32_t) {
                rxp_ = 0;
                headerMeta_ = meta;
                if (status == FeedStatus::More) {
                    status = FeedStatus::Header;
                }
            },
            [&](std::uint8_t value) {
                frame_[rxp_++] = value;
                if (rxp_ >= frame_.size()) {
                    rxp_ = 0;
                    deframer_.resync();
                    if (frameComplete() == FeedStatus::FrameReady) {
                        status = FeedStatus::FrameReady;
                    }
                }
            });
    }
    return ready_ ? FeedStatus::FrameReady : status;
}

RxResult Mp3hDecoder::end(WindowEnd /*reason*/)
{
    if (pendingValid_) {
        positionValid_ = decodePosition(pending_.data());
        pendingValid_ = false;
    }
    if (ready_) {
        ready_ = false;
        return positionValid_ ? RxResult::Ok : RxResult::NoPosition;
    }
    // Nothing new. The old code reported an error only for a frame with a bad check sum;
    // a frame cut off by the end of the window is an error by the Decoder contract.
    if (checkFailed_ || !deframer_.searching()) {
        return RxResult::Error;
    }
    return RxResult::Timeout;
}

}  // namespace cuf
