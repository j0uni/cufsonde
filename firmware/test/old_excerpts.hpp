// SPDX-License-Identifier: GPL-3.0-or-later
// Brings the verbatim excerpts of the old decoders (made by tools/extract_old.py) into
// namespaces, with the few declarations they need around them. Test code only.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

typedef uint8_t byte;
#define TAG "test"
#define LOG_D(...) ((void)0)

namespace old_shim {
// The fields of the old SondeData that the excerpts write, with the old types.
struct SondeData {
    float lat;
    float lon;
    float alt;
    float vs;
    float hs;
    float dir;
    uint8_t sats;
    uint8_t validPos;
};
struct SondeInfo {
    SondeData d;
};
struct Sonde {
    SondeInfo info{};
    SondeInfo *si() { return &info; }
};
inline Sonde sonde;
}  // namespace old_shim

namespace old_rs41 {
using old_shim::sonde;
using old_shim::SondeData;
struct RS41 {
    uint32_t bits2val(const uint8_t *bits, int len);
    void bitsToBytes(uint8_t *bits, uint8_t *bytes, int len);
};
#include "old_rs41.inc"
}  // namespace old_rs41

namespace old_m10m20 {
#include "old_m10m20.inc"
}  // namespace old_m10m20

namespace old_mp3h {
using old_rs41::atang2;
using old_rs41::wgs84r;
using old_shim::sonde;
using old_shim::SondeData;
#include "old_mp3h.inc"
inline int32_t call_i4(uint8_t *d) { return i4(d); }
inline int16_t call_i2(uint8_t *d) { return i2(d); }
}  // namespace old_mp3h

namespace old_dfm {
struct DFM {
    const int B = 8;
#include "old_dfm_h.inc"
    int use_ecc = 1;
    void deinterleave(uint8_t *str, int L, uint8_t *block);
    uint32_t bits2val(const uint8_t *bits, int len);
    int check(uint8_t code[8]);
    int hamming(uint8_t *ham, int L, uint8_t *sym);
    void bitsToBytes(uint8_t *bits, uint8_t *bytes, int len);
};
#include "old_dfm.inc"
}  // namespace old_dfm
