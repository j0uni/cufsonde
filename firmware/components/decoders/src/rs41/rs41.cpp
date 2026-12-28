/*
 * RS41 decoder functions
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS41.cpp of rdz_ttgo_sonde (decode41(),
 * ProcessSubframe(), GetRAP(), GetRATemp(), GetRAHumidity(),
 * _RS41_waterVaporSaturationPressure(), getSubtype(), the handling of posrs41() results and
 * the frame reception of receive()).
 *
 * As noted in that file: the layout of the 51 row sub-frame and the temperature and humidity
 * calculations were taken from https://github.com/einergehtnochrein/ra-firmware, the row
 * numbering follows https://github.com/bazjo/RS41_Decoding, and the frame and position
 * handling comes from the dxlAPRS toolchain (Christian Rabler, OE5DXL). The calibration
 * metadata (row mask, latest row, TX frequency, firmware, board, CPU and radio temperature)
 * was added by CUFSonde.
 *
 * Changes: a cuf::Decoder fed with raw radio bytes instead of a function that reads the
 * SX1278; results go to a SondeFix with empty optionals for what is not known; the
 * calibration rows are a byte array read at the offsets of the old packed struct, kept per
 * frequency inside the decoder; blocks shorter than the fields read from them are skipped.
 * The arithmetic is kept as it was so that results are bit-identical.
 */
#include "cuf/decoders/rs41.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

#include "cuf/dsp/bits.hpp"
#include "cuf/dsp/geodesy.hpp"
#include "cuf/dsp/timeconv.hpp"
#include "cuf/dsp/vaisala.hpp"

