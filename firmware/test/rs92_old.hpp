// SPDX-License-Identifier: GPL-3.0-or-later
// The old RS92 decoder (rdz-reference/RS92.cpp) for the equivalence test: verbatim excerpts cut
// out by tools/extract_old.py (see run-rs92-tests.sh), inside a namespace with stand-ins for
// what they use of the firmware around them. The old rs92gps.cpp, nav_gps_vel.cpp, rsc.cpp
// and rsc_decode.cpp are compiled unmodified and linked in; their declarations (gpx,
// print_frame) come from the old headers, which the including test has already included.
// Test code only.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// rdz-reference/rsc.h
long decodersc(char[], uint32_t[], uint32_t);
void initrsc(void);

namespace old_rs92 {

typedef uint8_t byte;
#define TAG "RS92"
#define LOG_D(...) ((void)0)
#define LOG_W(...) ((void)0)

// rdz-reference/Sonde.h: the fields the RS92 decoder writes, with their types.
struct SondeData {
    char id[10];
    char ser[12];
    bool validID;
    float lat;
    float lon;
    float alt;
    float vs;
    float hs;
    float dir;
    uint8_t sats;
    uint8_t validPos;
    uint32_t time;
    uint32_t frame;
    uint32_t vframe;
    bool validTime;
};
struct SondeInfo {
    int rssi;
    int32_t afc;
    SondeData d;
};
struct Sonde {
    SondeInfo list[1]{};
    SondeInfo *sondeList = list;
    SondeInfo *si() { return list; }
};
inline Sonde sonde;
struct RXTask {
    uint16_t receiveSonde = 0;
};
inline RXTask rxtask;

struct RadioShim {
    int16_t getRSSI() { return 0; }
    int32_t getFEI() { return 0; }
    int32_t getAFC() { return 0; }
};
inline RadioShim radio;

// RS92.h
class RS92 {
public:
    void process8N1data(uint8_t data);
    void decodeframe92(uint8_t *data);
    int waitRXcomplete();
};

#include "old_rs92_dec.inc"  // RS92.cpp

inline RS92 rs92;

}  // namespace old_rs92

#undef TAG
#undef LOG_D
#undef LOG_W
