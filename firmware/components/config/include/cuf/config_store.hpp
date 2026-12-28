// SPDX-License-Identifier: GPL-3.0-or-later
// Settings persistence in NVS (ESP-IDF only).
#pragma once
#include <string>

#include "cuf/config.hpp"

namespace cuf::config {

// Initialises the default NVS partition (erasing it only when NVS itself reports that its
// layout is unusable). Call once at boot before anything else in this header.
bool store_init();

// The stored settings, or the defaults when nothing valid is stored. Never fails.
Settings load();

// Validates, then replaces the stored document in one NVS blob write. On failure the
// previous document stays in place and *error (if given) says why.
bool save(const Settings& settings, std::string* error = nullptr);

}  // namespace cuf::config
