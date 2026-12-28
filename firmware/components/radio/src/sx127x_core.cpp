/*
 * Functions for using SX127x in FSK mode (mainly receive)
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * Partially based on the SX1278 libraray for managing Semtech modules
 *  Copyright (C) 2015 Wireless Open Source
 *  http://wirelessopensource.com
 *
 *  SPDX-License-Identifier:    LGPL-2.1-or-later
 *
 * Ported for CUFSonde 0.2 from rdz_ttgo_sonde RX_FSK/src/SX1278FSK.cpp. The register
 * sequences and formulas are rdz's; they are regrouped behind cuf::Radio:
 *
 *   begin()          ON()/setFSK(), setLNAGain(0) of startupRadio(); version check is new
 *   configure()      setFSK(), setBitrate(), setAFCBandwidth(), setRxBandwidth(), setRxConf(),
 *                    setSyncConf(), setPreambleDetect(), setPacketConfig(), setPayloadLength()
 *                    and the RegRssiConfig write of ON(), in the order of DecoderBase::setup()
 *                    and the decoders' setup() functions
 *   setFrequency()   setFrequency()
 *   startReceive()   clearIRQFlags(), startRX(); for AfcMode::Hold the "delay, setRawAFC()"
 *                    of M10M20::setup()
 *   read()/status()  fifoStatus(), readFifoByte(), preambleDetected() and the FIFO loop of
 *                    receivePacketTimeout() and of the decoders' receive() functions
 *   rssiDbm() ...    getRSSI(), getAFC(), getFEI()
 *   scan*()          scanBegin(), scanSetFrequency(), scanRSSI(), scanEnd() and the wait of
 *                    Scanner::scan()
 */
#include "cuf/sx127x_core.hpp"

#include <algorithm>

#include "cuf/sx127x_regs.hpp"

namespace cuf {

using namespace sx127x;

namespace {

constexpr std::uint32_t kMaxFrameLength = 2047;  // PayloadLength is 11 bits

}  // namespace

Sx127xCore::Sx127xCore(RegisterBus &bus) : bus_(bus) {}

// --- conversions ---------------------------------------------------------------------------

std::uint32_t Sx127xCore::frfFromHz(std::uint32_t hz) {
    // rdz: uint32_t frf = freq * 1.0 * (1<<19) / SX127X_CRYSTAL_FREQ;
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(hz) << 19) / kCrystalHz);
}

std::uint32_t Sx127xCore::hzFromFrf(std::uint32_t frf) {
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(frf) * kCrystalHz) >> 19);
}

std::uint32_t Sx127xCore::bitrateDivider16(std::uint32_t bitsPerSecond) {
    if (bitsPerSecond < 1200 || bitsPerSecond > 300000) {
        return 0;
    }
    // rdz: integer part floor(32 MHz / bps), fraction floor(16 * remainder + 0.5) & 0x0F.
    // Here both come from one rounded value, so a fraction that rounds up to 16/16 carries
    // into the integer part instead of wrapping to 0.
    const std::uint64_t num = static_cast<std::uint64_t>(kCrystalHz) * 16;
    return static_cast<std::uint32_t>((2 * num + bitsPerSecond) / (2ULL * bitsPerSecond));
}

std::uint8_t Sx127xCore::bandwidthReg(std::uint32_t hz) {
    if (hz < 2600 || hz > 250000) {
        return 0;
    }
    // rdz setRxBandwidth(), in the same single-precision arithmetic.
    float bw = static_cast<float>(hz);
    std::uint8_t exponent = 1;
    bw = kCrystalHz / bw / 8;
    while (bw > 31) {
        exponent++;
        bw /= 2.0f;
    }
    const std::uint8_t mantissa = bw < 17 ? 0 : bw < 21 ? 1 : 2;
    return static_cast<std::uint8_t>(exponent | (mantissa << 3));
}

std::uint32_t Sx127xCore::bandwidthHz(std::uint8_t reg) {
    const unsigned exponent = reg & 0x07;
    const unsigned mantissa = 16 + 4 * ((reg >> 3) & 0x03);
    return kCrystalHz / (mantissa << (exponent + 2));
}

