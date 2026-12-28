/*
 * Bit and byte helpers shared by the sonde decoders.
 *
 * Copyright (C) Hansi Reiser, DL9RDZ, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS41.cpp (reverse, bits2val, bitsToBytes,
 * getint32/getint24/getcard16/getint16), RX_FSK/src/DFM.cpp (bits2val, bitsToBytes),
 * RX_FSK/src/M10M20.cpp (getint32/getint24/getint24_r/getint16/getint16_r) and
 * RX_FSK/src/MP3H.cpp (u4/u2/i4/i2) of rdz_ttgo_sonde. The RS41 getters come from the
 * dxlAPRS toolchain (Christian Rabler, OE5DXL).
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace cuf::dsp {

/// Reverses the bit order of a byte. Replaces reverse() of RS41.cpp.
constexpr std::uint8_t reverse_bits(std::uint8_t n)
{
    constexpr std::uint8_t lookup[16] = {0x0, 0x8, 0x4, 0xc, 0x2, 0xa, 0x6, 0xe,
                                         0x1, 0x9, 0x5, 0xd, 0x3, 0xb, 0x7, 0xf};
    return static_cast<std::uint8_t>((lookup[n & 0x0f] << 4) | lookup[n >> 4]);
}

/// Value of up to 32 one-bit-per-byte entries, first entry is the most significant bit.
/// Replaces RS41/RS92/DFM::bits2val().
constexpr std::uint32_t bits_to_value(std::span<const std::uint8_t> bits)
{
    std::uint32_t val = 0;
    const std::size_t len = bits.size();
    for (std::size_t j = 0; j < len; j++) {
        val |= static_cast<std::uint32_t>(bits[j]) << (len - 1 - j);
    }
    return val;
}

/// Packs `nibbles`*4 one-bit-per-byte entries MSB first into bytes; a trailing half byte
/// ends up in the low nibble of the last byte. Replaces RS41/DFM::bitsToBytes(bits, bytes,
/// len) including its treatment of the last byte (masked with 0x0F also when it is full).
/// `bytes` needs (nibbles*4+7)/8 entries. Returns false if a span is too short.
constexpr bool pack_nibble_bits(std::span<const std::uint8_t> bits, std::span<std::uint8_t> bytes, int nibbles)
{
    if (nibbles <= 0) return false;
    const std::size_t nbits = static_cast<std::size_t>(nibbles) * 4;
    const std::size_t nbytes = (nbits + 7) / 8;
    if (bits.size() < nbits || bytes.size() < nbytes) return false;
    for (std::size_t n = 0; n < nbytes; n++) bytes[n] = 0;
    std::size_t i = 0;
    for (i = 0; i < nbits; i++) {
        bytes[i / 8] = static_cast<std::uint8_t>((bytes[i / 8] << 1) | (bits[i] ? 1 : 0));
    }
    bytes[(i - 1) / 8] &= 0x0F;
    return true;
}

// Fixed-width integers at the start of `d`. The caller guarantees the length.
// le_*: least significant byte first (RS41, RS92, MP3-H1, some M20 fields).
// be_*: most significant byte first (M10, M20).

constexpr std::uint16_t le_u16(const std::uint8_t *d)  // RS41 getcard16, MP3H u2
{
    return static_cast<std::uint16_t>(d[0] | (d[1] << 8));
}
constexpr std::int16_t le_i16(const std::uint8_t *d)  // RS41 getint16, M10M20 getint16_r, MP3H i2
{
    return static_cast<std::int16_t>(le_u16(d));
}
constexpr std::uint32_t le_u24(const std::uint8_t *d)  // RS41 getint24
{
    return static_cast<std::uint32_t>(d[0]) | (static_cast<std::uint32_t>(d[1]) << 8) |
           (static_cast<std::uint32_t>(d[2]) << 16);
}
constexpr std::int32_t le_i24_unsigned(const std::uint8_t *d)  // M10M20 getint24_r (no sign extension)
{
    return static_cast<std::int32_t>(le_u24(d));
}
constexpr std::uint32_t le_u32(const std::uint8_t *d)  // MP3H u4
{
    return static_cast<std::uint32_t>(d[0]) | (static_cast<std::uint32_t>(d[1]) << 8) |
           (static_cast<std::uint32_t>(d[2]) << 16) | (static_cast<std::uint32_t>(d[3]) << 24);
}
constexpr std::int32_t le_i32(const std::uint8_t *d)  // RS41 getint32, MP3H i4
{
    return static_cast<std::int32_t>(le_u32(d));
}
constexpr std::int16_t be_i16(const std::uint8_t *d)  // M10M20 getint16
{
    return static_cast<std::int16_t>(d[1] | (static_cast<std::uint16_t>(d[0]) << 8));
}
constexpr std::int32_t be_i24_unsigned(const std::uint8_t *d)  // M10M20 getint24 (no sign extension)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(d[2]) | (static_cast<std::uint32_t>(d[1]) << 8) |
                                     (static_cast<std::uint32_t>(d[0]) << 16));
}
constexpr std::int32_t be_i32(const std::uint8_t *d)  // M10M20 getint32
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(d[3]) | (static_cast<std::uint32_t>(d[2]) << 8) |
                                     (static_cast<std::uint32_t>(d[1]) << 16) |
                                     (static_cast<std::uint32_t>(d[0]) << 24));
}

}  // namespace cuf::dsp
