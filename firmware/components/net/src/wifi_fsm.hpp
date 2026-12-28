// SPDX-License-Identifier: GPL-3.0-or-later
// Wi-Fi decisions as a pure state machine: events and a millisecond clock go in, a list of
// actions comes out. No ESP-IDF includes; wifi.cpp is the thin part that talks to esp_wifi.
// Behaviour follows netmgr.cpp of the CUFSonde fork in its "client, access point on
// failure" mode: join the strongest saved network that is visible, fall back to the
// receiver's own AP when none can be joined, look again while nobody uses the AP, and
// leave a network whose broker stays unreachable when another saved network exists.
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "policy_adapter.hpp"

namespace cuf::net {

enum class DropReason : std::uint8_t { Other, AuthFailed, NotFound };

struct ScanHit {
    std::string ssid;
    std::int8_t rssi = -127;
    std::uint8_t channel = 0;
    std::array<std::uint8_t, 6> bssid{};
};

struct WifiAction {
    enum class Kind : std::uint8_t { StartScan, Connect, Disconnect, StartAp, StopAp };
    Kind kind;
    int network = -1;  // Connect: index into the saved networks
    std::uint8_t channel = 0;
    std::array<std::uint8_t, 6> bssid{};
};
using WifiActions = std::vector<WifiAction>;

class WifiFsm {
public:
    enum class Phase : std::uint8_t { Idle, Scanning, Connecting, Backoff, Up, ApWait };

    static constexpr std::uint32_t kScanTimeoutMs = 12000;
    static constexpr std::uint32_t kConnectTimeoutMs = 15000;  // association and DHCP
    static constexpr std::uint32_t kRetryDelayMs = 2000;
    static constexpr std::uint32_t kApRescanMs = 15000;
    static constexpr int kAttempts = 2;  // per network before it goes on cooldown

    explicit WifiFsm(std::vector<std::string> saved_ssids) : ssids_(std::move(saved_ssids)), auth_failed_(ssids_.size(), false) {}

    WifiActions start(std::uint32_t now);
    WifiActions on_scan_done(std::span<const ScanHit> hits, std::uint32_t now);
    WifiActions on_disconnected(DropReason reason, std::uint32_t now);
    WifiActions on_got_ip(std::uint32_t now);
    WifiActions on_lost_ip(std::uint32_t now);
    void on_ap_clients(int count) { ap_clients_ = count < 0 ? 0 : count; }
    // Broker health, about once a second. `ok` is a CONNACK, or credentials refused by a
    // broker that was reached: a refusal is not a reason to change network.
    WifiActions on_broker(bool required, bool ok, std::uint32_t now);
    WifiActions tick(std::uint32_t now);

    Phase phase() const { return phase_; }
    bool ap_active() const { return ap_; }
    int ap_clients() const { return ap_clients_; }
    int network() const { return target_; }  // being joined or in use, else -1
    // Most recent saved network whose password was refused and that has not joined since.
    int auth_failed_network() const;

private:
    void begin_scan(WifiActions& out, std::uint32_t now);
    void connect(WifiActions& out, std::uint32_t now);
    void enter_ap_wait(WifiActions& out, std::uint32_t now);
    void back_off(DropReason reason, std::uint32_t now);
    int find(const std::string& ssid) const;

    std::vector<std::string> ssids_;
    std::vector<bool> auth_failed_;
    policy::BrokerPolicy policy_;
    Phase phase_ = Phase::Idle;
    bool ap_ = false;
    int ap_clients_ = 0;
    int target_ = -1;
    int last_auth_failed_ = -1;
    std::uint8_t target_channel_ = 0;
    std::array<std::uint8_t, 6> target_bssid_{};
    int attempts_ = 0;
    DropReason last_reason_ = DropReason::Other;
    std::uint32_t since_ = 0;  // start of the current scan, connect attempt, backoff or AP wait
};

}  // namespace cuf::net