namespace cuf {

namespace {

// Offsets into the 51 x 16 byte sub-frame (`struct subframeBuffer` of RS41.cpp, itself from
// ra-firmware). Only the fields that are used are listed.
constexpr std::size_t kOffFrequency = 0x002;        // u16: TX is on 400 MHz + (frequency / 64) * 10 kHz
constexpr std::size_t kOffFirmware = 0x015;         // u16: 10000*major + 100*minor + patch
constexpr std::size_t kOffRefResistorLow = 0x03D;   // float: reference resistor low (750 Ohms)
constexpr std::size_t kOffRefResistorHigh = 0x041;  // float: reference resistor high (1100 Ohms)
constexpr std::size_t kOffRefCapLow = 0x045;        // float: reference capacitance low (0)
constexpr std::size_t kOffRefCapHigh = 0x049;       // float: reference capacitance high (47 pF)
constexpr std::size_t kOffTaylorT = 0x04D;          // float[3]: main temperature
constexpr std::size_t kOffCalT = 0x059;             // float: calibration factor for main sensor
constexpr std::size_t kOffPolyT = 0x05D;            // float[6]
constexpr std::size_t kOffCalibU = 0x075;           // float[2]: humidity sensor
constexpr std::size_t kOffMatrixU = 0x07D;          // float[7][6]: humidity sensor RH calculation
constexpr std::size_t kOffTaylorTU = 0x125;         // float[3]: U sensor temperature
constexpr std::size_t kOffCalTU = 0x131;            // float: calibration factor for U temperature
constexpr std::size_t kOffPolyTrh = 0x135;          // float[6]
constexpr std::size_t kOffVariant = 0x218;          // char[10]: sonde variant (e.g. "RS41-SG")
constexpr std::size_t kOffMainboard = 0x222;        // char[10]: name of mainboard (e.g. "RSM412")
constexpr std::size_t kOffMatrixP = 0x25E;          // float[18]: pressure sensor polynomial
constexpr std::size_t kOffVectorBp = 0x2A6;         // float[3]
constexpr std::size_t kOffMatrixBt = 0x2BA;         // float[12]
constexpr std::size_t kOffCpuTemp = 0x328;          // i8: temperature [C] of CPU (row 50)
constexpr std::size_t kOffRadioTemp = 0x329;        // i8: temperature [C] of radio chip (row 50)

// Rows that must be present.
// temp: 0xF8==bits 3..7 : we need refResistorlow/high, taylorT, polyT
constexpr std::uint64_t kRowsTemperature = 0xF8;
// humidity:  bits 3..20 and 37..46.  and bit 33 (variant)
constexpr std::uint64_t kRowsHumidity = 0x7FE2001FFFF8ULL;
// pressure:  bits 33 and 37..42 (variant; x25..x2a: matrixP)
constexpr std::uint64_t kRowsPressure = (0x3FULL << 0x25) | (1ULL << 0x21);
constexpr std::uint64_t kRowsSubtype = 3ULL << 0x21;
constexpr std::uint64_t kRowsBoard = (1ULL << 34) | (1ULL << 35);

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

std::optional<float> known(float v) {
    return std::isfinite(v) ? std::optional<float>(v) : std::nullopt;
}

// The characters of a fixed field up to its first NUL (what strncpy() took).
std::string_view field(const char *p, std::size_t max) {
    std::size_t n = 0;
    while (n < max && p[n] != '\0') {
        ++n;
    }
    return std::string_view(p, n);
}

/* Find the water vapor saturation pressure for a given temperature.
 * Uses the Hyland and Wexler equation with coefficients for T < 0°C.
 */
// taken from https://github.com/einergehtnochrein/ra-firmware
float waterVaporSaturationPressure(float Tcelsius) {
    /* Convert to Kelvin */
    float T = Tcelsius + 273.15f;

    /* Apply some correction magic */
    T = 0
        - 0.4931358f
        + (1.0f + 4.61e-3f) * T
        - 1.3746454e-5f * T * T
        + 1.2743214e-8f * T * T * T
        ;

    /* Plug into H+W equation */
    float p = expf(-5800.2206f / T
                  + 1.3914993f
                  + 6.5459673f * logf(T)
                  - 4.8640239e-2f * T
                  + 4.1764768e-5f * T * T
                  - 1.4452093e-8f * T * T * T
                  );

    /* Scale result to hPa */
    return p / 100.0f;
}

}  // namespace

// --- calibration memory -------------------------------------------------------------------

void Rs41Decoder::Sonde::clear() {
    *this = Sonde{};
}

float Rs41Decoder::Sonde::f32(std::size_t offset) const {
    return std::bit_cast<float>(dsp::le_u32(&raw[offset]));
}

std::uint16_t Rs41Decoder::Sonde::u16(std::size_t offset) const {
    return dsp::le_u16(&raw[offset]);
}

Rs41Decoder::Sonde *Rs41Decoder::find(std::uint32_t frequencyHz) {
    for (Sonde &s : cache_) {
        if (s.used && s.frequencyHz == frequencyHz) {
            return &s;
        }
    }
    return nullptr;
}

// An empty entry for the frequency: a free one, else the least recently used.
Rs41Decoder::Sonde *Rs41Decoder::claim(std::uint32_t frequencyHz) {
    Sonde *pick = nullptr;
    for (Sonde &s : cache_) {
        if (!s.used) {
            pick = &s;
            break;
        }
        if (pick == nullptr || s.lastUse < pick->lastUse) {
            pick = &s;
        }
    }
    pick->clear();
    pick->used = true;
    pick->frequencyHz = frequencyHz;
    return pick;
}

void Rs41Decoder::touch(Sonde &s) {
    s.lastUse = ++useCounter_;
}

void Rs41Decoder::clearCache() {
    reset();
    for (Sonde &s : cache_) {
        s.clear();
    }
}

std::size_t Rs41Decoder::cachedSondes() const {
    return static_cast<std::size_t>(
        std::count_if(cache_.begin(), cache_.end(), [](const Sonde &s) { return s.used; }));
}

bool Rs41Decoder::hasCached(std::uint32_t frequencyHz) const {
    return std::any_of(cache_.begin(), cache_.end(), [frequencyHz](const Sonde &s) {
        return s.used && s.frequencyHz == frequencyHz;
    });
}

// --- Decoder --------------------------------------------------------------------------------

Rs41Decoder::Rs41Decoder(std::uint32_t rxBandwidthHz, std::uint32_t afcBandwidthHz)
    : rxBandwidthHz_(rxBandwidthHz), afcBandwidthHz_(afcBandwidthHz), pressureHpa_(kNaN) {
    clearFix();
}

// rs41SetupCfg of RS41.cpp in physical units: 4800 bit/s, auto-AFC and auto-AGC triggered by
// the preamble detector (2 bytes, tolerance 8), 8 byte sync word, fixed length 320 - 8.
ReceivePlan Rs41Decoder::plan() const {
    ReceivePlan p;
    p.profile.bitRate = 4800;
    p.profile.rxBandwidthHz = rxBandwidthHz_;
    p.profile.afcBandwidthHz = afcBandwidthHz_;
    p.profile.sync = {0x08, 0x6D, 0x53, 0x88, 0x44, 0x69, 0x48, 0x1F};
    p.profile.preamblePattern = PreamblePattern::OneZero;
    p.profile.preamble = {.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 8};
    p.profile.afc = AfcMode::Auto;
    p.profile.autoGain = true;
    p.profile.frameLength = static_cast<std::uint16_t>(kPayloadLength);
    p.profile.rssiAverageSamples = 16;
    p.windowMs = 1000;
    return p;
}

void Rs41Decoder::clearFix() {
    fix_ = SondeFix{};
    fix_.type = SondeType::Rs41;
    pressureHpa_ = kNaN;
    freshPosition_ = false;
}

void Rs41Decoder::reset() {
    clearFix();
    active_ = nullptr;
    received_ = 0;
    headerSeen_ = false;
    headerMeta_ = RxMeta{};
    frameMeta_ = RxMeta{};
    corrected_.reset();
}

void Rs41Decoder::begin() {
    received_ = 0;
    headerSeen_ = false;
}

FeedStatus Rs41Decoder::feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) {
    if (bytes.empty() || received_ == kPayloadLength) {
        // The radio delivers exactly one frame per window; anything after it is not ours.
        return FeedStatus::More;
    }
    FeedStatus status = FeedStatus::More;
    if (!headerSeen_) {
        // The first byte follows the sync word, so the header has just been received.
        headerSeen_ = true;
        headerMeta_ = meta;
        status = FeedStatus::Header;
    }
    const std::size_t n = std::min(bytes.size(), kPayloadLength - received_);
    std::copy_n(bytes.begin(), n, frame_.begin() + static_cast<std::ptrdiff_t>(kSyncLength + received_));
    received_ += n;
    if (received_ == kPayloadLength) {
        status = FeedStatus::FrameReady;
    }
    return status;
}

