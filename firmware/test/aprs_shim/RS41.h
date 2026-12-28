// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "Sonde.h"

class RS41 {
public:
    static int getSubtype(char *buf, int buflen, SondeInfo *si);
};
