// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/aprs_session.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>

using namespace cuf;
using namespace cuf::aprs;

namespace {

using State = AprsStatus::State;

class FakeSocket final : public Transport {
public:
    void start(std::string_view host, std::uint16_t port) override {
        assert(host == "127.0.0.1" && port == 14580);
        ++starts;
    }
    Open pollOpen() override { return open; }
    int read(std::span<char> bytes) override {
        if (input.empty()) return eof ? -1 : 0;
        const auto count = std::min(bytes.size(), input.size());
        std::ranges::copy(std::string_view(input).substr(0, count), bytes.begin());
        input.erase(0, count);
        return static_cast<int>(count);
    }
    int write(std::span<const char> bytes) override {
        if (brokenWrite) return -1;
        const auto count = std::min(bytes.size(), writeLimit);
        sent.append(bytes.data(), count);
        return static_cast<int>(count);
    }
    void close() override {
        ++closes;
        input.clear();
    }

    Open open = Open::Ready;
    unsigned starts = 0;
    unsigned closes = 0;
    std::string input;
    std::string sent;
    std::size_t writeLimit = 1024;
    bool eof = false;
    bool brokenWrite = false;
};

struct Test {
    FakeSocket socket;
    Session session{socket};
    std::string pass = std::to_string(14'580).substr(1);
    Login login{"127.0.0.1", 14580, "N0TEST-11", pass, "test-1"};

    void tick(std::uint64_t now, bool online = true, std::uint32_t jitter = 0) {
        session.tick(now, online, login, jitter);
    }
    State state() const { return session.status().state; }
    void start(std::uint64_t now = 0) {
        socket.input = "# fake APRS server\r\n";
        tick(now);
    }
    void verify(std::uint64_t now) {
        socket.input = "# logresp n0test-11 verified, server test\r\n";
        tick(now);
        assert(state() == State::Connected);
    }
};

void handshake() {
    Test t;
    t.socket.open = Transport::Open::Pending;
    t.tick(0, false);
    assert(t.state() == State::Waiting && t.socket.starts == 0);
    t.tick(1);
    assert(t.socket.starts == 1 && t.socket.sent.empty());
    t.socket.open = Transport::Open::Ready;
    t.socket.input = "# t";
    t.tick(20);
    assert(t.socket.sent.empty());
    t.socket.writeLimit = 4;
    t.socket.input += "est banner\r\n";
    t.tick(21);
    assert(t.socket.sent == "user" && t.state() == State::Waiting);
    t.socket.writeLimit = 0;
    t.tick(22);
    assert(t.socket.sent == "user");
    t.socket.writeLimit = 1024;
    t.tick(23);
    assert(t.socket.sent == "user N0TEST-11 pass " + t.pass + " vers CUFSonde test-1\r\n");
    assert(!t.session.queuePacket("prelogin", 24));
    t.socket.input = "# logresp N0OTHER verified, test\r\n# logresp N0TEST-11 verifiedjunk\n";
    t.socket.input.append(600, 'x');
    t.socket.input += "# logresp N0TEST-11 verified\r\n# logresp N0TEST-11 veri\rXfied\r\n";
    t.tick(24);
    assert(t.state() == State::Waiting);
    t.socket.input = "# lo";
    t.tick(25);
    assert(t.state() == State::Waiting);
    t.socket.input += "gresp n0test-11 verified, server fake\r\n# keepalive\r\n";
    t.tick(26);
    assert(t.state() == State::Connected);
    t.socket.sent.clear();
    assert(!t.session.queuePacket("embedded\r\nnewline", 27));
    assert(t.session.queuePacket("N0TEST-11>APRRDZ:;X0123456 *", 27));
    assert(!t.session.queuePacket("queue is full", 27));
    t.socket.writeLimit = 8;
    t.tick(28);
    assert(t.socket.sent == "N0TEST-1");
    assert(!t.session.canQueuePacket());
    t.socket.writeLimit = 1024;
    t.tick(29);
    assert(t.socket.sent == "N0TEST-11>APRRDZ:;X0123456 *\r\n");
    assert(t.session.canQueuePacket());
    t.tick(30'028);
    assert(!t.socket.sent.ends_with("# CUFSonde\r\n"));
    t.tick(30'029);
    assert(t.socket.sent.ends_with("# CUFSonde\r\n"));
    t.socket.input = "# still here\r\n";
    t.tick(80'000);
    t.tick(169'999);
    assert(t.state() == State::Connected);
    t.tick(170'000);
    assert(t.state() == State::Failed && t.socket.closes == 1);
}

void rejected() {
    Test t;
    t.start();
    t.socket.input = "# logresp N0TEST-11 unverified, server test\r\n# logresp N0TEST-11 verified\r\n";
    t.tick(100);
    assert(t.state() == State::Rejected && t.socket.closes == 1);
    assert(!t.session.queuePacket("rejected", 101));
    t.tick(30'000, false);
    t.tick(3'600'099);
    assert(t.state() == State::Rejected && t.socket.starts == 1);
    t.start(3'600'100);
    assert(t.state() == State::Waiting && t.socket.starts == 2);
    t.socket.input = "# logresp N0TEST-11 unverified, server test\n";
    t.tick(3'600'101);
    assert(t.state() == State::Rejected);
    t.session.reset();  // the owner applies changed settings
    t.start(3'600'102);
    t.verify(3'600'103);
}

void networkFailures() {
    Test t;
    t.socket.open = Transport::Open::Failed;
    std::uint64_t now = 0;
    unsigned starts = 0;
    for (const std::uint64_t delay : {33'000, 66'000, 132'000, 264'000, 528'000, 600'000, 600'000}) {
        t.tick(now, true, static_cast<std::uint32_t>(delay == 600'000 ? 60'000 : delay / 11));
        assert(t.state() == State::Failed && t.socket.starts == ++starts);
        now += delay;
        t.tick(now - 1);
        assert(t.socket.starts == starts);
    }
    t.socket.open = Transport::Open::Pending;
    t.tick(now);
    assert(t.state() == State::Waiting && t.socket.starts == starts + 1);
    t.tick(now + 20'000);
    assert(t.state() == State::Failed);
    t.tick(now + 20'001, false);
    assert(t.state() == State::Waiting);

    Test noBanner;
    noBanner.tick(0);
    noBanner.tick(15'000);
    assert(noBanner.state() == State::Failed);
    Test noReply;
    noReply.start();
    noReply.tick(15'000);
    assert(noReply.state() == State::Failed);
    Test noWrite;
    noWrite.socket.brokenWrite = true;
    noWrite.start();
    assert(noWrite.state() == State::Failed);

    Test dropped;
    dropped.start();
    dropped.verify(1);
    assert(dropped.session.queuePacket("queued", 2));
    dropped.socket.sent.clear();
    dropped.socket.eof = true;
    dropped.tick(3);
    assert(dropped.state() == State::Failed && dropped.socket.sent.empty());
    dropped.socket.eof = false;
    dropped.start(30'003);
    dropped.verify(30'004);
    assert(dropped.socket.sent.find("queued") == std::string::npos);

    Test stalled;
    stalled.start();
    stalled.verify(1);
    stalled.socket.writeLimit = 0;
    assert(stalled.session.queuePacket("queued", 2));
    stalled.tick(10'001);
    assert(stalled.state() == State::Connected);
    stalled.tick(10'002);
    assert(stalled.state() == State::Failed);
}

}  // namespace

int main() {
    handshake();
    rejected();
    networkFailures();
    std::puts("APRS session passed handshake, bounds, rejection and reconnect tests");
}
