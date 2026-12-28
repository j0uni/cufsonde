/*
 * Copyright (C) Hansi Reiser, DL9RDZ, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/DFM.cpp and DFM.h of rdz_ttgo_sonde, which
 * follow the DFM decoder of rs1729/RS (Zilog80). See cuf/dsp/dfm.hpp.
 */
#include "cuf/dsp/dfm.hpp"

#include "cuf/dsp/bits.hpp"

namespace cuf::dsp {

namespace {

constexpr int B = 8;  // bits per code word
constexpr int S = 4;  // data bits per code word

constexpr std::uint8_t H[4][8] =  // extended Hamming(8,4) particy check matrix
    {{0, 1, 1, 1, 1, 0, 0, 0},
     {1, 0, 1, 1, 0, 1, 0, 0},
     {1, 1, 0, 1, 0, 0, 1, 0},
     {1, 1, 1, 0, 0, 0, 0, 1}};
constexpr std::uint8_t He[8] = {0x7, 0xB, 0xD, 0xE, 0x8, 0x4, 0x2, 0x1};  // Spalten von H:
                                                                           // 1-bit-error-Syndrome

constexpr int bitpick(std::uint8_t value, int bitpos) { return ((value) >> (7 - (bitpos))) & 0x01; }

}  // namespace

// Input: str: packed data, MSB first
bool dfm_deinterleave(std::span<const std::uint8_t> str, int L, std::span<std::uint8_t> block)
{
    if (L <= 0 || str.size() < static_cast<std::size_t>(L) || block.size() < static_cast<std::size_t>(B * L)) return false;
    int i, j;
    for (j = 0; j < B; j++) {  // L = 7 (CFG), 13 (DAT1, DAT2)
        for (i = 0; i < L; i++) {
            block[B * i + j] = bitpick(str[(L * j + i) / 8], (L * j + i) & 7) ? 0 : 1;
        }
    }
    return true;
}

// Error correction for hamming code
// returns 0: ok   >0: 1 error was corrected -1: uncorrectable error
int dfm_hamming_check(std::span<std::uint8_t, 8> code)
{
    int i, j;
    std::uint32_t synval = 0;
    std::uint8_t syndrom[4];
    int ret = 0;

    for (i = 0; i < 4; i++) {
        syndrom[i] = 0;
        for (j = 0; j < 8; j++) {
            syndrom[i] ^= H[i][j] & code[j];
        }
    }
    synval = bits_to_value(syndrom);
    if (synval) {
        ret = -1;
        for (j = 0; j < 8; j++) {   // 1-bit-error
            if (synval == He[j]) {  // reicht auf databits zu pruefen, d.h.
                ret = j + 1;        // (systematischer Code) He[0..3]
                break;
            }
        }
    } else
        ret = 0;
    if (ret > 0) code[ret - 1] ^= 0x1;

    return ret;
}

// Extended (8,4) Hamming code
// Return number of corrected bits, -1 if uncorrectable error
int dfm_hamming(std::span<std::uint8_t> ham, int L, std::span<std::uint8_t> sym, bool use_ecc)
{
    if (L <= 0 || ham.size() < static_cast<std::size_t>(B * L) || sym.size() < static_cast<std::size_t>(S * L)) return -1;
    int i, j;
    int ret = 0;               // DFM: length L = 7 or 13
    for (i = 0; i < L; i++) {  // L bytes (4bit data, 4bit parity)
        if (use_ecc) {
            int res = dfm_hamming_check(ham.subspan(static_cast<std::size_t>(8 * i)).first<8>());
            if (res < 0) ret = -1;
            else if (ret >= 0 && res > 0) ret++;
        }
        // systematic Hamming code: copy bits 0..3
        for (j = 0; j < 4; j++) {
            sym[4 * i + j] = ham[8 * i + j];
        }
    }
    return ret;
}

DfmBlocks dfm_decode_frame(std::span<const std::uint8_t, kDfmFrameLen> data, bool use_ecc)
{
    std::uint8_t hamming_conf[7 * B];   //  7*8=56
    std::uint8_t hamming_dat1[13 * B];  // 13*8=104
    std::uint8_t hamming_dat2[13 * B];

    std::uint8_t block_conf[7 * S];  //  7*4=28
    std::uint8_t block_dat1[13 * S]; // 13*4=52
    std::uint8_t block_dat2[13 * S];

    dfm_deinterleave(data.subspan(0, 7), 7, hamming_conf);
    dfm_deinterleave(data.subspan(7, 13), 13, hamming_dat1);
    dfm_deinterleave(data.subspan(20, 13), 13, hamming_dat2);

    DfmBlocks out;
    out.ret_conf = dfm_hamming(hamming_conf, 7, block_conf, use_ecc);
    out.ret_dat1 = dfm_hamming(hamming_dat1, 13, block_dat1, use_ecc);
    out.ret_dat2 = dfm_hamming(hamming_dat2, 13, block_dat2, use_ecc);

    pack_nibble_bits(block_conf, out.conf, 7);
    pack_nibble_bits(block_dat1, out.dat1, 13);
    pack_nibble_bits(block_dat2, out.dat2, 13);
    return out;
}

}  // namespace cuf::dsp
