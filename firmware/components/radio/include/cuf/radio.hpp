// SPDX-License-Identifier: GPL-3.0-or-later
// Radio abstraction: an FSK receiver described in physical units, with no chip registers.
//
// What sonde reception needs from a radio (taken from how the rdz_ttgo_sonde decoders drove
// the SX1278):
//   - 2-FSK demodulation at a given bit rate, RX filter bandwidth and AFC bandwidth;
//   - a sync word of 1..8 bytes that starts byte-aligned delivery of the RAW demodulated bits
//     (MSB first; no Manchester decoding, de-whitening, CRC or address filtering - all of that
//     is decoder work, because sonde framing does not line up with radio packet engines);
//   - either a fixed number of bytes after the sync word (RS41: 312, or 510 for its
//     518-byte extended frame) or an endless stream until stopped (RS92, DFM, M10/M20, MP3-H1, which
//     find their real frame start in software);
//   - optional preamble detection, also used to trigger automatic AFC/AGC;
//   - RSSI, AFC and frequency-error readout;
//   - receiving with a frequency correction measured earlier and then held (M10/M20: AFC is
//     measured on the preamble at 4800 bit/s, then the frame is received at 9600 bit/s with
//     AFC frozen at that value);
//   - a stepped RSSI sweep for the spectrum display.
//
// Threading: one task owns a Radio and calls it; implementations do their own bus locking.
//
// SX126x notes (there is no driver yet; these are the parts it has to emulate or report as
// missing through RadioCaps, and callers must cope with):
//   - No byte FIFO that can be drained during reception: the packet buffer holds 255 bytes
//     and is read after the packet ends. frameLength > 255 and frameLength == 0 (continuous)
//     therefore need emulation, e.g. direct/continuous demodulator output on a DIO pin with
//     bit sampling in software, or back-to-back fixed-length packets. Until that is proven on
//     the bench, capabilities().continuousStream is false and maxFrameLength is 255.
//   - No AFC and no frequency-error indicator in GFSK mode: automaticAfc and afcReadout are
//     false, afcHz()/feiHz() return nothing, afcBandwidthHz is ignored. AfcMode::Hold with
//     setAfcOffset() is emulated by retuning the synthesizer by the offset.
//   - RX bandwidth comes from a fixed list (4.8 kHz minimum); the driver picks the next
//     larger one, as the SX127x driver does with its own list.
//   - Preamble detection exists as an interrupt with a length in bits but without an error
//     tolerance setting; PreambleDetector::toleranceQuarterBits is ignored.
//   - No fast frequency hopping: scanRssi() is a full retune per step and is slower.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace cuf {

enum class RadioStatus : std::uint8_t {
    Ok,
    InvalidArgument,  // value outside what this radio can do (bit rate, bandwidth, lengths)
    Unsupported,      // the radio lacks the capability (see RadioCaps)
    HardwareError,    // chip did not answer or did not enter the requested mode
};

// Bytes as they appear on air after the preamble, first byte first, MSB first.
struct SyncWord {
    std::array<std::uint8_t, 8> bytes{};
    std::uint8_t length = 0;  // 1..8

    constexpr SyncWord() = default;
    constexpr SyncWord(std::initializer_list<std::uint8_t> init) {
        for (const std::uint8_t b : init) {
            if (length < bytes.size()) {
                bytes[length++] = b;
            }
        }
    }
    friend constexpr bool operator==(const SyncWord &, const SyncWord &) = default;
};

// Bit pattern of the preamble that precedes the sync word.
enum class PreamblePattern : std::uint8_t {
    OneZero,  // 1010 1010 (0xAA)
    ZeroOne,  // 0101 0101 (0x55)
};

struct PreambleDetector {
    bool enabled = false;
    std::uint8_t lengthBits = 16;            // alternating bits that must be seen (8, 16 or 24)
    std::uint8_t toleranceQuarterBits = 0;   // accepted timing/bit errors over that length, in
                                             // quarter-bit units; radios without it ignore it
    friend constexpr bool operator==(const PreambleDetector &, const PreambleDetector &) = default;
};

enum class AfcMode : std::uint8_t {
    // The radio measures the frequency error each time the preamble detector fires and
    // corrects it. Requires preamble.enabled.
    Auto,
    // No automatic measurement. The radio applies the held correction: the value last given
    // to setAfcOffset() (0 at power-up).
    Hold,
};

