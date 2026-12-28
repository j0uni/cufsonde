// SPDX-License-Identifier: GPL-3.0-or-later
// Test transport. It always connects to IPv4 loopback, whatever the arguments.
#include "aprs_fixture.hpp"
#include "cuf/aprs_session.hpp"

#include <cassert>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

class LoopbackSocket final : public cuf::aprs::Transport {
public:
    ~LoopbackSocket() override { close(); }

    void start(std::string_view host, std::uint16_t port) override {
        assert(host == "127.0.0.1" && fd_ < 0);
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0 || ::fcntl(fd_, F_SETFL, O_NONBLOCK) < 0) {
            close();
            return;
        }
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_port = htons(port);
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(fd_, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer)) < 0 && errno != EINPROGRESS) {
            close();
        }
    }

    Open pollOpen() override {
        if (fd_ < 0) return Open::Failed;
        pollfd descriptor{fd_, POLLOUT, 0};
        const int ready = ::poll(&descriptor, 1, 0);
        if (ready <= 0) return ready == 0 ? Open::Pending : Open::Failed;
        int error = 0;
        socklen_t size = sizeof(error);
        return ::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && !error ? Open::Ready : Open::Failed;
    }

    int read(std::span<char> bytes) override {
        const auto n = ::recv(fd_, bytes.data(), bytes.size(), 0);
        if (n > 0) return static_cast<int>(n);
        return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    }

    int write(std::span<const char> bytes) override {
        const auto n = ::send(fd_, bytes.data(), bytes.size(), 0);
        if (n >= 0) return static_cast<int>(n);
        return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
    }

    void close() override {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

private:
    int fd_ = -1;
};

}  // namespace

int main(int argc, char **argv) {
    using namespace std::chrono;
    using namespace cuf;
    using namespace cuf::aprs;
    assert(argc == 3);
    const std::string_view portText(argv[1]);
    std::uint16_t port = 0;
    const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    assert(parsed.ec == std::errc{} && parsed.ptr == portText.data() + portText.size() && port);
    const Login login{"127.0.0.1", port, "N0TEST-11", argv[2], "loopback-test"};
    std::array<char, kPacketSize> bytes;
    const auto size = encodePacket(bytes, aprsFixture(), kAprsMeta, RxResult::Ok, login.call);
    assert(size > 0);

    LoopbackSocket socket;
    Session session(socket);
    const auto start = steady_clock::now();
    std::uint64_t clockOffset = 0;
    unsigned ticksAfterQueue = 0;
    bool queued = false;
    for (;;) {
        const auto elapsed = duration_cast<milliseconds>(steady_clock::now() - start).count();
        if (elapsed >= 8000) return 1;
        const auto now = static_cast<std::uint64_t>(elapsed) + clockOffset;
        session.tick(now, true, login, 0);
        const auto state = session.status().state;
        if (state == AprsStatus::State::Failed) return queued ? 0 : 1;
        if (state == AprsStatus::State::Rejected) return 1;
        if (queued && ++ticksAfterQueue == 1) {
            clockOffset = 31'000;  // send a keepalive without making the test wait half a minute
        }
        if (!queued) queued = session.queuePacket({bytes.data(), size}, now);
        std::this_thread::sleep_for(milliseconds(2));
    }
}