RxResult Rs41Decoder::end(WindowEnd /*reason*/) {
    RxResult result;
    if (received_ == kPayloadLength) {
        result = decodeFrame();
    } else if (headerSeen_) {
        result = RxResult::Error;
    } else {
        result = RxResult::Timeout;
    }
    received_ = 0;
    headerSeen_ = false;
    return result;
}

// --- frame ----------------------------------------------------------------------------------

// returns: Ok/NoPosition: ok, Error: rs or crc error
RxResult Rs41Decoder::decodeFrame() {
    frameMeta_ = headerMeta_;
    std::fill_n(frame_.begin(), kSyncLength, std::uint8_t{0});
    dsp::rs41_descramble(std::span<std::uint8_t>(frame_).subspan(kSyncLength), kSyncLength);
    // The old code tried the long frame after the short one; on a 320 byte frame padded with
    // zeros that is the same code word again, so one attempt gives the same bytes.
    corrected_ = dsp::rs41_reed_solomon(frame_, dsp::kRs41ShortRsLen);

    if (active_ != nullptr && active_->frequencyHz != headerMeta_.frequencyHz) {
        // Retuned without reset(): what is known belongs to another channel.
        active_ = nullptr;
        clearFix();
    }

    // A status-only valid RS41 frame must not refresh old GPS data.
    freshPosition_ = false;
    extra_ = Rs41Extra{};
    fix_.rs41x.reset();
    bool serialOk = false;
    const bool crcOk = dsp::rs41_for_each_block(
        frame_, kFrameLength, [this, &serialOk](const dsp::Rs41Block &b) {
            if (!b.crc_ok) {
                return;
            }
            const std::size_t p = b.offset;
            const std::size_t payload = b.length - 2;
            switch (b.type) {
            case 'y':  // name
                if (statusBlock(p, b.length)) {
                    serialOk = true;
                }
                break;
            case '|':  // GPS info (0x7C): date, receiver channels
                if (payload >= 6) {
                    const std::uint32_t gpstime = static_cast<std::uint32_t>(dsp::le_i32(&frame_[p + 2]));
                    const std::uint16_t gpsweek = static_cast<std::uint16_t>(dsp::le_i16(&frame_[p]));
                    fix_.timeUtc = dsp::gps_week_ms_to_unix(gpsweek, gpstime);
                    fix_.timeMs = static_cast<std::uint16_t>(gpstime % 1000);
                }
                // then twelve receiver channels: satellite number and quality byte
                if (payload >= 30) {
                    extra_.satelliteCount = 0;
                    for (std::size_t i = 0; i < extra_.satellites.size(); i++) {
                        const std::uint8_t prn = frame_[p + 6 + 2 * i];
                        if (prn == 0) {
                            continue;
                        }
                        extra_.satellites[extra_.satelliteCount++] = {prn, frame_[p + 7 + 2 * i]};
                    }
                }
                break;
            case '{':  // pos
                if (payload >= 19) {
                    position(p);
                    fix_.satellites = frame_[p + 18];
                    // TODO: Maybe check elsewhere if sats < 4 => do not use position
                }
                if (payload >= 21) {
                    extra_.gpsSpeedAccuracy = frame_[p + 19];
                    extra_.gpsPdop = frame_[p + 20];
                    extra_.has |= Rs41Extra::kGpsAccuracy;
                }
                break;
            case 0x7d:  // GPS raw: smallest pseudorange and a packed status byte
                if (payload >= 5) {
                    extra_.gpsMinPr = static_cast<std::uint32_t>(dsp::le_i32(&frame_[p]));
                    extra_.gpsRawStatus = frame_[p + 4];
                    extra_.has |= Rs41Extra::kGpsRaw;
                }
                break;
            case 0x7e:  // XDATA
                xdataBlock(p, payload);
                break;
            case 0x82:  // pos + UTC date, new X version. Next byte after seconds is centiseconds.
                if (payload >= 26) {
                    position(p);
                    fix_.timeUtc = dsp::rs41_date_to_unix(&frame_[p + 18]);
                    fix_.timeMs = 0;
                    if (frame_[p + 25] < 100) {
                        fix_.timeMs = static_cast<std::uint16_t>(frame_[p + 25] * 10);
                    }
                }
                break;
            case 0x83:  // sat info, new X version
                if (payload >= 22) {
                    int sats = 0;
                    for (int i = 0; i < 32; i++) {
                        if (frame_[p + 18 + static_cast<std::size_t>(i / 8)] & (1 << (i & 7))) {
                            sats++;
                        }
                    }
                    fix_.satellites = static_cast<std::uint8_t>(sats);
                }
                // Per satellite, as rs41mod reads the block: 21 bytes with one bit per satellite
                // number 1..168 from payload byte 4, then a 4-bit status for each set bit in
                // the same order. Kept: GPS numbers 1..32 with a status, the first twelve.
                if (payload >= 41) {
                    extra_.satelliteCount = 0;
                    extra_.satellitesGnss = true;
                    std::size_t nth = 0;
                    for (std::size_t bit = 0; bit < 168 && nth < 32; bit++) {
                        if (!(frame_[p + 4 + bit / 8] & (1U << (bit & 7)))) {
                            continue;
                        }
                        const std::uint8_t nibbles = frame_[p + 25 + nth / 2];
                        const std::uint8_t status = (nth & 1) ? (nibbles >> 4) : (nibbles & 0x0f);
                        nth++;
                        if (bit < 32 && status != 0 && extra_.satelliteCount < extra_.satellites.size()) {
                            extra_.satellites[extra_.satelliteCount++] = {static_cast<std::uint8_t>(bit + 1), status};
                        }
                    }
                }
                break;
            case 'z':     // 0x7a is character z - 7A-MEAS temperature and humidity frame
                if (payload >= 40) {
                    measurement(b.type, p);
                }
                break;
            case 0x7f:    // 0x7f - short MEAS, no pressure
                if (payload >= 27) {
                    measurement(b.type, p);
                }
                break;
            default:
                break;
            }
        });

    if (!(serialOk && crcOk)) {
        return RxResult::Error;
    }
    if (active_ != nullptr) {
        extraFromRows(*active_);
    }
    fix_.rs41x = extra_;
    return freshPosition_ ? RxResult::Ok : RxResult::NoPosition;
}

