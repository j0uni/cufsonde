// SPDX-License-Identifier: GPL-3.0-or-later
// The one place where the net component touches the shared CUFSonde policy code in
// components/core: Wi-Fi broker policy (cuf/wifi_policy.hpp), MQTT control envelope
// (cuf/control.hpp) and CUF1 line parsing (cuf/provision.hpp). Nothing else in net/ names
// these symbols.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string_view>

#include "cuf/control.hpp"
#include "cuf/provision.hpp"
#include "cuf/wifi_policy.hpp"

#include "cuf/net.hpp"
#include "provision_core.hpp"

namespace cuf::net::policy {

// Entry numbers are 1..9 (0 is the receiver's own AP and never eligible).
// 30 s without broker on a live link -> observe() returns true once and the entry is on a
// 2 min cooldown.
class BrokerPolicy {
public:
    bool eligible(int entry, std::uint32_t now_ms) const { return impl_.eligible(entry, now_ms); }
    void fail(int entry, std::uint32_t now_ms) { impl_.fail(entry, now_ms); }
    void linked(int entry, std::uint32_t now_ms) { impl_.linked(entry, now_ms); }
    bool observe(bool broker_required, bool broker_ok, std::uint32_t now_ms) {
        return impl_.observe(broker_required, broker_ok, now_ms);
    }

private:
    ::cuf::WifiPolicy impl_;
};

struct Envelope {
    std::uint32_t counter;
    ControlCommand command;
    std::string_view signed_part;  // everything before the last ':'
    std::string_view mac_hex;      // 64 lowercase hex characters
};

// `text` must be NUL-terminated and writable (it is restored before return); the views in
// the result point into it. `nonce` is 16 hex characters. Rejects a counter <= previous.
inline std::optional<Envelope> parse_envelope(char* text, const char* nonce, std::uint32_t previous) {
    std::uint32_t counter = 0;
    ::cuf::Command command = ::cuf::Command::None;
    char* mac = nullptr;
    std::size_t signed_len = 0;
    if (!::cuf::parseEnvelope(text, nonce, previous, counter, command, mac, signed_len)) return std::nullopt;
    ControlCommand out;
    switch (command) {
    case ::cuf::Command::Scan: out = ControlCommand::Scan; break;
    case ::cuf::Command::Receive: out = ControlCommand::Receive; break;
    case ::cuf::Command::Spectrum: out = ControlCommand::Spectrum; break;
    default: return std::nullopt;
    }
    return Envelope{counter, out, std::string_view(text, signed_len), std::string_view(mac, 64)};
}

// Decodes and field-checks one "!CUF1|..." line (NUL-terminated).
inline bool parse_provision(const char* line, ProvisionRequest& out) {
    ::cuf::Provision p{};
    const bool ok = ::cuf::parseProvision(line, p);
    if (ok) {
        out = ProvisionRequest{};
        out.name = p.name;
        out.lat = std::strtod(p.lat, nullptr);
        out.lon = std::strtod(p.lon, nullptr);
        out.alt_m = std::strtod(p.alt, nullptr);
        out.primary = {p.ssid, p.wifiPassword};
        for (unsigned i = 0; i < p.backupCount; ++i) out.backups.push_back({p.backups[i].ssid, p.backups[i].password});
        out.mqtt_enabled = p.enabled[0] == '1';
        out.host = p.host;
        out.port = static_cast<std::uint16_t>(std::strtoul(p.port, nullptr, 10));
        out.user = p.user;
        out.mqtt_password = p.mqttPassword;
        out.prefix = p.prefix;
    }
    // The decoded record holds passwords; do not leave it on the stack.
    volatile char* wipe = reinterpret_cast<volatile char*>(&p);
    for (std::size_t i = 0; i < sizeof p; ++i) wipe[i] = 0;
    return ok;
}

}  // namespace cuf::net::policy
