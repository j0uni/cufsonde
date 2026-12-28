// SPDX-License-Identifier: GPL-3.0-or-later
// RSSI spectrum sweep for the spectrum view of the display and the web UI.
//
// Same measurement as rdz_ttgo_sonde's Scanner::scan() (RX_FSK/src/Scanner.cpp, DL9RDZ), on
// the chip-independent Radio scan API: the band is stepped in `hopHz` steps with the
// measurement filter set to the step, the whole band is gone through `passes` times keeping
// the strongest level per step (a sonde that sends in bursts is caught in at least one), and
// `samplesPerBin` neighbouring steps are averaged into one displayed bin. The strongest
// single step is the peak, smoothed between sweeps as rdz did.
//
// rdz sized the sweep from the display width. Here the sizes are settings; the defaults are
// rdz's OLED set (121 bins of 50 kHz from 400 MHz = 400..406.05 MHz, 10 steps of 5 kHz per
// bin, RSSI averaged over 8 samples, 3 passes).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "cuf/clock.hpp"
#include "cuf/radio.hpp"

namespace cuf {

inline constexpr std::size_t kMaxSpectrumBins = 488;   // rdz SPECTRUM_MAX_BINS
inline constexpr std::size_t kMaxSpectrumHops = 2405;  // rdz MAXN (481 * 5)
inline constexpr std::size_t kMaxSpectrumPeaks = 8;

struct SpectrumSettings {
    std::uint32_t startHz = 400000000;  // first measured frequency (rdz `startfreq`, MHz)
    std::uint32_t hopHz = 5000;         // step between measurements = measurement bandwidth
    std::uint16_t samplesPerBin = 10;   // steps averaged into one bin (rdz SMPL_PIX)
    std::uint16_t bins = 121;           // bins in the result (rdz PLOT_W)
    std::uint16_t averageSamples = 8;   // RSSI averaging in the radio, power of two 2..256
                                        // (rdz SMOOTH 2 -> 8, its TFT sets used 4)
    std::uint8_t passes = 3;            // sweeps over the band, strongest level kept
    std::uint32_t passDelayMs = 20;     // pause before each pass
    float peakMarginDb = 10.0f;         // a bin is listed as a peak if it is a local maximum
                                        // at least this far above the mean of all bins

    friend constexpr bool operator==(const SpectrumSettings &, const SpectrumSettings &) = default;
};

constexpr bool isValid(const SpectrumSettings &s) {
    const auto powerOfTwo = [](unsigned v) { return v >= 2 && v <= 256 && (v & (v - 1)) == 0; };
    return s.startHz > 0 && s.hopHz > 0 && s.samplesPerBin >= 1 && s.bins >= 1 &&
           s.bins <= kMaxSpectrumBins &&
           std::size_t(s.bins) * s.samplesPerBin <= kMaxSpectrumHops && s.passes >= 1 &&
           powerOfTwo(s.averageSamples) && s.peakMarginDb == s.peakMarginDb;
}

struct SpectrumPeak {
    std::uint32_t frequencyHz = 0;  // centre of the bin
    float dbm = 0;
};

// Result of one sweep.
struct Spectrum {
    std::uint32_t sequence = 0;     // 0 = no sweep yet; +1 per finished sweep
    std::uint32_t timeMs = 0;       // Clock time the sweep finished
    std::uint32_t durationMs = 0;
    std::uint32_t startHz = 0;      // first measured frequency = lower edge of bin 0
    std::uint32_t binHz = 0;        // bin spacing (hopHz * samplesPerBin)
    std::uint32_t hopHz = 0;
    std::uint16_t bins = 0;         // valid entries in `dbm`
    std::array<float, kMaxSpectrumBins> dbm{};  // mean level of each bin, dBm (0.5 dB steps
                                                // before averaging)

    // Strongest single measurement step. peakHz is smoothed between sweeps (rdz): a peak
    // within 20 kHz of the previous one moves it only part of the way.
    std::uint32_t peakHz = 0;
    float peakDbm = 0;

    // Strongest bins that stand out of the band (see SpectrumSettings::peakMarginDb),
    // strongest first.
    std::array<SpectrumPeak, kMaxSpectrumPeaks> peaks{};
    std::uint8_t peakCount = 0;

    // Frequency of the first measurement in bin i, and of the middle of the bin.
    constexpr std::uint32_t binStartHz(std::size_t i) const {
        return startHz + static_cast<std::uint32_t>(i) * binHz;
    }
    constexpr std::uint32_t binCentreHz(std::size_t i) const {
        return binStartHz(i) + (binHz - hopHz) / 2;
    }
};

class SpectrumSweeper {
public:
    // Runs one sweep and fills `out` (sequence is counted up from its previous value). The
    // radio must not be receiving; it is left needing configure(), as after any scan. On a
    // radio error `out` is left unchanged.
    RadioStatus run(Radio &radio, Clock &clock, const SpectrumSettings &settings, Spectrum &out);

private:
    // Strongest level per step in half-dB below 0 dBm (0..255), the resolution of both radio
    // chips. Kept here so a sweep needs no heap.
    std::array<std::uint8_t, kMaxSpectrumHops> hold_{};
    double peakHz_ = 0;
};

}  // namespace cuf
