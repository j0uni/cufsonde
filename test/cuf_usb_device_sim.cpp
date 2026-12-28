// SPDX-License-Identifier: GPL-3.0-or-later
// A CUFSonde 0.2 receiver as seen from its USB console, for test/cuf_usb_setup_test.mjs.
// Every protocol decision is made by the firmware's own code: the line assembler, CUF2
// (provision_cuf2.cpp), CUF1 (provision_core.cpp, the parser in cuf/provision.hpp), the
// settings write of the application (storePatch in firmware/main/config_apply.cpp) and
// settings.cpp. This file only stands in for NVS, the console and the restart, as
// firmware/components/net/src/provision.cpp and firmware/main/http_bridge.cpp do on the device.
//
// Argument "--cuf1-only": a receiver from before CUF2 (no ConfigAccess given to the console).
// stdin: console bytes, line by line. Lines starting with '@' are test controls, not serial data:
//   @dump            prints "@SETTINGS <settings JSON with secrets>"
//   @load <json>     merges a settings document (with secrets) into the settings
//   @fail-stage 0|1  CUF1: staging to storage fails
//   @fail-save 0|1   saving the settings fails (CUF1 at boot, CUF2 at once)
//   @booting 0|1     CUF2: the receiver is still starting
//   @invalid-base    makes the stored settings invalid, so a staged request is rejected at boot
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

#include "console_device.hpp"
#include "cuf/config.hpp"
#include "provision_core.hpp"
#include "provision_cuf2.hpp"

using namespace cuf::net;
using cuf::config::Settings;

namespace {

struct MemoryStore final : ProvisionStore {
    std::string line;
    bool has = false, applied_flag = false, fail_stage = false;
    bool has_pending() override { return has; }
    std::string pending() override { return line; }
    bool stage(std::string_view l) override {
        if (fail_stage) return false;
        line = l;
        has = true;
        return true;
    }
    bool applied() override { return applied_flag; }
    bool finish(bool applied, bool drop) override {
        applied_flag = applied;
        if (drop) {
            has = false;
            line.clear();
        }
        return true;
    }
};

bool g_save_ok = true;
bool save(const Settings&) { return g_save_ok; }

void say(const std::string& text) {
    std::fputs(text.c_str(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    const bool cuf2 = !(argc > 1 && std::strcmp(argv[1], "--cuf1-only") == 0);
    MemoryStore store;
    ConsoleDevice device;
    Settings& settings = device.settings;
    LineAssembler lines;
    say("I (312) app_init: Project name:     cufsonde");

    const auto on_line = [&](std::string_view line, bool overflow) {
        LineReply reply;
        switch (classify_line(line, overflow, cuf2)) {
        case LineKind::Ignore: return;
        case LineKind::Cuf2:
            device.save_ok = g_save_ok;
            say(handle_cuf2_line(device, line, overflow));
            return;
        case LineKind::Cuf1: reply = handle_provision_line(store, line); break;
        }
        if (reply.text.empty()) return;
        say(reply.text);
        if (reply.reboot) {
            say("ets Jul 29 2019 12:21:46");
            say("rst:0xc (SW_CPU_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)");
            const BootApply outcome = apply_pending_provision(store, settings, &save);
            say(outcome == BootApply::Applied ? "I (498) provision: USB settings applied" : "I (498) cufsonde: settings loaded");
        }
    };

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "@dump") {
            say("@SETTINGS " + cuf::config::to_json(settings, cuf::config::Secrets::Include));
            continue;
        }
        if (line.rfind("@load ", 0) == 0) {
            auto parsed = cuf::config::from_json(std::string_view(line).substr(6), &settings);
            if (parsed.settings) settings = std::move(*parsed.settings);
            say(parsed.settings ? "@OK" : "@ERR " + parsed.error);
            continue;
        }
        if (line.rfind("@fail-stage ", 0) == 0) { store.fail_stage = line.back() == '1'; say("@OK"); continue; }
        if (line.rfind("@fail-save ", 0) == 0) { g_save_ok = line.back() != '1'; say("@OK"); continue; }
        if (line.rfind("@booting ", 0) == 0) { device.booted = line.back() != '1'; say("@OK"); continue; }
        if (line == "@invalid-base") { settings.scan.altitude_m = 99999; say("@OK"); continue; }
        line += '\n';
        lines.feed(line.data(), line.size(), on_line);
    }
    return 0;
}
