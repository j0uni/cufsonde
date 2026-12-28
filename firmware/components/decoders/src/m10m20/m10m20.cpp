/*
 * Meteomodem M10 and M20 decoder.
 *
 * Copyright (C) 2019 Hansi Reiser, dl9rdz, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/M10M20.cpp of rdz_ttgo_sonde: decodeframeM10(),
 * decodeframeM20(), the frame handling of processM10data() and the radio set-up of setup().
 * The frame repair ("error correction, inspired by oe5dxl's sondeudp") and its tables of
 * variable bytes follow sondeudp of dxlAPRS (Christian Rabler, OE5DXL); the sensor formulas
 * of the M10 come from rs1729/RS (Zilog80).
 *
 * The arithmetic is kept expression by expression, including the float/double mix of the
 * old code, so that the same frame gives the same numbers. Differences are listed at the
 * places where they occur.
 */
#include "cuf/decoders/m10m20.hpp"

#include <cmath>
#include <string_view>

#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/crc.hpp"
#include "cuf/dsp/timeconv.hpp"

namespace cuf {

namespace {

using dsp::kM10CrcPos;
using dsp::kM10FrameLen;
using dsp::kM20BlockCrcPos;
using dsp::kM20FrameLen;

// Bytes of a frame that change from frame to frame; all others may be replaced by their
// last good value when the checksum fails.
using Set256 = std::uint32_t[8];
// VARSET=SET256{4..9,11..13,15..17,19..21,23..25,53..54,63,69,71,72,85,87,89,90,98..100};
constexpr Set256 kVarSetM10 = {0x03BBBBF0UL, 0x80600000UL, 0x06A001A0UL, 0x0000001CUL,
                               0x00000000UL, 0x00000000UL, 0x00000000UL, 0x00000000UL};
// VARSET=SET256{2,4,6,8..10,11..14,17,21..25,28..35,68,69}; (* known as variable *)
constexpr Set256 kVarSetM20 = {0xF3E27F54UL, 0x0000000FUL, 0x00000030UL, 0x00000000UL,
                               0x00444C39UL, 0x53445A00UL, 0x00000000UL, 0x00000000UL};

constexpr bool isVariable(const Set256 &set, std::size_t i) {
    return (set[i / 32] & (1u << (i % 32))) != 0;
}

constexpr char dez(unsigned nr) {
    nr = static_cast<std::uint8_t>(nr) % 10;
    return static_cast<char>('0' + nr);
}
constexpr char hex(unsigned nr) {
    nr = nr & 0x0f;
    if (nr < 10) return static_cast<char>('0' + nr);
    return static_cast<char>('A' + nr - 10);
}

constexpr float DEGMUL = 1.0 / 0xB60B60;
constexpr double VMUL = 0.005;
constexpr double VMUL_M20 = 0.01;
constexpr double PI = 3.1415926535897932384626433832795;
constexpr double RAD = PI / 180;

std::optional<float> known(float v) {
    return std::isnan(v) ? std::nullopt : std::optional<float>(v);
}

}  // namespace

M10M20Decoder::M10M20Decoder(SondeType configured, std::uint32_t rxBandwidthHz,
                             std::uint32_t afcBandwidthHz)
    : configured_(isMeteomodem(configured) ? configured : SondeType::M10M20),
      rxBandwidthHz_(rxBandwidthHz),
      afcBandwidthHz_(afcBandwidthHz) {
    fix_.type = configured_;
}

// M10M20::setup() as data. Step 1 ("tentative AFC mode"): 4800 bit/s, preamble detector on
// (size 2 bytes, tolerance 10), automatic AFC and AGC triggered by the preamble, wait up to
// 1000 ms. Step 2 (m10m20SetupCfg): 9600 bit/s, no automatic AFC/AGC, no preamble detector,
// one sync byte 0x66, endless packet; the AFC value of step 1 is written back after the
// receiver has started. The old code left the chip's RSSI smoothing at its reset value
// (8 samples) in both steps.
ReceivePlan M10M20Decoder::plan() const {
    ReceivePlan p;
    p.profile.bitRate = 9600;
    p.profile.rxBandwidthHz = rxBandwidthHz_;
    p.profile.afcBandwidthHz = afcBandwidthHz_;
    p.profile.sync = SyncWord{0x66};
    p.profile.preamblePattern = PreamblePattern::ZeroOne;
    p.profile.preamble = PreambleDetector{};
    p.profile.afc = AfcMode::Hold;
    p.profile.autoGain = false;
    p.profile.frameLength = 0;
    p.profile.rssiAverageSamples = 8;

    AcquireStep a;
    a.profile = p.profile;
    a.profile.bitRate = 4800;
    a.profile.preamble =
        PreambleDetector{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 10};
    a.profile.afc = AfcMode::Auto;
    a.profile.autoGain = true;
    a.timeoutMs = 1000;
    p.acquire = a;

    p.windowMs = 1100;
    return p;
}

void M10M20Decoder::reset() {
    fix_ = SondeFix{};
    fix_.type = configured_;
    frameMeta_ = RxMeta{};
    deframer_ = dsp::BitDeframer{dsp::BitDeframer::m10m20()};
    rxp_ = 0;
    headerMeta_ = RxMeta{};
    pending_ = Pending::None;
    pendingMeta_ = RxMeta{};
    headerInWindow_ = false;
    channel_ = nullptr;  // looked up again with the frequency of the next feed()
}

void M10M20Decoder::begin() {
    headerInWindow_ = false;
}

// Entry for a frequency: the existing one, else the least recently used one, started empty.
M10M20Decoder::Channel &M10M20Decoder::channelFor(std::uint32_t frequencyHz) {
    Channel *pick = &channels_[0];
    for (Channel &c : channels_) {
        if (c.lastUse != 0 && c.frequencyHz == frequencyHz) {
            c.lastUse = ++useCounter_;
            return c;
        }
        if (c.lastUse < pick->lastUse) {
            pick = &c;
        }
    }
    *pick = Channel{};
    pick->frequencyHz = frequencyHz;
    pick->lastUse = ++useCounter_;
    pick->isM20 = configured_ == SondeType::M20;
    return *pick;
}

// processM10data(): the bit loop is dsp::BitDeframer, the rest is here.
FeedStatus M10M20Decoder::feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) {
    if (channel_ == nullptr || channel_->frequencyHz != meta.frequencyHz) {
        channel_ = &channelFor(meta.frequencyHz);
    }
    Channel &ch = *channel_;
    bool header = false;
    bool ready = false;
    for (const std::uint8_t b : bytes) {
        deframer_.push(
            b,
            [&](std::uint32_t) {
                rxp_ = 0;
                headerMeta_ = meta;  // the old code read RSSI and AFC here
                header = true;
                headerInWindow_ = true;
            },
            [&](std::uint8_t value) {
                if (rxp_ < rx_.size()) {
                    rx_[rxp_++] = value;
                }
                // detect type of sonde:
                // 64 9F 20 => M10
                // 64 49 0x => M10 (?) -- not used here
                // 45 20 7x => M20
                if (rxp_ == 2) {
                    // Update: change type only if valid type information in received data
                    if (rx_[0] == 0x45 && rx_[1] == 0x20) {
                        ch.isM20 = true;
                    } else if (/*rx_[0]==0x64 &&*/ rx_[1] == 0x9F) {
                        ch.isM20 = false;
                    }
                }
                if (rxp_ >= (ch.isM20 ? kM20FrameLen : kM10FrameLen)) {
                    deframer_.resync();
                    if (pending_ == Pending::None) {
                        frameComplete(ch);
                        ready = ready || pending_ != Pending::None;
                    }
                    // else: a second frame before end() - cannot happen with chunks from
                    // RxSession (at most 64 bytes, a frame is at least 176) - is dropped.
                }
            });
    }
    if (ready) {
        return FeedStatus::FrameReady;
    }
    return header ? FeedStatus::Header : FeedStatus::More;
}

