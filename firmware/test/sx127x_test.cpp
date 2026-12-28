/*
 * The namespace `rdz` below is a transcription of register sequences from
 * rdz_ttgo_sonde RX_FSK/src/SX1278FSK.cpp, DecoderBase.cpp and the setup() functions of
 * RS41.cpp, RS92.cpp, DFM.cpp, M10M20.cpp and MP3H.cpp:
 *
 * Functions for using SX127x in FSK mode (mainly receive)
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * Partially based on the SX1278 libraray for managing Semtech modules
 *  Copyright (C) 2015 Wireless Open Source
 *  http://wirelessopensource.com
 *
 *  SPDX-License-Identifier:    LGPL-2.1-or-later
 *
 * Ported for CUFSonde 0.2 from rdz_ttgo_sonde as the reference the new driver is compared
 * with; the rest of the file is new.
 */
// Sx127xCore against a simulated SX127x: the registers it leaves in the chip for each sonde
// type are compared with what the old firmware's calls leave there, plus conversions,
// FIFO draining, framed and continuous reception, AFC hold and the scan sequence.
#include "cuf/board_radio.hpp"
#include "cuf/sx127x_core.hpp"
#include "cuf/sx127x_regs.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <initializer_list>
#include <span>
#include <vector>

using namespace cuf;
using namespace cuf::sx127x;

namespace {

int checks = 0;

void expect(bool ok) {
    ++checks;
    assert(ok);
}

// --- simulated chip ------------------------------------------------------------------------
// Models what the driver relies on: register storage, FIFO with its flags, PayloadReady in
// fixed-length packet mode with automatic restart once the FIFO has been emptied, FIFO
// clearing through the overrun flag and through sleep mode. It does not model the
// demodulator: test code puts bytes "after the sync word" into the FIFO with air().
class FakeChip : public RegisterBus {
public:
    struct Op {
        enum Kind { Write, Read, Burst, Delay, Reset } kind;
        std::uint8_t reg = 0;
        std::uint32_t value = 0;  // Write: value; Burst: count; Delay: microseconds
        friend bool operator==(const Op &, const Op &) = default;
    };

    std::array<std::uint8_t, 0x80> regs{};
    std::vector<Op> log;
    std::deque<std::uint8_t> fifo;
    bool modeReady = true;       // RegIrqFlags1 ModeReady
    bool opModeStuck = false;    // RegOpMode reads back 0x80 (a chip that stays in LoRa mode)
    bool preamble = false;       // RegIrqFlags1 PreambleDetect
    bool overrun = false;
    bool payloadReady = false;
    std::size_t packetBytes = 0;
    int underflows = 0;          // FIFO reads with nothing in it: the driver must never do it
    std::function<std::uint8_t(std::uint32_t)> rssiAtFrf;

    FakeChip() {
        regs[kRegOpMode] = 0x09;  // reset values
        regs[kRegLna] = 0x20;
        regs[kRegRxConfig] = 0x0E;
        regs[kRegRssiConfig] = 0x02;
        regs[kRegFifoThresh] = 0x8F;
        regs[kRegVersion] = 0x12;
        regs[kRegPllHop] = 0x2D;
    }

    std::uint8_t mode() const { return regs[kRegOpMode] & 0x07; }
    std::size_t payloadLength() const {
        return (static_cast<std::size_t>(regs[kRegPacketConfig2] & 0x07) << 8) |
               regs[kRegPayloadLength];
    }
    std::uint32_t frf() const {
        return (static_cast<std::uint32_t>(regs[kRegFrfMsb]) << 16) |
               (static_cast<std::uint32_t>(regs[kRegFrfMid]) << 8) | regs[kRegFrfLsb];
    }

    // Bytes demodulated after the sync word.
    void air(std::span<const std::uint8_t> bytes) {
        for (const std::uint8_t b : bytes) {
            if (mode() != kModeRx || payloadReady) {
                continue;  // not receiving, or packet complete and not read out yet
            }
            if (fifo.size() >= kFifoSize) {
                overrun = true;
            } else {
                fifo.push_back(b);
            }
            if (payloadLength() != 0 && ++packetBytes == payloadLength()) {
                payloadReady = true;
            }
        }
    }

    std::vector<Op> writes() const {
        std::vector<Op> out;
        for (const Op &op : log) {
            if (op.kind == Op::Write) {
                out.push_back(op);
            }
        }
        return out;
    }
    // Writes and delays, the part of the log whose order matters.
    std::vector<Op> actions() const {
        std::vector<Op> out;
        for (const Op &op : log) {
            if (op.kind != Op::Read) {
                out.push_back(op);
            }
        }
        return out;
    }
    std::uint32_t delayedUs() const {
        std::uint32_t sum = 0;
        for (const Op &op : log) {
            if (op.kind == Op::Delay) {
                sum += op.value;
            }
        }
        return sum;
    }
    std::size_t count(Op::Kind kind) const {
        std::size_t n = 0;
        for (const Op &op : log) {
            n += op.kind == kind;
        }
        return n;
    }

    // --- RegisterBus ---
    std::uint8_t read(std::uint8_t reg) override {
        log.push_back({Op::Read, reg, 0});
        switch (reg) {
            case kRegFifo: return pop();
            case kRegOpMode: return opModeStuck ? 0x80 : regs[reg];
            case kRegIrqFlags1:
                return static_cast<std::uint8_t>((modeReady ? kIrq1ModeReady : 0) |
                                                 (preamble ? kIrq1PreambleDetect : 0));
            case kRegIrqFlags2:
                return static_cast<std::uint8_t>(
                    (fifo.size() >= kFifoSize ? kIrq2FifoFull : 0) |
                    (fifo.empty() ? kIrq2FifoEmpty : 0) |
                    (fifo.size() > (regs[kRegFifoThresh] & 0x3Fu) ? kIrq2FifoLevel : 0) |
                    (overrun ? kIrq2FifoOverrun : 0) | (payloadReady ? kIrq2PayloadReady : 0));
            case kRegRssiValue: return rssiAtFrf ? rssiAtFrf(frf()) : regs[reg];
            default: return regs[reg];
        }
    }

    void write(std::uint8_t reg, std::uint8_t value) override {
        log.push_back({Op::Write, reg, value});
        switch (reg) {
            case kRegOpMode: {
                const std::uint8_t before = mode();
                regs[reg] = value;
                if (mode() == kModeSleep) {
                    fifo.clear();
                    overrun = false;
                }
                if (before == kModeRx && mode() != kModeRx) {
                    preamble = false;
                    payloadReady = false;
                }
                if (before != kModeRx && mode() == kModeRx) {
                    packetBytes = 0;
                }
                break;
            }
            case kRegIrqFlags1:
                if (value & kIrq1PreambleDetect) {
                    preamble = false;
                }
                break;
            case kRegIrqFlags2:
                if (value & kIrq2FifoOverrun) {
                    fifo.clear();
                    overrun = false;
                }
                break;
            default: regs[reg] = value;
        }
    }

    void readFifo(std::span<std::uint8_t> out) override {
        log.push_back({Op::Burst, kRegFifo, static_cast<std::uint32_t>(out.size())});
        for (std::uint8_t &b : out) {
            b = pop();
        }
    }