// Block 'y'. Returns true if it was taken (`serialok` of decode41()).
bool Rs41Decoder::statusBlock(std::size_t p, std::size_t len) {
    if (len < 42) {
        return false;  // 40 payload bytes plus CRC
    }
    const std::uint8_t *d = &frame_[p];
    const std::string_view serial = field(reinterpret_cast<const char *>(d + 2), 8);
    const bool changed = fix_.serial.view() != serial;
    if (changed) {
        // ID changed, i.e. new sonde on same frequency. clear calibration and all other data
        clearFix();
    }
    if (active_ == nullptr || changed) {
        Sonde *entry = find(headerMeta_.frequencyHz);
        const bool sameSonde = active_ == nullptr && entry != nullptr &&
                           field(entry->serial.data(), entry->serial.size()) == serial;
        if (!sameSonde) {
            if (entry == nullptr) {
                entry = claim(headerMeta_.frequencyHz);
            } else {
                const std::uint32_t hz = entry->frequencyHz;
                entry->clear();
                entry->used = true;
                entry->frequencyHz = hz;
            }
            std::copy_n(reinterpret_cast<const char *>(d + 2), 8, entry->serial.begin());
        }
        active_ = entry;
        // Back on a channel whose sonde is still the same: what its rows gave is known again.
        fix_.launchTimerS = entry->launchTimerS;
        fix_.burstTimerS = entry->burstTimerS;
        fix_.countdownS = entry->countdownS;
        fix_.countdownFrame = entry->countdownFrame;
        publishCalibration(*entry);
    }
    Sonde &cal = *active_;
    touch(cal);

    const std::uint16_t fnr = static_cast<std::uint16_t>(d[0] + (d[1] << 8));
    fix_.frame = fnr;
    fix_.virtualFrame = fnr;
    fix_.batteryV = d[10] / 10.0f;
    fix_.id.assign(serial);
    fix_.serial.assign(serial);

    extra_.flightMode = static_cast<std::uint16_t>(d[13] + (d[14] << 8));
    extra_.cryptoMode = d[15];
    extra_.referenceTempC = static_cast<std::int8_t>(d[16]);
    extra_.errorFlags = static_cast<std::uint16_t>(d[17] + (d[18] << 8));
    extra_.heaterPwm = static_cast<std::uint16_t>(d[19] + (d[20] << 8));
    extra_.txPower = d[21];
    extra_.highestSubframe = d[22];
    extra_.statusSubframe = d[23];
    extra_.has |= Rs41Extra::kStatus;

    const int calnr = d[23];
    // not sure about this
    if (calnr == 0x31) {
        const std::uint16_t bt = static_cast<std::uint16_t>(d[30] + 256 * d[31]);
        cal.burstTimerS = fix_.burstTimerS = bt;
    }
    // this should be right...
    if (calnr == 0x02) {
        const std::uint16_t kt = static_cast<std::uint16_t>(d[31] + 256 * d[32]);
        cal.launchTimerS = fix_.launchTimerS = kt;
    }
    // and this seems fine as well...
    if (calnr == 0x32) {
        const std::uint16_t cntdown = static_cast<std::uint16_t>(d[24] + (d[25] << 8));
        cal.countdownS = fix_.countdownS = cntdown;
        cal.countdownFrame = fix_.countdownFrame = fnr;
    }
    storeRow(cal, d + 24, calnr);
    return true;
}

