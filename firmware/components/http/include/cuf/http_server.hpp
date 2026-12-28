// SPDX-License-Identifier: GPL-3.0-or-later
// HTTP API and static file server on esp_http_server. Contract: docs/API.md.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "esp_err.h"

#include "cuf/http_provider.hpp"

namespace cuf::http {

struct ServerConfig {
    // Directory of the built web UI on a mounted filesystem, without trailing slash
    // (for example "/www"). Empty: only the API is served. The caller mounts it.
    std::string static_root;
    std::uint16_t port = 80;
};

// Owns one esp_http_server instance. `provider` must outlive the server.
class Server final : public EventSink {
public:
    Server(Provider& provider, ServerConfig config);
    ~Server() override;
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    esp_err_t start();
    void stop();
    bool running() const;

    // EventSink. Safe from any task; copies `json` and hands it to the server task.
    void publish(EventKind kind, std::string_view json) override;
    bool watched() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace cuf::http