// Checksum and repair of a complete frame; they decide between "frame with errors", "frame
// to decode" and "ignored frame" and are a few hundred integer operations. The field
// arithmetic waits for end().
void M10M20Decoder::frameComplete(Channel &ch) {
    done_ = rx_;
    if (ch.isM20) {
        pending_ = repairM20(ch, done_.data()) ? Pending::M20 : Pending::BadCrc;
    } else if (!repairM10(ch, done_.data())) {
        pending_ = Pending::BadCrc;
    } else if (done_[1] == 0x9F && done_[2] == 0x20) {
        pending_ = Pending::M10;
    } else {
        // decodeframeM10() returned 0 here ("ignored frame") and reception went on.
        return;
    }
    pendingMeta_ = headerMeta_;
}

// First part of decodeframeM10(). Returns whether the checksum is good (after repair).
bool M10M20Decoder::repairM10(Channel &ch, std::uint8_t *data) const {
    const std::span<const std::uint8_t> frame(data, kM10FrameLen);
    int repairstep = 16;
    bool crcok = false;
    // error correction, inspired by oe5dxl's sondeudp
    do {
        crcok = dsp::m10_frame_ok(frame, kM10CrcPos);
        if (crcok || repairstep == 0) break;
        for (std::size_t i = 0; i < kM10CrcPos; i++) {
            if (!isVariable(kVarSetM10, i) && ch.fixcnt[i] >= repairstep) {
                data[i] = ch.fixbytes[i];
            }
        }
        repairstep >>= 1;
    } while (true);
    if (crcok) {
        for (std::size_t i = 0; i < kM10CrcPos; i++) {
            // (as in the old code, a count that has reached 255 starts again from 0)
            if (ch.fixbytes[i] == data[i] && ch.fixcnt[i] < 255) {
                ch.fixcnt[i]++;
            } else {
                ch.fixcnt[i] = 0;
                ch.fixbytes[i] = data[i];
            }
        }
    }
    return crcok;
}

