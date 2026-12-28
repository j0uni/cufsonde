// SPDX-License-Identifier: GPL-3.0-or-later
// The old MP3-H1 decoder (rdz-reference/MP3H.cpp) for the equivalence test: verbatim excerpts
// cut out by tools/extract_old.py (see run-mp3h-tests.sh), inside a namespace with stand-ins
// for what they use of the firmware around them: the sonde record, the SX1278 FIFO, millis()
// and delay(). Test code only.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace old_mp3h {

typedef uint8_t byte;
#define TAG "MP3H"
#define LOG_D(...) ((void)0)
#define LOG_W(...) ((void)0)

// rdz-reference/Sonde.h: the fields the MP3-H1 decoder writes, with their types.
enum RxResult { RX_OK, RX_TIMEOUT, RX_ERROR, RX_UNKNOWN, RX_NOPOS };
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
    uint32_t vframe;
};
struct SondeInfo {
    int rssi;
    int32_t afc;
    SondeData d;
};
struct Sonde {
    SondeInfo info{};
    SondeInfo *si() { return &info; }
};
inline Sonde sonde;

// rdz-reference/Radio.h
#define FIFO_EMPTY 0x01
#define FIFO_FULL 0x02
#define FIFO_OVERRUN 0x04
#define FIFO_PAYLOAD_READY 0x08

// Time only moves in delay(), as on a device whose loop is much faster than the bit rate.
inline unsigned long g_millis = 0;
inline unsigned long millis() { return g_millis; }
inline void delay(unsigned long ms) { g_millis += ms; }

// A FIFO that is found empty once after every byte: at 2400 bit/s a byte arrives every
// 3.3 ms and the old loop polls far more often, so it handles "FIFO empty" after each byte.
struct RadioShim {
    std::vector<uint8_t> stream;
    size_t pos = 0;
    int phase = 0;
    bool exhausted() const { return pos >= stream.size(); }
    uint8_t fifoStatus()
    {
        if (phase == 2) { phase = 1; return 0; }           // the status read right after a byte
        if (phase == 1) { phase = 0; return FIFO_EMPTY; }  // the next poll finds nothing yet
        return exhausted() ? FIFO_EMPTY : 0;
    }
    uint8_t readFifoByte() { phase = 2; return stream[pos++]; }
    void clearIRQFlags() {}
    int16_t getRSSI() { return 0; }
    int32_t getFEI() { return 0; }
    int32_t getAFC() { return 0; }
};
inline RadioShim radio;

// MP3H.h
class MP3H {
public:
    void printRaw(uint8_t *data, int len);
    void processMP3Hdata(uint8_t data);
    int decodeframeMP3H(uint8_t *data);
    int receive();
};

#include "old_mp3h_geo.inc"  // RS41.cpp: atang2(), wgs84r()
#include "old_mp3h_mon.inc"  // DFM.cpp: MON[]
#include "old_mp3h_dec.inc"  // MP3H.cpp

inline MP3H mp3h;

}  // namespace old_mp3h

#undef TAG
#undef LOG_D
#undef LOG_W
#undef OFS
#undef PI
#undef RAD
#undef DEG