std::int32_t Sx127xCore::hzFromOffsetReg(std::int16_t raw) {
    return static_cast<std::int32_t>(raw * kFstepHz);
}

std::optional<std::int16_t> Sx127xCore::offsetRegFromHz(std::int32_t hz) {
    const double steps = hz / kFstepHz;
    const std::int32_t raw = static_cast<std::int32_t>(steps < 0 ? steps - 0.5 : steps + 0.5);
    if (raw < INT16_MIN || raw > INT16_MAX) {
        return std::nullopt;
    }
    return static_cast<std::int16_t>(raw);
}

std::optional<std::uint8_t> Sx127xCore::rssiSmoothing(unsigned samples) {
    // RssiSmoothing n averages 2^(n+1) samples.
    for (std::uint8_t n = 0; n < 8; n++) {
        if (samples == (2u << n)) {
            return n;
        }
    }
    return std::nullopt;
}

std::uint32_t Sx127xCore::scanSettleUs(std::uint32_t actualBandwidthHz, unsigned samples) {
    // Datasheet: TS_HOP 20 us, TS_RSSI = 2^(RssiSmoothing+1) / (4 * RxBw).
    if (actualBandwidthHz == 0) {
        return 20;
    }
    const std::uint64_t rssiUs = (static_cast<std::uint64_t>(samples) * 250000 +
                                  actualBandwidthHz - 1) / actualBandwidthHz;
    return 20 + static_cast<std::uint32_t>(rssiUs);
}

// --- helpers -------------------------------------------------------------------------------

RadioStatus Sx127xCore::enterFskStandby() {
    // rdz setFSK(). Sleep is the only mode in which the chip leaves LoRa mode; the second
    // write does that if the first one only put a LoRa-mode chip to sleep. Sleep also empties
    // the FIFO.
    bus_.write(kRegOpMode, kModeSleep);
    bus_.write(kRegOpMode, kModeSleep);
    bus_.delayUs(2000);  // stay in sleep mode for at least 1 ms
    bus_.write(kRegOpMode, kModeStandby);
    // rdz waited a fixed 100 ms here. The wait ends early when the chip reports ModeReady
    // (crystal oscillator running); if it never does, this is the same 100 ms.
    for (int ms = 0; ms < 100; ms++) {
        if (bus_.read(kRegIrqFlags1) & kIrq1ModeReady) {
            break;
        }
        bus_.delayUs(1000);
    }
    state_ = State::Standby;
    if (bus_.read(kRegOpMode) != kModeStandby) {
        return RadioStatus::HardwareError;
    }
    return RadioStatus::Ok;
}

void Sx127xCore::clearIrqFlags() {
    // rdz clearIRQFlags(). Writing 1 to FifoOverrun in flags 2 also empties the FIFO.
    bus_.write(kRegIrqFlags1, 0xFF);
    bus_.write(kRegIrqFlags2, 0xFF);
}

// Reads RegIrqFlags2 while receiving, remembers PayloadReady and recovers from an overrun.
// After an overrun the returned flags say "FIFO empty": the stale bytes are gone.
std::uint8_t Sx127xCore::pollFifoFlags() {
    std::uint8_t flags = bus_.read(kRegIrqFlags2);
    if (flags & kIrq2PayloadReady) {
        payloadReady_ = true;
    }
    if (flags & kIrq2FifoOverrun) {
        // As DFM::receive() did. The other rdz decoders only logged the overrun.
        clearIrqFlags();
        overrun_ = true;
        flags = kIrq2FifoEmpty;
    }
    return flags;
}

void Sx127xCore::writeFrf(std::uint32_t frf) {
    bus_.write(kRegFrfMsb, static_cast<std::uint8_t>(frf >> 16));
    bus_.write(kRegFrfMid, static_cast<std::uint8_t>(frf >> 8));
    bus_.write(kRegFrfLsb, static_cast<std::uint8_t>(frf));
}

std::int16_t Sx127xCore::readOffsetReg(std::uint8_t msbReg) {
    const std::uint8_t msb = bus_.read(msbReg);
    const std::uint8_t lsb = bus_.read(static_cast<std::uint8_t>(msbReg + 1));
    return static_cast<std::int16_t>(static_cast<std::uint16_t>((msb << 8) | lsb));
}

