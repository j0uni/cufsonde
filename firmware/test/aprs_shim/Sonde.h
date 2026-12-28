// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

#include "old_sonde_types.inc"

class Sonde {
public:
    SondeType realType(SondeInfo *si);
};
extern Sonde sonde;