// Complete receiver set-up for one sonde type. Plain value; compare with ==.
struct RadioProfile {
    std::uint32_t bitRate = 4800;            // bit/s on air (channel bits: for Manchester-coded
                                             // sondes twice the data rate)
    std::uint32_t rxBandwidthHz = 12500;     // single-sided RX filter bandwidth
    std::uint32_t afcBandwidthHz = 12500;    // RX filter bandwidth used while AFC measures
    SyncWord sync;                           // delivery starts with the byte after this word
    PreamblePattern preamblePattern = PreamblePattern::OneZero;
    PreambleDetector preamble;
    AfcMode afc = AfcMode::Hold;
    bool autoGain = false;                   // true: AGC retriggered with the preamble detector;
                                             // false: fixed maximum LNA gain
    std::uint16_t frameLength = 0;           // bytes delivered after the sync word, then the
                                             // radio stops until startReceive(); 0 = continuous
                                             // stream until standby()
    std::uint16_t rssiAverageSamples = 16;   // RSSI averaging, power of two 2..256

    friend constexpr bool operator==(const RadioProfile &, const RadioProfile &) = default;
};

// Chip-independent sanity check; a driver may still refuse values outside its own range.
constexpr bool isValid(const RadioProfile &p) {
    const auto powerOfTwo = [](unsigned v) { return v >= 2 && v <= 256 && (v & (v - 1)) == 0; };
    return p.bitRate > 0 && p.rxBandwidthHz > 0 && p.afcBandwidthHz > 0 && p.sync.length >= 1 &&
           p.sync.length <= p.sync.bytes.size() &&
           (!p.preamble.enabled || (p.preamble.lengthBits >= 8 && p.preamble.lengthBits <= 24)) &&
           (p.afc != AfcMode::Auto || p.preamble.enabled) &&
           (!p.autoGain || p.preamble.enabled) && powerOfTwo(p.rssiAverageSamples);
}

struct RadioCaps {
    bool continuousStream = false;       // frameLength == 0 works
    std::uint16_t maxFrameLength = 0;    // largest frameLength > 0 that works
    bool preambleDetector = false;       // RxStatus::preambleDetected is real
    bool automaticAfc = false;           // AfcMode::Auto works
    bool afcReadout = false;             // afcHz()/feiHz() return values
};

// Snapshot returned by Radio::status().
struct RxStatus {
    bool preambleDetected = false;  // a preamble was seen since startReceive()
    bool frameComplete = false;     // frameLength bytes have been received since
                                    // startReceive(); some may still wait in read()
    bool overrun = false;           // bytes were lost because read() was not called in time;
                                    // reported once, the radio has already recovered
};

class Radio {
public:
    virtual ~Radio() = default;

    virtual RadioCaps capabilities() const = 0;

    // Applies the whole profile and leaves the radio in standby (not receiving). Does not
    // change the frequency or the held AFC offset.
    virtual RadioStatus configure(const RadioProfile &profile) = 0;

    // Tunes to the nominal channel frequency. A station-wide crystal correction is the
    // driver's own setting and is added inside. Allowed in standby only.
    virtual RadioStatus setFrequency(std::uint32_t hz) = 0;

    // Starts (or restarts) reception with the current profile: clears pending bytes and
    // status flags, then searches for preamble/sync. With frameLength > 0 the radio stops by
    // itself after the frame; call again for the next one.
    virtual RadioStatus startReceive() = 0;

    // Stops receiving. Bytes not yet read are dropped.
    virtual void standby() = 0;

    // Moves bytes received after the sync word into `out`; never blocks. Returns how many
    // (0 = nothing waiting). Call at least every 20 ms while receiving: on an SX127x at
    // 9600 bit/s the 64-byte FIFO fills in 53 ms.
    virtual std::size_t read(std::span<std::uint8_t> out) = 0;

    virtual RxStatus status() = 0;

    // Current signal strength in dBm (negative). Valid while receiving or scanning; right
    // after reception starts, before the radio has measured anything, the lowest level the
    // radio can report.
    virtual float rssiDbm() = 0;

    // Correction the AFC currently applies / frequency error currently measured, in Hz.
    // Empty when the radio cannot tell (RadioCaps::afcReadout == false).
    virtual std::optional<std::int32_t> afcHz() = 0;
    virtual std::optional<std::int32_t> feiHz() = 0;

    // Sets the held frequency correction used with AfcMode::Hold (see there). Takes effect at
    // the next startReceive().
    virtual RadioStatus setAfcOffset(std::int32_t hz) = 0;

    // Stepped RSSI measurement for the spectrum view: scanBegin(), any number of scanRssi()
    // calls, scanEnd(). The radio must be reconfigured with configure() afterwards.
    //   rxBandwidthHz: measurement filter, normally the step between measured frequencies.
    //   averageSamples: RSSI averaging, power of two 2..256.
    virtual RadioStatus scanBegin(std::uint32_t rxBandwidthHz, std::uint16_t averageSamples) = 0;

    // Tunes to hz, waits for synthesizer and RSSI to settle (the driver knows how long),
    // returns the level in dBm. Blocks for roughly 0.2..2 ms per call depending on chip,
    // bandwidth and averaging.
    virtual float scanRssi(std::uint32_t hz) = 0;

    virtual void scanEnd() = 0;
};

}  // namespace cuf