// First part of decodeframeM20(). Returns whether the checksum is good (after repair).
// Difference: a frame length byte of 0 (frame of 1 byte) made the old code compare the
// checksum with a byte in front of its buffer; here such a frame has a bad checksum.
bool M10M20Decoder::repairM20(Channel &ch, std::uint8_t *data) const {
    const std::span<const std::uint8_t> frame(data, kM20FrameLen);
    int repairstep = 16;
    bool crcok = false;
    // check first block
    const bool crcbok = dsp::m20_first_block_ok(frame);
    const std::size_t frl = dsp::m20_frame_length(data[0]);  // frame len? (0x45+1 => 70)
    do {
        crcok = frl >= 2 && dsp::m10_frame_ok(frame, frl - 2);
        if (crcok || repairstep == 0) break;
        for (std::size_t i = crcbok ? kM20BlockCrcPos + 2 : 0; i + 2 < frl; i++) {
            if (!isVariable(kVarSetM20, i) && ch.fixcnt[i] >= repairstep) {
                data[i] = ch.fixbytes[i];
            }
        }
        repairstep >>= 1;
    } while (true);
    if (crcbok) {
        const std::size_t oklen = crcok ? frl - 2 : 21;
        for (std::size_t i = 0; i < oklen; i++) {
            if (ch.fixbytes[i] == data[i]) {
                if (ch.fixcnt[i] < 255) ch.fixcnt[i]++;
            } else {
                ch.fixcnt[i] = 0;
                ch.fixbytes[i] = data[i];
            }
        }
    }
    return crcok;
}

RxResult M10M20Decoder::end(WindowEnd /*reason*/) {
    if (pending_ != Pending::None) {
        const Pending what = pending_;
        pending_ = Pending::None;
        frameMeta_ = pendingMeta_;
        switch (what) {
        case Pending::M10:
            decodeM10(done_.data());
            return RxResult::Ok;
        case Pending::M20:
            return decodeM20(done_.data()) ? RxResult::Ok : RxResult::Error;
        default:
            return RxResult::Error;
        }
    }
    return headerInWindow_ ? RxResult::Error : RxResult::Timeout;
}

// The old SondeData was one record for whatever was decoded on the channel; values of an
// M10 (satellites, temperature, humidity) stayed in it when M20 frames followed. Here a
// change of the frame type starts an empty fix.
void M10M20Decoder::startFix(SondeType type) {
    if (fix_.type != type) {
        fix_ = SondeFix{};
        fix_.type = type;
    }
}

