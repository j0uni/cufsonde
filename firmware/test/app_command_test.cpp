// SPDX-License-Identifier: GPL-3.0-or-later
// One command meaning for HTTP, MQTT and buttons (firmware/main/command_route), and the
// decoder registry they are checked against.
#include <array>
#include <cstdio>

#include "check.hpp"
#include "command_route.hpp"
#include "cuf/decoder_set.hpp"

using namespace cuf;
using namespace cuf::app;
using Kind = ReceiverCommand::Kind;

int main() {
    std::array<Channel, 3> channels{};
    channels[0].frequencyHz = 402700000;
    channels[0].type = SondeType::Dfm;
    channels[1].frequencyHz = 403500000;
    channels[1].type = SondeType::Rs41;
    channels[2].frequencyHz = 405100000;
    channels[2].type = SondeType::Mp3h;
    std::array<bool, kSondeTypeCount> decodable{};
    decodable[static_cast<std::size_t>(SondeType::Dfm)] = true;
    decodable[static_cast<std::size_t>(SondeType::Rs41)] = true;
    const RouteContext ctx{channels, decodable};

    // ---- HTTP -------------------------------------------------------------------------------
    {
        http::ControlCommand c;
        c.kind = http::ControlKind::Scan;
        Routed r = routeHttp(c, ctx);
        CHECK(r.kind == Routed::Kind::Receiver && r.command.kind == Kind::Scan);
        c.kind = http::ControlKind::Spectrum;
        CHECK(routeHttp(c, ctx).command.kind == Kind::Spectrum);
        c.kind = http::ControlKind::Reboot;
        CHECK(routeHttp(c, ctx).kind == Routed::Kind::Restart);
        c.kind = http::ControlKind::UpdateCheck;
        CHECK(routeHttp(c, ctx).kind == Routed::Kind::Update);
        c.kind = http::ControlKind::UpdateInstall;
        CHECK(routeHttp(c, ctx).kind == Routed::Kind::Update);

        c.kind = http::ControlKind::Receive;
        r = routeHttp(c, ctx);
        CHECK(r.kind == Routed::Kind::Receiver && r.command.kind == Kind::Receive);

        c.channel = 2;  // 1-based in the API, index in the receiver
        r = routeHttp(c, ctx);
        CHECK(r.kind == Routed::Kind::Receiver && r.command.kind == Kind::ReceiveChannel && r.command.channel == 1);
        c.channel = 4;
        r = routeHttp(c, ctx);
        CHECK(r.kind == Routed::Kind::Invalid && r.field == "channel" && r.message == "no such channel");
        c.channel = 0;
        CHECK(routeHttp(c, ctx).kind == Routed::Kind::Invalid);
        c.channel = 3;  // MP3H: no decoder in this build
        r = routeHttp(c, ctx);
        CHECK(r.kind == Routed::Kind::Invalid && r.field == "channel" && r.message.find("MP3H") != std::string::npos);

        c.channel.reset();
        c.freq_mhz = 403.9;
        c.type = http::SondeType::Rs41;
        r = routeHttp(c, ctx);
        CHECK(r.kind == Routed::Kind::Receiver && r.command.kind == Kind::ReceiveFrequency);
        CHECK(r.command.frequencyHz == 403900000 && r.command.type == SondeType::Rs41);
        c.type = http::SondeType::M10;
        r = routeHttp(c, ctx);
        CHECK(r.kind == Routed::Kind::Invalid && r.field == "type");
        c.type.reset();
        CHECK(routeHttp(c, ctx).field == "type");
        c.freq_mhz.reset();
        c.type = http::SondeType::Rs41;
        CHECK(routeHttp(c, ctx).field == "freq");
        c.freq_mhz = 433.9;
        CHECK(routeHttp(c, ctx).field == "freq");
    }

    // ---- MQTT control and buttons end in the same receiver commands -------------------------
    CHECK(routeMqtt(net::ControlCommand::Scan).command.kind == Kind::Scan);
    CHECK(routeMqtt(net::ControlCommand::Receive).command.kind == Kind::Receive);
    CHECK(routeMqtt(net::ControlCommand::Spectrum).command.kind == Kind::Spectrum);
    CHECK(routeMqtt(net::ControlCommand::Scan).kind == Routed::Kind::Receiver);

    CHECK(routeButton(ui::UiCommand::Receive).command.kind == Kind::Receive);
    CHECK(routeButton(ui::UiCommand::NextSonde).command.kind == Kind::NextChannel);
    CHECK(routeButton(ui::UiCommand::Scan).command.kind == Kind::Scan);
    CHECK(routeButton(ui::UiCommand::Spectrum).command.kind == Kind::Spectrum);
    CHECK(routeButton(ui::UiCommand::WifiInfo).kind == Routed::Kind::Nothing);
    CHECK(routeButton(ui::UiCommand::AlternateScreen).kind == Routed::Kind::Nothing);
    CHECK(routeButton(ui::UiCommand::None).kind == Routed::Kind::Nothing);
    // The gesture table of the UI and the routing agree: short press while scanning holds
    // the channel, double press returns to the scanner.
    using ui::ButtonEvent;
    using ui::Gesture;
    CHECK(routeButton(ui::command_for(ButtonEvent{0, Gesture::Short}, ui::Mode::Scan)).command.kind == Kind::Receive);
    CHECK(routeButton(ui::command_for(ButtonEvent{0, Gesture::Short}, ui::Mode::Receive)).command.kind == Kind::NextChannel);
    CHECK(routeButton(ui::command_for(ButtonEvent{0, Gesture::Double}, ui::Mode::Receive)).command.kind == Kind::Scan);
    CHECK(routeButton(ui::command_for(ButtonEvent{0, Gesture::Medium}, ui::Mode::Scan)).command.kind == Kind::Spectrum);

    // ---- decoder registry -------------------------------------------------------------------
    {
        DecoderBandwidths bw;
        bw.dfm = {12500, 25000};
        DecoderSet set(bw);
        CHECK(set.bandwidths() == bw);
        std::size_t found = 0;
        for (std::size_t i = 0; i < kSondeTypeCount; ++i) {
            const auto type = static_cast<SondeType>(i);
            Decoder *decoder = set.decoderFor(type);
            CHECK(decoder == set.decoderFor(type));           // always the same object
            CHECK(!decoder || set.canDecode(type));
            CHECK(!decoder || decoder->type() == type);
            found += decoder ? 1 : 0;
        }
        CHECK(found == set.size());
        // M10 and M20 channels are decodable exactly when the combined decoder exists.
        const bool combined = set.decoderFor(SondeType::M10M20) != nullptr;
        CHECK(set.canDecode(SondeType::M10) == combined && set.canDecode(SondeType::M20) == combined);
        std::printf("decoders in this build: %zu of 5 families\n", set.size());
    }

    std::printf("CUFSonde application commands: %d checks passed\n", g_checks);
}
