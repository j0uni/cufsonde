/*
 * Functions for using SX127x in FSK mode (mainly receive)
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * Partially based on the SX1278 libraray for managing Semtech modules
 *  Copyright (C) 2015 Wireless Open Source
 *  http://wirelessopensource.com
 *
 *  SPDX-License-Identifier:	LGPL-2.1-or-later
 *
 * Ported for CUFSonde 0.2 from rdz_ttgo_sonde RX_FSK/src/SX1278FSK.{h,cpp}, restructured as
 * an implementation of cuf::Radio (see sx127x_core.cpp for what moved where).
 */
// Register-level SX127x FSK receiver, free of ESP-IDF: everything between the physical units
// of cuf::Radio and chip registers. It reaches the chip through RegisterBus, so the same code
// runs on the ESP32 (sx127x.hpp) and in host tests against a simulated chip.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "cuf/radio.hpp"

namespace cuf {

// SPI access to the chip plus the two things the driver needs from the platform. One call is
// one chip-select cycle. Implementations lock the bus per call if it is shared.
class RegisterBus {
public:
    virtual ~RegisterBus() = default;

    virtual std::uint8_t read(std::uint8_t reg) = 0;
    virtual void write(std::uint8_t reg, std::uint8_t value) = 0;

    // Burst read of out.size() bytes from the FIFO register (at most 16 at a time).
    virtual void readFifo(std::span<std::uint8_t> out) = 0;

    // Pulses the chip's reset line and waits until the chip is ready. Does nothing on boards
    // without a reset line wired to the MCU.
    virtual void reset() = 0;

    // Blocks the calling task for at least this long.
    virtual void delayUs(std::uint32_t us) = 0;
};

class Sx127xCore : public Radio {
public:
    // Delay between entering RX and writing the held AFC value back (AfcMode::Hold). rdz
    // M10M20::setup() used 5 ms, MP3H::setup() 50 ms.
    static constexpr std::uint32_t kAfcHoldDelayUs = 5000;

    // The lowest level the chip can report. Returned by scanRssi() outside
    // scanBegin()/scanEnd(), and by rssiDbm() and scanRssi() while the chip has no
    // measurement yet (see dbmFromRssiReg()).
    static constexpr float kNoSignalDbm = -127.5f;

    explicit Sx127xCore(RegisterBus &bus);

    // Diagnostics only (bench tools): the value of one chip register, read now. Reading the
    // FIFO register (0x00) takes a byte out of the FIFO.
    std::uint8_t debugReadRegister(std::uint8_t reg) { return bus_.read(reg); }
    // Diagnostics only: writes one register behind the driver's back. The driver state is
    // not updated; configure() afterwards.
    void debugWriteRegister(std::uint8_t reg, std::uint8_t value) { bus_.write(reg, value); }

    // Brings the chip up: reset (if wired), version check, FSK mode and standby, maximum LNA
    // gain. HardwareError if the chip does not answer as an SX1276/77/78/79 or does not reach
    // FSK standby. Must succeed once before anything else is called.
    RadioStatus begin();

    // Station-wide crystal correction in Hz, added to every frequency tuned (rdz "freqofs").
    // Applies from the next setFrequency()/scanRssi().
    void setFrequencyCorrectionHz(std::int32_t hz) { correctionHz_ = hz; }
    std::int32_t frequencyCorrectionHz() const { return correctionHz_; }

    // --- Radio --------------------------------------------------------------------------
    RadioCaps capabilities() const override;
    RadioStatus configure(const RadioProfile &profile) override;
    RadioStatus setFrequency(std::uint32_t hz) override;
    RadioStatus startReceive() override;
    void standby() override;
    std::size_t read(std::span<std::uint8_t> out) override;
    RxStatus status() override;
    float rssiDbm() override;
    std::optional<std::int32_t> afcHz() override;
    std::optional<std::int32_t> feiHz() override;
    RadioStatus setAfcOffset(std::int32_t hz) override;
    RadioStatus scanBegin(std::uint32_t rxBandwidthHz, std::uint16_t averageSamples) override;
    float scanRssi(std::uint32_t hz) override;
    void scanEnd() override;

    // --- conversions between physical units and register values (pure) -------------------
    // Frf register (24 bit) for a frequency: floor(hz * 2^19 / 32 MHz).
    static std::uint32_t frfFromHz(std::uint32_t hz);
    static std::uint32_t hzFromFrf(std::uint32_t frf);
    // Bit rate divider in 1/16 units: bits 19..4 go to RegBitrateMsb/Lsb, bits 3..0 to
    // RegBitRateFrac. 0 if the rate is outside 1200..300000 bit/s.
    static std::uint32_t bitrateDivider16(std::uint32_t bitsPerSecond);
    // RegRxBw/RegAfcBw value (mantissa code << 3 | exponent) for a single-sided bandwidth.
    // 0 if outside 2600..250000 Hz.
    static std::uint8_t bandwidthReg(std::uint32_t hz);
    // Bandwidth the chip really uses for a RegRxBw/RegAfcBw value.
    static std::uint32_t bandwidthHz(std::uint8_t reg);
    // RegAfc/RegFei (two's complement, 61.035 Hz per step) to Hz, truncated towards zero.
    static std::int32_t hzFromOffsetReg(std::int16_t raw);
    // Nearest register value; empty if hz does not fit in 16 bits.
    static std::optional<std::int16_t> offsetRegFromHz(std::int32_t hz);
    // RegRssiValue (0.5 dB steps below 0 dBm) to dBm.
    // RegRssiValue is in 0.5 dB steps below 0 dBm. It reads 0 from the sleep mode that
    // configure() passes through until the first measurement in RX is done (about 0.9 ms on
    // a T-Beam's SX1276 with the RS41 profile, 2026-12-27). 0 dBm is far above what the chip
    // can measure, so 0 is reported as "nothing measured", not as the strongest signal.
    static float dbmFromRssiReg(std::uint8_t raw) { return raw == 0 ? kNoSignalDbm : -0.5f * raw; }
    // RssiSmoothing field for 2..256 samples (power of two); empty otherwise.
    static std::optional<std::uint8_t> rssiSmoothing(unsigned samples);
    // Time for one scan step: PLL hop (20 us) plus RSSI settling, samples / (4 * RxBw).
    static std::uint32_t scanSettleUs(std::uint32_t actualBandwidthHz, unsigned samples);

private:
    enum class State : std::uint8_t { Standby, Receiving, Scanning };

    RadioStatus enterFskStandby();
    void clearIrqFlags();
    std::uint8_t pollFifoFlags();
    void writeFrf(std::uint32_t frf);
    std::int16_t readOffsetReg(std::uint8_t msbReg);

    RegisterBus &bus_;
    State state_ = State::Standby;
    RadioProfile profile_{};
    bool configured_ = false;
    std::int32_t correctionHz_ = 0;
    std::int16_t heldAfc_ = 0;
    std::size_t delivered_ = 0;     // bytes handed out since startReceive()
    bool preambleSeen_ = false;
    bool payloadReady_ = false;
    bool overrun_ = false;
    std::uint32_t scanLastFrf_ = 0xFFFFFFFF;
    std::uint32_t scanSettleUs_ = 0;
};

}  // namespace cuf
