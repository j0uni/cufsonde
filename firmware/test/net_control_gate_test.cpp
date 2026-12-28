// SPDX-License-Identifier: GPL-3.0-or-later
// MQTT control channel: what is accepted and what is refused.
#include <string>

#include "check.hpp"
#include "control_gate.hpp"

using namespace cuf::net;

static const std::string kGoodMac(64, 'a');
static std::string g_signed;

// Stands in for HMAC-SHA256 (mbedTLS on the device): one MAC is "right".
static bool fake_mac(std::string_view signed_part, std::string_view mac_hex, void*) {
    g_signed = signed_part;
    return mac_hex == kGoodMac;
}

static std::optional<ControlGate::Accepted> offer(const ControlGate& gate, const std::string& payload, bool retained = false) {
    return gate.check({payload, retained, 0, payload.size()}, &fake_mac, nullptr);
}

int main() {
    ControlGate gate;
    const std::string early = "0123456789abcdef:00000001:scan:" + kGoodMac;
    CHECK(!offer(gate, early));  // no challenge issued yet

    gate.rotate(0x01234567, 0x89abcdef);
    const std::string nonce = gate.challenge();
    CHECK(nonce == "0123456789abcdef");
    auto msg = [&](const char* counter, const char* command, const std::string& mac = kGoodMac) {
        return nonce + ":" + counter + ":" + command + ":" + mac;
    };

    // Accepted, with the HMAC taken over everything before the last colon.
    auto a = offer(gate, msg("00000001", "scan"));
    CHECK(a && a->command == ControlCommand::Scan && a->counter == 1);
    CHECK(g_signed == nonce + ":00000001:scan");
    // Not committed (the app did not take it): the same message may come again.
    CHECK(offer(gate, msg("00000001", "scan")).has_value());
    gate.commit(*a);
    // Replay and older counters are refused.
    CHECK(!offer(gate, msg("00000001", "scan")));
    CHECK(!offer(gate, msg("00000000", "receive")));
    auto b = offer(gate, msg("0000000a", "receive"));
    CHECK(b && b->command == ControlCommand::Receive && b->counter == 10);
    gate.commit(*b);
    CHECK(!offer(gate, msg("00000009", "spectrum")));
    CHECK(!offer(gate, msg("0000000a", "spectrum")));
    auto c = offer(gate, msg("ffffffff", "spectrum"));
    CHECK(c && c->command == ControlCommand::Spectrum);

    // Refused whatever the counter
    CHECK(!offer(gate, msg("0000000b", "scan", std::string(64, 'b'))));             // wrong MAC
    CHECK(!offer(gate, msg("0000000b", "reboot")));                                 // unknown command
    CHECK(!offer(gate, msg("0000000B", "scan")));                                   // counter not lowercase hex
    CHECK(!offer(gate, "fedcba9876543210:0000000b:scan:" + kGoodMac));              // another challenge
    CHECK(!offer(gate, msg("0000000b", "scan"), true));                             // retained
    const std::string good = msg("0000000b", "scan");
    CHECK(!gate.check({good, false, 0, good.size() + 40}, &fake_mac, nullptr));     // first piece of a longer message
    CHECK(!gate.check({good, false, 16, good.size()}, &fake_mac, nullptr));         // later piece
    CHECK(!gate.check({good, false, 0, good.size()}, nullptr, nullptr));            // no key
    CHECK(!offer(gate, good + std::string(1, '\0')));                               // embedded NUL
    CHECK(!offer(gate, good.substr(0, good.size() - 1)));                           // short MAC
    CHECK(!offer(gate, msg("0000000b", "scan", std::string(64, 'A'))));             // MAC not lowercase hex
    CHECK(!offer(gate, std::string(200, 'a')));                                     // oversize
    CHECK(!offer(gate, ""));
    CHECK(offer(gate, good).has_value());                                           // and the plain one still passes

    // New broker connection: new challenge, counter starts again, old messages are dead.
    gate.commit(*c);
    gate.rotate(0xdeadbeef, 0x00000001);
    CHECK(std::string(gate.challenge()) == "deadbeef00000001");
    CHECK(!offer(gate, msg("ffffffff", "spectrum")));
    CHECK(!offer(gate, good));
    CHECK(offer(gate, std::string(gate.challenge()) + ":00000001:scan:" + kGoodMac).has_value());

    std::printf("CUFSonde MQTT control gate: %d checks passed\n", g_checks);
}
