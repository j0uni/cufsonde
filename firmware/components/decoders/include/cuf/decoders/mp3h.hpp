/*
 * MP3-H1 (Meteo-Radiy) radiosonde decoder
 * Copyright (C) 2021 Hansi Reiser, dl9rdz
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/MP3H.h and RX_FSK/src/MP3H.cpp of rdz_ttgo_sonde
 * (frame offsets there are from rs1729/RS demod/mod/mp3h1mod.c by Zilog80).
 * Changes: a cuf::Decoder that is fed raw radio bytes instead of reading the SX1278 FIFO;
 * the file-scope state became members; the identity and date words, which the sonde sends
 * one per frame in a 16 frame cycle, are remembered per frequency so that they survive the
 * reset() of a channel hop; values that were not decoded are empty instead of 0.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "cuf/decoder.hpp"
#include "cuf/dsp/crc.hpp"
#include "cuf/dsp/line_code.hpp"

namespace cuf {

class Mp3hDecoder final : public Decoder {
public:
    static constexpr std::uint32_t kDefaultRxBandwidthHz = 12500;
    static constexpr std::uint32_t kDefaultAfcBandwidthHz = 12500;
    static constexpr std::uint32_t kWindowMs = 1100;
    /// Frequencies whose identity/date words are remembered across reset().
    static constexpr std::size_t kMemorySlots = 4;

    explicit Mp3hDecoder(std::uint32_t rxBandwidthHz = kDefaultRxBandwidthHz,
                         std::uint32_t afcBandwidthHz = kDefaultAfcBandwidthHz);

    SondeType type() const override { return SondeType::Mp3h; }
    ReceivePlan plan() const override;

    /// Clears fix() and the framing state. The identity and date words collected per
    /// frequency are kept (see forgetAll()).
    void reset() override;
    void begin() override;
    FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) override;
    RxResult end(WindowEnd reason) override;
    const SondeFix &fix() const override { return fix_; }
    const RxMeta &frameMeta() const override { return frameMeta_; }

    /// reset() plus dropping what is remembered per frequency.
    void forgetAll();

    /// Identity/date words known for a frequency (for tests and diagnostics): bit 0 = first
    /// identity word, bit 1 = second identity word, bit 2 = date. 0 if nothing is remembered.
    std::uint8_t knownWords(std::uint32_t frequencyHz) const;

private:
    // `mp3hstate` of MP3H.cpp, one per frequency.
    struct Memory {
        std::uint32_t frequencyHz = 0;
        std::uint32_t lastUse = 0;
        std::uint32_t id1 = 0;
        std::uint32_t id2 = 0;
        std::uint32_t gpsdate = 0;      // decimal DDMMYY, 0 = not received
        std::uint32_t gpsdatetime = 0;  // seconds of the day at which the date was received
        std::uint8_t idok = 0;          // bit 0: id1, bit 1: id2
        bool dateok = false;
        bool used = false;
    };

    Memory &memoryFor(std::uint32_t frequencyHz);
    void forgetSonde(Memory &m);
    FeedStatus frameComplete();
    bool decodePosition(const std::uint8_t *buf);

    std::uint32_t rxBandwidthHz_;
    std::uint32_t afcBandwidthHz_;

    std::array<Memory, kMemorySlots> memory_{};
    std::uint32_t tick_ = 0;

    dsp::BitDeframer deframer_{dsp::BitDeframer::mp3h()};
    std::array<std::uint8_t, dsp::kMp3hFrameLen> frame_{};    // being collected
    std::array<std::uint8_t, dsp::kMp3hFrameLen> pending_{};  // good frame, position not yet decoded
    std::size_t rxp_ = 0;
    bool pendingValid_ = false;
    bool positionValid_ = false;  // the latest decoded frame carried a usable position
    bool ready_ = false;          // a good frame with a new time stamp arrived in this window
    bool checkFailed_ = false;    // a frame with a bad check sum arrived in this window
    std::optional<std::uint32_t> lastTime_;  // time stamp of the frame reported last

    SondeFix fix_{};
    RxMeta headerMeta_{};
    RxMeta frameMeta_{};
};

}  // namespace cuf
