/*
 * Bit stream to byte framing for the Manchester coded sondes (RS92, DFM, M10, M20, MP3-H1).
 *
 * Copyright (C) Hansi Reiser, DL9RDZ, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from the bit loops of RS92::process8N1data() (RX_FSK/src/RS92.cpp),
 * DFM::processDFMdata() (DFM.cpp), M10M20::processM10data() (M10M20.cpp) and
 * MP3H::processMP3Hdata() (MP3H.cpp) of rdz_ttgo_sonde. The four loops differ only in how
 * a pair of raw bits becomes a data bit, in the sync patterns and in what happens with a
 * finished byte; the first two are the LineCode and the Config here, the last stays with
 * the decoder (callbacks). Reading RSSI/AFC at sync and frame decoding are not part of it.
 */
#pragma once

#include <cstdint>

namespace cuf::dsp {

enum class LineCode : std::uint8_t {
    /// Data bit = first raw bit of each pair, 16 raw bits per byte, MSB first (DFM, MP3-H1).
    ManchesterFirstHalf,
    /// Data bit = XOR of the two raw bits of a pair, 16 raw bits per byte, MSB first (M10, M20).
    ManchesterXor,
    /// Data bit = second raw bit of each pair; 10 data bits per byte: start bit, 8 bits LSB
    /// first, stop bit (RS92).
    ManchesterUart8N1,
};

/// Finds a 32 bit sync pattern in the raw bit stream of the radio (bytes, MSB first) and
/// then delivers data bytes until the owner asks for a new search.
class BitDeframer {
public:
    struct Config {
        LineCode code;
        std::uint32_t sync_a;  ///< raw (line coded) pattern that starts a frame
        std::uint32_t sync_b;  ///< second accepted pattern (the inverted signal); equal to sync_a if none
    };

    // Sync patterns of the old decoders.
    static constexpr Config rs92() { return {LineCode::ManchesterUart8N1, 0x669AA9A9u, 0x669AA9A9u}; }
    static constexpr Config dfm() { return {LineCode::ManchesterFirstHalf, 0x6566A5AAu, 0x9A995A55u}; }  // sync_a: DFM06/17 (bytes must be inverted), sync_b: DFM09
    static constexpr Config m10m20() { return {LineCode::ManchesterXor, 0xcccca64cu, 0x333359b3u}; }
    static constexpr Config mp3h() { return {LineCode::ManchesterFirstHalf, 0x9AAA5A66u, 0x6555a599u}; }

    constexpr explicit BitDeframer(Config cfg) : cfg_(cfg) {}

    constexpr bool searching() const { return searching_; }

    /// Back to searching for the sync pattern (frame complete or rejected). The old code
    /// does this (`rxsearching = true`) from inside the byte handler; the rest of the
    /// current input byte is then already searched.
    constexpr void resync() { searching_ = true; }

    /// Feeds one byte from the radio.
    /// on_sync(std::uint32_t pattern): a sync pattern was found, data bytes follow.
    /// on_byte(std::uint8_t value): next data byte; may call resync().
    template <typename OnSync, typename OnByte>
    void push(std::uint8_t dt, OnSync &&on_sync, OnByte &&on_byte)
    {
        const unsigned period = cfg_.code == LineCode::ManchesterUart8N1 ? 20u : 16u;
        for (int i = 0; i < 8; i++) {
            const std::uint8_t d = (dt & 0x80) ? 1 : 0;
            dt = static_cast<std::uint8_t>(dt << 1);
            rxdata_ = (rxdata_ << 1) | d;
            switch (cfg_.code) {
            case LineCode::ManchesterFirstHalf:
                if ((rxbitc_ & 1) == 0) rxbyte_ = static_cast<std::uint16_t>((rxbyte_ << 1) | d);  // "bit1"
                break;
            case LineCode::ManchesterXor:
                if ((rxbitc_ & 1) == 0) rxbyte_ = static_cast<std::uint16_t>((rxbyte_ << 1) | d);  // "bit1"
                else rxbyte_ = rxbyte_ ^ d;  // "bit2" ==> 01 or 10 => 1, otherweise => 0
                break;
            case LineCode::ManchesterUart8N1:
                if ((rxbitc_ & 1) == 1) rxbyte_ = static_cast<std::uint16_t>((rxbyte_ >> 1) + (d << 9));  // mancester decoded data
                break;
            }
            if (searching_) {
                if (rxdata_ == cfg_.sync_a || rxdata_ == cfg_.sync_b) {
                    searching_ = false;
                    rxbitc_ = 0;
                    on_sync(rxdata_);
                }
            } else {
                rxbitc_ = static_cast<std::uint8_t>((rxbitc_ + 1) % period);
                if (rxbitc_ == 0) {
                    if (cfg_.code == LineCode::ManchesterUart8N1)
                        on_byte(static_cast<std::uint8_t>((rxbyte_ >> 1) & 0xff));  // got startbit, 8 data bit, stop bit
                    else
                        on_byte(static_cast<std::uint8_t>(rxbyte_ & 0xff));  // got 8 data bit
                }
            }
        }
    }

private:
    Config cfg_;
    std::uint32_t rxdata_ = 0;
    std::uint16_t rxbyte_ = 0;
    std::uint8_t rxbitc_ = 0;
    bool searching_ = true;
};

}  // namespace cuf::dsp
