// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/net.hpp"

#include "net_internal.hpp"

namespace cuf::net {

bool net_start(const config::Settings& settings, ControlHandler handler, void* context) {
    detail::mqtt_init(settings, handler, context);
    return detail::wifi_start(settings, {&detail::mqtt_link_changed, &detail::mqtt_health});
}

void net_stop() {
    detail::mqtt_shutdown();
    detail::wifi_stop();
}

std::mutex &download_turn() {
    static std::mutex turn;
    return turn;
}

Status status() {
    Status out;
    detail::mqtt_fill(out);
    detail::wifi_fill(out);
    return out;
}

bool publish(std::string_view topic_suffix, std::string_view payload, int qos, bool retain) {
    return detail::mqtt_publish(topic_suffix, payload, qos, retain);
}

bool publish_packet(std::string_view json) { return publish("packet", json, 1, true); }
bool publish_uptime(std::string_view json) { return publish("uptime", json, 1, true); }

}  // namespace cuf::net
