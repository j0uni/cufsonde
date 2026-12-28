/*
 * Meteomodem M10 and M20 decoder.
 *
 * Copyright (C) 2019 Hansi Reiser, dl9rdz, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/M10M20.h and RX_FSK/src/M10M20.cpp of
 * rdz_ttgo_sonde. The frame repair follows sondeudp of dxlAPRS (Christian Rabler, OE5DXL),
 * checksum and field layout come from rs1729/RS (Zilog80).
 *
 * One class serves the three channel types M10M20, M10 and M20, as M10M20.cpp did: whatever
 * the configured type, the frame type is taken from the first two frame bytes. The radio
 * set-up of M10M20::setup() (preamble search with AFC at 4800 bit/s, then reception at
 * 9600 bit/s with that AFC value held) is the ReceivePlan returned by plan(); the receive
 * loop of M10M20::receive() is cuf::RxSession.
 *
 * What is remembered where:
 *  - reset() clears the fix and all bit/frame state;
 *  - per frequency (RxMeta::frequencyHz), kept across reset() for the last kChannels
 *    frequencies: whether the sonde there sends M10 or M20 frames (a frame whose first two
 *    bytes are damaged is collected with the length of the last known type) and the repair
 *    memory, i.e. for every frame byte its last good value and how often it repeated. The old
 *    code kept both in file-level statics shared by all channels.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "cuf/decoder.hpp"
#include "cuf/dsp/line_code.hpp"

namespace cuf {

class M10M20Decoder final : public Decoder {
public:
    static constexpr std::size_t kChannels = 4;  // frequencies remembered across reset()

    // `configured` is SondeType::M10M20, M10 or M20 (anything else is taken as M10M20). It is
    // what type() reports and what fix().type shows until a frame has been decoded; M20 also
    // makes M20 the first guess on a frequency without history. Bandwidths in Hz, the
    // defaults are the rdz defaults (decoder.hpp table).
    explicit M10M20Decoder(SondeType configured = SondeType::M10M20,
                           std::uint32_t rxBandwidthHz = 12500,
                           std::uint32_t afcBandwidthHz = 20800);

    SondeType type() const override { return configured_; }
    ReceivePlan plan() const override;
    void reset() override;
    void begin() override;
    FeedStatus feed(std::span<const std::uint8_t> bytes, const RxMeta &meta) override;
    RxResult end(WindowEnd reason) override;
    const SondeFix &fix() const override { return fix_; }
    const RxMeta &frameMeta() const override { return frameMeta_; }

private:
    static constexpr std::size_t kMaxFrame = 101;  // M10; an M20 frame is 88 bytes

    // What is known about one frequency.
    struct Channel {
        std::uint32_t frequencyHz = 0;
        std::uint32_t lastUse = 0;  // 0 = unused entry
        bool isM20 = false;
        std::array<std::uint8_t, kMaxFrame> fixcnt{};
        std::array<std::uint8_t, kMaxFrame> fixbytes{};
    };

    enum class Pending : std::uint8_t { None, BadCrc, M10, M20 };

    Channel &channelFor(std::uint32_t frequencyHz);
    void frameComplete(Channel &ch);
    bool repairM10(Channel &ch, std::uint8_t *data) const;
    bool repairM20(Channel &ch, std::uint8_t *data) const;
    void decodeM10(const std::uint8_t *data);
    bool decodeM20(const std::uint8_t *data);
    void startFix(SondeType type);

    SondeType configured_;
    std::uint32_t rxBandwidthHz_;
    std::uint32_t afcBandwidthHz_;

    std::array<Channel, kChannels> channels_{};
    Channel *channel_ = nullptr;  // entry of the frequency being fed
    std::uint32_t useCounter_ = 0;

    dsp::BitDeframer deframer_{dsp::BitDeframer::m10m20()};
    std::array<std::uint8_t, kMaxFrame> rx_{};    // frame being collected
    std::size_t rxp_ = 0;
    RxMeta headerMeta_{};                         // meta of the chunk with its sync
    std::array<std::uint8_t, kMaxFrame> done_{};  // complete frame waiting for end()
    Pending pending_ = Pending::None;
    RxMeta pendingMeta_{};
    bool headerInWindow_ = false;

    SondeFix fix_{};
    RxMeta frameMeta_{};
};

}  // namespace cuf
