// SPDX-License-Identifier: GPL-3.0-or-later
// The application's side of CUF2 USB set-up for host builds: what App does in
// firmware/main/http_bridge.cpp (console_config_json, console_apply_config) without the
// receiver, the state hub and NVS. The settings write itself is the firmware's storePatch().
// Used by firmware/test/app_cuf2_test.cpp and test/cuf_usb_device_sim.cpp.
#pragma once
#include <functional>
#include <string>
#include <string_view>

#include "config_apply.hpp"
#include "cuf/config.hpp"
#include "cuf/net_provision.hpp"

struct ConsoleDevice final : cuf::net::ConfigAccess {
    cuf::config::Settings settings;
    bool booted = true;        // false: the receiver is still starting
    bool store_ok = true;      // false: NVS did not initialise
    bool save_ok = true;       // false: the write fails
    int saves = 0;
    cuf::app::ConfigChange change;  // of the last write

    std::string console_config_json() override {
        return cuf::config::to_json(settings, cuf::config::Secrets::Redact);
    }

    cuf::net::ConfigReply console_apply_config(std::string_view patch) override {
        if (!booted) {
            cuf::net::ConfigReply busy;
            busy.code = cuf::net::ConfigReply::Code::Busy;
            return busy;
        }
        std::function<bool(const cuf::config::Settings&)> save;
        if (store_ok) save = [this](const cuf::config::Settings&) { return save_ok && ++saves > 0; };
        return cuf::app::toConsoleReply(cuf::app::storePatch(patch, settings, save, change));
    }
};