// --- lifecycle -----------------------------------------------------------------------------

RadioStatus Sx127xCore::begin() {
    configured_ = false;
    bus_.reset();
    if (bus_.read(kRegVersion) != kChipVersion) {
        return RadioStatus::HardwareError;
    }
    if (enterFskStandby() != RadioStatus::Ok) {
        return RadioStatus::HardwareError;
    }
    bus_.write(kRegPllHop, kPllHopOff);
    // rdz startupRadio(): setLNAGain(0). This is the gain used while AGC is off.
    bus_.write(kRegLna, kLnaMaxGain);
    return RadioStatus::Ok;
}

RadioCaps Sx127xCore::capabilities() const {
    return RadioCaps{.continuousStream = true,
                     .maxFrameLength = kMaxFrameLength,
                     .preambleDetector = true,
                     .automaticAfc = true,
                     .afcReadout = true};
}

RadioStatus Sx127xCore::configure(const RadioProfile &p) {
    if (!isValid(p)) {
        return RadioStatus::InvalidArgument;
    }
    const std::uint32_t divider = bitrateDivider16(p.bitRate);
    const std::uint8_t rxBw = bandwidthReg(p.rxBandwidthHz);
    const std::uint8_t afcBw = bandwidthReg(p.afcBandwidthHz);
    const std::optional<std::uint8_t> smoothing = rssiSmoothing(p.rssiAverageSamples);
    if (divider == 0 || divider > 0xFFFFF || rxBw == 0 || afcBw == 0 || !smoothing ||
        p.frameLength > kMaxFrameLength) {
        return RadioStatus::InvalidArgument;
    }

    std::uint8_t preamble = kPreambleDetectorOffValue;
    if (p.preamble.enabled) {
        const std::uint8_t bits = p.preamble.lengthBits;
        if ((bits != 8 && bits != 16 && bits != 24) || p.preamble.toleranceQuarterBits > 31) {
            return RadioStatus::InvalidArgument;
        }
        // PreambleDetectorSize is in bytes - 1; the tolerance is counted in chips, four per bit.
        preamble = static_cast<std::uint8_t>(kPreambleDetectorOn | ((bits / 8 - 1) << 5) |
                                             p.preamble.toleranceQuarterBits);
    }

    std::uint8_t rxConfig = 0;
    if (p.afc == AfcMode::Auto) {
        rxConfig |= kRxConfigAfcAuto;
    }
    if (p.autoGain) {
        rxConfig |= kRxConfigAgcAuto;
    }
    if (rxConfig != 0) {
        rxConfig |= kRxConfigTriggerPreamble;  // isValid() made sure the detector is on
    }

    std::uint8_t syncConfig = kSyncAutoRestartNoPllWait | kSyncOn |
                              static_cast<std::uint8_t>(p.sync.length - 1);
    if (p.preamblePattern == PreamblePattern::ZeroOne) {
        syncConfig |= kSyncPreamblePolarity55;
    }

    if (enterFskStandby() != RadioStatus::Ok) {
        configured_ = false;
        return RadioStatus::HardwareError;
    }

    bus_.write(kRegBitrateMsb, static_cast<std::uint8_t>(divider >> 12));
    bus_.write(kRegBitrateLsb, static_cast<std::uint8_t>(divider >> 4));
    bus_.write(kRegBitRateFrac, static_cast<std::uint8_t>(divider & 0x0F));
    bus_.write(kRegAfcBw, afcBw);
    bus_.write(kRegRxBw, rxBw);
    bus_.write(kRegRxConfig, rxConfig);
    bus_.write(kRegSyncConfig, syncConfig);
    for (std::uint8_t i = 0; i < p.sync.length; i++) {
        bus_.write(static_cast<std::uint8_t>(kRegSyncValue1 + i), p.sync.bytes[i]);
    }
    bus_.write(kRegPreambleDetect, preamble);
    // Fixed-length packet mode without CRC, coding or address filter; length 0 is the
    // chip's unlimited-length mode, the continuous stream.
    bus_.write(kRegPacketConfig1, kPacketConfig1);
    bus_.write(kRegPacketConfig2, static_cast<std::uint8_t>(kPacketConfig2 | (p.frameLength >> 8)));
    bus_.write(kRegPayloadLength, static_cast<std::uint8_t>(p.frameLength & 0xFF));
    // Not written by rdz (it relied on the reset value); read() depends on it.
    bus_.write(kRegFifoThresh, kFifoThreshValue);
    bus_.write(kRegRssiConfig, *smoothing);

    profile_ = p;
    configured_ = true;
    return RadioStatus::Ok;
}

