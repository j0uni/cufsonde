// SPDX-License-Identifier: GPL-3.0-or-later
// Seams between wifi.cpp, mqtt.cpp and net.cpp.
#pragma once
#include <string_view>

#include "cuf/config.hpp"
#include "cuf/net.hpp"

namespace cuf::net::detail {

struct BrokerHealth {
    bool required = false;  // MQTT is configured
    bool ok = false;        // CONNACK received, or the broker answered and refused the login
};

struct WifiHooks {
    void (*link_changed)(bool up) = nullptr;  // called on the Wi-Fi task
    BrokerHealth (*broker_health)() = nullptr;
};

bool wifi_start(const config::Settings& settings, WifiHooks hooks);
void wifi_stop();
void wifi_fill(Status& status);

void mqtt_init(const config::Settings& settings, ControlHandler handler, void* context);
void mqtt_link_changed(bool up);
BrokerHealth mqtt_health();
void mqtt_fill(Status& status);
bool mqtt_publish(std::string_view topic_suffix, std::string_view payload, int qos, bool retain);
void mqtt_shutdown();

}  // namespace cuf::net::detail
