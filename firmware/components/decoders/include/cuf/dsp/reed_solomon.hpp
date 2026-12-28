/*
 * General purpose Reed-Solomon decoder for 8-bit symbols or less
 * Copyright 2003 Phil Karn, KA9Q
 * May be used under the terms of the GNU Lesser General Public License (LGPL)
 *
 * Copyright 2016 Hannes Schmelzer, OE5HPM
 *   doing several cleanups and architecture changes, no functional change yet
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/rsc_decode.cpp (rdz_ttgo_sonde, taken there from
 * the dxlAPRS toolchain). Changes: the malloc'ed `struct rs` and the global codec pointer are
 * replaced by a constexpr value type whose tables are built at compile time, the decoder
 * works on std::span, variable-length arrays became fixed arrays. The algorithm and its
 * results are unchanged. encode() follows encode_rs.h of the same library by Phil Karn.
 */
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace cuf::dsp {

class ReedSolomon {
public:
    /// Largest number of parity symbols this build supports (decoder scratch space).
    static constexpr int kMaxRoots = 32;

    /// symsize: bits per symbol (<= 8); gfpoly: field generator polynomial; fcr: first
    /// consecutive root (index form); prim: primitive element; nroots: parity symbols;
    /// pad: symbols missing at the front of a shortened block.
    /// Same parameters and same checks as init_rs_char(); a rejected set gives !valid().
    constexpr ReedSolomon(int symsize, int gfpoly, int fcr, int prim, int nroots, int pad)
    {
        if (symsize < 0 || symsize > 8) return;
        if (fcr < 0 || fcr >= (1 << symsize)) return;
        if (prim <= 0 || prim >= (1 << symsize)) return;
        if (nroots < 0 || nroots >= (1 << symsize)) return;
        if (pad < 0 || pad >= ((1 << symsize) - 1 - nroots)) return;
        if (nroots > kMaxRoots) return;

        mm_ = symsize;
        nn_ = (1 << symsize) - 1;
        pad_ = pad;

        /* Generate Galois field lookup tables */
        index_of_[0] = static_cast<std::uint8_t>(nn_); /* log(zero) = -inf */
        alpha_to_[nn_] = 0;                            /* alpha**-inf = 0 */
        int sr = 1;
        for (int i = 0; i < nn_; i++) {
            index_of_[sr] = static_cast<std::uint8_t>(i);
            alpha_to_[i] = static_cast<std::uint8_t>(sr);
            sr <<= 1;
            if (sr & (1 << symsize)) sr ^= gfpoly;
            sr &= nn_;
        }
        if (sr != 1) return; /* field generator polynomial is not primitive! */

        fcr_ = fcr;
        prim_ = prim;
        nroots_ = nroots;

        /* Find prim-th root of 1, used in decoding */
        int iprim = 1;
        for (; (iprim % prim) != 0; iprim += nn_) {
        }
        iprim_ = iprim / prim;

        /* Form RS code generator polynomial from its roots */
        genpoly_[0] = 1;
        for (int i = 0, root = fcr * prim; i < nroots; i++, root += prim) {
            genpoly_[i + 1] = 1;
            /* Multiply genpoly[] by  @**(root + x) */
            for (int j = i; j > 0; j--) {
                if (genpoly_[j] != 0)
                    genpoly_[j] = genpoly_[j - 1] ^ alpha_to_[modnn(index_of_[genpoly_[j]] + root)];
                else
                    genpoly_[j] = genpoly_[j - 1];
            }
            /* genpoly[0] can never be zero */
            genpoly_[0] = alpha_to_[modnn(index_of_[genpoly_[0]] + root)];
        }
        /* convert genpoly[] to index form for quicker encoding */
        for (int i = 0; i <= nroots; i++) genpoly_[i] = index_of_[genpoly_[i]];

        valid_ = true;
    }

    constexpr bool valid() const { return valid_; }
    constexpr int block_length() const { return nn_ - pad_; }  ///< symbols per (shortened) block
    constexpr int parity_length() const { return nroots_; }
    constexpr int data_length() const { return nn_ - pad_ - nroots_; }

    /// Corrects `data` (block_length() symbols: data then parity) in place.
    /// Replaces decode_rs_char(). eras_pos holds no_eras erasure positions on entry and
    /// receives the positions of the corrected symbols (as far as it has room).
    /// Returns the number of corrected symbols, or -1 if the block is uncorrectable, the
    /// codec is invalid or `data` is too short.
    int decode(std::span<std::uint8_t> data, std::span<int> eras_pos = {}, int no_eras = 0) const;

    /// Computes the parity_length() parity symbols for data_length() data symbols.
    bool encode(std::span<const std::uint8_t> data, std::span<std::uint8_t> parity) const;

private:
    constexpr int modnn(int x) const
    {
        while (x >= nn_) {
            x -= nn_;
            x = (x >> mm_) + (x & nn_);
        }
        return x;
    }

    std::array<std::uint8_t, 256> alpha_to_{};           /* log lookup table */
    std::array<std::uint8_t, 256> index_of_{};           /* Antilog lookup table */
    std::array<std::uint8_t, kMaxRoots + 1> genpoly_{};  /* Generator polynomial */
    int mm_ = 0;     /* Bits per symbol */
    int nn_ = 0;     /* Symbols per block (= (1<<mm)-1) */
    int nroots_ = 0; /* Number of generator roots = number of parity symbols */
    int fcr_ = 0;    /* First consecutive root, index form */
    int prim_ = 0;   /* Primitive element, index form */
    int iprim_ = 0;  /* prim-th root of 1, index form */
    int pad_ = 0;    /* Padding bytes in shortened block */
    bool valid_ = false;
};

}  // namespace cuf::dsp
