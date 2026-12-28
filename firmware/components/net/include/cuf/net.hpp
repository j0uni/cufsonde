// SPDX-License-Identifier: GPL-3.0-or-later
// Network side of the receiver: Wi-Fi with broker-aware failover and a fallback access
// point, and MQTT telemetry with the authenticated control channel. The HTTP API is a
// separate part. This header has no ESP-IDF includes.
#pragma once
#include <mutex>
#include <cstdint>
#include <string_view>

#include "cuf/config.hpp"

namespace cuf::net {

enum class LinkState : std::uint8_t {
    Off,          // not started
    Scanning,     // looking for a saved network
    Connecting,   // joining one, or waiting to retry
    Up,           // joined and has an address
    AccessPoint,  // no saved network usable; only the receiver's own AP
};

enum class BrokerState : std::uint8_t {
    Disabled,      // MQTT is off in the settings
    Disconnected,  // no CONNACK yet, or connection lost
    Connected,
    AuthRejected,  // broker reachable, credentials or client id refused
};

enum class ControlCommand : std::uint8_t { Scan, Receive, Spectrum };

// Called on the MQTT task for each authenticated control message. Must not block: hand
// the command to the application's queue and return whether it was taken. Returning true
// publishes "accepted" on <prefix>cuf/ack; that means accepted input, not confirmed tuning.
using ControlHandler = bool (*)(ControlCommand command, void* context);

struct Status {
    LinkState link = LinkState::Off;
    bool ap_active = false;        // the receiver's own AP is up (it stays up until a network is joined)
    std::uint8_t ap_clients = 0;
    char ssid[33] = {};            // network being joined or in use; empty otherwise
    char ip[16] = {};              // station address when Up, else the AP address when the AP is up
    std::int8_t rssi = 0;          // dBm, valid when Up
    bool wifi_auth_failed = false; // a saved network refused the password
    char wifi_auth_failed_ssid[33] = {};
    BrokerState broker = BrokerState::Disabled;
    bool control_enabled = false;  // build has a control key of 32 or more characters
};

// Starts Wi-Fi and, when enabled in the settings, MQTT. The settings are copied. Call once,
// after cuf::config::store_init(). A change of settings takes effect after a restart.
bool net_start(const config::Settings& settings, ControlHandler handler = nullptr, void* context = nullptr);

// Publishes status "offline", closes MQTT and turns Wi-Fi off. For use before a restart.
void net_stop();

// Held while a background download has its TLS connection open. Two at once do not fit in memory.
std::mutex &download_turn();

// Snapshot for the display and the HTTP API. Safe from any task.
Status status();

// Queues one message on <prefix><topic_suffix> and returns at once; false when the broker
// is not connected (nothing is kept for later, so no stale retained packet is ever sent).
// The payload is an already encoded document; this component does not encode telemetry.
bool publish(std::string_view topic_suffix, std::string_view payload, int qos, bool retain);

// The two telemetry topics with the QoS and retain flag of the consumer contract
// (QoS 1, retained). "status" (online / offline / last will "lost connection") is
// published by this component itself.
bool publish_packet(std::string_view json);
bool publish_uptime(std::string_view json);

}  // namespace cuf::net