    void reset() override { log.push_back({Op::Reset, 0, 0}); }
    void delayUs(std::uint32_t us) override { log.push_back({Op::Delay, 0, us}); }

private:
    std::uint8_t pop() {
        if (fifo.empty()) {
            ++underflows;
            return 0;
        }
        const std::uint8_t b = fifo.front();
        fifo.pop_front();
        if (fifo.empty() && payloadReady) {
            payloadReady = false;  // AutoRestartRx: next packet
            packetBytes = 0;
        }
        return b;
    }
};

using Op = FakeChip::Op;

Op W(std::uint8_t reg, std::uint8_t value) { return {Op::Write, reg, value}; }
Op D(std::uint32_t us) { return {Op::Delay, 0, us}; }

// --- the old firmware's register sequences ------------------------------------------------
namespace rdz {

constexpr double kCrystal = 32000000;

// SX1278FSK::setFSK(), without the delays and the read-back
void setFSK(FakeChip &c) {
    c.write(kRegOpMode, 0x00);
    c.write(kRegOpMode, 0x00);
    c.write(kRegOpMode, 0x01);
}

// SX1278FSK::ON()
void on(FakeChip &c, bool rssiSmooth = true) {
    setFSK(c);
    if (rssiSmooth) {
        c.write(kRegRssiConfig, 0x03);
    }
}

// The values SX1278FSK::setBitrate() writes
struct Bitrate {
    std::uint8_t msb, lsb, frac;
    bool fracWrapped;  // the fraction rounded to 16/16 and was masked to 0
};
Bitrate bitrate(float bps) {
    std::uint16_t bitRate = (kCrystal * 1.0) / bps;
    std::uint16_t fracRate = (kCrystal * 16.0) / bps - bitRate * 16 + 0.5;
    return {static_cast<std::uint8_t>((bitRate & 0xFF00) >> 8),
            static_cast<std::uint8_t>(bitRate & 0x00FF), static_cast<std::uint8_t>(fracRate & 0x0F),
            fracRate > 15};
}
void setBitrate(FakeChip &c, float bps) {
    c.write(kRegOpMode, 0x01);
    const Bitrate b = bitrate(bps);
    c.write(kRegBitrateMsb, b.msb);
    c.write(kRegBitrateLsb, b.lsb);
    c.write(kRegBitRateFrac, b.frac);
}

// The value SX1278FSK::setRxBandwidth()/setAFCBandwidth() write
std::uint8_t bandwidth(float bw) {
    std::uint8_t rxbwexp = 1;
    bw = 32000000 / bw / 8;
    while (bw > 31) {
        rxbwexp++;
        bw /= 2.0;
    }
    std::uint8_t rxbwmant = bw < 17 ? 0 : bw < 21 ? 1 : 2;
    return rxbwexp | (rxbwmant << 3);
}
void setRxBandwidth(FakeChip &c, float bw) {
    c.write(kRegOpMode, 0x01);
    c.write(kRegRxBw, bandwidth(bw));
}
void setAFCBandwidth(FakeChip &c, float bw) {
    c.write(kRegOpMode, 0x01);
    c.write(kRegAfcBw, bandwidth(bw));
}

// SX1278FSK::setFrequency() with freqofs 0. `freq` is a float there too.
std::uint32_t frf(float freq) {
    return freq * 1.0 * (1 << 19) / kCrystal;
}
void setFrequency(FakeChip &c, float freq) {
    c.write(kRegOpMode, 0x01);
    const std::uint32_t f = frf(freq);
    c.write(kRegFrfMsb, (f & 0xff0000) >> 16);
    c.write(kRegFrfMid, (f & 0x00ff00) >> 8);
    c.write(kRegFrfLsb, (f & 0x0000ff));
}

void setSyncConf(FakeChip &c, std::uint8_t conf, int len, const char *sync) {
    c.write(kRegSyncConfig, conf);
    for (int i = 0; i < len; i++) {
        c.write(static_cast<std::uint8_t>(kRegSyncValue1 + i), static_cast<std::uint8_t>(sync[i]));
    }
}

void setPacketConfig(FakeChip &c, std::uint8_t conf1, std::uint8_t conf2) {
    c.write(kRegPacketConfig1, conf1);
    c.write(kRegPacketConfig2, conf2);
}

void setPayloadLength(FakeChip &c, int len) {
    std::uint8_t conf2 = c.read(kRegPacketConfig2);
    conf2 = (conf2 & 0xF8) | ((len >> 8) & 0x7);
    c.write(kRegPacketConfig2, conf2);
    c.write(kRegPayloadLength, len & 0xFF);
}

void clearIRQFlags(FakeChip &c) {
    c.write(kRegIrqFlags1, 0xFF);
    c.write(kRegIrqFlags2, 0xFF);
}

void startRX(FakeChip &c) {
    c.write(kRegPllHop, 0x2D);
    c.write(kRegOpMode, 0x05);
}

struct SetupCfg {  // decoderSetupCfg
    std::uint16_t bitrate;
    std::uint8_t rx_cfg, sync_cfg, sync_len;
    const char *sync_data;
    std::uint8_t preamble_cfg;
};

// DecoderBase::setup()
void decoderBaseSetup(FakeChip &c, const SetupCfg &cfg, std::uint16_t agcbw, std::uint16_t rxbw) {
    setFSK(c);
    setBitrate(c, cfg.bitrate);
    setAFCBandwidth(c, agcbw);
    setRxBandwidth(c, rxbw);
    c.write(kRegRxConfig, cfg.rx_cfg);
    setSyncConf(c, cfg.sync_cfg, cfg.sync_len, cfg.sync_data);
    c.write(kRegPreambleDetect, cfg.preamble_cfg);
}

// Bandwidth defaults of Sonde.cpp defaultConfig(): rs41 agcbw 12500 rxbw 6300, rs92 rxbw
// 12500, dfm agcbw 20800 rxbw 10400, m10m20 agcbw 20800 rxbw 12500, mp3h agcbw 12500 rxbw
// 12500.

// RS41::setup() followed by the radio part of RS41::receive() up to RX
void rs41(FakeChip &c, float freq) {
    on(c);
    decoderBaseSetup(c, {4800, 0x1E, 0x57, 8, "\x08\x6D\x53\x88\x44\x69\x48\x1F", 0xA8}, 12500, 6300);
    setPacketConfig(c, 0x08, 0x40);
    setFrequency(c, freq);
    clearIRQFlags(c);
    setPayloadLength(c, 320 - 8);  // RS41MAXLEN-8
    c.write(kRegOpMode, 0x05);     // receivePacketTimeout() -> receive()
}

// RS92::setup(): rxbw is used for both bandwidths
void rs92(FakeChip &c, float freq) {
    on(c);
    decoderBaseSetup(c, {4800, 0x1E, 0x70, 2, "\x66\x65", 0xA8}, 12500, 12500);
    setPacketConfig(c, 0x08, 0x40);
    setFrequency(c, freq);
    clearIRQFlags(c);
    setPayloadLength(c, 0);
    startRX(c);
}

// DFM::setup()
void dfm(FakeChip &c, float freq) {
    on(c);
    decoderBaseSetup(c, {2500, 0x1E, 0x70, 2, "\xAA\xAA", 0xA8}, 20800, 10400);
    setPacketConfig(c, 0x08, 0x40);
    setPayloadLength(c, 0);
    setFrequency(c, freq);
    clearIRQFlags(c);
    startRX(c);
}

// M10M20::setup(), step 1 ("Tentative AFC mode") up to RX
void m10Acquire(FakeChip &c, float freq) {
    on(c, false);
    setFSK(c);
    setFrequency(c, freq);
    setAFCBandwidth(c, 20800);
    setRxBandwidth(c, 12500);
    clearIRQFlags(c);
    setBitrate(c, 4800);
    c.write(kRegPreambleDetect, 0x80 | 0x20 | 0x0A);
    c.write(kRegRxConfig, 0x10 | 0x08 | 0x06);
    setPacketConfig(c, 0x08, 0x40);
    setPayloadLength(c, 0);
    startRX(c);
}

// M10M20::setup(), step 2 ("Real reception"), run after step 1 found a preamble
void m10Main(FakeChip &c) {
    decoderBaseSetup(c, {9600, 0x00, 0x70, 1, "\x66\x66", 0x00 | 0x00 | 0x1F}, 20800, 12500);
    setPacketConfig(c, 0x08, 0x40);
    setPayloadLength(c, 0);
    const std::uint16_t afc = (c.read(kRegAfcMsb) << 8) | c.read(kRegAfcLsb);  // getRawAFC()
    startRX(c);
    c.delayUs(5000);                    // delay(5)
    c.write(kRegAfcMsb, afc >> 8);      // setRawAFC()
    c.write(kRegAfcLsb, afc & 0xFF);
}

// MP3H::setup()
void mp3h(FakeChip &c, float freq) {
    on(c);
    setFSK(c);
    setFrequency(c, freq);
    setAFCBandwidth(c, 12500);
    setRxBandwidth(c, 12500);
    decoderBaseSetup(c, {2400, 0x00, 0x70, 1, "\x66\x66", 0x00 | 0x00 | 0x1F}, 12500, 12500);
    setPacketConfig(c, 0x08, 0x40);
    setPayloadLength(c, 0);
    const std::uint16_t afc = (c.read(kRegAfcMsb) << 8) | c.read(kRegAfcLsb);
    startRX(c);
    c.delayUs(50000);
    c.write(kRegAfcMsb, afc >> 8);
    c.write(kRegAfcLsb, afc & 0xFF);
}

}  // namespace rdz

// --- the profiles of the table in decoder.hpp ---------------------------------------------

const PreambleDetector kDetector16x8{.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 8};

RadioProfile rs41Profile() {
    return {.bitRate = 4800,
            .rxBandwidthHz = 6300,
            .afcBandwidthHz = 12500,
            .sync = {0x08, 0x6D, 0x53, 0x88, 0x44, 0x69, 0x48, 0x1F},
            .preamblePattern = PreamblePattern::OneZero,
            .preamble = kDetector16x8,
            .afc = AfcMode::Auto,
            .autoGain = true,
            .frameLength = 312,
            .rssiAverageSamples = 16};
}

RadioProfile rs92Profile() {
    return {.bitRate = 4800,
            .rxBandwidthHz = 12500,
            .afcBandwidthHz = 12500,
            .sync = {0x66},
            .preamblePattern = PreamblePattern::ZeroOne,
            .preamble = kDetector16x8,
            .afc = AfcMode::Auto,
            .autoGain = true,
            .frameLength = 0,
            .rssiAverageSamples = 16};
}

RadioProfile dfmProfile() {
    RadioProfile p = rs92Profile();
    p.bitRate = 2500;
    p.rxBandwidthHz = 10400;
    p.afcBandwidthHz = 20800;
    p.sync = {0xAA};
    return p;
}

RadioProfile m10AcquireProfile() {
    RadioProfile p = rs92Profile();
    p.afcBandwidthHz = 20800;
    p.preamble.toleranceQuarterBits = 10;
    p.rssiAverageSamples = 8;
    return p;
}

RadioProfile m10MainProfile() {
    return {.bitRate = 9600,
            .rxBandwidthHz = 12500,
            .afcBandwidthHz = 20800,
            .sync = {0x66},
            .preamblePattern = PreamblePattern::ZeroOne,
            .preamble = {},
            .afc = AfcMode::Hold,
            .autoGain = false,
            .frameLength = 0,
            .rssiAverageSamples = 8};
}

RadioProfile mp3hProfile() {
    RadioProfile p = m10MainProfile();
    p.bitRate = 2400;
    p.afcBandwidthHz = 12500;
    p.rssiAverageSamples = 16;
    return p;
}

// Registers that make up the receiver set-up. SyncValue2..8 are compared up to the sync size
// the chip uses (RegSyncConfig bits 2..0), see compare().
constexpr std::array<std::uint8_t, 19> kSetupRegs{
    kRegOpMode, kRegBitrateMsb, kRegBitrateLsb, kRegBitRateFrac, kRegFrfMsb, kRegFrfMid,
    kRegFrfLsb, kRegLna, kRegRxConfig, kRegRssiConfig, kRegRxBw, kRegAfcBw, kRegPreambleDetect,
    kRegSyncConfig, kRegPacketConfig1, kRegPacketConfig2, kRegPayloadLength, kRegFifoThresh,
    kRegPllHop};

// True if both chips hold the same receiver set-up. `syncToo` is false for the one case in
// which the old firmware did not write the sync registers at all (M10/M20 step 1).
bool sameSetup(const FakeChip &a, const FakeChip &b, bool syncToo = true) {
    bool same = true;
    for (const std::uint8_t reg : kSetupRegs) {
        if (reg == kRegSyncConfig && !syncToo) {
            continue;
        }
        if (a.regs[reg] != b.regs[reg]) {
            std::printf("register 0x%02X: new 0x%02X, rdz 0x%02X\n", reg, a.regs[reg], b.regs[reg]);
            same = false;
        }
    }
    if (syncToo) {
        const int size = (a.regs[kRegSyncConfig] & 0x07) + 1;
        for (int i = 0; i < size; i++) {
            if (a.regs[kRegSyncValue1 + i] != b.regs[kRegSyncValue1 + i]) {
                std::printf("sync value %d differs\n", i + 1);
                same = false;
            }
        }
    }
    return same;
}

// One register's final value.
struct Reg {
    std::uint8_t reg, value;
};

void expectRegs(const FakeChip &chip, std::initializer_list<Reg> expected) {
    for (const Reg &r : expected) {
        if (chip.regs[r.reg] != r.value) {
            std::printf("register 0x%02X is 0x%02X, expected 0x%02X\n", r.reg, chip.regs[r.reg],
                        r.value);
        }
        expect(chip.regs[r.reg] == r.value);
    }
}

std::vector<std::uint8_t> ramp(std::size_t n, std::uint8_t first = 0) {
    std::vector<std::uint8_t> v(n);
    for (std::size_t i = 0; i < n; i++) {
        v[i] = static_cast<std::uint8_t>(first + i);
    }
    return v;
}

// --- tests ---------------------------------------------------------------------------------

void testFrequency() {
    // Frf = floor(hz * 2^19 / 32 MHz) = floor(hz * 256 / 15625); one step is 61.035 Hz.
    expect(Sx127xCore::frfFromHz(400000000) == 0x640000);
    expect(Sx127xCore::frfFromHz(403000000) == 0x64C000);
    expect(Sx127xCore::frfFromHz(404500000) == 0x652000);
    expect(Sx127xCore::frfFromHz(406000000) == 0x658000);
    expect(Sx127xCore::frfFromHz(402700000) == 6597836);  // 6597836.8, truncated as rdz did
    expect(Sx127xCore::hzFromFrf(0x64C000) == 403000000);

    // Against the old expression. rdz carried the frequency in a `float`, which near 400 MHz
    // only holds multiples of 32 Hz; the old result is therefore the exact one for a
    // frequency up to 16 Hz away, i.e. the same or one step off. With the float's own value
    // as input both agree exactly.
    int oneOff = 0;
    for (std::uint32_t hz = 400000000; hz <= 406000000; hz += 1000) {
        const std::uint32_t ours = Sx127xCore::frfFromHz(hz);
        const std::uint32_t exact = static_cast<std::uint32_t>(hz * 1.0 * (1 << 19) / 32000000);
        expect(ours == exact);
        const std::uint32_t old = rdz::frf(static_cast<float>(hz));
        expect(old == ours || old + 1 == ours || old == ours + 1);
        oneOff += old != ours;
        const float asFloat = static_cast<float>(hz);
        expect(rdz::frf(asFloat) == Sx127xCore::frfFromHz(static_cast<std::uint32_t>(asFloat)));
        expect(Sx127xCore::hzFromFrf(ours) <= hz && hz - Sx127xCore::hzFromFrf(ours) < 62);
    }
    std::printf("frf: %d of 6001 kHz steps differ by one 61 Hz step from rdz's float result\n",
                oneOff);

    // setFrequency(): standby, then the three Frf bytes; the crystal correction is added.
    FakeChip chip;
    Sx127xCore radio(chip);
    expect(radio.setFrequency(402700000) == RadioStatus::Ok);
    expect(chip.writes() == std::vector<Op>{W(kRegOpMode, 0x01), W(kRegFrfMsb, 0x64),
                                             W(kRegFrfMid, 0xAC), W(kRegFrfLsb, 0xCC)});
    FakeChip old;
    rdz::setFrequency(old, 402700000);
    expect(old.writes() == chip.writes());

    radio.setFrequencyCorrectionHz(-2500);
    expect(radio.frequencyCorrectionHz() == -2500);
    expect(radio.setFrequency(403000000) == RadioStatus::Ok);
    expect(chip.frf() == Sx127xCore::frfFromHz(402997500));
    expect(radio.setFrequency(0) == RadioStatus::InvalidArgument);
    expect(radio.setFrequency(1100000000) == RadioStatus::InvalidArgument);
}

void testBitrate() {
    // divider = 32 MHz / bit rate, in 1/16 units:
    //   4800: 6666.67 -> 6666 = 0x1A0A, fraction 0.67 * 16 = 10.7 -> 11
    //   2500: 12800 = 0x3200 exactly
    //   9600: 3333.33 -> 3333 = 0x0D05, fraction 5.3 -> 5
    //   2400: 13333.33 -> 13333 = 0x3415, fraction 5.3 -> 5
    expect(Sx127xCore::bitrateDivider16(4800) == ((0x1A0Au << 4) | 11));
    expect(Sx127xCore::bitrateDivider16(2500) == (0x3200u << 4));
    expect(Sx127xCore::bitrateDivider16(9600) == ((0x0D05u << 4) | 5));
    expect(Sx127xCore::bitrateDivider16(2400) == ((0x3415u << 4) | 5));
    expect(Sx127xCore::bitrateDivider16(1199) == 0);
    expect(Sx127xCore::bitrateDivider16(300001) == 0);

    // Same as the old code for every rate, except where its fraction rounded up to 16/16
    // and was masked to 0 (an error of one whole divider step there; here it carries).
    int wrapped = 0;
    for (std::uint32_t bps = 1200; bps <= 300000; bps++) {
        const rdz::Bitrate old = rdz::bitrate(static_cast<float>(bps));
        const std::uint32_t ours = Sx127xCore::bitrateDivider16(bps);
        const std::uint32_t oldValue = (static_cast<std::uint32_t>(old.msb) << 12) |
                                       (static_cast<std::uint32_t>(old.lsb) << 4) | old.frac;
        if (old.fracWrapped) {
            ++wrapped;
            expect(ours == oldValue + 16);
        } else {
            expect(ours == oldValue);
        }
    }
    for (const std::uint32_t bps : {4800u, 2500u, 9600u, 2400u}) {
        expect(!rdz::bitrate(static_cast<float>(bps)).fracWrapped);
    }
    std::printf("bit rate: rdz's fraction wraps for %d of 298801 rates, none of them used\n",
                wrapped);
}

void testBandwidth() {
    // x = 32 MHz / bw / 8, halved until <= 31 (exponent counts up from 1); mantissa code
    // 0 (16) for x < 17, 1 (20) for x < 21, else 2 (24); bandwidth = 32 MHz / (mant * 2^(exp+2))
    //   6300:  634.9 -> 19.84 after 5 halvings: exp 6, mant 20 -> 0x0E, 6250 Hz
    //   12500: 320 -> 20: exp 5, mant 20 -> 0x0D, 12500 Hz
    //   10400: 384.6 -> 24.04: exp 5, mant 24 -> 0x15, 10416 Hz
    //   20800: 192.3 -> 24.04: exp 4, mant 24 -> 0x14, 20833 Hz
    expect(Sx127xCore::bandwidthReg(6300) == 0x0E);
    expect(Sx127xCore::bandwidthReg(12500) == 0x0D);
    expect(Sx127xCore::bandwidthReg(10400) == 0x15);
    expect(Sx127xCore::bandwidthReg(20800) == 0x14);
    expect(Sx127xCore::bandwidthHz(0x0E) == 6250);
    expect(Sx127xCore::bandwidthHz(0x0D) == 12500);
    expect(Sx127xCore::bandwidthHz(0x15) == 10416);
    expect(Sx127xCore::bandwidthHz(0x14) == 20833);
    expect(Sx127xCore::bandwidthReg(2599) == 0);
    expect(Sx127xCore::bandwidthReg(250001) == 0);
    expect(Sx127xCore::bandwidthReg(250000) == 0x01);
    for (std::uint32_t bw = 2600; bw <= 250000; bw++) {
        const std::uint8_t reg = Sx127xCore::bandwidthReg(bw);
        expect(reg == rdz::bandwidth(static_cast<float>(bw)));
        expect((reg & 0x07) >= 1 && (reg >> 3) <= 2);
    }
}

void testOffsetAndRssi() {
    // rdz getAFC()/getFEI(): (int32_t)(int16 register * 61.03515625)
    expect(Sx127xCore::hzFromOffsetReg(0) == 0);
    expect(Sx127xCore::hzFromOffsetReg(1) == 61);
    expect(Sx127xCore::hzFromOffsetReg(-1) == -61);
    expect(Sx127xCore::hzFromOffsetReg(100) == 6103);
    expect(Sx127xCore::hzFromOffsetReg(-48) == -2929);
    // Hz -> register -> Hz gives back every value the chip can report.
    for (int raw = INT16_MIN; raw <= INT16_MAX; raw++) {
        const std::int32_t hz = Sx127xCore::hzFromOffsetReg(static_cast<std::int16_t>(raw));
        expect(hz == static_cast<std::int32_t>(raw * (32000000 * 1.0 / (1 << 19))));
        expect(Sx127xCore::offsetRegFromHz(hz) == static_cast<std::int16_t>(raw));
    }
    expect(Sx127xCore::offsetRegFromHz(30) == 0);
    expect(Sx127xCore::offsetRegFromHz(31) == 1);
    expect(Sx127xCore::offsetRegFromHz(-31) == -1);
    expect(!Sx127xCore::offsetRegFromHz(2100000));
    expect(!Sx127xCore::offsetRegFromHz(-2100000));

    FakeChip chip;
    Sx127xCore radio(chip);
    chip.regs[kRegAfcMsb] = 0xFF;  // -48
    chip.regs[kRegAfcLsb] = 0xD0;
    chip.regs[kRegFeiMsb] = 0x00;  // +100
    chip.regs[kRegFeiLsb] = 0x64;
    expect(radio.afcHz() == -2929);
    expect(radio.feiHz() == 6103);

    // RSSI register: 0.5 dB steps below 0 dBm (rdz showed -getRSSI()/2).
    chip.regs[kRegRssiValue] = 181;
    expect(radio.rssiDbm() == -90.5f);
    // 0 is what the register holds before the first measurement after sleep: never 0 dBm.
    expect(Sx127xCore::dbmFromRssiReg(0) == Sx127xCore::kNoSignalDbm);
    expect(Sx127xCore::dbmFromRssiReg(1) == -0.5f);
    chip.regs[kRegRssiValue] = 0;
    expect(radio.rssiDbm() == Sx127xCore::kNoSignalDbm);
    expect(Sx127xCore::dbmFromRssiReg(255) == -127.5f);

    expect(Sx127xCore::rssiSmoothing(2) == 0);
    expect(Sx127xCore::rssiSmoothing(8) == 2);
    expect(Sx127xCore::rssiSmoothing(16) == 3);  // the 0x03 of rdz ON()
    expect(Sx127xCore::rssiSmoothing(256) == 7);
    expect(!Sx127xCore::rssiSmoothing(12));
    expect(!Sx127xCore::rssiSmoothing(1));
    expect(!Sx127xCore::rssiSmoothing(512));
}

void testBegin() {
    {
        FakeChip chip;
        Sx127xCore radio(chip);
        expect(radio.begin() == RadioStatus::Ok);
        // reset, sleep twice (leaves LoRa mode), 2 ms, standby, hop off, maximum LNA gain
        expect(chip.actions() ==
               std::vector<Op>{{Op::Reset, 0, 0}, W(kRegOpMode, 0x00), W(kRegOpMode, 0x00), D(2000),
                               W(kRegOpMode, 0x01), W(kRegPllHop, 0x2D), W(kRegLna, 0x20)});
        const RadioCaps caps = radio.capabilities();
        expect(caps.continuousStream && caps.maxFrameLength == 2047 && caps.preambleDetector &&
               caps.automaticAfc && caps.afcReadout);
        // Nothing can be received before configure().
        expect(radio.startReceive() == RadioStatus::InvalidArgument);
    }
    {
        FakeChip chip;
        chip.regs[kRegVersion] = 0x00;  // no chip: MISO low
        Sx127xCore radio(chip);
        expect(radio.begin() == RadioStatus::HardwareError);
        expect(chip.writes().empty());
    }
    {
        FakeChip chip;
        chip.opModeStuck = true;
        Sx127xCore radio(chip);
        expect(radio.begin() == RadioStatus::HardwareError);
        expect(radio.configure(rs41Profile()) == RadioStatus::HardwareError);
    }
    {
        // A chip that never reports ModeReady gets the 100 ms rdz always waited.
        FakeChip chip;
        chip.modeReady = false;
        Sx127xCore radio(chip);
        expect(radio.begin() == RadioStatus::Ok);
        expect(chip.delayedUs() == 2000 + 100 * 1000);
    }
}

// Runs configure + setFrequency + startReceive on a fresh chip.
struct Rig {
    FakeChip chip;
    Sx127xCore radio{chip};

