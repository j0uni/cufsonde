// SPDX-License-Identifier: GPL-3.0-or-later
#include "command_route.hpp"

#include <cmath>

#include "convert.hpp"

namespace cuf::app {

namespace {

Routed receiver(const ReceiverCommand &command) {
    Routed out;
    out.kind = Routed::Kind::Receiver;
    out.command = command;
    return out;
}

Routed invalid(std::string message, std::string field) {
    Routed out;
    out.kind = Routed::Kind::Invalid;
    out.message = std::move(message);
    out.field = std::move(field);
    return out;
}

std::string noDecoder(SondeType type) {
    return "this firmware build has no decoder for " + std::string(apiTypeName(type));
}

}  // namespace

Routed routeHttp(const http::ControlCommand &command, const RouteContext &context) {
    const auto decodable = [&context](SondeType type) {
        return context.decodable[static_cast<std::size_t>(type)];
    };
    switch (command.kind) {
        case http::ControlKind::Scan: return receiver(ReceiverCommand::scan());
        case http::ControlKind::Spectrum: return receiver(ReceiverCommand::spectrum());
        case http::ControlKind::Reboot: {
            Routed out;
            out.kind = Routed::Kind::Restart;
            return out;
        }
        case http::ControlKind::UpdateCheck:
        case http::ControlKind::UpdateInstall: {
            Routed out;
            out.kind = Routed::Kind::Update;
            return out;
        }
        case http::ControlKind::Receive: break;
    }
    if (command.channel) {
        const int number = *command.channel;  // 1-based
        if (number < 1 || static_cast<std::size_t>(number) > context.channels.size()) {
            return invalid("no such channel", "channel");
        }
        const SondeType type = context.channels[static_cast<std::size_t>(number - 1)].type;
        if (!decodable(type)) return invalid(noDecoder(type), "channel");
        return receiver(ReceiverCommand::receiveChannel(number - 1));
    }
    if (command.freq_mhz || command.type) {
        if (!command.freq_mhz) return invalid("freq is required with type", "freq");
        if (!command.type) return invalid("type is required with freq", "type");
        const double hz = *command.freq_mhz * 1e6;
        if (!std::isfinite(hz) || hz < 395e6 || hz > 410e6) return invalid("frequency out of range", "freq");
        const SondeType type = toSondeType(*command.type);
        if (!decodable(type)) return invalid(noDecoder(type), "type");
        return receiver(ReceiverCommand::receiveFrequency(static_cast<std::uint32_t>(std::lround(hz)), type));
    }
    return receiver(ReceiverCommand::receive());
}

Routed routeMqtt(net::ControlCommand command) {
    switch (command) {
        case net::ControlCommand::Scan: return receiver(ReceiverCommand::scan());
        case net::ControlCommand::Receive: return receiver(ReceiverCommand::receive());
        case net::ControlCommand::Spectrum: return receiver(ReceiverCommand::spectrum());
    }
    return invalid("unknown command", "");
}

Routed routeButton(ui::UiCommand command) {
    switch (command) {
        case ui::UiCommand::Receive: return receiver(ReceiverCommand::receive());
        case ui::UiCommand::NextSonde: return receiver(ReceiverCommand::nextChannel());
        case ui::UiCommand::Scan: return receiver(ReceiverCommand::scan());
        case ui::UiCommand::Spectrum: return receiver(ReceiverCommand::spectrum());
        case ui::UiCommand::WifiInfo:
        case ui::UiCommand::AlternateScreen:
        case ui::UiCommand::None: break;
    }
    return {};
}

}  // namespace cuf::app
