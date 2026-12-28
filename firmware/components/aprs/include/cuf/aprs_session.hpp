// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <span>
#include <string_view>

#include "cuf/aprs_packet.hpp"
#include "cuf/aprs_status.hpp"

namespace cuf::aprs {

// All methods return without waiting for the network. The transport owns its socket.
class Transport {
public:
    enum class Open { Pending, Ready, Failed };
    virtual ~Transport() = default;
    virtual void start(std::string_view host, std::uint16_t port) = 0;
    virtual Open pollOpen() = 0;
    // A positive byte count, zero for would-block, or -1 for EOF or failure.
    virtual int read(std::span<char> bytes) = 0;
    virtual int write(std::span<const char> bytes) = 0;
    virtual void close() = 0;
};

struct Login {
    std::string_view host;
    std::uint16_t port;
    std::string_view call;
    std::string_view passcode;
    std::string_view version;
};

class Session {
public:
    explicit Session(Transport &transport) : transport_(transport) {}

    // Call reset before passing changed login settings. Session never retains the passcode.
    void reset();
    void tick(std::uint64_t nowMs, bool online, const Login &login, std::uint32_t jitter);
    bool canQueuePacket() const;
    bool queuePacket(std::string_view packet, std::uint64_t nowMs);
    AprsStatus status() const;

private:
    enum class Phase { Idle, Opening, Banner, Login, Reply, Connected, Backoff, Rejected };
    void transition(Phase phase, std::uint64_t deadline = 0);
    void close();
    void fail(std::uint64_t nowMs, std::uint32_t jitter);
    bool readLines(std::uint64_t nowMs, std::string_view call);
    void readLine(std::string_view line, std::uint64_t nowMs, std::string_view call);
    bool writeLogin(const Login &login, std::uint64_t nowMs);
    bool writePacket(std::uint64_t nowMs);

    Transport &transport_;
    Phase phase_ = Phase::Idle;
    bool online_ = false;
    std::uint64_t deadline_ = 0;
    std::uint32_t retryMs_ = 30'000;

    std::array<char, 512> line_{};
    std::size_t lineSize_ = 0;
    bool discardLine_ = false;

    std::array<char, kPacketSize + 1> outgoing_{};
    std::size_t outgoingSize_ = 0;
    std::size_t written_ = 0;  // login or outgoing packet offset
    std::uint64_t writeDeadline_ = 0;
    std::uint64_t lastWrite_ = 0;
    std::uint64_t connectedAt_ = 0;
};

}  // namespace cuf::aprs
