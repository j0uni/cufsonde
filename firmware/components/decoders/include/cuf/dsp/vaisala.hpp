/*
 * dxlAPRS toolchain
 *
 * Copyright (C) Christian Rabler <oe5dxl@oevsv.at>
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/rsc.cpp, rsc.h (Reed-Solomon parameters of the
 * Vaisala sondes), RX_FSK/src/RS41.cpp (reedsolomon41(), scramble[] and the frame
 * preparation in RS41::receive(), the sub-block walk of RS41::decode41()) and
 * RX_FSK/src/RS92.cpp (reedsolomon92()) of rdz_ttgo_sonde by Hansi Reiser, DL9RDZ.
 * Changes: no global codec, std::span instead of pointer and length, bounds are checked.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "cuf/dsp/crc.hpp"
#include "cuf/dsp/reed_solomon.hpp"

namespace cuf::dsp {

/// RS(255,231) over GF(2^8), polynomial 0x11d, first root 0: the code of RS41 and RS92.
/// Replaces initrsc() and the global `rs`; decode() on it replaces decodersc().
inline constexpr ReedSolomon kVaisalaRs{8, 0x11d, 0, 1, 24, 0};

inline constexpr std::size_t kRs41ShortFrameLen = 320;
inline constexpr std::size_t kRs41LongFrameLen = 518;
inline constexpr unsigned kRs41ShortRsLen = 131;  ///< `len2` of a 320 byte frame
inline constexpr unsigned kRs41LongRsLen = 230;   ///< `len2` of a 518 byte frame
inline constexpr std::size_t kRs41FirstBlock = 57; ///< 8 byte header, 48 byte parity, 1 byte frame type

/// Error correction of an RS41 frame (two interleaved code words: bytes 56,58,.. with
/// parity at 8..31 and bytes 57,59,.. with parity at 32..55). len2 is the index of the last
/// byte pair to include (131 for the short frame, 230 for the long one).
/// Returns the number of corrected bytes, or -1 if either code word is uncorrectable or
/// `frame` is shorter than 2*len2+58 bytes. Replaces reedsolomon41(buf, buf_len, len2).
std::int32_t rs41_reed_solomon(std::span<std::uint8_t> frame, unsigned len2);

/// Short frame first, then the long one, as RS41::decode41() does. `frame` is the working
/// buffer (bytes past the received length must be zero); it needs 518 bytes for the second
/// attempt, which is skipped (-1) on a shorter buffer.
std::int32_t rs41_reed_solomon_auto(std::span<std::uint8_t> frame);

/// Error correction of a 240 byte RS92 frame (data 6..215, parity 216..239).
/// Returns the decoder result: corrected bytes or -1. Replaces reedsolomon92(buf, buf_len).
std::int32_t rs92_reed_solomon(std::span<std::uint8_t> frame);

/// The 64 byte RS41 de-whitening sequence (`scramble[]` of RS41.cpp; the same values are
/// `mask[]` in rs92gps.cpp).
inline constexpr std::array<std::uint8_t, 64> kRs41Mask = {
    150U, 131U, 62U,  81U,  177U, 73U,  8U,   152U, 50U,  5U,   89U,  14U,  249U, 68U,  198U, 38U,
    33U,  96U,  194U, 234U, 121U, 93U,  109U, 161U, 84U,  105U, 71U,  12U,  220U, 232U, 92U,  241U,
    247U, 118U, 130U, 127U, 7U,   153U, 162U, 44U,  147U, 124U, 48U,  99U,  245U, 16U,  46U,  97U,
    208U, 188U, 180U, 182U, 6U,   170U, 244U, 35U,  120U, 110U, 59U,  174U, 191U, 123U, 76U,  193U};

/// Turns bytes as they come from the radio (MSB first) into RS41 frame bytes: bit order
/// reversed, then XOR with the mask. `first_index` is the frame position of data[0] (the
/// radio delivers the frame from byte 8 on, after the sync word). Replaces the two loops of
/// RS41::receive().
void rs41_descramble(std::span<std::uint8_t> data, std::size_t first_index = 0);

/// One sub-block of an RS41 frame.
struct Rs41Block {
    std::uint8_t type;    ///< block id, e.g. 'y' status, '|' GPS time, '{' GPS position
    std::size_t offset;   ///< frame index of the first payload byte
    std::size_t length;   ///< payload length including the two CRC bytes
    bool crc_ok;
};

/// Walks the sub-blocks of a corrected RS41 frame from byte 57 up to `maxlen` exactly as
/// the loop in RS41::decode41() and calls visit(const Rs41Block&) for each of them. Returns
/// true if no block had a bad CRC (`crcok` of decode41(); also true when there is no block).
template <typename Visit>
bool rs41_for_each_block(std::span<const std::uint8_t> frame, std::size_t maxlen, Visit &&visit)
{
    if (maxlen > frame.size()) maxlen = frame.size();
    bool all_ok = true;
    std::size_t p = kRs41FirstBlock;
    while (p < maxlen) {
        if (p + 2 > maxlen) break;  // the old loop read the length byte past maxlen here
        const std::uint8_t typ = frame[p++];
        const std::size_t len = static_cast<std::size_t>(frame[p++]) + 2;
        if (p + len > maxlen) break;
        const bool ok = rs41_block_crc_ok(frame, p, p + len);
        if (!ok) all_ok = false;
        visit(Rs41Block{typ, p, len, ok});
        p += len;
    }
    return all_ok;
}

}  // namespace cuf::dsp
