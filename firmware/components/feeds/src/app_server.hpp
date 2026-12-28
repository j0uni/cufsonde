// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "cuf/app_position_input.hpp"

namespace cuf {

// The server the rdzSonde app connects to (rdz "JSON-RDZ"): one client, which gets every line.
// Nothing here waits. Only checked position records reach the sink.
class AppServer {
public:
    bool start(const std::string &hostName);
    void poll(const AppPositionInput::Sink &sink);  // takes a new client, notices a lost one
    void send(std::string_view line, std::uint32_t nowMs);
    bool connected() const { return client_ >= 0; }

private:
    void drop(const char *why);

    AppPositionInput input_;
    int listener_ = -1;
    int client_ = -1;
    std::uint32_t sentMs_ = 0;
};

}  // namespace cuf
