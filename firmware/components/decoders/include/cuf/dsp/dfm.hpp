/*
 * DFM frame helpers: de-interleaving and extended Hamming(8,4) error correction.
 *
 * Copyright (C) Hansi Reiser, DL9RDZ, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/DFM.cpp and DFM.h of rdz_ttgo_sonde
 * (DFM::deinterleave, DFM::check, DFM::hamming, DFM::bitsToBytes and the first half of
 * DFM::decodeFrameDFM). That code follows the DFM decoder of rs1729/RS (Zilog80).
 * Changes: free functions over std::span, no decoder object.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cuf::dsp {

inline constexpr std::size_t kDfmFrameLen = 33;  ///< bytes after the sync word: 7 CFG + 13 DAT1 + 13 DAT2

/// De-interleaves L code words of 8 bits from L packed bytes (MSB first) into `block`
/// (8*L entries of 0/1) and inverts every bit. L = 7 (CFG) or 13 (DAT).
/// Replaces DFM::deinterleave(str, L, block).
bool dfm_deinterleave(std::span<const std::uint8_t> str, int L, std::span<std::uint8_t> block);

/// Checks and corrects one Hamming(8,4) code word of 8 bits in place.
/// Returns 0: no error, >0: position+1 of the corrected bit, -1: uncorrectable.
/// Replaces DFM::check(code).
int dfm_hamming_check(std::span<std::uint8_t, 8> code);

/// Corrects L code words in `ham` (8*L bits) and copies the 4 data bits of each to `sym`
/// (4*L bits). Returns the number of corrected bits, or -1 if any code word was
/// uncorrectable. With use_ecc == false nothing is checked and 0 is returned.
/// Replaces DFM::hamming(ham, L, sym).
int dfm_hamming(std::span<std::uint8_t> ham, int L, std::span<std::uint8_t> sym, bool use_ecc = true);

/// The three blocks of a DFM frame after de-interleaving, error correction and packing.
struct DfmBlocks {
    std::array<std::uint8_t, 4> conf{};  ///< 7 nibbles, the last byte holds one nibble
    std::array<std::uint8_t, 7> dat1{};  ///< 13 nibbles
    std::array<std::uint8_t, 7> dat2{};
    int ret_conf = -1;  ///< dfm_hamming() result of each block
    int ret_dat1 = -1;
    int ret_dat2 = -1;

    /// Blocks the old decoder passes on to decodeCFG()/decodeDAT().
    constexpr bool conf_usable() const { return ret_conf >= 0; }
    constexpr bool dat1_usable() const { return ret_dat1 >= 0 && ret_dat1 <= 4; }
    constexpr bool dat2_usable() const { return ret_dat2 >= 0 && ret_dat2 <= 4; }
    /// Frame verdict of decodeFrameDFM(): RX_OK (true) or RX_ERROR (false).
    constexpr bool frame_ok() const
    {
        if (ret_dat1 > 4 || ret_dat2 > 4) return false;
        return (ret_conf | ret_dat1 | ret_dat2) >= 0;
    }
};

/// Replaces the pure part of DFM::decodeFrameDFM(data): `data` are the 33 frame bytes
/// (already inverted for DFM06/DFM17 by the caller, as before).
DfmBlocks dfm_decode_frame(std::span<const std::uint8_t, kDfmFrameLen> data, bool use_ecc = true);

}  // namespace cuf::dsp
