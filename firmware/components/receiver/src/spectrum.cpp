// SPDX-License-Identifier: GPL-3.0-or-later
// Sweep procedure, per-bin averaging and peak smoothing follow Scanner::scan() of
// rdz_ttgo_sonde (RX_FSK/src/Scanner.cpp, Hansi Reiser DL9RDZ, GPL-2.0-or-later); the code is
// new and uses the Radio scan API instead of SX1278 registers. Differences on purpose:
// - levels are dBm, not the negated RSSI register;
// - rdz reported the peak one step below the strongest one (`peakidx--`), compensating that
//   its PLL hop was read before the new frequency had settled. Radio::scanRssi() returns the
//   level of the frequency it was given, so there is no such shift here;
// - settling delays are the radio driver's business (scanRssi() blocks as long as needed).
#include "cuf/spectrum.hpp"

#include <algorithm>
#include <cmath>

namespace cuf {

namespace {

std::uint8_t toHalfDb(float dbm) {
    const float v = std::round(-2.0f * dbm);
    return v <= 0.0f ? 0 : v >= 255.0f ? 255 : static_cast<std::uint8_t>(v);
}

float toDbm(unsigned halfDb) {
    return -0.5f * static_cast<float>(halfDb);
}

}  // namespace

RadioStatus SpectrumSweeper::run(Radio &radio, Clock &clock, const SpectrumSettings &s,
                                 Spectrum &out) {
    if (!isValid(s)) {
        return RadioStatus::InvalidArgument;
    }
    const std::size_t hops = std::size_t(s.bins) * s.samplesPerBin;
    const std::uint32_t started = clock.nowMs();

    const RadioStatus status = radio.scanBegin(s.hopHz, s.averageSamples);
    if (status != RadioStatus::Ok) {
        return status;
    }
    for (unsigned pass = 0; pass < s.passes; ++pass) {
        clock.sleepMs(s.passDelayMs);
        for (std::size_t i = 0; i < hops; ++i) {
            const std::uint8_t level =
                toHalfDb(radio.scanRssi(s.startHz + static_cast<std::uint32_t>(i) * s.hopHz));
            // Smaller number = stronger signal.
            if (pass == 0 || level < hold_[i]) {
                hold_[i] = level;
            }
        }
    }
    radio.scanEnd();

    out.startHz = s.startHz;
    out.hopHz = s.hopHz;
    out.binHz = s.hopHz * s.samplesPerBin;
    out.bins = s.bins;

    // Bin means, and the strongest single step. Like rdz, a later step replaces the peak only
    // if it is more than 0.5 dB stronger, so a flat top reports its first step.
    int peakLevel = 9999;
    std::size_t peakIndex = 0;
    float total = 0;
    for (std::size_t b = 0; b < s.bins; ++b) {
        unsigned sum = 0;
        for (std::size_t j = 0; j < s.samplesPerBin; ++j) {
            const std::size_t i = b * s.samplesPerBin + j;
            sum += hold_[i];
            if (int(hold_[i]) < peakLevel - 1) {
                peakLevel = hold_[i];
                peakIndex = i;
            }
        }
        out.dbm[b] = -0.5f * static_cast<float>(sum) / static_cast<float>(s.samplesPerBin);
        total += out.dbm[b];
    }
    std::fill(out.dbm.begin() + s.bins, out.dbm.end(), 0.0f);

    const double newPeak = double(s.startHz) + double(peakIndex) * s.hopHz;
    if (peakHz_ == 0 || newPeak < peakHz_ - 20000 || newPeak > peakHz_ + 20000) {
        peakHz_ = newPeak;  // another signal
    } else if (newPeak < peakHz_) {
        peakHz_ = 0.75 * newPeak + 0.25 * peakHz_;  // some bias towards lower, as rdz
    } else {
        peakHz_ = 0.25 * newPeak + 0.75 * peakHz_;
    }
    out.peakHz = static_cast<std::uint32_t>(std::llround(peakHz_));
    out.peakDbm = toDbm(static_cast<unsigned>(peakLevel));

    // Peak list: local maxima that stand out of the band mean, strongest first.
    const float limit = total / static_cast<float>(s.bins) + s.peakMarginDb;
    out.peakCount = 0;
    for (std::size_t b = 0; b < s.bins; ++b) {
        const float v = out.dbm[b];
        const bool risesFromLeft = b == 0 || v > out.dbm[b - 1];
        const bool noHigherRight = b + 1 == s.bins || v >= out.dbm[b + 1];
        if (v < limit || !risesFromLeft || !noHigherRight) {
            continue;
        }
        std::size_t at = out.peakCount;
        while (at > 0 && out.peaks[at - 1].dbm < v) {
            --at;
        }
        if (at >= kMaxSpectrumPeaks) {
            continue;
        }
        const std::size_t last = std::min<std::size_t>(out.peakCount, kMaxSpectrumPeaks - 1);
        for (std::size_t k = last; k > at; --k) {
            out.peaks[k] = out.peaks[k - 1];
        }
        out.peaks[at] = SpectrumPeak{.frequencyHz = out.binCentreHz(b), .dbm = v};
        if (out.peakCount < kMaxSpectrumPeaks) {
            ++out.peakCount;
        }
    }
    for (std::size_t k = out.peakCount; k < kMaxSpectrumPeaks; ++k) {
        out.peaks[k] = SpectrumPeak{};
    }

    out.timeMs = clock.nowMs();
    out.durationMs = out.timeMs - started;
    ++out.sequence;
    return RadioStatus::Ok;
}

}  // namespace cuf
