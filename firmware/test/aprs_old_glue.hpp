// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cuf/sonde.hpp"

// The returned text is overwritten by the next reference call.
std::string_view oldAprsPacket(const cuf::SondeFix &fix, const cuf::RxMeta &meta,
                               const char *call, const char *objectCall);
