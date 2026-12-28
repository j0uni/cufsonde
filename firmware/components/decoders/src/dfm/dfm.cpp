/*
 * DFM decoder functions
 *
 * Copyright (C) 2019 Hansi Reiser, dl9rdz, and the rdz_ttgo_sonde contributors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/DFM.cpp of rdz_ttgo_sonde (finddfname, get_Temp,
 * decodeCFG, decodeDAT, killid, and the frame and window logic of processDFMdata and
 * receive). finddfname is "inspired by oe5dxl's finddnmae in sondeudp.c of dxlaprs"; the
 * temperature formula is the one of the DFM decoder of rs1729/RS as used in auto_rx.
 * Changes: see cuf/decoders/dfm.hpp. The arithmetic is kept expression for expression,
 * including single precision, so that results equal the old decoder's.
 */
#include "cuf/decoders/dfm.hpp"

#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>

#include "cuf/dsp/timeconv.hpp"

namespace cuf {

namespace {

constexpr std::uint32_t kSyncInverted = 0x6566A5AAu;  // DFM06, DFM17: data bytes are inverted

constexpr std::string_view kSubtypeLong[] = {"",      "DFMxx",  "DFM06", "DFM06P", "PS15",
                                             "DFM09", "DFM09P", "DFM17", "DFM17P"};

// snprintf(out, cap, "D%x ", value)
void formatHexId(char *out, std::size_t cap, std::uint32_t value) {
    char tmp[12];
    std::size_t n = 0;
    tmp[n++] = 'D';
    char digits[8];
    int nd = 0;
    do {
        digits[nd++] = "0123456789abcdef"[value & 0xF];
        value >>= 4;
    } while (value != 0);
    while (nd > 0) {
        tmp[n++] = digits[--nd];
    }
    tmp[n++] = ' ';
    const std::size_t len = n < cap - 1 ? n : cap - 1;
    std::memcpy(out, tmp, len);
    out[len] = '\0';
}

// snprintf(out, cap, "D%d", value)
void formatDecId(char *out, std::size_t cap, std::int32_t value) {
    char tmp[14];
    std::size_t n = 0;
    tmp[n++] = 'D';
    std::uint32_t mag = static_cast<std::uint32_t>(value);
    if (value < 0) {
        tmp[n++] = '-';
        mag = 0u - mag;
    }
    char digits[10];
    int nd = 0;
    do {
        digits[nd++] = static_cast<char>('0' + mag % 10);
        mag /= 10;
    } while (mag != 0);
    while (nd > 0) {
        tmp[n++] = digits[--nd];
    }
    const std::size_t len = n < cap - 1 ? n : cap - 1;
    std::memcpy(out, tmp, len);
    out[len] = '\0';
}

}  // namespace

DfmDecoder::DfmDecoder(std::uint32_t rxBandwidthHz, std::uint32_t afcBandwidthHz) {
    // Old DFMSetupCfg: 2500 bit/s; rx_cfg 0x1E = automatic AFC and AGC, triggered by the
    // preamble detector; preamble_cfg 0xA8 = detector on, 2 bytes, tolerance 8; sync
    // "\xAA\xAA" of which one byte was compared (see decoder.hpp); continuous reception.
    RadioProfile &p = plan_.profile;
    p.bitRate = kBitRate;
    p.rxBandwidthHz = rxBandwidthHz;
    p.afcBandwidthHz = afcBandwidthHz;
    p.sync = SyncWord{0xAA};
    p.preamblePattern = PreamblePattern::ZeroOne;
    p.preamble = PreambleDetector{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 8};
    p.afc = AfcMode::Auto;
    p.autoGain = true;
    p.frameLength = 0;
    plan_.windowMs = kWindowMs;
    fix_.type = SondeType::Dfm;
}

ReceivePlan DfmDecoder::plan() const { return plan_; }

void DfmDecoder::resetFraming() {
    deframer_ = dsp::BitDeframer(dsp::BitDeframer::dfm());
    rxp_ = 0;
    inverse_ = false;
    headerMeta_ = RxMeta{};
    lastFrameMeta_ = RxMeta{};
    frames_ = 0;
    headerSeen_ = false;
    latched_ = false;
    carry_ = false;
}

void DfmDecoder::reset() {
    resetFraming();
    cur_ = -1;
    haveFrequency_ = false;
    frequencyHz_ = 0;
    fix_ = SondeFix{};
    fix_.type = SondeType::Dfm;
    frameMeta_ = RxMeta{};
}

int DfmDecoder::find(std::uint32_t frequencyHz) const {
    for (std::size_t i = 0; i < sondes_.size(); ++i) {
        if (sondes_[i].used && sondes_[i].frequencyHz == frequencyHz) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void DfmDecoder::select(int index) {
    cur_ = index;
    if (index >= 0) {
        Sonde &s = sondes_[static_cast<std::size_t>(index)];
        s.lastUse = ++useCounter_;
        s.st.cycledone = 0;  // belongs to a receive window
    }
}

int DfmDecoder::create(std::uint32_t frequencyHz) {
    // a free record, else the least recently selected one
    std::size_t pick = 0;
    bool found = false;
    for (std::size_t i = 0; i < sondes_.size() && !found; ++i) {
        if (!sondes_[i].used) {
            pick = i;
            found = true;
        }
    }
    if (!found) {
        for (std::size_t i = 1; i < sondes_.size(); ++i) {
            // unsigned difference: correct also after the counter wrapped
            if (useCounter_ - sondes_[i].lastUse > useCounter_ - sondes_[pick].lastUse) {
                pick = i;
            }
        }
    }
    sondes_[pick] = Sonde{};
    sondes_[pick].used = true;
    sondes_[pick].frequencyHz = frequencyHz;
    return static_cast<int>(pick);
}

bool DfmDecoder::remembers(std::uint32_t frequencyHz) const { return find(frequencyHz) >= 0; }

std::size_t DfmDecoder::remembered() const {
    std::size_t n = 0;
    for (const Sonde &s : sondes_) {
        n += s.used ? 1 : 0;
    }
    return n;
}

void DfmDecoder::begin() {
    if (carry_) {
        // The previous window ended inside a chunk; what followed already counts here.
        carry_ = false;
        verdict();
        return;
    }
    frames_ = 0;
    headerSeen_ = false;
    latched_ = false;
    if (cur_ >= 0) {
        sondes_[static_cast<std::size_t>(cur_)].st.cycledone = 0;
    }
}

FeedStatus DfmDecoder::feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) {
    if (!haveFrequency_ || meta.frequencyHz != frequencyHz_) {
        if (haveFrequency_) {
            resetFraming();  // another frequency without reset(): another bit stream
        }
        haveFrequency_ = true;
        frequencyHz_ = meta.frequencyHz;
        select(find(frequencyHz_));
    }
    bool header = false;
    for (const std::uint8_t b : bytes) {
        deframer_.push(
            b,
            [&](std::uint32_t pattern) {
                rxp_ = 0;
                headerMeta_ = meta;
                inverse_ = pattern == kSyncInverted;
                headerSeen_ = true;
                header = true;
                if (cur_ < 0) {
                    select(create(frequencyHz_));
                }
                // invers=1: DFM17 or DFM06; invers=0: DFM09
                sondes_[static_cast<std::size_t>(cur_)].st.invers = inverse_ ? 1 : 0;
            },
            [&](std::uint8_t value) {
                if (inverse_) {
                    value = static_cast<std::uint8_t>(~value);
                }
                data_[rxp_++] = value;
                if (rxp_ >= dsp::kDfmFrameLen) {
                    rxp_ = 0;
                    deframer_.resync();
                    frameDone();
                }
            });
    }
    if (latched_) {
        return FeedStatus::FrameReady;
    }
    return header ? FeedStatus::Header : FeedStatus::More;
}

// Old DFM::decodeFrameDFM() followed by the checks DFM::receive() made after each frame.
void DfmDecoder::frameDone() {
    Sonde &s = sondes_[static_cast<std::size_t>(cur_)];
    const dsp::DfmBlocks blocks = dsp::dfm_decode_frame(std::span<const std::uint8_t, dsp::kDfmFrameLen>(data_));
    if (blocks.conf_usable()) decodeCFG(s, blocks.conf.data());
    // Consistent with autorx: If more than 4 corrected bit errors in DAT block, assume it is possibly corrupt
    if (blocks.dat1_usable()) decodeDAT(s, blocks.dat1.data());
    if (blocks.dat2_usable()) decodeDAT(s, blocks.dat2.data());
    lastFrameMeta_ = headerMeta_;
    if (frames_ < kFramesPerWindow) {
        ++frames_;
    }
    if (!latched_) {
        verdict();
    }
}

// Old receive(): "if(dfmstate.cycledone==1) return RX_OK;
//                 if(dfmstate.cycledone>1 || rxframes==0) return RX_ERROR;"
// Returns true and keeps the result and the fix of this moment if the window is decided.
// Whatever is decoded from here on counts for the next window, as it did when the old
// code left the bytes in the radio FIFO for its next receive().
bool DfmDecoder::verdict() {
    if (cur_ < 0) {
        return false;
    }
    Sonde &s = sondes_[static_cast<std::size_t>(cur_)];
    if (s.st.cycledone == 0 && frames_ < kFramesPerWindow) {
        return false;
    }
    publish();
    // OK: All DAT frames (0/1/2/3/4/8) have been received in the last cycle
    if (s.st.cycledone == 1) {
        latchedResult_ = fix_.hasPosition() ? RxResult::Ok : RxResult::NoPosition;
    } else {
        latchedResult_ = RxResult::Error;
    }
    latched_ = true;
    carry_ = true;
    frames_ = 0;
    headerSeen_ = false;
    s.st.cycledone = 0;
    return true;
}

RxResult DfmDecoder::end(WindowEnd /*reason*/) {
    if (latched_) {
        latched_ = false;
        return latchedResult_;
    }
    carry_ = false;
    publish();
    return (frames_ > 0 || headerSeen_) ? RxResult::Error : RxResult::Timeout;
}

void DfmDecoder::publish() {
    SondeFix f{};
    f.type = SondeType::Dfm;
    if (cur_ >= 0) {
        const Data &d = sondes_[static_cast<std::size_t>(cur_)].d;
        // As getType() of the old json.cpp: the long model name, "DFMx<channel>" for a
        // channel count no model is known for. (There the latter fell back to plain "DFM"
        // for channels 8..F because `subtype` is a signed 8 bit value.)
        if (d.subtype != 0) {
            const unsigned sub = static_cast<std::uint8_t>(d.subtype);
            if ((sub & 0xFu) == static_cast<unsigned>(DFM_UNK)) {
                const char name[6] = {'D', 'F', 'M', 'x', "0123456789ABCDEF"[sub >> 4], '\0'};
                f.subtype.assign(name);
            } else if ((sub & 0xFu) < std::size(kSubtypeLong)) {
                f.subtype.assign(kSubtypeLong[sub & 0xFu]);
            }
        }
        if (d.validID) {
            f.id.assign(d.id);
            f.serial.assign(d.ser);
        }
        if (d.validPos & 0x01) f.latitudeDeg = d.lat;
        if (d.validPos & 0x02) f.longitudeDeg = d.lon;
        if (d.validPos & 0x04) f.altitudeM = d.alt;
        if (d.validPos & 0x08) f.verticalMs = d.vs;
        if (d.validPos & 0x10) f.horizontalMs = d.hs;
        if (d.validPos & 0x20) f.headingDeg = d.dir;
        if (d.validPos & 0x40) f.satellites = d.sats;
        if (d.haveTime) {
            f.timeUtc = d.time;
            f.virtualFrame = d.vframe;
        }
        if (d.haveFrame) f.frame = d.frame;
        if (!std::isnan(d.temperature)) f.temperatureC = d.temperature;
        if (d.batteryVoltage >= 0) f.batteryV = d.batteryVoltage;
    }
    fix_ = f;
    frameMeta_ = lastFrameMeta_;
}

void DfmDecoder::killid(Sonde &s) {
    Data *sd = &s.d;
    sd->validID = false;
    *(sd->id) = 0;
    *(sd->ser) = 0;
    s.st = State{};
}

#define DFMIDTHRESHOLD 2
/* inspired by oe5dxl's finddnmae in sondeudp.c of dxlaprs */
void DfmDecoder::finddfname(Sonde &s, const std::uint8_t *b) {
    State &dfmstate = s.st;
    std::uint8_t st;
    std::uint32_t thres;
    std::uint32_t i;
    std::uint8_t ix;
    std::uint16_t d;
    Data *sd = &s.d;

    st = b[0];                                              /* frame start byte */
    ix = b[3];                                              /* hi/lo part of ser;  (LSB due to our bitsToBytes...) */
    d = static_cast<std::uint16_t>((b[1] << 8) + b[2]);     /* data byte */
    /* find highest channel number single frame serial,
       (2 frame serial will make a single serial too) */
    if (dfmstate.idcnt0 < DFMIDTHRESHOLD && dfmstate.idcnt1 < DFMIDTHRESHOLD) {
        std::uint32_t v = (static_cast<std::uint32_t>(st) << 20) | (static_cast<std::uint32_t>(d) << 4) | ix;
        if (st > (dfmstate.lastfrid >> 20)) {
            dfmstate.lastfrid = static_cast<int>(v);
            dfmstate.lastfrcnt = 0;
        } else if (st == (dfmstate.lastfrid >> 20)) {
            /* same id found */
            if (v == static_cast<std::uint32_t>(dfmstate.lastfrid)) {
                ++dfmstate.lastfrcnt;
                thres = DFMIDTHRESHOLD * 2;
                /* may be a 2 frame serial so increase safety level */
                if (ix <= 1) thres *= 2;
                /* may be not a dfm6 so increase safety level */
                if ((st >> 4) != 6) thres *= 2;
                if (static_cast<std::uint32_t>(dfmstate.lastfrcnt) >= thres) {
                    /* id found */
                    if (static_cast<std::uint32_t>(dfmstate.lastfrcnt) == thres) {
                        std::uint32_t id = (static_cast<std::uint32_t>(st & 0x0F) << 20) | (static_cast<std::uint32_t>(d) << 4) | ix;
                        std::uint32_t chkid = id;
                        int k;
                        /* check validity */
                        for (k = 0; k < 6; k++) {
                            if ((chkid & 0x0f) > 9) {
                                break; /* not ok */
                            }
                            chkid >>= 4;
                        }
                        if (k == 6) {
                            formatHexId(sd->id, 10, id);
                            std::memcpy(sd->ser, sd->id + 1, 9);
                            sd->validID = true;
                            // Subtype is set later, as we need more data to distingish 0xC DFM09P and DFM17
                            sd->subtype = 0;
                            dfmstate.ptu_chan = (st >> 4) & 0x0F;
                            return;
                        }
                        dfmstate.lastfrcnt = 0;
                    }
                }
            } else {
                dfmstate.lastfrid = static_cast<int>(v); /* not stable ser */
                dfmstate.lastfrcnt = 0UL;
            }
        }
    } /*find highest channel number single frame serial */

    i = 0;
    while (i < dfmstate.nameregtop && dfmstate.start[i] != st) i++;
    if (i < dfmstate.nameregtop) {
        if (ix <= 1UL && (dfmstate.cnt[2 * i + ix] == 0 || dfmstate.dat[2 * i + ix] == d)) {
            dfmstate.dat[2 * i + ix] = d;
            if (dfmstate.cnt[2 * i + ix] < 255) dfmstate.cnt[2 * i + ix]++;
            unsigned hits_lo = dfmstate.cnt[2 * i];
            unsigned hits_hi = dfmstate.cnt[2 * i + 1];
            bool halves_ready =
                (hits_lo > DFMIDTHRESHOLD && hits_hi > DFMIDTHRESHOLD) ||
                (hits_lo > 0 && hits_hi > 0 && st == (dfmstate.lastfrid >> 20) && (st >> 4) > 6);
            if (halves_ready) {
                if (dfmstate.idcnt0 <= 1) {
                    dfmstate.idcnt0 = static_cast<int>(hits_lo);
                    dfmstate.idcnt1 = static_cast<int>(hits_hi);
                    dfmstate.nameregok = static_cast<std::uint8_t>(i);
                    // generate id.....
                    // ((dat[2*i]<<16)|dat[2*i+1])%100000000 in the old `int` arithmetic
                    const std::int32_t both = static_cast<std::int32_t>(
                        (static_cast<std::uint32_t>(dfmstate.dat[2 * i]) << 16) | dfmstate.dat[2 * i + 1]);
                    formatDecId(sd->id, 10, both % 100000000);
                    std::memcpy(sd->ser, sd->id + 1, 9);
                    sd->validID = true;
                    // Subtype is set later, as we need more data to distingish 0xC DFM09P and DFM17
                    sd->subtype = 0;
                    dfmstate.ptu_chan = (st >> 4) & 0x0F;
                }
            }
        } else {
            /* data changed so not ser */
            dfmstate.cnt[2 * i] = 0;
            dfmstate.cnt[2 * i + 1] = 0;
            if (dfmstate.nameregok == i) { /* found id wrong */
                dfmstate.idcnt0 = 0;
                dfmstate.idcnt1 = 0;
            }
        }
    } else if (ix <= 1) { /* add new entry for possible ID */
        dfmstate.start[dfmstate.nameregtop] = st;
        dfmstate.cnt[2 * dfmstate.nameregtop] = 0;
        dfmstate.cnt[2 * dfmstate.nameregtop + 1] = 0;
        dfmstate.cnt[2 * dfmstate.nameregtop + ix] = 1;
        dfmstate.dat[2 * dfmstate.nameregtop + ix] = d;
        if (dfmstate.nameregtop < 49) dfmstate.nameregtop++;
    }
}
#undef DFMIDTHRESHOLD

float DfmDecoder::get_Temp(const Sonde &s) {
    const State &dfmstate = s.st;
    const Data *si = &s.d;
    if (!si->subtype) {  // type not yet known, so don't try to decode
        return NAN;
    }
    float f = dfmstate.meas[0], f1 = dfmstate.meas[3], f2 = dfmstate.meas[4];
    if (dfmstate.sensP) {
        f = dfmstate.meas[1];
        f1 = dfmstate.meas[5];
        f2 = dfmstate.meas[6];
    }
    // as in autorx / dfm
    float BB0 = 3260.0;      // B/Kelvin, fit -55C..+40C
    float T0 = 25 + 273.15;  // t0=25C
    float R0 = 5.0e3;        // R0=R25=5k
    float Rf = 220e3;        // Rf = 220k, for DFM17: 332k
    if (si->subtype == DFM_17 || si->subtype == DFM_17P) Rf = 332e3;
    float g = f2 / Rf;
    float R = (f - f1) / g;  // meas[0,3,4] > 0 ?
    float T = 0;             // T/Kelvin
    if (f * f1 * f2 == 0) R = 0;
    if (R > 0) T = 1 / (1 / T0 + 1 / BB0 * std::log(R / R0));
    T = T - 273.15;  // Celsius
    if (T < -100 || T > 50) {
        return NAN;
    }
    return T;
}

void DfmDecoder::decodeCFG(Sonde &s, const std::uint8_t *cfg) {
    State &dfmstate = s.st;
    Data *si = &s.d;
    // new ID
    finddfname(s, cfg);
    // get meas
    std::uint8_t conf_id = (*cfg) >> 4;
    if (conf_id <= 8) {
        std::uint32_t val = (static_cast<std::uint32_t>(cfg[1]) << 12) | (static_cast<std::uint32_t>(cfg[2]) << 4) | cfg[3];
        std::uint8_t exp = cfg[0] & 0xF;
        dfmstate.meas[conf_id] = val / (float)(1 << exp);
        dfmstate.measok |= (1 << conf_id);
    }

    // get type (if we have an ID, but no type yet, and (needed only for 0xC), meas[6])
    if (si->validID && si->subtype == 0 && (dfmstate.measok & (1 << 6))) {
        switch (dfmstate.ptu_chan) {
        case 0x6: si->subtype = DFM_06; break;
        case 0x7:
        case 0x8:
            si->subtype = DFM_06P;
            dfmstate.sensP = 1;
            break;  // (TODO: OR PS15)
        case 0xA:
            // Can be DFM_17 or DFM_09, decided based on polarity
            if (dfmstate.invers) si->subtype = DFM_17;
            else si->subtype = DFM_09;
            break;
        case 0xB: si->subtype = DFM_17; break;
        case 0xC:  // DFM-09P or DFM-17
            if (dfmstate.meas[6] < 220e3) {
                si->subtype = DFM_09P;
                dfmstate.sensP = 1;
            } else si->subtype = DFM_17;
            break;
        case 0xD:
            si->subtype = DFM_17P;
            dfmstate.sensP = 1;
            break;
        default: si->subtype = DFM_UNK;
        }
        if (si->subtype == DFM_UNK) {
            // the old `int8_t subtype |= (ptu_chan<<4)`: negative for channels 8..F
            si->subtype = static_cast<std::int8_t>(static_cast<std::uint8_t>(si->subtype | (dfmstate.ptu_chan << 4)));
        }
    }

    // get batt
    if (si->validID && dfmstate.ptu_chan >= 0x0A && si->subtype > 0) {
        // otherwise don't try, as we might not have the right type yet...
        int cid = (dfmstate.sensP) ? 0x7 : 0x5;
        if (conf_id == cid) {
            std::uint16_t val = static_cast<std::uint16_t>(cfg[1] << 8 | cfg[2]);
            si->batteryVoltage = val / 1000.0;
        }
    }
}

void DfmDecoder::decodeDAT(Sonde &s, const std::uint8_t *dat) {
    State &dfmstate = s.st;
    Data *si = &s.d;

    // We handle this case already here, because we need to update dfmstate.datesec before the cycle complete handling
    if (dat[6] == 8) {
        int y = (dat[0] << 4) + (dat[1] >> 4);
        int m = dat[1] & 0x0F;
        int d = dat[2] >> 3;
        int h = ((dat[2] & 0x07) << 2) + (dat[3] >> 6);
        int mi = (dat[3] & 0x3F);
        si->sats = dat[4];
        si->validPos |= 0x40;
        // convert to unix time
        const std::uint32_t tt = static_cast<std::uint32_t>(dsp::dfm_date_to_unix(y, m, d, h, mi));
        // If we get a time stamp much different to the previously received one, kill the ID.
        // most likely, we have a new sonde now, so wait for the new ID.
        // (The old `tt-dfmstate.datesec > MAXIDAGE` was an unsigned comparison: an earlier
        // time stamp kills the ID too, and so does the first date after a start.)
        if (tt - dfmstate.datesec > kMaxIdAgeS) killid(s);
        dfmstate.datesec = tt;
        dfmstate.good |= 0x100;
    } else if (dat[6] > 8) return;  // we ignore those...

    /* Here we update data that should be updated only after receiving a "complete" frame (mainly for consistent SondeHub exports)
     * We do this (a) when there is a DAT8 block and (b) when there is wrap from DAT7 to DAT0, for these fields:
     * => frame
     * => vframe (only used for SondeHub as virtual frame number)
     * => time (calculated with using date and msec)
     * [assuming that if there is no DAT8, then the date value did not change.]
     */

    if (dat[6] == 8 || dat[6] < dfmstate.lastdat) {  // After DAT8, or after a "warp around"
        if (dfmstate.good & 1) {
            si->frame = dfmstate.frame;
            si->haveFrame = true;
        }
        if ((dfmstate.good & 0x102) == 0x102) {
            si->time = dfmstate.datesec + dfmstate.msec / 1000;
            // Lets be consistent with autorx: the timestamp uses the msec value truncated to seconds,
            // whereas the virtual frame number for DFM uses the msec value rounded to full seconds.
            // Actually, tt is real UTC, and the transformation to GPS seconds lacks adjusting for leap seconds
            si->vframe = dfmstate.datesec + (dfmstate.msec + 500) / 1000 - 315964800;
            si->haveTime = true;
        }
        // All fields updated? 1=OK, 2=with errors
        si->temperature = get_Temp(s);
        dfmstate.cycledone = ((dfmstate.good & 0x11F) == 0x11F) ? 1 : 2;
        dfmstate.good = 0;
        dfmstate.lastdat = 0;
    } else {
        dfmstate.lastdat = dat[6];
    }
    dfmstate.good |= (1 << dat[6]);

    switch (dat[6]) {
    case 0:
        dfmstate.frame = dat[3];
        dfmstate.posmode = dat[2];
        if (dat[2] <= 1 || dat[2] >= 5) dfmstate.posmode = 2;
        if (dfmstate.posmode >= 3) {
            int val = (((std::uint16_t)dat[0]) << 8) + (std::uint16_t)dat[1];
            float vh = ((std::uint16_t)dat[4] << 8) + dat[5];
            dfmstate.msec = static_cast<std::uint16_t>(val);
            si->hs = vh * 0.01;
            if (si->hs != 0) si->validPos |= 0x10;
            else si->validPos &= ~0x10;
        }
        break;
    case 1:
        if (dfmstate.posmode <= 2) {
            int val = (((std::uint16_t)dat[4]) << 8) + (std::uint16_t)dat[5];
            dfmstate.msec = static_cast<std::uint16_t>(val);
        } else {  // lat and dir
            float lat, dir;
            lat = (std::int32_t)(((std::uint32_t)dat[0] << 24) + ((std::uint32_t)dat[1] << 16) + ((std::uint32_t)dat[2] << 8) + ((std::uint32_t)dat[3]));
            dir = ((std::uint16_t)dat[4] << 8) + dat[5];
            lat = lat * 0.0000001;
            if (lat != 0 && si->lat != 0 && std::fabs(lat - si->lat) > .25) killid(s);
            si->lat = lat;
            si->dir = dir * 0.01;
            if ((lat != 0) | (dir != 0)) si->validPos |= 0x21;
            else si->validPos &= ~0x21;
        }
        break;
    case 2:
        if (dfmstate.posmode <= 2) {  // Lat, Hor-V
            float lat, vh;
            lat = (std::int32_t)(((std::uint32_t)dat[0] << 24) + ((std::uint32_t)dat[1] << 16) + ((std::uint32_t)dat[2] << 8) + ((std::uint32_t)dat[3]));
            vh = ((std::uint16_t)dat[4] << 8) + dat[5];
            lat = lat * 0.0000001;
            if (lat != 0 && si->lat != 0 && std::fabs(lat - si->lat) > .25) killid(s);
            si->lat = lat;
            si->hs = vh * 0.01;
            if (lat != 0 || vh != 0) si->validPos |= 0x11;
            else si->validPos &= ~0x11;
        } else {  // Lon, Vert-V
            float lon, vv;
            lon = (std::int32_t)(((std::uint32_t)dat[0] << 24) + ((std::uint32_t)dat[1] << 16) + ((std::uint32_t)dat[2] << 8) + (std::uint32_t)dat[3]);
            vv = ((std::uint16_t)dat[4] << 8) + dat[5];
            lon = lon * 0.0000001;
            if (lon != 0 && si->lon != 0 && std::fabs(lon - si->lon) > .25) killid(s);
            si->lon = lon;
            si->vs = vv * 0.01;
            if (lon != 0 || vv != 0) si->validPos |= 0x0A;
            else si->validPos &= ~0x0A;
        }
        break;
    case 3:
        if (dfmstate.posmode <= 2) {  // Lon, Dir
            float lon, dir;
            lon = (std::int32_t)(((std::uint32_t)dat[0] << 24) + ((std::uint32_t)dat[1] << 16) + ((std::uint32_t)dat[2] << 8) + (std::uint32_t)dat[3]);
            dir = ((std::uint16_t)dat[4] << 8) + dat[5];
            lon = lon * 0.0000001;
            if (lon != 0 && si->lon != 0 && std::fabs(lon - si->lon) > .25) killid(s);
            si->lon = lon;
            si->dir = dir * 0.01;
            if (lon != 0 || dir != 0) si->validPos |= 0x22;
            else si->validPos &= ~0x22;
        } else {  // Alt
            float alt;
            alt = ((std::uint32_t)dat[0] << 24) + ((std::uint32_t)dat[1] << 16) + ((std::uint32_t)dat[2] << 8) + dat[3];
            si->alt = alt * 0.01;
            if (alt != 0) si->validPos |= 0x04;
            else si->validPos &= ~0x04;
        }
        break;
    case 4:
        if (dfmstate.posmode <= 2) {  // Alt, Vert-V
            float alt, vv;
            alt = ((std::uint32_t)dat[0] << 24) + ((std::uint32_t)dat[1] << 16) + ((std::uint32_t)dat[2] << 8) + dat[3];
            vv = (std::int16_t)(((std::int16_t)dat[4] << 8) | dat[5]);
            si->alt = alt * 0.01;
            si->vs = vv * 0.01;
            if (alt != 0 || vv != 0) si->validPos |= 0x0C;
            else si->validPos &= ~0x0C;
        }
        break;
    case 8:
        // handled above
        break;
    default:
        break;
    }
}

}  // namespace cuf
