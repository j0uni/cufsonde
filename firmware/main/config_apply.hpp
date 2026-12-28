// SPDX-License-Identifier: GPL-3.0-or-later
// PUT /api/config and CUF2 USB set-up: turn a patch into validated settings, and decide what of a change the
// running firmware can take over at once and what needs a restart. Pure, no ESP-IDF includes
// (host-tested in firmware/test/app_config_test.cpp).
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "cuf/config.hpp"
#include "cuf/http_provider.hpp"
#include "cuf/net_provision.hpp"

namespace cuf::app {

struct PatchResult {
    std::optional<config::Settings> settings;  // set when the patch is acceptable
    std::string field;                         // settings path of the first problem, may be empty
    std::string message;
};

// Merges `patch` (a JSON object in the settings schema, see docs/API.md) into `current` and
// validates the result. Secrets that the patch does not name are kept.
PatchResult mergePatch(std::string_view patch, const config::Settings &current);

// What changed between two settings, grouped by who has to hear about it.
struct ConfigChange {
    bool channels = false;      // frequency list: ReceiverTask::setChannels
    bool receiver = false;      // scan.* or spectrum sweep: ReceiverTask::setSettings
    bool finding = false;       // scan.mode, scan.import or scan.sweep: channel book, import task
    bool presentation = false;  // station position, report interval, token, spectrum display,
                                // lock rule shown in the state: the state hub
    bool restart = false;       // station.name, wifi, mqtt (but its intervals), board, outputs,
                                // radio, display: read once at boot
    constexpr bool any() const { return channels || receiver || finding || presentation || restart; }
};

ConfigChange diffSettings(const config::Settings &before, const config::Settings &after);

// The settings write behind PUT /api/config and the CUF2 PUT: merge and validate `patch`,
// store the result with `save` (empty: the storage is unusable) and only then replace
// `settings`. `change` says what the caller has to hand on; it is empty when the result is
// not Ok or when nothing differed, and then `save` was not called.
http::ConfigResult storePatch(std::string_view patch, config::Settings &settings,
                              const std::function<bool(const config::Settings &)> &save, ConfigChange &change);

// The outcome of App::apply_config() as CUF2 USB set-up reports it (docs/USB-SETUP.md):
// Invalid with a field is a refused value, Invalid without one is a document that did not
// parse, Busy is the settings storage.
net::ConfigReply toConsoleReply(const http::ConfigResult &result);

}  // namespace cuf::app
