// SPDX-License-Identifier: GPL-3.0-or-later
#include "wifi_fsm.hpp"

namespace cuf::net {

namespace {
bool elapsed(std::uint32_t now, std::uint32_t since, std::uint32_t span_ms) {
    return static_cast<std::uint32_t>(now - since) >= span_ms;  // correct across the 49-day wrap
}
}  // namespace

int WifiFsm::find(const std::string& ssid) const {
    for (std::size_t i = 0; i < ssids_.size(); ++i)
        if (ssids_[i] == ssid) return static_cast<int>(i);
    return -1;
}

int WifiFsm::auth_failed_network() const {
    if (last_auth_failed_ >= 0 && auth_failed_[static_cast<std::size_t>(last_auth_failed_)]) return last_auth_failed_;
    for (std::size_t i = 0; i < auth_failed_.size(); ++i)
        if (auth_failed_[i]) return static_cast<int>(i);
    return -1;
}

void WifiFsm::begin_scan(WifiActions& out, std::uint32_t now) {
    phase_ = Phase::Scanning;
    target_ = -1;
    since_ = now;
    out.push_back({WifiAction::Kind::StartScan});
}

void WifiFsm::connect(WifiActions& out, std::uint32_t now) {
    phase_ = Phase::Connecting;
    since_ = now;
    ++attempts_;
    out.push_back({WifiAction::Kind::Connect, target_, target_channel_, target_bssid_});
}

void WifiFsm::enter_ap_wait(WifiActions& out, std::uint32_t now) {
    if (!ap_) {
        ap_ = true;
        ap_clients_ = 0;
        out.push_back({WifiAction::Kind::StartAp});
    }
    phase_ = Phase::ApWait;
    target_ = -1;
    since_ = now;
}

void WifiFsm::back_off(DropReason reason, std::uint32_t now) {
    phase_ = Phase::Backoff;
    last_reason_ = reason;
    since_ = now;
}

WifiActions WifiFsm::start(std::uint32_t now) {
    WifiActions out;
    if (ssids_.empty()) enter_ap_wait(out, now);  // nothing to join: the AP is the only way in
    else begin_scan(out, now);
    return out;
}

WifiActions WifiFsm::on_scan_done(std::span<const ScanHit> hits, std::uint32_t now) {
    WifiActions out;
    if (phase_ != Phase::Scanning) return out;
    const ScanHit* best = nullptr;
    int best_index = -1;
    for (const ScanHit& hit : hits) {
        const int index = find(hit.ssid);
        if (index < 0 || !policy_.eligible(index + 1, now)) continue;
        if (best && hit.rssi <= best->rssi) continue;
        best = &hit;
        best_index = index;
    }
    if (!best) {
        enter_ap_wait(out, now);
        return out;
    }
    target_ = best_index;
    target_channel_ = best->channel;
    target_bssid_ = best->bssid;
    attempts_ = 0;
    connect(out, now);
    return out;
}

WifiActions WifiFsm::on_disconnected(DropReason reason, std::uint32_t now) {
    WifiActions out;
    if (phase_ == Phase::Connecting) back_off(reason, now);
    else if (phase_ == Phase::Up) begin_scan(out, now);  // plain loss of the link: look again at once
    // In every other phase this is the echo of our own Disconnect.
    return out;
}

WifiActions WifiFsm::on_got_ip(std::uint32_t now) {
    WifiActions out;
    if (phase_ != Phase::Connecting || target_ < 0) return out;
    phase_ = Phase::Up;
    since_ = now;
    auth_failed_[static_cast<std::size_t>(target_)] = false;
    policy_.linked(target_ + 1, now);
    if (ap_) {
        ap_ = false;
        ap_clients_ = 0;
        out.push_back({WifiAction::Kind::StopAp});
    }
    return out;
}

WifiActions WifiFsm::on_lost_ip(std::uint32_t now) {
    WifiActions out;
    if (phase_ != Phase::Up) return out;
    out.push_back({WifiAction::Kind::Disconnect});
    begin_scan(out, now);
    return out;
}

WifiActions WifiFsm::on_broker(bool required, bool ok, std::uint32_t now) {
    WifiActions out;
    // With one saved network there is nowhere to go: leaving it would only take the
    // receiver off the LAN, so the policy is not consulted at all.
    if (phase_ != Phase::Up || ssids_.size() < 2) return out;
    if (!policy_.observe(required, ok, now)) return out;
    out.push_back({WifiAction::Kind::Disconnect});
    begin_scan(out, now);
    return out;
}

WifiActions WifiFsm::tick(std::uint32_t now) {
    WifiActions out;
    switch (phase_) {
    case Phase::Scanning:
        if (elapsed(now, since_, kScanTimeoutMs)) enter_ap_wait(out, now);
        break;
    case Phase::Connecting:
        if (elapsed(now, since_, kConnectTimeoutMs)) {
            out.push_back({WifiAction::Kind::Disconnect});
            back_off(DropReason::Other, now);
        }
        break;
    case Phase::Backoff:
        if (!elapsed(now, since_, kRetryDelayMs)) break;
        if (attempts_ < kAttempts) {
            connect(out, now);
            break;
        }
        if (last_reason_ == DropReason::AuthFailed) {
            auth_failed_[static_cast<std::size_t>(target_)] = true;
            last_auth_failed_ = target_;
        }
        policy_.fail(target_ + 1, now);
        begin_scan(out, now);
        break;
    case Phase::ApWait:
        // Scanning takes the AP off its channel for a moment, so only while nobody uses it.
        if (!ssids_.empty() && ap_clients_ == 0 && elapsed(now, since_, kApRescanMs)) begin_scan(out, now);
        break;
    case Phase::Idle:
    case Phase::Up: break;
    }
    return out;
}

}  // namespace cuf::net