// One XDATA block: an instrument number, then text (hex digits for the known instruments).
void Rs41Decoder::xdataBlock(std::size_t p, std::size_t payload) {
    if (payload < 2) {
        return;
    }
    std::array<char, 96> text{};
    std::size_t n = extra_.xdata.view().size();
    std::copy_n(extra_.xdata.view().data(), n, text.begin());
    const auto put = [&text, &n](char c) {
        if (n < text.size() - 1) {
            text[n++] = c;
        }
    };
    if (n > 0) {
        put('#');
    }
    bool plain = true;
    for (std::size_t i = 1; i < payload; i++) {
        const unsigned char c = frame_[p + i];
        plain = plain && c > 0x20 && c < 0x7f && c != '"' && c != '\\' && c != '#';
    }
    if (plain) {
        for (std::size_t i = 1; i < payload; i++) {
            put(static_cast<char>(frame_[p + i]));
        }
    } else {
        static constexpr char kHex[] = "0123456789abcdef";
        for (const char c : std::string_view("raw:")) {
            put(c);
        }
        for (std::size_t i = 0; i < payload; i++) {
            put(kHex[frame_[p + i] >> 4]);
            put(kHex[frame_[p + i] & 15]);
        }
    }
    extra_.xdata.assign(std::string_view(text.data(), n));
}

// The parts of Rs41Extra that come from calibration rows, as far as the rows are there.
void Rs41Decoder::extraFromRows(const Sonde &s) {
    const auto rows = [&s](std::size_t offset, std::size_t length) {
        for (std::size_t row = offset / kRowLength; row <= (offset + length - 1) / kRowLength; row++) {
            if (!(s.valid & (1ULL << row))) {
                return false;
            }
        }
        return true;
    };
    // Text of a fixed-width field: empty unless every byte is printable.
    const auto text = [&s](std::size_t offset) {
        std::array<char, 10> chars{};
        for (std::size_t i = 0; i < chars.size(); i++) {
            const unsigned char ch = s.raw[offset + i];
            if (ch != 0 && (ch < 32 || ch >= 127 || ch == '"' || ch == '\\')) {
                return Text<11>{};
            }
            chars[i] = static_cast<char>(ch);
        }
        Text<11> out;
        std::string_view v = field(chars.data(), chars.size());
        while (!v.empty() && v.back() == ' ') {
            v.remove_suffix(1);
        }
        out.assign(v);
        return out;
    };
    if (rows(0x22C, 10)) {
        extra_.mainboardSerial = text(0x22C);
        if (!extra_.mainboardSerial.empty()) {
            extra_.has |= Rs41Extra::kMainboardSerial;
        }
    }
    if (rows(0x243, 10)) {
        extra_.pressureSensorSerial = text(0x243);
        if (!extra_.pressureSensorSerial.empty()) {
            extra_.has |= Rs41Extra::kPressureSerial;
        }
    }
    if (rows(0x02B, 1)) {
        extra_.burstkillStatus = s.raw[0x02B];
        extra_.has |= Rs41Extra::kBurstkill;
    }
    if (s.valid & (1ULL << 50)) {
        extra_.framesUntilKill = s.u16(0x320);
        extra_.launchHeightM = s.u16(0x322);
        extra_.powerLevel = s.raw[0x326];
        extra_.softwareResets = s.raw[0x327];
        extra_.discardedGpsPackets = s.raw[0x32C];
        extra_.gpsPacketsMissing = s.raw[0x32D];
        extra_.has |= Rs41Extra::kRow50;
    }
}

