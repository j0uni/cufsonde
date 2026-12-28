// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for rdz-reference/Sonde.h (equivalence tests only): just what the old
// rs92gps.cpp uses, and its printing switched off.
#pragma once

#include <Arduino.h>

struct SondeShim {
    struct {
        struct {
            int alt2d = 0;
        } rs92;
    } config;
};
inline SondeShim sonde;

#undef fprintf
#define fprintf(...) ((void)0)
