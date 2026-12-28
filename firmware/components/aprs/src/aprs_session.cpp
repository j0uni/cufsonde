// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/aprs_session.hpp"

#include <algorithm>

namespace cuf::aprs {
namespace {

constexpr std::uint64_t kOpenMs = 20'000;
constexpr std::uint64_t kHandshakeMs = 15'000;
constexpr std::uint64_t kWriteMs = 10'000;
constexpr std::uint64_t kKeepaliveMs = 30'000;
constexpr std::uint64_t kSilentMs = 90'000;
constexpr std::uint64_t kRejectedMs = 3'600'000;
constexpr std::uint32_t kMinRetryMs = 30'000;
constexpr std::uint32_t kMaxRetryMs = 600'000;
constexpr std::string_view kKeepalive = "# CUFSonde";

std::string_view word(std::string_view &line) {
    const auto first = line.find_first_not_of(" \t");
    line.remove_prefix(std::min(first, line.size()));
    const auto length = std::min(line.find_first_of(" \t,"), line.size());
    const auto value = line.substr(0, length);
    line.remove_prefix(length);
    return value;
}

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

bool sameCall(std::string_view a, std::string_view b) {
    if (a.ends_with("-0")) a.remove_suffix(2);
    if (b.ends_with("-0")) b.remove_suffix(2);
    return std::ranges::equal(a, b, {}, upper, upper);
}

bool token(std::string_view value, std::size_t max) {
    return !value.empty() && value.size() <= max && std::ranges::all_of(value, [](char c) {
        return c > ' ' && c <= '~';
    });
}

// The login exists only in a local buffer while writing. Clear it also on a short write.
void clearLogin(std::span<char> buffer) {
    volatile char *data = buffer.data();
    for (std::size_t i = 0; i < buffer.size(); ++i) data[i] = 0;
}

}  // namespace

void Session::transition(Phase phase, std::uint64_t deadline) {
    phase_ = phase;
    deadline_ = deadline;
}

void Session::close() {
    transport_.close();
    outgoingSize_ = written_ = lineSize_ = 0;
    discardLine_ = false;
}

void Session::reset() {
    close();
    retryMs_ = kMinRetryMs;
    transition(Phase::Idle);
}

AprsStatus Session::status() const {
    using State = AprsStatus::State;
    if (phase_ == Phase::Rejected) return {State::Rejected};
    if (!online_) return {State::Waiting};
    if (phase_ == Phase::Connected) return {State::Connected};
    if (phase_ == Phase::Backoff) return {State::Failed};
    return {State::Waiting};
}

void Session::fail(std::uint64_t nowMs, std::uint32_t jitter) {
    close();
    const auto span = retryMs_ / 10;
    const auto low = retryMs_ == kMaxRetryMs ? retryMs_ - span : retryMs_;
    transition(Phase::Backoff, nowMs + low + jitter % (span + 1));
    retryMs_ = std::min(retryMs_ * 2, kMaxRetryMs);
}

void Session::tick(std::uint64_t nowMs, bool online, const Login &login, std::uint32_t jitter) {
    online_ = online;
    if (!online) {
        if (phase_ == Phase::Opening || phase_ == Phase::Banner || phase_ == Phase::Login ||
            phase_ == Phase::Reply || phase_ == Phase::Connected) fail(nowMs, jitter);
        return;
    }
    if (phase_ == Phase::Backoff || phase_ == Phase::Rejected) {
        if (nowMs < deadline_) return;
        transition(Phase::Idle);
    }
    if (phase_ == Phase::Idle) {
        transport_.start(login.host, login.port);
        transition(Phase::Opening, nowMs + kOpenMs);
    }
    if (nowMs >= deadline_) {
        fail(nowMs, jitter);
        return;
    }
    if (phase_ == Phase::Opening) {
        const auto opened = transport_.pollOpen();
        if (opened == Transport::Open::Pending) return;
        if (opened == Transport::Open::Failed) {
            fail(nowMs, jitter);
            return;
        }
        transition(Phase::Banner, nowMs + kHandshakeMs);
    }
    if (phase_ != Phase::Login && !readLines(nowMs, login.call)) {
        fail(nowMs, jitter);
        return;
    }
    if (phase_ == Phase::Login && !writeLogin(login, nowMs)) fail(nowMs, jitter);
    if (phase_ == Phase::Connected) {
        if (nowMs - connectedAt_ >= 2 * kKeepaliveMs) retryMs_ = kMinRetryMs;
        if (!outgoingSize_ && nowMs - lastWrite_ >= kKeepaliveMs) queuePacket(kKeepalive, nowMs);
        if (!writePacket(nowMs)) fail(nowMs, jitter);
    }
}

bool Session::readLines(std::uint64_t nowMs, std::string_view call) {
    std::array<char, 256> bytes;
    for (int chunk = 0; chunk < 4; ++chunk) {
        const int n = transport_.read(bytes);
        if (n <= 0) return n == 0;
        for (const char c : std::span(bytes).first(static_cast<std::size_t>(n))) {
            if (c == '\n') {
                const bool valid = !discardLine_;
                auto line = std::string_view(line_.data(), lineSize_);
                lineSize_ = 0;
                discardLine_ = false;
                if (line.ends_with('\r')) line.remove_suffix(1);
                if (valid && !line.empty()) readLine(line, nowMs, call);
                if (phase_ == Phase::Rejected) return true;
            } else if (!discardLine_) {
                if (lineSize_ == line_.size() || (lineSize_ && line_[lineSize_ - 1] == '\r') ||
                    (c != '\r' && c != '\t' && (c < ' ' || c > '~'))) discardLine_ = true;
                else line_[lineSize_++] = c;
            }
        }
        if (phase_ == Phase::Login) break;
    }
    return true;
}

void Session::readLine(std::string_view line, std::uint64_t nowMs, std::string_view call) {
    if (!line.starts_with('#')) {
        if (phase_ == Phase::Connected && line.find('>') != std::string_view::npos) deadline_ = nowMs + kSilentMs;
        return;
    }
    line.remove_prefix(1);
    if (word(line) == "logresp") {
        if (phase_ != Phase::Reply || !sameCall(word(line), call)) return;
        const auto result = word(line);
        if (result == "unverified") {
            close();
            retryMs_ = kMinRetryMs;
            transition(Phase::Rejected, nowMs + kRejectedMs);
        } else if (result == "verified") {
            connectedAt_ = nowMs;
            transition(Phase::Connected, nowMs + kSilentMs);
        }
    } else if (phase_ == Phase::Banner) {
        transition(Phase::Login, nowMs + kHandshakeMs);
    } else if (phase_ == Phase::Connected) {
        deadline_ = nowMs + kSilentMs;
    }
}

bool Session::writeLogin(const Login &login, std::uint64_t nowMs) {
    if (!token(login.call, 9) || !token(login.version, 31) || !token(login.passcode, 5) ||
        !std::ranges::all_of(login.passcode, [](char c) { return c >= '0' && c <= '9'; })) return false;
    std::array<char, 80> line;
    auto *end = line.data();
    for (const std::string_view part : {std::string_view("user "), login.call, std::string_view(" pass "),
                                       login.passcode, std::string_view(" vers CUFSonde "), login.version,
                                       std::string_view("\r\n")}) end = std::ranges::copy(part, end).out;
    const auto bytes = std::span<const char>(line.data(), end);
    const int n = transport_.write(bytes.subspan(written_));
    clearLogin(line);
    if (n < 0) return false;
    written_ += static_cast<std::size_t>(n);
    if (written_ == bytes.size()) {
        written_ = 0;
        lastWrite_ = nowMs;
        transition(Phase::Reply, nowMs + kHandshakeMs);
    }
    return true;
}

bool Session::canQueuePacket() const { return phase_ == Phase::Connected && !outgoingSize_; }

bool Session::queuePacket(std::string_view packet, std::uint64_t nowMs) {
    if (!canQueuePacket() || packet.empty() || packet.size() > kPacketSize - 1 ||
        packet.find_first_of("\r\n") != std::string_view::npos) return false;
    auto *end = std::ranges::copy(packet, outgoing_.data()).out;
    *end++ = '\r';
    *end = '\n';
    outgoingSize_ = packet.size() + 2;
    writeDeadline_ = nowMs + kWriteMs;
    return true;
}

bool Session::writePacket(std::uint64_t nowMs) {
    if (!outgoingSize_) return true;
    if (nowMs >= writeDeadline_) return false;
    const int n = transport_.write(std::span(outgoing_).subspan(written_, outgoingSize_ - written_));
    if (n < 0) return false;
    written_ += static_cast<std::size_t>(n);
    if (written_ == outgoingSize_) {
        written_ = outgoingSize_ = 0;
        lastWrite_ = nowMs;
    }
    return true;
}

}  // namespace cuf::aprs
