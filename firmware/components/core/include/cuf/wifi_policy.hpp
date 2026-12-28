// SPDX-License-Identifier: GPL-3.0-or-later
// Broker-aware Wi-Fi failover policy. CUFSonde's own code, carried over from an
// earlier Arduino-based build with unchanged behaviour.
//
// Station entries are numbered 1..9 (entry 0 is the device's own access point and is never
// eligible). When the link is up but the MQTT broker has been unreachable for GraceMs, the
// current entry is marked failed for CooldownMs and observe() asks once for a rotation.
#pragma once

#include <cstdint>

namespace cuf {

class WifiPolicy {
public:
    static constexpr std::uint32_t GraceMs = 30000;
    static constexpr std::uint32_t CooldownMs = 120000;

    void reset() { *this = WifiPolicy{}; }

    bool eligible(int entry, std::uint32_t now) const {
        if (!valid(entry)) {
            return false;
        }
        return !failed_[entry].active || std::uint32_t(now - failed_[entry].at) >= CooldownMs;
    }

    void fail(int entry, std::uint32_t now) {
        if (valid(entry)) {
            failed_[entry] = {now, true};
        }
    }

    void linked(int entry, std::uint32_t now) {
        link_ = entry;
        healthyAt_ = now;
        rotating_ = false;
    }

    // Returns true exactly once when the caller should move to another network.
    bool observe(bool enabled, bool brokerConnected, std::uint32_t now) {
        if (!enabled || !valid(link_)) {
            healthyAt_ = now;
            return false;
        }
        if (brokerConnected) {
            failed_[link_].active = false;
            healthyAt_ = now;
            rotating_ = false;
            return false;
        }
        if (rotating_ || std::uint32_t(now - healthyAt_) < GraceMs) {
            return false;
        }
        fail(link_, now);
        rotating_ = true;
        return true;
    }

private:
    static constexpr int kEntries = 10;

    static bool valid(int entry) { return entry > 0 && entry < kEntries; }

    struct Fail {
        std::uint32_t at = 0;
        bool active = false;
    };

    Fail failed_[kEntries]{};
    int link_ = -1;
    std::uint32_t healthyAt_ = 0;
    bool rotating_ = false;
};

}  // namespace cuf