RadioStatus Sx127xCore::setFrequency(std::uint32_t hz) {
    const std::int64_t tuned = static_cast<std::int64_t>(hz) + correctionHz_;
    if (tuned <= 0 || tuned >= (static_cast<std::int64_t>(kCrystalHz) << 5)) {
        return RadioStatus::InvalidArgument;  // Frf is 24 bits: below 1024 MHz
    }
    bus_.write(kRegOpMode, kModeStandby);
    state_ = State::Standby;
    writeFrf(frfFromHz(static_cast<std::uint32_t>(tuned)));
    return RadioStatus::Ok;
}

RadioStatus Sx127xCore::startReceive() {
    if (!configured_) {
        return RadioStatus::InvalidArgument;
    }
    // Leave RX first so that a restart begins a new preamble/sync search.
    bus_.write(kRegOpMode, kModeStandby);
    state_ = State::Standby;
    clearIrqFlags();
    delivered_ = 0;
    preambleSeen_ = false;
    payloadReady_ = false;
    overrun_ = false;

    // rdz startRX()
    bus_.write(kRegPllHop, kPllHopOff);
    bus_.write(kRegOpMode, kModeRx);
    if (profile_.afc == AfcMode::Hold) {
        // rdz M10M20::setup(): read the AFC value, start RX, wait 5 ms, write the value back.
        bus_.delayUs(kAfcHoldDelayUs);
        const std::uint16_t raw = static_cast<std::uint16_t>(heldAfc_);
        bus_.write(kRegAfcMsb, static_cast<std::uint8_t>(raw >> 8));
        bus_.write(kRegAfcLsb, static_cast<std::uint8_t>(raw & 0xFF));
    }
    // The mode field reads back the state the chip is in, not the one requested. Measured on
    // a T-Beam's SX1276 (2026-12-27): standby right after this write; then, when reception
    // starts on the preamble detector (RxConfig trigger 110), it stays at 0x04 with a live
    // RSSI until a preamble arrives, and reads 0x05 only when no trigger is configured.
    // All three mean the chip took the command; other values are a bus or chip fault.
    const std::uint8_t mode = bus_.read(kRegOpMode);
    if (mode != kModeRx && mode != kModeFsRx && mode != kModeStandby) {
        return RadioStatus::HardwareError;
    }
    state_ = State::Receiving;
    return RadioStatus::Ok;
}

void Sx127xCore::standby() {
    if (state_ == State::Scanning) {
        scanEnd();
        return;
    }
    bus_.write(kRegOpMode, kModeStandby);
    state_ = State::Standby;
}

std::size_t Sx127xCore::read(std::span<std::uint8_t> out) {
    if (state_ != State::Receiving) {
        return 0;
    }
    const bool framed = profile_.frameLength != 0;
    std::size_t n = 0;
    bool empty = false;
    while (n < out.size() && !(framed && delivered_ >= profile_.frameLength)) {
        const std::uint8_t flags = pollFifoFlags();
        if (flags & kIrq2FifoEmpty) {
            empty = true;
            break;
        }
        std::size_t room = out.size() - n;
        if (framed) {
            room = std::min<std::size_t>(room, profile_.frameLength - delivered_);
        }
        if ((flags & kIrq2FifoLevel) && room >= kFifoLevelBytes) {
            bus_.readFifo(out.subspan(n, kFifoLevelBytes));
            n += kFifoLevelBytes;
            delivered_ += kFifoLevelBytes;
        } else {
            out[n++] = bus_.read(kRegFifo);
            delivered_++;
        }
    }
    // The frame is over when all its bytes are out, or when the chip says it is complete and
    // has nothing left (bytes were lost on the way). Stop, or the chip would restart by
    // itself and deliver the next frame into this one.
    if (framed && (delivered_ >= profile_.frameLength || (payloadReady_ && empty))) {
        payloadReady_ = true;
        bus_.write(kRegOpMode, kModeStandby);
        state_ = State::Standby;
    }
    return n;
}