// ProcessSubframe(): the total subframe consists of 51 rows, each row 16 bytes
// based on https://github.com/bazjo/RS41_Decoding/tree/master/RS41-SGP#Subframe
void Rs41Decoder::storeRow(Sonde &s, const std::uint8_t *row, int number) {
    if (number < 0 || number >= static_cast<int>(kCalibrationRows)) {
        return;
    }
    std::copy_n(row, kRowLength, s.raw.begin() + static_cast<std::ptrdiff_t>(kRowLength) * number);
    s.valid |= (1ULL << number);
    s.lastRow = static_cast<std::uint8_t>(number);
    publishCalibration(s);
}

// What the rows received so far say, into the fix: the CUFSonde calibration metadata and the
// sub-type (RS41::getSubtype()).
void Rs41Decoder::publishCalibration(const Sonde &s) {
    if (s.valid == 0) {
        fix_.rs41.reset();
        fix_.subtype.clear();
        return;
    }
    Rs41Calibration c;
    c.rowMask = s.valid;
    c.subframeIndex = s.lastRow;
    std::copy_n(s.raw.begin() + static_cast<std::ptrdiff_t>(kRowLength) * s.lastRow, kRowLength,
                c.subframe.begin());
    if (s.valid & 1ULL) {
        c.txMHz = 400.0f + s.u16(kOffFrequency) / 6400.0f;
    }
    if (s.valid & (1ULL << 1)) {
        c.firmware = s.u16(kOffFirmware);
    }
    if ((s.valid & kRowsBoard) == kRowsBoard) {
        std::array<char, 10> board{};
        for (std::size_t i = 0; i < board.size(); i++) {
            const unsigned char ch = s.raw[kOffMainboard + i];
            board[i] = (ch >= 32 && ch < 127 && ch != '"' && ch != '\\') ? static_cast<char>(ch) : '\0';
        }
        c.board.assign(field(board.data(), board.size()));
    }
    if (s.valid & (1ULL << 50)) {
        c.cpuTempC = static_cast<std::int8_t>(s.raw[kOffCpuTemp]);
        c.radioTempC = static_cast<std::int8_t>(s.raw[kOffRadioTemp]);
    }
    fix_.rs41 = c;

    // or 1 instead of 3 for the first 8 chars only, as in autorx?
    if ((s.valid & kRowsSubtype) == kRowsSubtype) {
        fix_.subtype.assign(field(reinterpret_cast<const char *>(&s.raw[kOffVariant]), 10));
    } else {
        fix_.subtype.clear();
    }
}

// Blocks '{' and 0x82: ECEF position and velocity (posrs41()).
void Rs41Decoder::position(std::size_t p) {
    const std::uint8_t *b = &frame_[p];
    const double x = static_cast<double>(dsp::le_i32(b)) * 0.01;
    const double y = static_cast<double>(dsp::le_i32(b + 4)) * 0.01;
    const double z = static_cast<double>(dsp::le_i32(b + 8)) * 0.01;

    if (x == 0 && y == 0 && z == 0) {
        // RS41 sometimes sends frame with all 0
        return;
    }
    /*speed */
    const double vx = static_cast<double>(dsp::le_i16(b + 12)) * 0.01;
    const double vy = static_cast<double>(dsp::le_i16(b + 14)) * 0.01;
    const double vz = static_cast<double>(dsp::le_i16(b + 16)) * 0.01;
    const dsp::EcefFix f = dsp::ecef_fix_rs41(x, y, z, vx, vy, vz);
    if (0 == static_cast<int>(f.lat_rad * 10000) && 0 == static_cast<int>(f.lon_rad * 10000)) {
        // no position: keep the previous one, the frame does not count as a new one
        return;
    }
    fix_.latitudeDeg = f.lat;
    fix_.longitudeDeg = f.lon;
    fix_.altitudeM = f.alt;
    fix_.verticalMs = f.vs;
    fix_.horizontalMs = f.hs;
    fix_.headingDeg = f.dir;
    freshPosition_ = true;
}

