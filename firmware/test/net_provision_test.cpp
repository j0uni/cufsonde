// SPDX-License-Identifier: GPL-3.0-or-later
// CUF1 USB provisioning: replies, staging, apply on boot. With a line as argv[1] (made by
// flasher/provision-codec.js in scripts/cuf-test.sh) it also checks the browser's encoding.
#include <cstring>
#include <string>

#include "check.hpp"
#include "provision_core.hpp"

using namespace cuf::net;
using cuf::config::Settings;

struct FakeStore final : ProvisionStore {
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
        if (drop) { has = false; line.clear(); }
        return true;
    }
};

static std::string hex(const std::string& s) {
    std::string out;
    char h[3];
    for (const unsigned char c : s) {
        std::snprintf(h, sizeof h, "%02x", c);
        out += h;
    }
    return out;
}

static std::string frame(std::initializer_list<const char*> fields) {
    std::string out = "!CUF1";
    for (const char* f : fields) out += "|" + hex(f);
    return out;
}

static int g_saves = 0;
static bool g_save_ok = true;
static bool save(const Settings&) {
    ++g_saves;
    return g_save_ok;
}

int main(int argc, char** argv) {
    const std::string good = frame({"LabWiFi", "password123", "station-1", "60.5", "23.8", "100", "mqtt.example.org",
                                    "1883", "user", "secret", "sond/station-1/", "1", "Second", "backup123", "Open", ""});
    FakeStore store;
    Settings settings;
    settings.wifi.ap = {"MyAP", "my-ap-pass"};
    settings.wifi.networks = {{"Old1", "oldpass-1"}, {"Second", "stale-pass"}, {"Old2", ""}};
    settings.scan.altitude_m = 900;

    // Handshake and lines that are not ours
    CHECK(handle_provision_line(store, "!CUF?").text == "CUF1 READY new");
    CHECK(handle_provision_line(store, "!CUF?\r").text == "CUF1 READY new");
    CHECK(handle_provision_line(store, "").text.empty());
    CHECK(handle_provision_line(store, "help").text.empty());
    CHECK(apply_pending_provision(store, settings, &save) == BootApply::Nothing && g_saves == 0);

    // Invalid requests are not staged
    CHECK(handle_provision_line(store, "!CUF1|zz").text == "CUF1 ERR invalid fields");
    CHECK(handle_provision_line(store, frame({"LabWiFi", "short", "station-1", "60.5", "23.8", "100", "h", "1883", "", "", "sond/", "1"})).text == "CUF1 ERR invalid fields");
    CHECK(handle_provision_line(store, frame({"LabWiFi", "password123", "bad/name", "60.5", "23.8", "100", "h", "1883", "", "", "sond/", "1"})).text == "CUF1 ERR invalid fields");
    CHECK(handle_provision_line(store, frame({"Lab\xFFWiFi", "password123", "station-1", "60.5", "23.8", "100", "h", "1883", "", "", "sond/", "1"})).text == "CUF1 ERR invalid fields");
    CHECK(handle_provision_line(store, "!CUF NOPE").text == "CUF1 ERR invalid fields");
    CHECK(!store.has);

    // Stage, then report pending; storage failure is reported as such
    store.fail_stage = true;
    CHECK(handle_provision_line(store, good).text == "CUF1 ERR storage");
    store.fail_stage = false;
    const LineReply staged = handle_provision_line(store, good + "\r\n");
    CHECK(staged.text == "CUF1 STAGED" && !staged.reboot);
    CHECK(store.has && store.line == good);
    CHECK(handle_provision_line(store, "!CUF?").text == "CUF1 READY pending");
    const LineReply reboot = handle_provision_line(store, "!CUF REBOOT");
    CHECK(reboot.text == "CUF1 REBOOT" && reboot.reboot);

    // Boot: a failed save changes nothing and keeps the request for the next boot
    g_save_ok = false;
    const Settings before = settings;
    CHECK(apply_pending_provision(store, settings, &save) == BootApply::SaveFailed);
    CHECK(settings == before && store.has && !store.applied_flag);
    g_save_ok = true;
    CHECK(apply_pending_provision(store, settings, &save) == BootApply::Applied);
    CHECK(!store.has && store.line.empty() && store.applied_flag);
    CHECK(handle_provision_line(store, "!CUF?").text == "CUF1 READY applied");

    // What the request changed, and what it left alone
    CHECK(settings.station.name == "station-1" && settings.station.lat == 60.5 && settings.station.lon == 23.8 && settings.station.alt_m == 100.0);
    CHECK(settings.mqtt.enabled && settings.mqtt.host == "mqtt.example.org" && settings.mqtt.port == 1883);
    CHECK(settings.mqtt.user == "user" && settings.mqtt.password == "secret" && settings.mqtt.prefix == "sond/station-1/");
    const auto& n = settings.wifi.networks;
    CHECK(n.size() == 5);
    CHECK(n[0] == (cuf::config::Network{"LabWiFi", "password123"}));
    CHECK(n[1] == (cuf::config::Network{"Second", "backup123"}));  // new password, not listed twice
    CHECK(n[2] == (cuf::config::Network{"Open", ""}));
    CHECK(n[3].ssid == "Old1" && n[3].password == "oldpass-1" && n[4].ssid == "Old2");
    CHECK(settings.wifi.ap == before.wifi.ap && settings.scan.altitude_m == 900);
    CHECK(!cuf::config::validate(settings));

    // Never more than nine networks: new ones first, oldest saved ones fall off
    {
        Settings full = settings;
        for (int i = 0; i < 4; ++i) full.wifi.networks.push_back({"Extra" + std::to_string(i), ""});
        CHECK(full.wifi.networks.size() == 9);
        ProvisionRequest r;
        r.name = "s";
        r.primary = {"Brand", "new-pass-1"};
        r.backups = {{"New2", ""}};
        full.http.token = "lost-token-0001";
        apply_provision(full, r);
        CHECK(full.http.token.empty());  // USB setup is the way out of a lost HTTP write token
        CHECK(full.wifi.networks.size() == 9 && full.wifi.networks[0].ssid == "Brand" && full.wifi.networks[2].ssid == "LabWiFi");
        CHECK(full.wifi.networks[8].ssid == "Extra1");
    }

    // A staged line that can no longer be used is dropped instead of staying pending
    store.has = true;
    store.line = "!CUF1|00";
    CHECK(apply_pending_provision(store, settings, &save) == BootApply::Rejected);
    CHECK(!store.has && !store.applied_flag);
    CHECK(handle_provision_line(store, "!CUF?").text == "CUF1 READY new");

    // MQTT disabled with no broker given, as the browser sends it
    CHECK(handle_provision_line(store, frame({"Home", "", "rx", "0", "0", "0", "", "1883", "", "", "", "0"})).text == "CUF1 STAGED");

    if (argc > 1) {  // line from flasher/provision-codec.js
        FakeStore web;
        Settings s;
        CHECK(handle_provision_line(web, argv[1]).text == "CUF1 STAGED");
        CHECK(apply_pending_provision(web, s, &save) == BootApply::Applied);
        CHECK(s.station.name == "web-1" && s.wifi.networks.size() == 2);
        CHECK(s.wifi.networks[0] == (cuf::config::Network{"K\xC3\xA4ytt\xC3\xB6|x", "a=b c:d|e"}));
        CHECK(s.wifi.networks[1] == (cuf::config::Network{"Vara", "varaverkko1"}));
        CHECK(s.mqtt.enabled && s.mqtt.prefix == "sond/web-1/" && s.mqtt.port == 8883 && s.station.lat == 60.25);
    } else {
        std::puts("  (browser-encoded line not given, skipped)");
    }

    std::printf("CUFSonde USB provisioning flow: %d checks passed\n", g_checks);
}
