// SPDX-License-Identifier: GPL-3.0-or-later
// Compiles every header-only part of core with the target toolchain, so a header that only
// the host tests use cannot rot unnoticed in the firmware build.
#include "cuf/clock.hpp"
#include "cuf/control.hpp"
#include "cuf/core.hpp"
#include "cuf/manifest.hpp"
#include "cuf/provision.hpp"
#include "cuf/scan_policy.hpp"
#include "cuf/sonde.hpp"
#include "cuf/telemetry.hpp"
#include "cuf/wifi_policy.hpp"