    explicit Rig(const RadioProfile &profile, std::uint32_t hz = 403000000) {
        expect(radio.begin() == RadioStatus::Ok);
        expect(radio.configure(profile) == RadioStatus::Ok);
        expect(chip.mode() == kModeStandby);  // configure() leaves the radio in standby
        expect(radio.setFrequency(hz) == RadioStatus::Ok);
        chip.log.clear();
    }
    void start() { expect(radio.startReceive() == RadioStatus::Ok); }
};

// For each sonde type: the registers after the new driver's calls equal those after the old
// firmware's calls, and equal the values worked out by hand from the old source.
void testProfileRegisters() {
    const float freq = 403000000;  // exact in a float, so Frf is identical too

    {
        // RS41: rs41SetupCfg {4800, rx 0x1E, sync 0x57 + 8 bytes, preamble 0xA8}, bandwidths
        // agc 12500 / rx 6300, setPacketConfig(0x08, 0x40), setPayloadLength(312):
        // 312 = 0x138 -> PacketConfig2 0x40 | 1, PayloadLength 0x38.
        // 0x57 = AutoRestartRx on | preamble 0xAA | sync on | size 8.
        // 0x1E = AFC auto | AGC auto | trigger on preamble. 0xA8 = detector on, 2 bytes, tol 8.
        Rig rig(rs41Profile());
        rig.start();
        FakeChip old;
        rdz::rs41(old, freq);
        expect(sameSetup(rig.chip, old));
        expectRegs(rig.chip,
                   {{kRegBitrateMsb, 0x1A}, {kRegBitrateLsb, 0x0A}, {kRegBitRateFrac, 0x0B},
                    {kRegAfcBw, 0x0D}, {kRegRxBw, 0x0E}, {kRegRxConfig, 0x1E},
                    {kRegSyncConfig, 0x57}, {kRegSyncValue1, 0x08}, {kRegSyncValue1 + 1, 0x6D},
                    {kRegSyncValue1 + 2, 0x53}, {kRegSyncValue1 + 3, 0x88},
                    {kRegSyncValue1 + 4, 0x44}, {kRegSyncValue1 + 5, 0x69},
                    {kRegSyncValue1 + 6, 0x48}, {kRegSyncValue1 + 7, 0x1F},
                    {kRegPreambleDetect, 0xA8}, {kRegPacketConfig1, 0x08},
                    {kRegPacketConfig2, 0x41}, {kRegPayloadLength, 0x38}, {kRegRssiConfig, 0x03},
                    {kRegFrfMsb, 0x64}, {kRegFrfMid, 0xC0}, {kRegFrfLsb, 0x00},
                    {kRegOpMode, 0x05}, {kRegLna, 0x20}, {kRegPllHop, 0x2D}});

        // The extended frame: 510 = 0x1FE.
        RadioProfile ext = rs41Profile();
        ext.frameLength = 510;
        Rig rigExt(ext);
        expectRegs(rigExt.chip, {{kRegPacketConfig2, 0x41}, {kRegPayloadLength, 0xFE}});
    }
    {
        // RS92: rs92SetupCfg {4800, 0x1E, sync 0x70 + "\x66\x65" (size 1: only 0x66 is
        // compared by the chip), 0xA8}, both bandwidths 12500, payload length 0 (unlimited).
        // 0x70 = AutoRestartRx on | preamble 0x55 | sync on | size 1.
        Rig rig(rs92Profile());
        rig.start();
        FakeChip old;
        rdz::rs92(old, freq);
        expect(sameSetup(rig.chip, old));
        expectRegs(rig.chip,
                   {{kRegBitrateMsb, 0x1A}, {kRegBitrateLsb, 0x0A}, {kRegBitRateFrac, 0x0B},
                    {kRegAfcBw, 0x0D}, {kRegRxBw, 0x0D}, {kRegRxConfig, 0x1E},
                    {kRegSyncConfig, 0x70}, {kRegSyncValue1, 0x66}, {kRegPreambleDetect, 0xA8},
                    {kRegPacketConfig1, 0x08}, {kRegPacketConfig2, 0x40},
                    {kRegPayloadLength, 0x00}, {kRegRssiConfig, 0x03}, {kRegOpMode, 0x05}});
        // The one register that differs: rdz also wrote the unused second sync byte.
        expect(old.regs[kRegSyncValue1 + 1] == 0x65 && rig.chip.regs[kRegSyncValue1 + 1] == 0x00);
    }
    {
        // DFM: DFMSetupCfg {2500, 0x1E, 0x70 + "\xAA\xAA", 0xA8}, agc 20800 / rx 10400.
        Rig rig(dfmProfile());
        rig.start();
        FakeChip old;
        rdz::dfm(old, freq);
        expect(sameSetup(rig.chip, old));
        expectRegs(rig.chip,
                   {{kRegBitrateMsb, 0x32}, {kRegBitrateLsb, 0x00}, {kRegBitRateFrac, 0x00},
                    {kRegAfcBw, 0x14}, {kRegRxBw, 0x15}, {kRegRxConfig, 0x1E},
                    {kRegSyncConfig, 0x70}, {kRegSyncValue1, 0xAA}, {kRegPreambleDetect, 0xA8},
                    {kRegPacketConfig1, 0x08}, {kRegPacketConfig2, 0x40},
                    {kRegPayloadLength, 0x00}, {kRegRssiConfig, 0x03}, {kRegOpMode, 0x05}});
    }
    {
        // M10/M20 step 1: 4800 bit/s, preamble 0x80|0x20|0x0A = 0xAA (on, 2 bytes, tol 10),
        // rx config 0x1E, agc 20800 / rx 12500. ON(false) left RegRssiConfig alone: 0x02
        // after reset = 8 samples, which is what the acquire profile asks for.
        // rdz did not write the sync registers in this step (they kept the previous sonde
        // type's values), so they are left out of the comparison.
        Rig rig(m10AcquireProfile());
        rig.start();
        FakeChip old;
        rdz::m10Acquire(old, freq);
        expect(sameSetup(rig.chip, old, false));
        expectRegs(rig.chip,
                   {{kRegBitrateMsb, 0x1A}, {kRegBitrateLsb, 0x0A}, {kRegBitRateFrac, 0x0B},
                    {kRegAfcBw, 0x14}, {kRegRxBw, 0x0D}, {kRegRxConfig, 0x1E},
                    {kRegPreambleDetect, 0xAA}, {kRegPacketConfig1, 0x08},
                    {kRegPacketConfig2, 0x40}, {kRegPayloadLength, 0x00},
                    {kRegRssiConfig, 0x02}, {kRegOpMode, 0x05}});

        // Step 2 on the same chips, the way RxSession::open() does it: preamble found, AFC
        // read, standby, main profile, setAfcOffset(), startReceive().
        // m10m20SetupCfg {9600, rx 0x00, 0x70 + "\x66", preamble 0x1F (off)}.
        rig.chip.regs[kRegAfcMsb] = old.regs[kRegAfcMsb] = 0xFF;  // AFC found -2929 Hz (-48)
        rig.chip.regs[kRegAfcLsb] = old.regs[kRegAfcLsb] = 0xD0;
        rig.chip.preamble = true;
        expect(rig.radio.status().preambleDetected);
        const std::int32_t afc = rig.radio.afcHz().value();
        expect(afc == -2929);
        rig.radio.standby();
        expect(rig.radio.configure(m10MainProfile()) == RadioStatus::Ok);
        expect(rig.radio.setAfcOffset(afc) == RadioStatus::Ok);
        rig.chip.regs[kRegAfcMsb] = 0;  // whatever the chip does to it: the driver must not
        rig.chip.regs[kRegAfcLsb] = 0;  // depend on the register having kept the value
        rig.chip.log.clear();
        rig.start();
        rdz::m10Main(old);
        expect(sameSetup(rig.chip, old));
        expect(rig.chip.regs[kRegAfcMsb] == 0xFF && rig.chip.regs[kRegAfcLsb] == 0xD0);
        expect(old.regs[kRegAfcMsb] == 0xFF && old.regs[kRegAfcLsb] == 0xD0);
        expectRegs(rig.chip,
                   {{kRegBitrateMsb, 0x0D}, {kRegBitrateLsb, 0x05}, {kRegBitRateFrac, 0x05},
                    {kRegAfcBw, 0x14}, {kRegRxBw, 0x0D}, {kRegRxConfig, 0x00},
                    {kRegSyncConfig, 0x70}, {kRegSyncValue1, 0x66}, {kRegPreambleDetect, 0x1F},
                    {kRegPacketConfig1, 0x08}, {kRegPacketConfig2, 0x40},
                    {kRegPayloadLength, 0x00}, {kRegRssiConfig, 0x02}, {kRegOpMode, 0x05}});
        // RX, 5 ms, AFC written back: the tail of both logs is the same.
        const std::vector<Op> tail{W(kRegPllHop, 0x2D), W(kRegOpMode, 0x05), D(5000),
                                   W(kRegAfcMsb, 0xFF), W(kRegAfcLsb, 0xD0)};
        const std::vector<Op> ours = rig.chip.actions();
        const std::vector<Op> theirs = old.actions();
        expect(ours.size() >= tail.size() && theirs.size() >= tail.size());
        expect(std::vector<Op>(ours.end() - 5, ours.end()) == tail);
        expect(std::vector<Op>(theirs.end() - 5, theirs.end()) == tail);
    }
    {
        // MP3-H1: mp3hSetupCfg {2400, rx 0x00, 0x70 + "\x66", preamble 0x1F}, both
        // bandwidths 12500. rdz wrote back whatever RegAfc held (no acquire step) after
        // 50 ms; the driver writes the held offset (0 unless set) after 5 ms.
        Rig rig(mp3hProfile());
        rig.start();
        FakeChip old;
        rdz::mp3h(old, freq);
        expect(sameSetup(rig.chip, old));
        expectRegs(rig.chip,
                   {{kRegBitrateMsb, 0x34}, {kRegBitrateLsb, 0x15}, {kRegBitRateFrac, 0x05},
                    {kRegAfcBw, 0x0D}, {kRegRxBw, 0x0D}, {kRegRxConfig, 0x00},
                    {kRegSyncConfig, 0x70}, {kRegSyncValue1, 0x66}, {kRegPreambleDetect, 0x1F},
                    {kRegPacketConfig1, 0x08}, {kRegPacketConfig2, 0x40},
                    {kRegPayloadLength, 0x00}, {kRegRssiConfig, 0x03}, {kRegOpMode, 0x05},
                    {kRegAfcMsb, 0x00}, {kRegAfcLsb, 0x00}});
    }
}

void testConfigure() {
    // The write sequence of configure(), in the order of DecoderBase::setup(), for RS41.
    FakeChip chip;
    Sx127xCore radio(chip);
    expect(radio.begin() == RadioStatus::Ok);
    expect(radio.setFrequency(404000000) == RadioStatus::Ok);
    expect(radio.setAfcOffset(1000) == RadioStatus::Ok);
    const std::uint32_t frf = chip.frf();
    chip.log.clear();
    expect(radio.configure(rs41Profile()) == RadioStatus::Ok);
    expect(chip.actions() ==
           std::vector<Op>{W(kRegOpMode, 0x00), W(kRegOpMode, 0x00), D(2000), W(kRegOpMode, 0x01),
                           W(kRegBitrateMsb, 0x1A), W(kRegBitrateLsb, 0x0A), W(kRegBitRateFrac, 0x0B),
                           W(kRegAfcBw, 0x0D), W(kRegRxBw, 0x0E), W(kRegRxConfig, 0x1E),
                           W(kRegSyncConfig, 0x57), W(0x28, 0x08), W(0x29, 0x6D), W(0x2A, 0x53),
                           W(0x2B, 0x88), W(0x2C, 0x44), W(0x2D, 0x69), W(0x2E, 0x48),
                           W(0x2F, 0x1F), W(kRegPreambleDetect, 0xA8), W(kRegPacketConfig1, 0x08),
                           W(kRegPacketConfig2, 0x41), W(kRegPayloadLength, 0x38),
                           W(kRegFifoThresh, 0x8F), W(kRegRssiConfig, 0x03)});
    expect(chip.frf() == frf);  // configure() does not change the frequency

    // RxConfig for the other combinations of automatic AFC and AGC.
    RadioProfile p = rs92Profile();
    p.autoGain = false;
    expect(radio.configure(p) == RadioStatus::Ok);
    expect(chip.regs[kRegRxConfig] == 0x16);
    p.autoGain = true;
    p.afc = AfcMode::Hold;
    expect(radio.configure(p) == RadioStatus::Ok);
    expect(chip.regs[kRegRxConfig] == 0x0E);
    // Preamble detector sizes.
    p.preamble.lengthBits = 8;
    p.preamble.toleranceQuarterBits = 0;
    expect(radio.configure(p) == RadioStatus::Ok);
    expect(chip.regs[kRegPreambleDetect] == 0x80);
    p.preamble.lengthBits = 24;
    p.preamble.toleranceQuarterBits = 31;
    expect(radio.configure(p) == RadioStatus::Ok);
    expect(chip.regs[kRegPreambleDetect] == 0xDF);
    // RSSI averaging.
    // RSSI averaging. (256 samples, RssiSmoothing 7, cannot be asked for: the profile's
    // field is 8 bits wide.)
    p.rssiAverageSamples = 128;
    expect(radio.configure(p) == RadioStatus::Ok);
    expect(chip.regs[kRegRssiConfig] == 0x06);

    // Refused values leave the chip untouched.
    chip.log.clear();
    const auto refused = [&](const std::function<void(RadioProfile &)> &change) {
        RadioProfile bad = rs41Profile();
        change(bad);
        return radio.configure(bad) == RadioStatus::InvalidArgument;
    };
    expect(refused([](RadioProfile &b) { b.bitRate = 600; }));
    expect(refused([](RadioProfile &b) { b.bitRate = 400000; }));
    expect(refused([](RadioProfile &b) { b.rxBandwidthHz = 1000; }));
    expect(refused([](RadioProfile &b) { b.afcBandwidthHz = 300000; }));
    expect(refused([](RadioProfile &b) { b.preamble.lengthBits = 12; }));
    expect(refused([](RadioProfile &b) { b.preamble.toleranceQuarterBits = 32; }));
    expect(refused([](RadioProfile &b) { b.frameLength = 2048; }));
    expect(refused([](RadioProfile &b) { b.sync.length = 0; }));
    expect(refused([](RadioProfile &b) { b.rssiAverageSamples = 12; }));
    expect(refused([](RadioProfile &b) { b.preamble.enabled = false; }));  // AFC auto needs it
    expect(chip.log.empty());
    RadioProfile longest = rs41Profile();
    longest.frameLength = 2047;
    expect(radio.configure(longest) == RadioStatus::Ok);
    expectRegs(chip, {{kRegPacketConfig2, 0x47}, {kRegPayloadLength, 0xFF}});
}

void testStartReceive() {
    // Automatic AFC: standby, flags and FIFO cleared, hop off, RX. No AFC write.
    Rig rig(rs92Profile());
    rig.chip.fifo.assign(5, 0xEE);  // stale bytes
    rig.start();
    expect(rig.chip.actions() == std::vector<Op>{W(kRegOpMode, 0x01), W(kRegIrqFlags1, 0xFF),
                                                  W(kRegIrqFlags2, 0xFF), W(kRegPllHop, 0x2D),
                                                  W(kRegOpMode, 0x05)});
    expect(rig.chip.fifo.empty());

    // Preamble flag is remembered until the next startReceive(), although the chip drops it.
    expect(!rig.radio.status().preambleDetected);
    rig.chip.preamble = true;
    expect(rig.radio.status().preambleDetected);
    rig.chip.preamble = false;
    expect(rig.radio.status().preambleDetected);
    rig.start();
    expect(!rig.radio.status().preambleDetected);

    // standby() stops and drops what was not read.
    const std::vector<std::uint8_t> bytes = ramp(4);
    rig.chip.air(bytes);
    rig.radio.standby();
    expect(rig.chip.mode() == kModeStandby);
    std::array<std::uint8_t, 8> buf;
    expect(rig.radio.read(buf) == 0);
    rig.start();
    expect(rig.radio.read(buf) == 0);

    // A chip that does not go to RX.
    rig.chip.opModeStuck = true;
    expect(rig.radio.startReceive() == RadioStatus::HardwareError);
}

void testAfcHold() {
    Rig rig(m10MainProfile());
    // Power-up value is 0.
    rig.start();
    expect(rig.chip.actions() ==
           std::vector<Op>{W(kRegOpMode, 0x01), W(kRegIrqFlags1, 0xFF), W(kRegIrqFlags2, 0xFF),
                           W(kRegPllHop, 0x2D), W(kRegOpMode, 0x05),
                           D(Sx127xCore::kAfcHoldDelayUs), W(kRegAfcMsb, 0x00), W(kRegAfcLsb, 0x00)});

    // +3000 Hz = 49.15 steps -> 49 = 0x0031; takes effect at the next startReceive() and is
    // kept over configure() and further starts.
    expect(rig.radio.setAfcOffset(3000) == RadioStatus::Ok);
    expect(rig.chip.regs[kRegAfcLsb] == 0x00);
    rig.start();
    expect(rig.chip.regs[kRegAfcMsb] == 0x00 && rig.chip.regs[kRegAfcLsb] == 0x31);
    expect(rig.radio.afcHz() == 2990);
    expect(rig.radio.configure(m10MainProfile()) == RadioStatus::Ok);
    rig.chip.regs[kRegAfcLsb] = 0;
    rig.start();
    expect(rig.chip.regs[kRegAfcLsb] == 0x31);

    // Negative: -5000 Hz = -81.9 -> -82 = 0xFFAE
    expect(rig.radio.setAfcOffset(-5000) == RadioStatus::Ok);
    rig.start();
    expect(rig.chip.regs[kRegAfcMsb] == 0xFF && rig.chip.regs[kRegAfcLsb] == 0xAE);

    // Outside the register's range (+-2 MHz): refused, old value kept.
    expect(rig.radio.setAfcOffset(2100000) == RadioStatus::InvalidArgument);
    rig.start();
    expect(rig.chip.regs[kRegAfcMsb] == 0xFF && rig.chip.regs[kRegAfcLsb] == 0xAE);

    // With automatic AFC the register is the chip's.
    expect(rig.radio.configure(rs92Profile()) == RadioStatus::Ok);
    rig.chip.log.clear();
    rig.start();
    for (const Op &op : rig.chip.writes()) {
        expect(op.reg != kRegAfcMsb && op.reg != kRegAfcLsb);
    }
    expect(rig.chip.delayedUs() == 0);
}

void testContinuousRead() {
    Rig rig(dfmProfile());
    rig.start();
    std::array<std::uint8_t, 64> buf{};

    expect(rig.radio.read(buf) == 0);

    // A few bytes: one at a time, each after a look at the flags (as rdz did).
    const std::vector<std::uint8_t> few = ramp(10, 0x10);
    rig.chip.air(few);
    rig.chip.log.clear();
    expect(rig.radio.read(buf) == 10);
    expect(std::equal(few.begin(), few.end(), buf.begin()));
    expect(rig.chip.count(Op::Burst) == 0);
    expect(rig.radio.read(buf) == 0);

    // 40 bytes waiting: FifoLevel (16 or more) allows two bursts of 16, the last 8 single.
    const std::vector<std::uint8_t> many = ramp(40, 0x40);
    rig.chip.air(many);
    rig.chip.log.clear();
    expect(rig.radio.read(buf) == 40);
    expect(std::equal(many.begin(), many.end(), buf.begin()));
    expect(rig.chip.count(Op::Burst) == 2);

    // Caller's buffer smaller than what waits: the rest stays for the next call; no burst
    // into less than 16 bytes of room.
    rig.chip.air(many);
    std::array<std::uint8_t, 24> small{};
    expect(rig.radio.read(small) == 24);
    expect(std::equal(small.begin(), small.end(), many.begin()));
    expect(rig.radio.read(small) == 16);
    expect(std::equal(small.begin(), small.begin() + 16, many.begin() + 24));
    expect(rig.radio.read(std::span<std::uint8_t>()) == 0);

    // A long stream in uneven pieces arrives complete and in order; no frame limit, no
    // frameComplete, the chip stays in RX.
    std::vector<std::uint8_t> got;
    const std::vector<std::uint8_t> stream = ramp(1000, 3);
    std::size_t sent = 0;
    for (std::size_t piece = 1; sent < stream.size(); piece = piece % 53 + 7) {
        const std::size_t n = std::min(piece, stream.size() - sent);
        rig.chip.air(std::span<const std::uint8_t>(stream.data() + sent, n));
        sent += n;
        const std::size_t r = rig.radio.read(buf);
        got.insert(got.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(r));
        const RxStatus s = rig.radio.status();
        expect(!s.frameComplete && !s.overrun);
    }
    expect(got == stream);
    expect(rig.chip.mode() == kModeRx);
    expect(rig.chip.underflows == 0);
}

void testOverrun() {
    Rig rig(rs92Profile());
    rig.start();
    std::array<std::uint8_t, 64> buf{};

    // 70 bytes without a read: 6 are lost.
    rig.chip.air(ramp(70));
    expect(rig.chip.overrun);
    rig.chip.log.clear();
    // The driver recovers as DFM::receive() did (both flag registers written with 0xFF,
    // which empties the FIFO) and hands out none of the stale bytes.
    expect(rig.radio.read(buf) == 0);
    expect(rig.chip.writes() ==
           std::vector<Op>{W(kRegIrqFlags1, 0xFF), W(kRegIrqFlags2, 0xFF)});
    expect(!rig.chip.overrun && rig.chip.fifo.empty());
    // Reported once.
    expect(rig.radio.status().overrun);
    expect(!rig.radio.status().overrun);
    // Reception goes on.
    const std::vector<std::uint8_t> next = ramp(5, 0xA0);
    rig.chip.air(next);
    expect(rig.radio.read(buf) == 5);
    expect(std::equal(next.begin(), next.end(), buf.begin()));
    expect(rig.chip.mode() == kModeRx);

    // Also noticed when only status() is polled, and cleared by startReceive().
    rig.chip.air(ramp(65));
    expect(rig.radio.status().overrun);
    rig.chip.air(ramp(65));
    rig.start();
    expect(!rig.radio.status().overrun);
    expect(rig.chip.underflows == 0);
}

void testFramedReceive() {
    // RS41: 312 bytes after the 8-byte sync word, then the radio stops.
    Rig rig(rs41Profile());
    std::array<std::uint8_t, 64> buf{};
    std::vector<std::uint8_t> air = ramp(400, 1);  // the sonde keeps sending: next frame

    for (int frame = 0; frame < 2; frame++) {
        rig.start();
        expect(!rig.radio.status().frameComplete);
        std::vector<std::uint8_t> got;
        std::size_t sent = 0;
        bool completeSeenWithBytesWaiting = false;
        while (sent < air.size()) {
            const std::size_t n = std::min<std::size_t>(20, air.size() - sent);
            rig.chip.air(std::span<const std::uint8_t>(air.data() + sent, n));
            sent += n;
            if (rig.radio.status().frameComplete && got.size() < 312) {
                completeSeenWithBytesWaiting = true;  // "some may still wait in read()"
            }
            const std::size_t r = rig.radio.read(buf);
            got.insert(got.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(r));
        }
        expect(got.size() == 312);
        expect(std::equal(got.begin(), got.end(), air.begin()));
        expect(completeSeenWithBytesWaiting);
        expect(rig.radio.status().frameComplete);
        // Stopped: standby, nothing more comes, although the chip itself would have
        // restarted (AutoRestartRx) and the sonde kept sending.
        expect(rig.chip.mode() == kModeStandby);
        expect(rig.radio.read(buf) == 0);
        expect(rig.chip.fifo.empty());
        air = ramp(400, 77);
    }
    expect(rig.chip.underflows == 0);

    // A frame shorter than one burst, read through a large buffer: exactly frameLength.
    RadioProfile tiny = rs41Profile();
    tiny.frameLength = 20;
    Rig small(tiny);
    small.start();
    small.chip.air(ramp(50));
    expect(small.chip.fifo.size() == 20);  // the chip takes no more than the packet
    expect(small.radio.read(buf) == 20);
    expect(small.radio.status().frameComplete);
    expect(small.chip.mode() == kModeStandby);

    // Nothing received: no frameComplete, radio keeps listening.
    small.start();
    expect(small.radio.read(buf) == 0);
    expect(!small.radio.status().frameComplete);
    expect(small.chip.mode() == kModeRx);

    // Bytes lost inside a frame (overrun): reported, and the frame is not completed.
    Rig lossy(rs41Profile());
    lossy.start();
    lossy.chip.air(ramp(100));
    expect(lossy.radio.read(buf) == 0);
    expect(lossy.radio.status().overrun);
    expect(!lossy.radio.status().frameComplete);
    expect(lossy.chip.underflows == 0);
}

void testScan() {
    FakeChip chip;
    Sx127xCore radio(chip);
    expect(radio.begin() == RadioStatus::Ok);
    expect(radio.configure(rs41Profile()) == RadioStatus::Ok);
    expect(radio.setFrequency(400000000) == RadioStatus::Ok);  // Frf 0x640000
    expect(radio.scanRssi(400000000) == Sx127xCore::kNoSignalDbm);  // not scanning
    chip.log.clear();

    // A carrier at 400.100 MHz, -70 dBm, on a -120 dBm floor.
    const std::uint32_t carrier = Sx127xCore::frfFromHz(400100000);
    chip.rssiAtFrf = [carrier](std::uint32_t frf) -> std::uint8_t {
        return frf == carrier ? 140 : 240;
    };

    // rdz scanBegin(chanbw, smooth) after setFrequency(): fast hop on, RX bandwidth, RSSI
    // smoothing, RX. 2857 Hz (the old TFT scan step) -> 0x17 = 2604 Hz; 4 samples -> 1.
    expect(Sx127xCore::bandwidthReg(2857) == 0x17);
    expect(radio.scanBegin(2857, 4) == RadioStatus::Ok);
    expect(chip.writes() == std::vector<Op>{W(kRegOpMode, 0x01), W(kRegPllHop, 0xAD),
                                             W(kRegRxBw, 0x17), W(kRegRssiConfig, 0x01),
                                             W(kRegOpMode, 0x05)});

    // Settling: 20 us hop + samples / (4 * bandwidth) = 4 / (4 * 2604 Hz) = 385 us.
    expect(Sx127xCore::scanSettleUs(2604, 4) == 405);
    expect(Sx127xCore::scanSettleUs(12500, 16) == 340);
    expect(Sx127xCore::scanSettleUs(250000, 2) == 22);

    // Steps: only the Frf bytes that change are written, the low byte always (it starts the
    // hop); then the wait, then the RSSI register.
    chip.log.clear();
    expect(radio.scanRssi(400000000) == -120.0f);  // Frf 0x640000: same as tuned
    expect(chip.log == std::vector<Op>{W(kRegFrfLsb, 0x00), D(405), {Op::Read, kRegRssiValue, 0}});
    chip.log.clear();
    expect(radio.scanRssi(400010000) == -120.0f);  // Frf 0x6400A3
    expect(chip.actions() == std::vector<Op>{W(kRegFrfLsb, 0xA3), D(405)});
    chip.log.clear();
    expect(radio.scanRssi(400100000) == -70.0f);  // Frf 0x640666
    expect(chip.actions() == std::vector<Op>{W(kRegFrfMid, 0x06), W(kRegFrfLsb, 0x66), D(405)});
    chip.log.clear();
    expect(radio.scanRssi(404000000) == -120.0f);  // Frf 0x650000
    expect(chip.actions() == std::vector<Op>{W(kRegFrfMsb, 0x65), W(kRegFrfMid, 0x00),
                                              W(kRegFrfLsb, 0x00), D(405)});

    // The crystal correction applies to scan frequencies too (rdz left it out there).
    radio.setFrequencyCorrectionHz(-10000);
    expect(radio.scanRssi(400110000) == -70.0f);
    radio.setFrequencyCorrectionHz(0);

    // A sweep finds the carrier.
    std::uint32_t peakHz = 0;
    float peak = -200.0f;
    for (std::uint32_t hz = 400000000; hz <= 400200000; hz += 2500) {
        const float level = radio.scanRssi(hz);
        if (level > peak) {
            peak = level;
            peakHz = hz;
        }
    }
    expect(peakHz == 400100000 && peak == -70.0f);

    // scanEnd(): hop off (rdz), and standby. The profile is gone: configure() first.
    chip.log.clear();
    radio.scanEnd();
    expect(chip.writes() == std::vector<Op>{W(kRegPllHop, 0x2D), W(kRegOpMode, 0x01)});
    expect(radio.scanRssi(400000000) == Sx127xCore::kNoSignalDbm);
    expect(radio.startReceive() == RadioStatus::InvalidArgument);
    expect(radio.configure(rs41Profile()) == RadioStatus::Ok);
    expect(chip.regs[kRegRxBw] == 0x0E && chip.regs[kRegRssiConfig] == 0x03);
    expect(radio.startReceive() == RadioStatus::Ok);

    // Starting a scan while receiving stops the reception; standby() ends a scan.
    expect(radio.scanBegin(12500, 16) == RadioStatus::Ok);
    std::array<std::uint8_t, 8> buf;
    expect(radio.read(buf) == 0);
    radio.standby();
    expect(chip.regs[kRegPllHop] == 0x2D && chip.mode() == kModeStandby);

    expect(radio.scanBegin(1000, 4) == RadioStatus::InvalidArgument);
    expect(radio.scanBegin(12500, 3) == RadioStatus::InvalidArgument);
}

void testPinTable() {
    // Values as cited in board_radio.hpp.
    expect((kRadioPinsTtgo.sck == 5 && kRadioPinsTtgo.miso == 19 && kRadioPinsTtgo.mosi == 27 &&
            kRadioPinsTtgo.cs == 18));
    expect((kRadioPinsM5Core2.sck == 18 && kRadioPinsM5Core2.miso == 38 &&
            kRadioPinsM5Core2.mosi == 23 && kRadioPinsM5Core2.cs == 33));
    expect((kRadioPinsM5CoreGray.sck == 18 && kRadioPinsM5CoreGray.miso == 19 &&
            kRadioPinsM5CoreGray.mosi == 23 && kRadioPinsM5CoreGray.cs == 5));
    expect((kRadioPinsCydTftBus.sck == 14 && kRadioPinsCydTftBus.miso == 12 &&
            kRadioPinsCydTftBus.mosi == 13 && kRadioPinsCydTftBus.cs == 27));
    expect((kRadioPinsCydExternal.sck == 18 && kRadioPinsCydExternal.miso == 19 &&
            kRadioPinsCydExternal.mosi == 23 && kRadioPinsCydExternal.cs == 27));
    for (std::size_t i = 0; i < kRadioPinTable.size(); i++) {
        const RadioPins &p = kRadioPinTable[i];
        expect(p.reset == -1);  // rdz never drove the reset line
        expect(p.sck != p.miso && p.sck != p.mosi && p.sck != p.cs && p.miso != p.mosi &&
               p.miso != p.cs && p.mosi != p.cs);
        for (std::size_t j = 0; j < i; j++) {
            expect(kRadioPinTable[j].board != p.board);
        }
    }
}

}  // namespace

int main() {
    testFrequency();
    testBitrate();
    testBandwidth();
    testOffsetAndRssi();
    testBegin();
    testProfileRegisters();
    testConfigure();
    testStartReceive();
    testAfcHold();
    testContinuousRead();
    testOverrun();
    testFramedReceive();
    testScan();
    testPinTable();
    std::printf("sx127x: %d checks passed\n", checks);
    return 0;
}
