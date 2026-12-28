// SPDX-License-Identifier: GPL-3.0-or-later
// One meaning for a command whatever its source: the HTTP API, the authenticated MQTT
// control channel and the buttons are all translated here into a cuf::ReceiverCommand (or a
// restart), which the application posts to the receiver task. Pure, no ESP-IDF includes
// (host-tested in firmware/test/app_command_test.cpp).
#pragma once

#include <span>
#include <string>

#include "cuf/http_provider.hpp"
#include "cuf/net.hpp"
#include "cuf/receiver.hpp"
#include "cuf/ui/screens.hpp"

namespace cuf::app {

struct Routed {
    enum class Kind : std::uint8_t {
        Receiver,  // post `command` to the receiver task
        Restart,   // restart the device (HTTP only)
        Update,    // check or install an update (HTTP only)
        Nothing,   // valid, but not a receiver matter (a button that only changes the screen)
        Invalid,   // refused: `message` and `field` say why
    };
    Kind kind = Kind::Nothing;
    ReceiverCommand command;
    std::string message;
    std::string field;
};

// What a command is checked against.
struct RouteContext {
    std::span<const Channel> channels;                    // the frequency list in use
    std::span<const bool, kSondeTypeCount> decodable;     // by SondeType: a decoder exists
};

Routed routeHttp(const http::ControlCommand &command, const RouteContext &context);
Routed routeMqtt(net::ControlCommand command);
Routed routeButton(ui::UiCommand command);

}  // namespace cuf::app
