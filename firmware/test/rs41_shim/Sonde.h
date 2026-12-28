// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for rdz-reference/Sonde.h, only for compiling the unmodified old RS41.cpp in
// the RS41 equivalence test (firmware/test/run-rs41-tests.sh). The data types the decoder
// writes (RxResult, SondeType, SondeData, SondeInfo) are the old ones, cut out verbatim by
// tools/extract_old.py into old_sonde_types.inc; only the Sonde class is reduced to what
// RS41.cpp uses.
#pragma once

#include <Arduino.h>
#include <inttypes.h>
#include <math.h>
#include <time.h>

typedef bool boolean;

#include "old_sonde_types.inc"

class Sonde {
public:
    struct {
        struct {
            int agcbw = 12500;
            int rxbw = 6300;
        } rs41;
    } config;
    SondeInfo info{};
    SondeInfo *si() { return &info; }
    void clearAllData(SondeInfo *si);
};
extern Sonde sonde;
