/*
 * dxlAPRS toolchain
 *
 * Copyright (C) Christian Rabler <oe5dxl@oevsv.at>
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS41.cpp (reedsolomon41, RS41::receive) and
 * RX_FSK/src/RS92.cpp (reedsolomon92) of rdz_ttgo_sonde by Hansi Reiser, DL9RDZ.
 * See cuf/dsp/vaisala.hpp.
 */
#include "cuf/dsp/vaisala.hpp"

#include "cuf/dsp/bits.hpp"

namespace cuf::dsp {

std::int32_t rs41_reed_solomon(std::span<std::uint8_t> buf, unsigned len2)
{
    if (len2 > 230U || buf.size() < static_cast<std::size_t>(len2) * 2U + 58U) return -1;

    std::uint32_t i;
    std::int32_t res1;
    std::int32_t res;
    std::uint8_t b1[256];
    std::uint8_t b[256];
    std::uint32_t tmp;
    for (i = 0UL; i <= 255UL; i++) {
        b[i] = 0;
        b1[i] = 0;
    } /* end for */
    tmp = len2;
    i = 0UL;
    if (i <= tmp) for (;; i++) {
        b[230UL - i] = buf[i * 2UL + 56UL];
        b1[230UL - i] = buf[i * 2UL + 57UL];
        if (i == tmp) break;
    } /* end for */
    for (i = 0UL; i <= 23UL; i++) {
        b[254UL - i] = buf[i + 8UL];
        b1[254UL - i] = buf[i + 32UL];
    } /* end for */
    res = kVaisalaRs.decode(std::span<std::uint8_t>(b, 255));
    res1 = kVaisalaRs.decode(std::span<std::uint8_t>(b1, 255));
    if (res > 0L && res <= 12L) {
        tmp = len2;
        i = 0UL;
        if (i <= tmp) for (;; i++) {
            buf[i * 2UL + 56UL] = b[230UL - i];
            if (i == tmp) break;
        } /* end for */
        for (i = 0UL; i <= 23UL; i++) {
            buf[i + 8UL] = b[254UL - i];
        } /* end for */
    }
    if (res1 > 0L && res1 <= 12L) {
        tmp = len2;
        i = 0UL;
        if (i <= tmp) for (;; i++) {
            buf[i * 2UL + 57UL] = b1[230UL - i];
            if (i == tmp) break;
        } /* end for */
        for (i = 0UL; i <= 23UL; i++) {
            buf[i + 32UL] = b1[254UL - i];
        } /* end for */
    }
    if (res < 0L || res1 < 0L) return -1L;
    else return res + res1;
} /* end reedsolomon41() */

std::int32_t rs41_reed_solomon_auto(std::span<std::uint8_t> frame)
{
    std::int32_t corr = rs41_reed_solomon(frame, kRs41ShortRsLen);  // try short frame first
    if (corr < 0) {
        corr = rs41_reed_solomon(frame, kRs41LongRsLen);  // try long frame
    }
    return corr;
}

std::int32_t rs92_reed_solomon(std::span<std::uint8_t> buf)
{
    if (buf.size() < 240U) return -1;

    std::uint32_t i;
    std::int32_t res;
    std::uint8_t b[256];
    for (i = 0UL; i <= 255UL; i++) {
        b[i] = 0;
    } /* end for */
    for (i = 0UL; i <= 209UL; i++) {
        b[230UL - i] = buf[i + 6UL];
    } /* end for */
    for (i = 0UL; i <= 23UL; i++) {
        b[254UL - i] = buf[i + 216UL];
    } /* end for */
    res = kVaisalaRs.decode(std::span<std::uint8_t>(b, 255));
    if (res > 0L && res <= 12L) {
        for (i = 0UL; i <= 209UL; i++) {
            buf[i + 6UL] = b[230UL - i];
        } /* end for */
        for (i = 0UL; i <= 23UL; i++) {
            buf[i + 216UL] = b[254UL - i];
        } /* end for */
    }
    return res;
} /* end reedsolomon92() */

void rs41_descramble(std::span<std::uint8_t> data, std::size_t first_index)
{
    for (std::size_t i = 0; i < data.size(); i++) {
        data[i] = reverse_bits(data[i]);
    }
    for (std::size_t i = 0; i < data.size(); i++) {
        data[i] = data[i] ^ kRs41Mask[(first_index + i) & 0x3F];
    }
}

}  // namespace cuf::dsp
