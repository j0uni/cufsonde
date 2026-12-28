// SPDX-License-Identifier: GPL-3.0-or-later
#include "app_server.hpp"

#include <array>
#include <cerrno>
#include <unistd.h>

#include "esp_log.h"
#include "lwip/sockets.h"
#include "mdns.h"

#include "cuf/feeds.hpp"

namespace cuf {

namespace {

constexpr char kTag[] = "cuf.app_feed";
constexpr std::uint32_t kStuckMs = 15000;  // the phone takes nothing for this long: it is gone

void announce(const std::string &hostName) {
    // Without it the app still works when the receiver's address is typed in.
    esp_err_t err = mdns_init();
    if (err == ESP_OK) err = mdns_hostname_set(hostName.c_str());
    if (err == ESP_OK) err = mdns_instance_name_set(hostName.c_str());
    if (err == ESP_OK) err = mdns_service_add(nullptr, "_jsonrdz", "_tcp", kAppPort, nullptr, 0);
    if (err != ESP_OK) ESP_LOGW(kTag, "the app cannot find the receiver by itself (%s)", esp_err_to_name(err));
}

}  // namespace

bool AppServer::start(const std::string &hostName) {
    listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener_ < 0) return false;
    const int on = 1;
    setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kAppPort);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listener_, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0 || listen(listener_, 1) != 0 ||
        fcntl(listener_, F_SETFL, O_NONBLOCK) != 0) {
        ESP_LOGE(kTag, "port %u not available (errno %d)", kAppPort, errno);
        close(listener_);
        listener_ = -1;
        return false;
    }
    announce(hostName);
    ESP_LOGI(kTag, "waiting for the app on port %u", kAppPort);
    return true;
}

void AppServer::drop(const char *why) {
    ESP_LOGI(kTag, "app disconnected (%s)", why);
    close(client_);
    client_ = -1;
    input_.reset();
}

void AppServer::poll(const AppPositionInput::Sink &sink) {
    if (listener_ < 0) return;
    const int fresh = accept(listener_, nullptr, nullptr);
    if (fresh >= 0) {
        // A phone that comes back on another network never closed its old connection.
        if (client_ >= 0) drop("a newer connection");
        fcntl(fresh, F_SETFL, O_NONBLOCK);
        client_ = fresh;
        sentMs_ = 0;
        ESP_LOGI(kTag, "app connected");
    }
    if (client_ < 0) return;
    std::array<char, 128> bytes;
    for (int i = 0; i < 8; ++i) {
        const auto n = recv(client_, bytes.data(), bytes.size(), 0);
        if (n > 0) {
            input_.feed({bytes.data(), static_cast<std::size_t>(n)}, sink);
            continue;
        }
        if (n == 0) drop("closed");
        else if (errno != EAGAIN && errno != EWOULDBLOCK) drop("error");
        return;
    }
}

void AppServer::send(std::string_view line, std::uint32_t nowMs) {
    if (client_ < 0 || line.empty()) return;
    if (sentMs_ == 0) sentMs_ = nowMs;
    const auto n = ::send(client_, line.data(), line.size(), 0);
    if (n == static_cast<ssize_t>(line.size())) sentMs_ = nowMs;
    else if (n >= 0) drop("half a line sent");  // it would not find the start of the next one
    else if (errno != EAGAIN && errno != EWOULDBLOCK) drop("error");
    else if (nowMs - sentMs_ > kStuckMs) drop("no answer");
}

}  // namespace cuf
