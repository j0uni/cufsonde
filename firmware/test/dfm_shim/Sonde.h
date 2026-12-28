// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for rdz-reference/Sonde.h, only for compiling the unmodified old DFM.cpp in
// firmware/test/run-dfm-tests.sh: the result codes, the fields of SondeData/SondeInfo that
// DFM.cpp reads or writes (same names and types as in the old header) and the two settings
// it uses. Not used by the firmware.
#pragma once

#include <Arduino.h>

enum RxResult { RX_OK, RX_TIMEOUT, RX_ERROR, RX_UNKNOWN, RX_NOPOS };

typedef struct st_sondedata {
    char id[10];
    char ser[12];
    bool validID;
    char typestr[5];
    int8_t subtype;
    float lat;
    float lon;
    float alt;
    float vs;
    float hs;
    float dir;
    uint8_t sats;
    uint8_t validPos;
    uint32_t time;
    uint16_t msec;
    uint32_t frame;
    uint32_t vframe;
    bool validTime;
    float temperature;
    float batteryVoltage = -1;
} SondeData;

struct SondeInfo {
    SondeData d;
    int rssi = 0;
    int32_t afc = 0;
};

struct OldSondeShim {
    struct {
        struct {
            int agcbw = 20800;
            int rxbw = 10400;
        } dfm;
    } config;
    SondeInfo info{};
    SondeInfo *si() { return &info; }
};
inline OldSondeShim sonde;

// Arduino time, driven by the test (dfm_test.cpp).
unsigned long millis();
void delay(unsigned long ms);