// Second part of decodeframeM10(): a frame 64 9F 20 with good checksum.
void M10M20Decoder::decodeM10(const std::uint8_t *data) {
    using dsp::be_i16;
    using dsp::be_i32;
    using dsp::le_i16;
    using dsp::le_i24_unsigned;

    startFix(SondeType::M10);  // old: typestr "M10 ", subtype 1

    // getid...
    char ids[12];
    ids[0] = 'M';
    ids[1] = 'E';
    ids[2] = hex(data[95] / 16);
    ids[3] = hex(data[95]);
    ids[4] = hex(data[93]);
    std::uint32_t id = data[96] + data[97] * 256;
    ids[5] = hex(id / 4096);
    ids[6] = hex(id / 256);
    ids[7] = hex(id / 16);
    ids[8] = hex(id);
    ids[9] = 0;
    fix_.id.assign(std::string_view(ids));
    // ID printed on sonde is ...-.-abbbb, with a=id>>13, bbbb=id&0x1fff in decimal
    ids[0] = hex(data[95] / 16);
    ids[1] = dez((data[95] & 0x0f) / 10);
    ids[2] = dez((data[95] & 0x0f));
    ids[3] = '-';
    ids[4] = dez(data[93]);
    ids[5] = '-';
    ids[6] = dez(id >> 13);
    id &= 0x1fff;
    ids[7] = dez(id / 1000);
    ids[8] = dez((id / 100) % 10);
    ids[9] = dez((id / 10) % 10);
    ids[10] = dez(id % 10);
    ids[11] = 0;
    fix_.serial.assign(std::string_view(ids));

    // position data
    const float lat = be_i32(data + 14) * DEGMUL;
    const float lon = be_i32(data + 18) * DEGMUL;
    const float alt = static_cast<float>(be_i32(data + 22) * 0.001);
    const float ve = static_cast<float>(be_i16(data + 4) * VMUL);
    const float vn = static_cast<float>(be_i16(data + 6) * VMUL);
    const float vs = static_cast<float>(be_i16(data + 8) * VMUL);
    float dir = static_cast<float>(std::atan2(ve, vn) * (1.0 / RAD));
    if (dir < 0) dir += 360;
    fix_.latitudeDeg = lat;
    fix_.longitudeDeg = lon;
    fix_.altitudeM = alt;
    fix_.verticalMs = vs;
    fix_.horizontalMs = std::sqrt(ve * ve + vn * vn);
    fix_.satellites = data[30];
    fix_.headingDeg = dir;

    // m10 temp
    float T = NAN;
    {
        // (constants written as in the old code: double literals converted to float)
        const float p0 = 1.07303516e-03, p1 = 2.41296733e-04, p2 = 2.26744154e-06,
                    p3 = 6.52855181e-08;
        const float Rs[3] = {12.1e3, 36.5e3, 475.0e3};
        const float Rp[3] = {1e20, 330.0e3, 2000.0e3};
        const std::uint8_t sct = data[62];
        float rt = static_cast<float>(le_i16(data + 63) & (0xFFF));
        if (rt != 0 && sct < 3) {
            rt = (4095 - rt) / rt - (Rs[sct] / Rp[sct]);
            if (rt > 0) {
                rt = Rs[sct] / rt;
                if (rt > 0) {
                    rt = std::log(rt);
                    rt = static_cast<float>(1 / (p0 + p1 * rt + p2 * rt * rt + p3 * rt * rt * rt) -
                                            273.15);
                    if (rt > -99 && rt < 50) {
                        T = rt;
                    }
                }
            }
        }
        fix_.temperatureC = known(T);
    }

    // m10 battery
    const std::uint16_t batADC = static_cast<std::uint16_t>(le_i16(data + 0x45));
    fix_.batteryV = static_cast<float>(2.709 * batADC * 2.5 / 1023.0);

    // m10 humidity (the old code also worked out the temperature of the humidity sensor
    // here but did not use or store it)
    {
        const float cRHc55 = static_cast<float>(static_cast<std::uint32_t>(le_i24_unsigned(data + 0x35))) /
                             static_cast<float>(static_cast<std::uint32_t>(le_i24_unsigned(data + 0x32)));
        float rh = static_cast<float>((cRHc55 - 0.8955) / 0.002);
        const float T0 = 0.0, T1 = -30.0;
        if (T < T0) rh = static_cast<float>(rh + (T0 - T / 5.5));
        if (T < T1) rh = static_cast<float>(rh * (1.0 + (T1 - T) / 75.0));
        if (rh < 0.0) rh = 0.0f;
        if (rh > 100.0) rh = 100.0f;
        fix_.humidityPct = known(rh);  // 0/0 counts gave NaN in the old record
    }

    const std::uint32_t gpstime = static_cast<std::uint32_t>(be_i32(data + 10));
    const std::uint16_t gpsweek = static_cast<std::uint16_t>(be_i16(data + 32));
    const std::uint32_t time = dsp::gps_week_ms_to_unix(gpsweek, gpstime);
    fix_.timeUtc = time;
    // consistent with autorx, vframe is based on GPS time without the -18 seconds adjustment
    // for the GPS time / UTC time difference
    fix_.virtualFrame = dsp::unix_to_gps_seconds(time);
}