// Blocks 'z' and 0x7f: raw measurements, converted with the calibration rows if the needed
// ones have been received.
void Rs41Decoder::measurement(std::uint8_t type, std::size_t p) {
    for (std::size_t i = 0; i < 3; i++) {
        extra_.rawTemp[i] = dsp::le_u24(&frame_[p + 3 * i]);
        extra_.rawHumidity[i] = dsp::le_u24(&frame_[p + 9 + 3 * i]);
        extra_.rawTempHumi[i] = dsp::le_u24(&frame_[p + 18 + 3 * i]);
    }
    extra_.has |= Rs41Extra::kMeasurement;
    if (type == 'z') {
        for (std::size_t i = 0; i < 3; i++) {
            extra_.rawPressure[i] = dsp::le_u24(&frame_[p + 27 + 3 * i]);
        }
        extra_.ptuRaw = dsp::le_i16(&frame_[p + 38]);
        extra_.has |= Rs41Extra::kPressure;
    }
    if (active_ == nullptr) {
        return;
    }
    const Sonde &calibration = *active_;
    const std::uint8_t *d = &frame_[p];
    const std::uint32_t tempMeasMain = dsp::le_u24(d + 0);
    const std::uint32_t tempMeasRef1 = dsp::le_u24(d + 3);
    const std::uint32_t tempMeasRef2 = dsp::le_u24(d + 6);
    const std::uint32_t humidityMain = dsp::le_u24(d + 9);
    const std::uint32_t humidityRef1 = dsp::le_u24(d + 12);
    const std::uint32_t humidityRef2 = dsp::le_u24(d + 15);
    const std::uint32_t tempHumiMain = dsp::le_u24(d + 18);
    const std::uint32_t tempHumiRef1 = dsp::le_u24(d + 21);
    const std::uint32_t tempHumiRef2 = dsp::le_u24(d + 24);

    const bool validExternalTemperature = (calibration.valid & kRowsTemperature) == kRowsTemperature;
    const bool validHumidity = (calibration.valid & kRowsHumidity) == kRowsHumidity;
    const bool validPressure = (calibration.valid & kRowsPressure) == kRowsPressure &&
                               calibration.raw[kOffVariant + 7] == 'P' && (type == 'z');

    if (validPressure) {
        const std::uint32_t pressureMain = dsp::le_u24(d + 27);
        const std::uint32_t pressureRef1 = dsp::le_u24(d + 30);
        const std::uint32_t pressureRef2 = dsp::le_u24(d + 33);
        const std::int16_t ptraw = dsp::le_i16(d + 38);
        pressureHpa_ = pressure(calibration, pressureMain, pressureRef1, pressureRef2, ptraw);
        fix_.pressureHpa = known(pressureHpa_);
    }

    if (validExternalTemperature) {
        const float external = temperature(calibration, tempMeasMain, tempMeasRef1, tempMeasRef2,
                                           calibration.f32(kOffCalT), kOffTaylorT, kOffPolyT);
        fix_.temperatureC = known(external);

        if (validHumidity) {
            const float sensor = temperature(calibration, tempHumiMain, tempHumiRef1, tempHumiRef2,
                                             calibration.f32(kOffCalTU), kOffTaylorTU, kOffPolyTrh);
            fix_.humiditySensorTempC = known(sensor);
            float rh = humidity(calibration, humidityMain, humidityRef1, humidityRef2, sensor,
                                external, pressureHpa_, fix_.altitudeM.value_or(kNaN));
            // drop humidity if invalid. faulty sonde can cause a value INFINITY that breaks JSON export.
            if (rh < 0 || rh > 100) {
                rh = kNaN;
            }
            fix_.humidityPct = known(rh);
        }
    }
}

// --- sensor maths ---------------------------------------------------------------------------

#define PM(x) calibration.f32(kOffMatrixP + 4 * (x))
float Rs41Decoder::pressure(const Sonde &calibration, std::uint32_t m, std::uint32_t m1,
                            std::uint32_t m2, std::int16_t ptraw) {
    float pt = static_cast<float>((float)ptraw * 0.01);
    float pw[6];
    pw[0] = PM(0) + pt * PM(7) + pt * pt * PM(11) + pt * pt * pt * PM(15);
    pw[1] = PM(1) + pt * PM(8) + pt * pt * PM(12) + pt * pt * pt * PM(16);
    pw[2] = PM(2) + pt * PM(9) + pt * pt * PM(13) + pt * pt * pt * PM(17);
    pw[3] = PM(3) + pt * PM(10) + pt * pt * PM(14);
    pw[4] = PM(4);
    pw[5] = PM(5);
    float f = (float)m;    //meas[9];
    float f1 = (float)m1;  //meas[10];
    float f2 = (float)m2;  //meas[11];
    float r = f - f1;
    if (r != 0.0) {
        r = (f2 - f1) * PM(6) / r;
        float xx = 1.0;
        float p = 0.0;
        for (int i = 0; i <= 5; i++) {
            p += pw[i] * xx;
            xx = xx * r;
        }
        return p;
    }
    return NAN;
}
#undef PM

