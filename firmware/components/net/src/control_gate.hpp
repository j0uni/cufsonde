// SPDX-License-Identifier: GPL-3.0-or-later
// Acceptance rules of the MQTT control channel, as in conn-mqtt.cpp of the CUFSonde fork:
// a fresh 16-hex challenge per broker connection, and under it a strictly increasing
// counter, so a recorded message is refused both in the same session (counter) and in any
// later one (challenge). Retained and fragmented deliveries are refused. Pure C++; the
// HMAC itself is supplied by the caller (mbedTLS on the device).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string_view>

#include "policy_adapter.hpp"

namespace cuf::net {

class ControlGate {
public:
    // True when `mac_hex` (64 lowercase hex) is HMAC-SHA256(key, signed_part).
    using MacCheck = bool (*)(std::string_view signed_part, std::string_view mac_hex, void* context);

    struct Delivery {
        std::string_view payload;
        bool retained = false;
        std::size_t offset = 0;       // of this piece within the message
        std::size_t total_len = 0;    // of the whole message
    };

    struct Accepted {
        ControlCommand command;
        std::uint32_t counter;
    };

    // New challenge from two random words; the counter starts again below 1.
    void rotate(std::uint32_t random_high, std::uint32_t random_low) {
        std::snprintf(nonce_, sizeof nonce_, "%08lx%08lx", static_cast<unsigned long>(random_high),
                      static_cast<unsigned long>(random_low));
        counter_ = 0;
    }
    const char* challenge() const { return nonce_; }

    // Checks one delivery on the control topic. Does not change state: call commit() once
    // the command has really been handed on, so a command that could not be taken can be
    // sent again with the same counter.
    std::optional<Accepted> check(const Delivery& d, MacCheck mac_ok, void* context) const {
        if (!nonce_[0] || !mac_ok) return std::nullopt;
        if (d.retained || d.offset != 0 || d.payload.size() != d.total_len) return std::nullopt;
        if (d.payload.size() >= kMaxPayload || d.payload.find('\0') != std::string_view::npos) return std::nullopt;
        char text[kMaxPayload];
        std::memcpy(text, d.payload.data(), d.payload.size());
        text[d.payload.size()] = '\0';
        const auto envelope = policy::parse_envelope(text, nonce_, counter_);
        if (!envelope || !mac_ok(envelope->signed_part, envelope->mac_hex, context)) return std::nullopt;
        return Accepted{envelope->command, envelope->counter};
    }

    void commit(const Accepted& accepted) {
        if (accepted.counter > counter_) counter_ = accepted.counter;
    }

private:
    static constexpr std::size_t kMaxPayload = 128;
    char nonce_[17] = {};
    std::uint32_t counter_ = 0;
};

}  // namespace cuf::net
