// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace cuf {

// Sends each datagram to one computer. Looking up a host name may take seconds, so it is done
// once and again only every ten minutes, or every half minute while it fails.
class ChaseSender {
public:
    void start(const std::string &host, std::uint16_t port);
    void send(std::string_view datagram, std::uint32_t nowMs);
    bool failed() const { return failed_; }

private:
    bool resolve();

    std::string host_;
    std::uint16_t port_ = 0;
    int socket_ = -1;
    std::uint32_t address_ = 0;  // network byte order
    std::uint32_t resolvedMs_ = 0;
    bool tried_ = false;
    bool failed_ = false;
};

}  // namespace cuf
