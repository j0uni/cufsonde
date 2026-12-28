// SPDX-License-Identifier: GPL-3.0-or-later
#include "chasemapper.hpp"

#include "esp_log.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

namespace cuf {

namespace {
constexpr char kTag[] = "cuf.chasemapper";
}

void ChaseSender::start(const std::string &host, std::uint16_t port) {
    host_ = host;
    port_ = port;
    ESP_LOGI(kTag, "sending to %s:%u", host.c_str(), port);
}

bool ChaseSender::resolve() {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo *found = nullptr;
    const bool ok = getaddrinfo(host_.c_str(), nullptr, &hints, &found) == 0 && found != nullptr;
    if (ok) address_ = reinterpret_cast<const sockaddr_in *>(found->ai_addr)->sin_addr.s_addr;
    if (found != nullptr) freeaddrinfo(found);
    if (!ok && !failed_) ESP_LOGW(kTag, "no address for %s", host_.c_str());
    return ok;
}

void ChaseSender::send(std::string_view datagram, std::uint32_t nowMs) {
    if (host_.empty() || datagram.empty()) return;
    if (!tried_ || nowMs - resolvedMs_ > (failed_ ? 30000U : 600000U)) {
        failed_ = !resolve();
        tried_ = true;
        resolvedMs_ = nowMs;
    }
    if (failed_) return;
    if (socket_ < 0) {
        socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socket_ < 0) return;
        const int on = 1;  // the address may be the network's broadcast address
        setsockopt(socket_, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    }
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port_);
    to.sin_addr.s_addr = address_;
    // Lost when Wi-Fi is down; the next frame comes in a second.
    sendto(socket_, datagram.data(), datagram.size(), 0, reinterpret_cast<const sockaddr *>(&to), sizeof to);
}

}  // namespace cuf
