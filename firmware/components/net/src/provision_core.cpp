// SPDX-License-Identifier: GPL-3.0-or-later
// Behaviour follows an earlier Arduino-based CUFSonde build (replies, staging, apply on
// boot, which saved networks are kept); storage is the JSON settings instead of text files.
#include "provision_core.hpp"

#include "policy_adapter.hpp"

namespace cuf::net {

void apply_provision(config::Settings& settings, const ProvisionRequest& request) {
    settings.station.name = request.name;
    settings.station.lat = request.lat;
    settings.station.lon = request.lon;
    settings.station.alt_m = request.alt_m;

    settings.mqtt.enabled = request.mqtt_enabled;
    settings.mqtt.host = request.host;
    settings.mqtt.port = request.port;
    settings.mqtt.user = request.user;
    settings.mqtt.password = request.mqtt_password;
    settings.mqtt.prefix = request.prefix;

    std::vector<config::Network> networks;
    networks.push_back(request.primary);
    for (const config::Network& backup : request.backups) networks.push_back(backup);
    for (const config::Network& saved : settings.wifi.networks) {
        if (networks.size() >= config::kMaxNetworks) break;
        bool named_again = false;
        for (const config::Network& fresh : networks) named_again |= fresh.ssid == saved.ssid;
        if (!named_again) networks.push_back(saved);
    }
    settings.wifi.networks = std::move(networks);

    // USB setup is the documented way out of a lost HTTP write token (docs/API.md).
    settings.http.token.clear();
}

namespace {

// A request is usable when it parses and the settings it leads to are valid.
bool usable(const std::string& line, const config::Settings& base, config::Settings* result) {
    ProvisionRequest request;
    if (!policy::parse_provision(line.c_str(), request)) return false;
    config::Settings next = base;
    apply_provision(next, request);
    if (config::validate(next)) return false;
    if (!config::encode_for_store(next)) return false;
    if (result) *result = std::move(next);
    return true;
}

}  // namespace

LineReply handle_provision_line(ProvisionStore& store, std::string_view raw) {
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n' || raw.back() == ' ')) raw.remove_suffix(1);
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\r')) raw.remove_prefix(1);
    if (raw.substr(0, 4) != "!CUF") return {};
    if (raw == "!CUF?") {
        if (store.has_pending()) return {"CUF1 READY pending", false};
        return {store.applied() ? "CUF1 READY applied" : "CUF1 READY new", false};
    }
    if (raw == "!CUF REBOOT") return {"CUF1 REBOOT", true};
    const std::string line(raw);
    if (line.find('\0') != std::string::npos || !usable(line, config::Settings{}, nullptr))
        return {"CUF1 ERR invalid fields", false};
    return {store.stage(line) ? "CUF1 STAGED" : "CUF1 ERR storage", false};
}

BootApply apply_pending_provision(ProvisionStore& store, config::Settings& settings,
                                  bool (*save)(const config::Settings&)) {
    if (!store.has_pending()) return BootApply::Nothing;
    config::Settings next;
    if (!usable(store.pending(), settings, &next)) {
        store.finish(false, true);  // can never apply; do not report "pending" for ever
        return BootApply::Rejected;
    }
    if (!save(next)) {
        store.finish(false, false);  // keep it staged and try again on the next boot
        return BootApply::SaveFailed;
    }
    settings = std::move(next);
    store.finish(true, true);
    return BootApply::Applied;
}

}  // namespace cuf::net
