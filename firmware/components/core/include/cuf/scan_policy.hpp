// SPDX-License-Identifier: GPL-3.0-or-later
// Scan/lock policy: which channel the receiver stays on. CUFSonde's own code, carried over
// from an earlier Arduino-based build; `anySonde` was added.
//
// Rules (times are milliseconds from a free-running 32-bit counter, wrap-safe):
// There are two rules for staying on a sonde.
// The altitude rule (default):
// - Scanning advances channel by channel until a fresh frame shows a sonde at or below the
//   altitude threshold that is descending faster than 0.5 m/s: lock that channel.
// - While locked, stay until the target has been silent for LostMs, or has been still
//   (|vertical| <= 0.5 m/s and |horizontal| <= 1 m/s) for LandedMs: release.
// - A sonde released as landed is not locked again until it is seen above the threshold.
// `anySonde`: the first decoded frame that names a sonde locks its channel, whatever the
// altitude and with or without a position. Only LostMs of silence releases it: a sonde on the
// ground is kept for as long as it transmits.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace cuf {

inline constexpr std::uint32_t LostMs = 30000;
inline constexpr std::uint32_t LandedMs = 30000;

enum class ScanAction { Advance, Lock, Stay, Release };

struct Observation {
    int channel;
    const char *id;
    bool packet;
    bool fresh;
    float altitude;
    float vertical;
    float horizontal;
};

class ScanPolicy {
public:
    int locked() const { return locked_; }

    void clear() {
        locked_ = -1;
        stationary_ = false;
        target_[0] = 0;
    }

    ScanAction observe(const Observation &o, std::uint32_t now, float threshold = 1500,
                       bool anySonde = false) {
        const bool idOk = o.id && *o.id;
        const bool fresh = o.packet && o.fresh && idOk && std::isfinite(o.altitude) &&
                           std::isfinite(o.vertical);
        if (locked_ >= 0) {
            if (o.channel == locked_ && o.packet && same(o.id, target_)) {
                last_ = now;
                const bool still = !anySonde && fresh && std::fabs(o.vertical) <= 0.5f &&
                                   std::isfinite(o.horizontal) && std::fabs(o.horizontal) <= 1.0f;
                if (!still) {
                    stationary_ = false;
                } else if (!stationary_) {
                    stationary_ = true;
                    still_ = now;
                } else if (std::uint32_t(now - still_) >= LandedMs) {
                    copy(landed_, target_);
                    clear();
                    return ScanAction::Release;
                }
            }
            if (std::uint32_t(now - last_) >= LostMs) {
                clear();
                return ScanAction::Release;
            }
            return ScanAction::Stay;
        }
        const bool wanted = anySonde ? o.packet && idOk
                                     : fresh && o.altitude <= threshold && o.vertical < -0.5f &&
                                           !same(o.id, landed_);
        if (wanted) {
            locked_ = o.channel;
            copy(target_, o.id);
            last_ = now;
            stationary_ = false;
            return ScanAction::Lock;
        }
        // A genuinely airborne old landed sonde can start another flight; do not hold a stale
        // landing forever.
        if (fresh && o.altitude > threshold && same(o.id, landed_)) {
            landed_[0] = 0;
        }
        return ScanAction::Advance;
    }

private:
    static constexpr std::size_t kIdLen = 11;

    static bool same(const char *a, const char *b) {
        return a && b && *a && *b && std::strncmp(a, b, kIdLen) == 0;
    }

    static void copy(char *dst, const char *src) {
        std::size_t n = 0;
        if (src) {
            while (n < kIdLen && src[n]) {
                dst[n] = src[n];
                ++n;
            }
        }
        dst[n] = 0;
    }

    int locked_ = -1;
    char target_[kIdLen + 1] = {};
    char landed_[kIdLen + 1] = {};
    std::uint32_t last_ = 0;
    std::uint32_t still_ = 0;
    bool stationary_ = false;
};

}  // namespace cuf
