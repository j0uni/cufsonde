// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.hpp"

#include <new>

#include "cuf/aprs_socket.hpp"
#include "esp_app_desc.h"
#include "esp_random.h"

namespace cuf::app {
namespace {

struct AprsOutput {
    explicit AprsOutput(const config::Aprs &settings) : port(settings.port) {
        host.assign(settings.host);
        call.assign(settings.callsign);
        passcode.assign(settings.passcode);
    }

    // Snapshot at boot, like the other outputs.
    Text<64> host;
    Text<10> call;
    Text<6> passcode;
    std::uint16_t port;
    aprs::EspSocket socket;
    aprs::Session session{socket};
    aprs::ReportRate rate;
    Text<12> pendingSerial;
};

// Constructed before the event task starts and used only on that task after boot.
std::unique_ptr<AprsOutput> output;

}  // namespace

void App::startAprs() {
    if (!settings_.outputs.aprs.enabled) return;
    output.reset(new (std::nothrow) AprsOutput(settings_.outputs.aprs));
    hub_.setAprsStatus({output ? AprsStatus::State::Waiting : AprsStatus::State::Failed});
}

void App::aprsFrame(const FeedFrame &frame) {
    if (!output || !output->session.canQueuePacket()) return;
    const auto serial = frame.fix.serial.view();
    const auto now = uptimeMs();
    if (!output->rate.due(serial, now)) return;
    std::array<char, aprs::kPacketSize> packet;
    const auto size = aprs::encodePacket(packet, frame.fix, frame.meta, frame.result, output->call.view());
    if (output->session.queuePacket({packet.data(), size}, now)) output->pendingSerial.assign(serial);
}

void App::updateAprs() {
    if (!output) return;
    const auto &s = *output;
    const aprs::Login login{s.host.view(), s.port, s.call.view(), s.passcode.view(), esp_app_get_description()->version};
    const auto now = uptimeMs();
    output->session.tick(now, net::status().link == net::LinkState::Up, login, esp_random());
    const auto status = output->session.status();
    if (status.state != AprsStatus::State::Connected) output->pendingSerial.clear();
    else if (!output->pendingSerial.empty() && output->session.canQueuePacket()) {
        // Start the interval after the whole line has reached the socket, including CRLF.
        output->rate.sent(output->pendingSerial.view(), now);
        output->pendingSerial.clear();
    }
    if (hub_.setAprsStatus(status)) requestState();
}

}  // namespace cuf::app
