// SPDX-License-Identifier: GPL-3.0-or-later
// MQTT on esp-mqtt. Topics, QoS, retain flags, last will and the control channel are those
// of conn-mqtt.cpp in the CUFSonde fork of rdz_ttgo_sonde (see CREDITS.md):
//   <prefix>status         QoS 1 retained: "online", "offline", last will "lost connection"
//   <prefix>packet/uptime  QoS 1 retained, payload encoded by the caller
//   <prefix>cuf/challenge  QoS 1 retained, 16 hex, new on every broker connection
//   <prefix>cuf/control    subscribed QoS 1; <challenge>:<counter>:<command>:<HMAC-SHA256>
//   <prefix>cuf/ack        QoS 1, "accepted"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/md.h"
#include "mqtt_client.h"
#include "sdkconfig.h"

#include "control_gate.hpp"
#include "net_internal.hpp"

namespace cuf::net::detail {

namespace {

constexpr char kTag[] = "mqtt";

// Build-time only: never in the settings, the web UI or the log.
constexpr char kControlKey[] = CONFIG_CUF_MQTT_KEY;
constexpr bool kControlEnabled = sizeof(kControlKey) - 1 >= 32;

struct State {
    esp_mqtt_client_handle_t client = nullptr;
    std::string prefix;
    std::string control_topic;
    ControlHandler handler = nullptr;
    void* handler_context = nullptr;
    ControlGate gate;  // touched only on the MQTT task
    bool started = false;
    std::atomic<bool> connected{false};
    std::atomic<bool> auth_rejected{false};
};

State& state() {
    static State instance;
    return instance;
}

bool mac_ok(std::string_view signed_part, std::string_view mac_hex, void*) {
    unsigned char digest[32];
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md || mac_hex.size() != 64 ||
        mbedtls_md_hmac(md, reinterpret_cast<const unsigned char*>(kControlKey), sizeof(kControlKey) - 1,
                        reinterpret_cast<const unsigned char*>(signed_part.data()), signed_part.size(), digest) != 0)
        return false;
    static constexpr char kHex[] = "0123456789abcdef";
    unsigned diff = 0;  // compare without an early exit
    for (int i = 0; i < 32; ++i) {
        diff |= static_cast<unsigned>(mac_hex[2 * i] ^ kHex[digest[i] >> 4]);
        diff |= static_cast<unsigned>(mac_hex[2 * i + 1] ^ kHex[digest[i] & 15]);
    }
    return diff == 0;
}

void send(const std::string& topic, std::string_view payload, int qos, bool retain) {
    esp_mqtt_client_enqueue(state().client, topic.c_str(), payload.data(), static_cast<int>(payload.size()), qos, retain, true);
}

void on_connected() {
    State& s = state();
    s.auth_rejected = false;
    s.connected = true;
    ESP_LOGI(kTag, "broker connected");
    send(s.prefix + "status", "online", 1, true);
    if (!kControlEnabled) return;
    s.gate.rotate(esp_random(), esp_random());
    esp_mqtt_client_subscribe_single(s.client, s.control_topic.c_str(), 1);
    send(s.prefix + "cuf/challenge", s.gate.challenge(), 1, true);
}

void on_data(const esp_mqtt_event_t& event) {
    State& s = state();
    if (!kControlEnabled || event.topic_len <= 0 || event.data_len < 0) return;
    // A later piece of a fragmented message has no topic and is dropped above.
    if (std::string_view(event.topic, static_cast<std::size_t>(event.topic_len)) != s.control_topic) return;
    const ControlGate::Delivery delivery{
        std::string_view(event.data, static_cast<std::size_t>(event.data_len)), event.retain,
        static_cast<std::size_t>(event.current_data_offset), static_cast<std::size_t>(event.total_data_len)};
    const auto accepted = s.gate.check(delivery, &mac_ok, nullptr);
    if (!accepted) {
        ESP_LOGW(kTag, "control message refused");
        return;
    }
    if (!s.handler || !s.handler(accepted->command, s.handler_context)) return;  // not taken: may be sent again
    s.gate.commit(*accepted);
    send(s.prefix + "cuf/ack", "accepted", 1, false);
}

void on_event(void*, esp_event_base_t, std::int32_t id, void* data) {
    State& s = state();
    const auto* event = static_cast<const esp_mqtt_event_t*>(data);
    switch (static_cast<esp_mqtt_event_id_t>(id)) {
    case MQTT_EVENT_CONNECTED: on_connected(); break;
    case MQTT_EVENT_DISCONNECTED:
        if (s.connected.exchange(false)) ESP_LOGI(kTag, "broker connection lost");
        break;
    case MQTT_EVENT_ERROR:
        if (event->error_handle && event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            const auto code = event->error_handle->connect_return_code;
            if (code == MQTT_CONNECTION_REFUSE_BAD_USERNAME || code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED ||
                code == MQTT_CONNECTION_REFUSE_ID_REJECTED) {
                if (!s.auth_rejected.exchange(true)) ESP_LOGW(kTag, "broker reachable, credentials rejected");
            }
        }
        break;
    case MQTT_EVENT_DATA: on_data(*event); break;
    default: break;
    }
}

}  // namespace