// taken from https://github.com/einergehtnochrein/ra-firmware
float Rs41Decoder::temperature(const Sonde &calibration, std::uint32_t measuredCurrent,
                               std::uint32_t refMin, std::uint32_t refMax, float calT,
                               std::size_t taylorTOffset, std::size_t polyTOffset) {
    const float taylorT[3] = {calibration.f32(taylorTOffset), calibration.f32(taylorTOffset + 4),
                              calibration.f32(taylorTOffset + 8)};
    float polyT[6];
    for (std::size_t i = 0; i < 6; i++) {
        polyT[i] = calibration.f32(polyTOffset + 4 * i);
    }
    const float refResistorLow = calibration.f32(kOffRefResistorLow);
    const float refResistorHigh = calibration.f32(kOffRefResistorHigh);
    /* Reference values for temperature are two known resistors.
     * From that we can derive the resistance of the sensor.
     */
    float current = (float(measuredCurrent) - float(refMin)) / float(refMax - refMin);
    float res = refResistorLow
             + (refResistorHigh - refResistorLow) * current;
    float x = res * calT;

    float Tuncal = 0
             + taylorT[0]
             + taylorT[1] * x
             + taylorT[2] * x * x;

    /* Apply calibration polynomial */
    float result =
          Tuncal + polyT[0]
          + polyT[1] * Tuncal
          + polyT[2] * Tuncal * Tuncal
          + polyT[3] * Tuncal * Tuncal * Tuncal
          + polyT[4] * Tuncal * Tuncal * Tuncal * Tuncal
          + polyT[5] * Tuncal * Tuncal * Tuncal * Tuncal * Tuncal;

    return result;
}

// taken from https://github.com/einergehtnochrein/ra-firmware
float Rs41Decoder::humidity(const Sonde &calibration, std::uint32_t humCurrent,
                            std::uint32_t humMin, std::uint32_t humMax, float sensorTemp,
                            float externalTemp, float pressure, float altitude) {
    const float refCapLow = calibration.f32(kOffRefCapLow);
    const float refCapHigh = calibration.f32(kOffRefCapHigh);
    const float calibU[2] = {calibration.f32(kOffCalibU), calibration.f32(kOffCalibU + 4)};
    float current = float(humCurrent - humMin) / float(humMax - humMin);
    /* Compute absolute capacitance from the known references */
    float C = refCapLow
             + (refCapHigh - refCapLow) * current;

    /* Apply calibration */
    float Cp = (C / calibU[0] - 1.0f) * calibU[1];

    /* Compensation for low temperature and pressure at altitude */
    if (std::isnan(pressure)) {
        // if no pressure is available (non-SGP), estimate based on altitude
        pressure = 1013.25f * expf(-1.18575919e-4f * altitude);
    }

    float Tp = (sensorTemp - 20.0f) / 180.0f;
    float sum = 0;
    float powc = 1.0f;
    float p = pressure / 1000.0f;
    for (int i = 0; i < 3; i++) {
        float l = 0;
        float powt = 1.0f;
        for (int j = 0; j < 4; j++) {
            l += calibration.f32(kOffMatrixBt + 4 * static_cast<std::size_t>(4 * i + j)) * powt;
            powt *= Tp;
        }
        float x = calibration.f32(kOffVectorBp + 4 * static_cast<std::size_t>(i));
        sum += l * (x * p / (1.0f + x * p) - x * powc / (1.0f + x));
        powc *= Cp;
    }
    Cp -= sum;
    sum = 0.0;

    float xj = 1.0f;
    for (int j = 0; j < 7; j++) {
        float yk = 1.0f;
        for (int k = 0; k < 6; k++) {
            sum += xj * yk * calibration.f32(kOffMatrixU + 4 * static_cast<std::size_t>(6 * j + k));
            yk *= Tp;
        }
        xj *= Cp;
    }

    /* Since there is always a small difference between the temperature readings for
     * the atmospheric (main) tempoerature sensor and the temperature sensor inside
     * the humidity sensor device, transform the humidity value to the atmospheric conditions
     * with its different water vapor saturation pressure.
    */
    float RH = sum
             * waterVaporSaturationPressure(sensorTemp)
             / waterVaporSaturationPressure(externalTemp);

    return RH;
}

}  // namespace cuf