// Second part of decodeframeM20(): a frame with good checksum. Returns false for a frame
// whose position is implausible (the old code returned "frame with errors" then, after it
// had stored id and serial).
bool M10M20Decoder::decodeM20(const std::uint8_t *data) {
    using dsp::be_i16;
    using dsp::be_i24_unsigned;
    using dsp::be_i32;
    using dsp::le_i16;

    startFix(SondeType::M20);  // old: typestr "M20 ", subtype 2

    // getid...
    char ids[11] = {'M', 'E', '0', '0', '0', '0', '0', '0', '0', '0', '0'};
    std::uint32_t id = data[18];
    ids[2] = hex(id / 16);
    ids[3] = hex(id);
    //
    id = static_cast<std::uint32_t>(le_i16(data + 19) / 4);
    ids[4] = static_cast<char>((id / 10000) % 10 + 48);
    ids[5] = static_cast<char>((id / 1000) % 10 + 48);
    ids[6] = static_cast<char>((id / 100) % 10 + 48);
    ids[7] = static_cast<char>((id / 10) % 10 + 48);
    ids[8] = static_cast<char>(id % 10 + 48);
    ids[9] = 0;
    fix_.id.assign(std::string_view(ids));
    // Serial: AAB-C-DDEEE
    char ser[12];
    const std::uint8_t tmp = data[18] & 0x7F;
    ser[0] = static_cast<char>((tmp / 12) + '0');
    ser[1] = static_cast<char>(((tmp % 12 + 1) / 10) + '0');
    ser[2] = static_cast<char>(((tmp % 12 + 1) % 10) + '0');
    ser[3] = '-';
    ser[4] = static_cast<char>(((data[19] & 0x03) << 1) + (data[18] / 128) + 1 + '0');
    ser[5] = '-';
    ser[6] = ids[4];
    ser[7] = ids[5];
    ser[8] = ids[6];
    ser[9] = ids[7];
    ser[10] = ids[8];
    ser[11] = 0;
    fix_.serial.assign(std::string_view(ser));

    // position data
    // 0x1C  4 byte
    const float lat = static_cast<float>(be_i32(data + 28) * 1e-6);
    // 0x20  4 byte
    const float lon = static_cast<float>(be_i32(data + 32) * 1e-6);
    // 0x08  3 byte
    const float alt = static_cast<float>(be_i24_unsigned(data + 8) * VMUL_M20);
    // Power-off / garbage frames can pass CRC with nonsense coords — reject like CRC fail.
    // Lon uses signed degrees (-180..180 inclusive).
    if (lat < -90.f || lat > 90.f || lon < -180.f || lon > 180.f || alt < 0.f || alt > 50000.f) {
        return false;
    }
    fix_.latitudeDeg = lat;
    fix_.longitudeDeg = lon;
    fix_.altitudeM = alt;
    // 0x0B  2 byte
    const float ve = static_cast<float>(be_i16(data + 11) * VMUL_M20);
    // 0x0D  2 byte
    const float vn = static_cast<float>(be_i16(data + 13) * VMUL_M20);
    // 0x18  2 byte
    fix_.verticalMs = static_cast<float>(be_i16(data + 24) * VMUL_M20);
    fix_.horizontalMs = std::sqrt(ve * ve + vn * vn);
    float dir = static_cast<float>(std::atan2(ve, vn) * (1.0 / RAD));
    if (dir < 0) dir += 360;
    fix_.headingDeg = dir;

    // 0x0F  3 byte
    const std::uint32_t tow = static_cast<std::uint32_t>(be_i24_unsigned(data + 15));
    const std::uint16_t week = static_cast<std::uint16_t>(be_i16(data + 26));
    const std::uint32_t time = dsp::gps_week_s_to_unix(week, tow);
    fix_.timeUtc = time;
    fix_.virtualFrame = dsp::unix_to_gps_seconds(time);

    // vBatt
    fix_.batteryV = static_cast<float>(data[0x26] * (3.3 / 255));
    return true;
}

}  // namespace cuf