RxStatus Sx127xCore::status() {
    if (state_ == State::Receiving) {
        if (bus_.read(kRegIrqFlags1) & kIrq1PreambleDetect) {
            preambleSeen_ = true;
        }
        pollFifoFlags();
    }
    RxStatus s;
    s.preambleDetected = preambleSeen_;
    s.frameComplete = profile_.frameLength != 0 && payloadReady_;
    s.overrun = overrun_;
    overrun_ = false;
    return s;
}

float Sx127xCore::rssiDbm() {
    return dbmFromRssiReg(bus_.read(kRegRssiValue));
}

std::optional<std::int32_t> Sx127xCore::afcHz() {
    return hzFromOffsetReg(readOffsetReg(kRegAfcMsb));
}

std::optional<std::int32_t> Sx127xCore::feiHz() {
    return hzFromOffsetReg(readOffsetReg(kRegFeiMsb));
}

RadioStatus Sx127xCore::setAfcOffset(std::int32_t hz) {
    const std::optional<std::int16_t> raw = offsetRegFromHz(hz);
    if (!raw) {
        return RadioStatus::InvalidArgument;
    }
    heldAfc_ = *raw;
    return RadioStatus::Ok;
}

// --- scan ----------------------------------------------------------------------------------

RadioStatus Sx127xCore::scanBegin(std::uint32_t rxBandwidthHz, std::uint16_t averageSamples) {
    const std::uint8_t rxBw = bandwidthReg(rxBandwidthHz);
    const std::optional<std::uint8_t> smoothing = rssiSmoothing(averageSamples);
    if (rxBw == 0 || !smoothing) {
        return RadioStatus::InvalidArgument;
    }
    // rdz scanBegin(), after the setFrequency() of Scanner::scan() had put the chip in standby
    bus_.write(kRegOpMode, kModeStandby);
    bus_.write(kRegPllHop, kPllHopOn);
    bus_.write(kRegRxBw, rxBw);
    bus_.write(kRegRssiConfig, *smoothing);
    const std::uint8_t msb = bus_.read(kRegFrfMsb);
    const std::uint8_t mid = bus_.read(kRegFrfMid);
    const std::uint8_t lsb = bus_.read(kRegFrfLsb);
    scanLastFrf_ = (static_cast<std::uint32_t>(msb) << 16) | (static_cast<std::uint32_t>(mid) << 8) | lsb;
    scanSettleUs_ = scanSettleUs(bandwidthHz(rxBw), averageSamples);
    bus_.write(kRegOpMode, kModeRx);
    configured_ = false;  // RX bandwidth and RSSI averaging are no longer the profile's
    state_ = State::Scanning;
    return RadioStatus::Ok;
}

float Sx127xCore::scanRssi(std::uint32_t hz) {
    if (state_ != State::Scanning) {
        return kNoSignalDbm;
    }
    // rdz scanSetFrequency(): with FastHopOn the write to FrfLsb starts the hop, so that
    // byte is always written and the others only when they change.
    const std::uint32_t frf =
        frfFromHz(static_cast<std::uint32_t>(static_cast<std::int64_t>(hz) + correctionHz_));
    if ((scanLastFrf_ >> 16) != (frf >> 16)) {
        bus_.write(kRegFrfMsb, static_cast<std::uint8_t>(frf >> 16));
    }
    if (((scanLastFrf_ >> 8) & 0xFF) != ((frf >> 8) & 0xFF)) {
        bus_.write(kRegFrfMid, static_cast<std::uint8_t>(frf >> 8));
    }
    bus_.write(kRegFrfLsb, static_cast<std::uint8_t>(frf));
    scanLastFrf_ = frf;
    bus_.delayUs(scanSettleUs_);
    return dbmFromRssiReg(bus_.read(kRegRssiValue));
}

void Sx127xCore::scanEnd() {
    if (state_ != State::Scanning) {
        return;
    }
    bus_.write(kRegPllHop, kPllHopOff);
    bus_.write(kRegOpMode, kModeStandby);
    state_ = State::Standby;
}

}  // namespace cuf
