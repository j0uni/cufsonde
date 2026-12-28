// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/aprs_socket.hpp"

#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

#include "lwip/dns.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"

namespace cuf::aprs {
namespace {

// Only the event task starts a request. The lwIP callback publishes the address and then
// releases the mailbox. Do not reuse it until that callback has finished, even after a timeout.
struct DnsMailbox {
    enum class State { Idle, Busy, Done };
    std::atomic<State> state{State::Idle};
    Text<64> host;
    std::uint32_t address = 0;
};
DnsMailbox dns;

void dnsDone(const char *, const ip_addr_t *address, void *) {
    dns.address = address && IP_IS_V4(address) ? ip4_addr_get_u32(ip_2_ip4(address)) : 0;
    dns.state.store(DnsMailbox::State::Done, std::memory_order_release);
}

void dnsStart(void *) {
    // Acquire the hostname written before the event task posted this callback.
    if (dns.state.load(std::memory_order_acquire) != DnsMailbox::State::Busy) return;
    ip_addr_t address;
    const err_t result = dns_gethostbyname_addrtype(dns.host.c_str(), &address, dnsDone, nullptr, LWIP_DNS_ADDRTYPE_IPV4);
    if (result != ERR_INPROGRESS) dnsDone(nullptr, result == ERR_OK ? &address : nullptr, nullptr);
}

bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

}  // namespace

EspSocket::~EspSocket() { close(); }

void EspSocket::close() {
    ownsLookup_ = false;
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

void EspSocket::start(std::string_view host, std::uint16_t port) {
    close();
    host_.assign(host.size() < host_.data.size() ? host : std::string_view{});
    port_ = port;
}

Transport::Open EspSocket::pollOpen() {
    if (fd_ >= 0) {
        fd_set writes, errors;
        FD_ZERO(&writes);
        FD_ZERO(&errors);
        FD_SET(fd_, &writes);
        FD_SET(fd_, &errors);
        timeval timeout{};
        const int ready = ::select(fd_ + 1, nullptr, &writes, &errors, &timeout);
        if (ready == 0 || (ready < 0 && errno == EINTR)) return Open::Pending;
        if (ready < 0) return Open::Failed;
        int error = 0;
        socklen_t size = sizeof(error);
        return ::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && !error ? Open::Ready : Open::Failed;
    }
    if (host_.empty() || !port_) return Open::Failed;
    const auto state = dns.state.load(std::memory_order_acquire);
    if (state == DnsMailbox::State::Busy) return Open::Pending;
    if (ownsLookup_) {
        ownsLookup_ = false;
        return dns.address ? startConnect(dns.address) : Open::Failed;
    }
    dns.host = host_;
    dns.state.store(DnsMailbox::State::Busy, std::memory_order_release);
    if (tcpip_try_callback(dnsStart, nullptr) != ERR_OK) {
        dns.state.store(DnsMailbox::State::Idle, std::memory_order_relaxed);
        return Open::Failed;
    }
    ownsLookup_ = true;
    return Open::Pending;
}

Transport::Open EspSocket::startConnect(std::uint32_t address) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd_ < 0 || ::fcntl(fd_, F_SETFL, O_NONBLOCK) < 0) return Open::Failed;
    sockaddr_in peer{};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(port_);
    peer.sin_addr.s_addr = address;
    if (::connect(fd_, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer)) == 0) return Open::Ready;
    return errno == EINPROGRESS ? Open::Pending : Open::Failed;
}

int EspSocket::read(std::span<char> bytes) {
    const auto n = ::recv(fd_, bytes.data(), bytes.size(), MSG_DONTWAIT);
    if (n > 0) return static_cast<int>(n);
    return n < 0 && wouldBlock() ? 0 : -1;
}

int EspSocket::write(std::span<const char> bytes) {
    const auto n = ::send(fd_, bytes.data(), bytes.size(), MSG_DONTWAIT);
    if (n >= 0) return static_cast<int>(n);
    return wouldBlock() ? 0 : -1;
}

}  // namespace cuf::aprs
