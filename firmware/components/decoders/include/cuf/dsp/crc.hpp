/*
 * Frame checksums of the supported sondes.
 *
 * Copyright (C) Hansi Reiser, DL9RDZ, and the rdz_ttgo_sonde contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported for CUFSonde 0.2 from rdz_ttgo_sonde:
 *  - RX_FSK/src/RS41.cpp crcrs()/Gencrctab() (dxlAPRS toolchain, Christian Rabler OE5DXL)
 *    and RX_FSK/src/rs92gps.cpp crc16() (rs1729/RS, Zilog80): both are CRC-16/CCITT-FALSE,
 *    computed here bit by bit instead of with a run-time table;
 *  - RX_FSK/src/M10M20.cpp update_checkM10M20()/crc_M10M20()/checkM10M20crc() and the first
 *    block check of decodeframeM20() (checksum by rs1729/RS, frame logic after sondeudp of
 *    dxlAPRS);
 *  - RX_FSK/src/MP3H.cpp checkMP3CRC() (offsets from rs1729/RS mp3h1mod.c).
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace cuf::dsp {

/// CRC-16/CCITT-FALSE: polynomial 0x1021, start 0xFFFF, MSB first, no final XOR.
constexpr std::uint16_t crc16_ccitt_false(std::span<const std::uint8_t> data)
{
    int rem = 0xFFFF;
    for (std::uint8_t byte : data) {
        rem = rem ^ (byte << 8);
        for (int j = 0; j < 8; j++) {
            if (rem & 0x8000) {
                rem = (rem << 1) ^ 0x1021;
            } else {
                rem = (rem << 1);
            }
            rem &= 0xFFFF;
        }
    }
    return static_cast<std::uint16_t>(rem);
}

/// CRC-16/MODBUS: polynomial 0xA001 (reflected 0x8005), start 0xFFFF, LSB first.
constexpr std::uint16_t crc16_modbus(std::span<const std::uint8_t> data)
{
    std::uint16_t rem = 0xffff;
    for (std::uint8_t byte : data) {
        rem ^= byte;
        for (int j = 0; j < 8; j++) {
            if (rem & 0x1)
                rem = static_cast<std::uint16_t>((rem >> 1) ^ 0xA001);
            else
                rem = static_cast<std::uint16_t>(rem >> 1);
        }
    }
    return rem;
}

/// True if the CRC over frame[from .. to-3] equals the little-endian CRC stored in
/// frame[to-2], frame[to-1]. Replaces crcrs(frame, len, from, to) of RS41.cpp.
constexpr bool rs41_block_crc_ok(std::span<const std::uint8_t> frame, std::size_t from, std::size_t to)
{
    if (to < from + 2 || to > frame.size()) return false;
    const std::uint16_t crc = crc16_ccitt_false(frame.subspan(from, to - 2 - from));
    return frame[to - 2] == static_cast<std::uint8_t>(crc & 0xFF) && frame[to - 1] == static_cast<std::uint8_t>(crc >> 8);
}

/// RS92 block check on the 240 byte frame: CRC over frame[start .. start+len-1] against the
/// little-endian value at frame[start+len]. Replaces the pair crc16(start, len) / crc_frame
/// of rs92gps.cpp, including its rule that a block reaching the frame end is not checked
/// (start+len >= 240 gives false).
constexpr bool rs92_block_crc_ok(std::span<const std::uint8_t> frame, std::size_t start, std::size_t len)
{
    constexpr std::size_t kFrameLen = 240;
    if (frame.size() < kFrameLen || start + len >= kFrameLen || start + len + 1 >= kFrameLen) return false;
    const std::uint16_t crc = crc16_ccitt_false(frame.subspan(start, len));
    return crc == static_cast<std::uint16_t>(frame[start + len] | (frame[start + len + 1] << 8));
}

/// One step of the M10/M20 checksum. Replaces update_checkM10M20().
constexpr std::uint16_t m10_checksum_update(int c, std::uint8_t b)
{
    int c0 = 0, c1 = 0, t = 0, t6 = 0, t7 = 0, s = 0;
    c1 = c & 0xFF;
    // B
    b = static_cast<std::uint8_t>((b >> 1) | ((b & 1) << 7));
    b ^= (b >> 2) & 0xFF;
    // A1
    t6 = (c & 1) ^ ((c >> 2) & 1) ^ ((c >> 4) & 1);
    t7 = ((c >> 1) & 1) ^ ((c >> 3) & 1) ^ ((c >> 5) & 1);
    t = (c & 0x3F) | (t6 << 6) | (t7 << 7);
    // A2
    s = (c >> 7) & 0xFF;
    s ^= (s >> 2) & 0xFF;
    c0 = b ^ t ^ s;
    return static_cast<std::uint16_t>(((c1 << 8) | c0) & 0xFFFF);
}

/// M10/M20 checksum of a byte range. Replaces crc_M10M20(len, msg).
constexpr std::uint16_t m10_checksum(std::span<const std::uint8_t> msg)
{
    std::uint16_t cs = 0;
    for (std::uint8_t b : msg) cs = m10_checksum_update(cs, b);
    return cs;
}

/// True if the checksum of msg[0 .. crcpos-1] equals the big-endian value at msg[crcpos].
/// Replaces checkM10M20crc(crcpos, msg). M10: crcpos 99; M20: frame length - 2.
constexpr bool m10_frame_ok(std::span<const std::uint8_t> msg, std::size_t crcpos)
{
    if (msg.size() < crcpos + 2) return false;
    const std::uint16_t cs = m10_checksum(msg.first(crcpos));
    const std::uint16_t cs1 = static_cast<std::uint16_t>((msg[crcpos] << 8) | msg[crcpos + 1]);
    return cs1 == cs;
}

inline constexpr std::size_t kM10FrameLen = 101;
inline constexpr std::size_t kM10CrcPos = 99;
inline constexpr std::size_t kM20FrameLen = 88;
inline constexpr std::size_t kM20BlockCrcPos = 22;

/// M20 first block: checksum over 0x16 followed by data[2 .. 21], compared with the
/// big-endian value at data[22]. Replaces the `crcbok` computation of decodeframeM20().
constexpr bool m20_first_block_ok(std::span<const std::uint8_t> data)
{
    if (data.size() < kM20BlockCrcPos + 2) return false;
    std::uint16_t cs = m10_checksum_update(0, 0x16);
    for (std::size_t i = 2; i < kM20BlockCrcPos; i++) cs = m10_checksum_update(cs, data[i]);
    return cs == static_cast<std::uint16_t>((data[kM20BlockCrcPos] << 8) | data[kM20BlockCrcPos + 1]);
}

/// Number of bytes of an M20 frame as decodeframeM20() takes it from the first byte
/// (data[0]+1, at most 88).
constexpr std::size_t m20_frame_length(std::uint8_t first_byte)
{
    std::size_t frl = static_cast<std::size_t>(first_byte) + 1;
    if (frl > kM20FrameLen) frl = kM20FrameLen;
    return frl;
}

inline constexpr std::size_t kMp3hFrameLen = 49;
inline constexpr std::size_t kMp3hCrcPos = 45;

/// MP3-H1: CRC-16/MODBUS over data[0 .. 44] against the little-endian value at data[45].
/// Replaces checkMP3CRC().
constexpr bool mp3h_frame_ok(std::span<const std::uint8_t> data)
{
    if (data.size() < kMp3hCrcPos + 2) return false;
    const std::uint16_t crcdat = static_cast<std::uint16_t>(data[kMp3hCrcPos] | (data[kMp3hCrcPos + 1] << 8));
    return crc16_modbus(data.first(kMp3hCrcPos)) == crcdat;
}

}  // namespace cuf::dsp
