/*
 * RS92 (Vaisala RS92-SGP) radiosonde decoder
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS92.cpp of rdz_ttgo_sonde: the frame assembly of
 * RS92::process8N1data(), RS92::decodeframe92() and what RS92::waitRXcomplete() copied
 * into the sonde record. See cuf/decoders/rs92.hpp for what changed.
 */
#include "cuf/decoders/rs92.hpp"

#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/crc.hpp"
#include "cuf/dsp/timeconv.hpp"
#include "cuf/dsp/vaisala.hpp"

namespace cuf {

namespace {

// Frame layout (rs92gps.c): header 2A 2A 2A 2A 2A 10, then blocks of id byte, length in
// words, data and CRC.
constexpr std::size_t kHeaderLen = 6;
constexpr std::size_t pos_FrameNb = 0x08;  // configuration block data: 0x65 0x10 before it
constexpr std::size_t pos_SondeID = 0x0C;  // 8 byte
constexpr std::size_t posGPS_TOW = 0x48;   // GPS block data: 0x67 0x3D before it
constexpr std::size_t LEN_CFG = 2 * 0x10;
constexpr std::size_t LEN_GPS = 2 * 0x3D;

}  // namespace

Rs92Decoder::Rs92Decoder(std::uint32_t rxBandwidthHz, std::uint32_t afcBandwidthHz)
    : rxBandwidthHz_(rxBandwidthHz), afcBandwidthHz_(afcBandwidthHz)
{
    reset();
}

ReceivePlan Rs92Decoder::plan() const
{
    // rs92SetupCfg: 4800 bit/s, AFC and AGC triggered by a 16 bit preamble (tolerance 8),
    // one sync byte 0x66 after a 0x55 preamble, endless reception.
    ReceivePlan p;
    p.profile.bitRate = 4800;
    p.profile.rxBandwidthHz = rxBandwidthHz_;
    p.profile.afcBandwidthHz = afcBandwidthHz_;
    p.profile.sync = SyncWord{0x66};
    p.profile.preamblePattern = PreamblePattern::ZeroOne;
    p.profile.preamble = PreambleDetector{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 8};
    p.profile.afc = AfcMode::Auto;
    p.profile.autoGain = true;
    p.profile.frameLength = 0;
    p.windowMs = kWindowMs;
    return p;
}

void Rs92Decoder::reset()
{
    fix_ = SondeFix{};
    fix_.type = SondeType::Rs92;
    deframer_ = dsp::BitDeframer(dsp::BitDeframer::rs92());
    // the first six bytes are the sync pattern and are not delivered: data1[]/data2[]
    collecting_ = Frame{0x2A, 0x2A, 0x2A, 0x2A, 0x2A, 0x10};
    rxp_ = 0;
    doneValid_ = false;
    headerSeen_ = false;
    info_ = FrameInfo{};
    headerMeta_ = RxMeta{};
    doneMeta_ = RxMeta{};
    frameMeta_ = RxMeta{};
    // gps_ is not cleared: what it keeps between frames (the week number of the ephemerides,
    // the PRN 32 toggle) is not tied to one sonde, and a position is only taken from it when
    // it comes from the frame just processed.
}

void Rs92Decoder::begin()
{
    headerSeen_ = false;
}

FeedStatus Rs92Decoder::feed(std::span<const std::uint8_t> bytes, const RxMeta &meta)
{
    FeedStatus status = FeedStatus::More;
    for (const std::uint8_t b : bytes) {
        deframer_.push(
            b,
            [&](std::uint32_t) {
                rxp_ = kHeaderLen;
                headerSeen_ = true;
                headerMeta_ = meta;
                if (status == FeedStatus::More) {
                    status = FeedStatus::Header;
                }
            },
            [&](std::uint8_t value) {
                collecting_[rxp_++] = value;
                if (rxp_ == 7 && collecting_[6] != 0x65) {
                    // wrong start
                    deframer_.resync();
                }
                if (rxp_ >= kFrameLen) {
                    deframer_.resync();
                    rxp_ = kHeaderLen;
                    done_ = collecting_;
                    doneMeta_ = headerMeta_;
                    doneValid_ = true;
                    status = FeedStatus::FrameReady;
                }
            });
    }
    return doneValid_ ? FeedStatus::FrameReady : status;
}

RxResult Rs92Decoder::end(WindowEnd /*reason*/)
{
    if (!doneValid_) {
        // a sync pattern without a frame, or a frame still coming in (it continues in the
        // next window)
        return (headerSeen_ || !deframer_.searching()) ? RxResult::Error : RxResult::Timeout;
    }
    doneValid_ = false;

    // decodeframe92()
    info_ = FrameInfo{};
    info_.corrected = dsp::rs92_reed_solomon(done_);
    const std::uint8_t *f = done_.data();

    // The old firmware went on with whatever the frame held. Here the configuration block
    // (frame number, serial) must be intact, and the GPS block is used only if it is.
    info_.configOk = f[6] == 0x65 && f[7] == 0x10 && dsp::rs92_block_crc_ok(done_, pos_FrameNb, LEN_CFG);
    if (info_.configOk) {
        for (std::size_t i = 0; i < 8; i++) {
            if (f[pos_SondeID + i] < 0x20 || f[pos_SondeID + i] > 0x7E) {
                info_.configOk = false;  // get_SondeID(): not a serial
            }
        }
    }
    if (!info_.configOk) {
        return RxResult::Error;
    }
    info_.gpsOk = f[posGPS_TOW - 2] == 0x67 && f[posGPS_TOW - 1] == 0x3D && dsp::rs92_block_crc_ok(done_, posGPS_TOW, LEN_GPS);
    frameMeta_ = doneMeta_;

    // waitRXcomplete(): id and ser are both the 8 character serial
    char id[9];
    for (std::size_t i = 0; i < 8; i++) {
        id[i] = static_cast<char>(f[pos_SondeID + i]);
    }
    id[8] = '\0';
    fix_.id.assign(id);
    fix_.serial.assign(id);
    const std::uint32_t frnr = dsp::le_u16(f + pos_FrameNb);
    fix_.frame = frnr;
    fix_.virtualFrame = frnr;

    if (!info_.gpsOk) {
        return RxResult::NoPosition;
    }

    const gps::Rs92Gps::Result r = gps_.process_frame(done_, alt2d_);
    const gps::Rs92Gpx &gpx = gps_.gpx();
    if (r.err != 0 || !gps_.has_ephemeris()) {
        // The frame carries the time of week only; the week comes with the ephemerides.
        return RxResult::NoPosition;
    }
    info_.satellites = r.k;
    fix_.satellites = static_cast<std::uint8_t>(r.k);
    if (gpx.week > 0 && gpx.gpssec >= 0) {
        // The old code computed (gpssec/1000) + 86382 + week*604800 + 315878400 although
        // gpssec already is in seconds, which put the time at the start of the GPS week.
        fix_.timeUtc = dsp::gps_week_s_to_unix(static_cast<std::uint16_t>(gpx.week), static_cast<std::uint32_t>(gpx.gpssec));
        fix_.timeMs = static_cast<std::uint16_t>(dsp::le_u32(f + posGPS_TOW) % 1000u);
    }

    // The solver leaves lat = lon = alt = 0 when no combination of four satellites was
    // acceptable: that is no position.
    if (!r.position() || (gpx.lat == 0 && gpx.lon == 0 && gpx.alt == 0)) {
        return RxResult::NoPosition;
    }
    info_.gdop = gpx.dop;
    fix_.latitudeDeg = gpx.lat;
    fix_.longitudeDeg = gpx.lon;
    fix_.altitudeM = static_cast<float>(gpx.alt);
    if (velocity_ && r.n > 0) {
        fix_.verticalMs = static_cast<float>(gpx.vU);
        fix_.horizontalMs = static_cast<float>(gpx.vH);
        fix_.headingDeg = static_cast<float>(gpx.vD);
    } else {
        fix_.verticalMs.reset();
        fix_.horizontalMs.reset();
        fix_.headingDeg.reset();
    }
    return RxResult::Ok;
}

}  // namespace cuf