void mqtt_init(const config::Settings& settings, ControlHandler handler, void* context) {
    State& s = state();
    const config::Mqtt& m = settings.mqtt;
    if (s.client || !m.enabled || m.host.empty()) return;
    s.prefix = config::topic_prefix(settings);
    s.control_topic = s.prefix + "cuf/control";
    s.handler = handler;
    s.handler_context = context;

    char client_id[24];
    std::snprintf(client_id, sizeof client_id, "%s%04u", settings.station.name.c_str(), static_cast<unsigned>(esp_random() % 1000));
    const std::string will_topic = s.prefix + "status";

    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.hostname = m.host.c_str();
    cfg.broker.address.port = m.port;
    cfg.broker.address.transport = MQTT_TRANSPORT_OVER_TCP;
    cfg.credentials.client_id = client_id;
    if (!m.user.empty()) cfg.credentials.username = m.user.c_str();
    if (!m.password.empty()) cfg.credentials.authentication.password = m.password.c_str();
    cfg.session.last_will.topic = will_topic.c_str();
    cfg.session.last_will.msg = "lost connection";
    cfg.session.last_will.qos = 1;
    cfg.session.last_will.retain = 1;
    cfg.session.keepalive = 30;
    cfg.network.reconnect_timeout_ms = 5000;
    cfg.network.timeout_ms = 5000;
    cfg.buffer.size = 1536;      // incoming: control messages are short
    cfg.buffer.out_size = 3072;  // a packet document is up to about 2.3 kB (RS41 with every extra key)
    cfg.outbox.limit = 16 * 1024;

    s.client = esp_mqtt_client_init(&cfg);  // copies every string above
    if (!s.client) {
        ESP_LOGE(kTag, "client init failed");
        return;
    }
    esp_mqtt_client_register_event(s.client, MQTT_EVENT_ANY, &on_event, nullptr);
    ESP_LOGI(kTag, "broker %s:%u, control %s", m.host.c_str(), static_cast<unsigned>(m.port), kControlEnabled ? "on" : "off");
}

// Called on the Wi-Fi task. The client is started with the first link and then left to
// reconnect on its own; a link change only cuts the wait short in either direction.
void mqtt_link_changed(bool up) {
    State& s = state();
    if (!s.client) return;
    if (!up) {
        if (s.started) esp_mqtt_client_disconnect(s.client);
        s.connected = false;
    } else if (!s.started) {
        s.started = esp_mqtt_client_start(s.client) == ESP_OK;
    } else {
        esp_mqtt_client_reconnect(s.client);
    }
}

BrokerHealth mqtt_health() {
    State& s = state();
    return {s.client != nullptr, s.connected || s.auth_rejected};
}

void mqtt_fill(Status& status) {
    State& s = state();
    status.control_enabled = kControlEnabled;
    if (!s.client) status.broker = BrokerState::Disabled;
    else if (s.connected) status.broker = BrokerState::Connected;
    else status.broker = s.auth_rejected ? BrokerState::AuthRejected : BrokerState::Disconnected;
}

bool mqtt_publish(std::string_view topic_suffix, std::string_view payload, int qos, bool retain) {
    State& s = state();
    if (!s.client || !s.connected || qos < 0 || qos > 1) return false;
    std::string topic;
    topic.reserve(s.prefix.size() + topic_suffix.size());
    topic += s.prefix;
    topic += topic_suffix;
    return esp_mqtt_client_enqueue(s.client, topic.c_str(), payload.data(), static_cast<int>(payload.size()), qos, retain, true) >= 0;
}

void mqtt_shutdown() {
    State& s = state();
    if (!s.client || !s.started) return;
    if (s.connected) {
        // Blocking publish so that "offline" is on the wire before the DISCONNECT.
        const std::string topic = s.prefix + "status";
        esp_mqtt_client_publish(s.client, topic.c_str(), "offline", 0, 1, 1);
    }
    esp_mqtt_client_stop(s.client);
    s.started = false;
    s.connected = false;
}

}  // namespace cuf::net::detail
