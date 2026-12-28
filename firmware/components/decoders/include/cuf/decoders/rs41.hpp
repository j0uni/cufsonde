/*
 * RS41.h
 * Functions for decoding RS41 sondes with SX127x chips
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS41.h and RX_FSK/src/RS41.cpp of rdz_ttgo_sonde.
 * Changes: the decoder is a cuf::Decoder (bytes in, SondeFix out) and no longer talks to the
 * radio or to a global sonde record; the calibration data of the sonde is kept inside the
 * decoder, per frequency, instead of in a malloc'ed block behind SondeInfo::extra.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "cuf/decoder.hpp"
#include "cuf/dsp/vaisala.hpp"

namespace cuf {

// Vaisala RS41 (all variants with the 320 byte standard frame; of a 518 byte extended frame
// only the blocks that lie completely in the first 320 bytes are decoded, as in rdz).
//
// Result of a receive window:
//   Ok          status block ('y', carries the serial) and all block CRCs good, and the frame
//               gave a new valid position
//   NoPosition  the same without a new valid position (no GPS fix yet, all-zero position
//               block); fix() keeps the last position it had
//   Error       a frame was received but the status block or any block CRC is bad, or the
//               window ended in the middle of a frame; blocks with a good CRC still update
//               fix()
//   Timeout     no byte arrived in the window
//
// What is kept over reset(): the receiver calls reset() on every channel hop, but an RS41
// sends its 51 calibration rows one per frame (51 s for all of them) and temperature,
// humidity, pressure, sub-type and kill timers depend on them. The rows are therefore kept in
// a small cache keyed by RxMeta::frequencyHz (kCacheEntries entries, least recently used one
// replaced). After reset() an entry is used again once a frame on its frequency shows the same
// serial; a different serial on that frequency empties the entry first.
class Rs41Decoder final : public Decoder {
public:
    static constexpr std::uint32_t kDefaultRxBandwidthHz = 6300;
    static constexpr std::uint32_t kDefaultAfcBandwidthHz = 12500;
    static constexpr std::size_t kCacheEntries = 4;
    static constexpr std::size_t kFrameLength = dsp::kRs41ShortFrameLen;  // with the sync word
    static constexpr std::size_t kSyncLength = 8;
    static constexpr std::size_t kPayloadLength = kFrameLength - kSyncLength;  // bytes fed per frame
    static constexpr unsigned kCalibrationRows = 51;
    static constexpr std::size_t kRowLength = 16;

    explicit Rs41Decoder(std::uint32_t rxBandwidthHz = kDefaultRxBandwidthHz,
                         std::uint32_t afcBandwidthHz = kDefaultAfcBandwidthHz);
    Rs41Decoder(const Rs41Decoder &) = delete;  // active_ points into cache_
    Rs41Decoder &operator=(const Rs41Decoder &) = delete;

    SondeType type() const override { return SondeType::Rs41; }
    ReceivePlan plan() const override;
    void reset() override;
    void begin() override;
    FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) override;
    RxResult end(WindowEnd reason) override;
    const SondeFix &fix() const override { return fix_; }
    const RxMeta &frameMeta() const override { return frameMeta_; }

    // Number of bytes corrected by Reed-Solomon in the latest frame, -1 if it could not be
    // corrected (the frame may still decode: every block has its own CRC), empty before the
    // first frame after reset().
    std::optional<std::int32_t> lastCorrectedBytes() const { return corrected_; }

    // Forgets the cached calibration of all frequencies (reset() does not).
    void clearCache();

    // How many cache entries are in use, and whether one exists for a frequency (diagnostics
    // and tests).
    std::size_t cachedSondes() const;
    bool hasCached(std::uint32_t frequencyHz) const;

private:
    // The sub-frame ("calibration") memory of one sonde: 51 rows of 16 bytes. Layout of the
    // contents: see rs41.cpp.
    struct Sonde {
        bool used = false;
        std::uint32_t frequencyHz = 0;
        std::uint32_t lastUse = 0;                 // value of useCounter_ when last touched
        std::array<char, 8> serial{};              // as sent, not terminated
        std::uint64_t valid = 0;                   // bit n: row n received
        std::uint8_t lastRow = 0;                  // most recently received row
        std::array<std::uint8_t, kCalibrationRows * kRowLength> raw{};
        std::optional<std::uint16_t> launchTimerS;
        std::optional<std::uint16_t> burstTimerS;
        std::optional<std::uint16_t> countdownS;
        std::optional<std::uint16_t> countdownFrame;

        void clear();
        float f32(std::size_t offset) const;
        std::uint16_t u16(std::size_t offset) const;
    };

    Sonde *find(std::uint32_t frequencyHz);
    Sonde *claim(std::uint32_t frequencyHz);
    void touch(Sonde &s);

    void clearFix();
    RxResult decodeFrame();
    bool statusBlock(std::size_t p, std::size_t len);
    void position(std::size_t p);
    void measurement(std::uint8_t type, std::size_t p);
    void storeRow(Sonde &s, const std::uint8_t *row, int number);
    void publishCalibration(const Sonde &s);
    void extraFromRows(const Sonde &s);
    void xdataBlock(std::size_t p, std::size_t payload);

    static float pressure(const Sonde &cal, std::uint32_t m, std::uint32_t m1, std::uint32_t m2,
                          std::int16_t ptraw);
    static float temperature(const Sonde &cal, std::uint32_t measuredCurrent, std::uint32_t refMin,
                             std::uint32_t refMax, float calT, std::size_t taylorT,
                             std::size_t polyT);
    static float humidity(const Sonde &cal, std::uint32_t humCurrent, std::uint32_t humMin,
                          std::uint32_t humMax, float sensorTemp, float externalTemp,
                          float pressure, float altitude);

    std::uint32_t rxBandwidthHz_;
    std::uint32_t afcBandwidthHz_;

    // Reception of the current window.
    std::array<std::uint8_t, kFrameLength> frame_{};
    std::size_t received_ = 0;   // payload bytes in frame_ (from index kSyncLength)
    RxMeta headerMeta_{};        // meta of the chunk that started the frame
    bool headerSeen_ = false;

    // Result side.
    SondeFix fix_{};
    RxMeta frameMeta_{};
    std::optional<std::int32_t> corrected_;
    float pressureHpa_;          // pressure as the old decoder kept it: NaN = none
    bool freshPosition_ = false; // the frame being decoded gave a valid position
    Rs41Extra extra_{};          // collected from the frame being decoded

    // Calibration cache; active_ is the entry of the sonde now being received, set by a
    // status block and dropped by reset().
    std::array<Sonde, kCacheEntries> cache_{};
    Sonde *active_ = nullptr;
    std::uint32_t useCounter_ = 0;
};

}  // namespace cuf
