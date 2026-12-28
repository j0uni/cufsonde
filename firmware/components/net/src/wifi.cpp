// SPDX-License-Identifier: GPL-3.0-or-later
// esp_wifi / esp_netif side of the Wi-Fi manager. Events are queued to one task, which
// feeds WifiFsm and carries out the actions it returns. All decisions are in wifi_fsm.cpp.
// No DNS server is ever set here: the station uses what DHCP gives it and nothing else.
#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "net_internal.hpp"
#include "wifi_fsm.hpp"

namespace cuf::net::detail {

namespace {

constexpr char kTag[] = "wifi";
constexpr std::uint16_t kScanCap = 20;

struct Event {
    enum class Kind : std::uint8_t { ScanDone, Disconnected, GotIp, LostIp, ApClients, Stop };
    Kind kind;
    std::uint8_t reason = 0;
};

struct State {
    config::Wifi wifi;
    std::string hostname;
    WifiHooks hooks;
    std::optional<WifiFsm> fsm;
    QueueHandle_t queue = nullptr;
    esp_netif_t* sta = nullptr;
    esp_netif_t* ap = nullptr;
    bool link_up = false;
    std::mutex status_mutex;
    Status status;  // only the Wi-Fi fields are kept here
};

State& state() {
    static State instance;
    return instance;
}

std::uint32_t now_ms() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }

void post(Event event) {
    if (state().queue) xQueueSend(state().queue, &event, 0);
}

void on_event(void*, esp_event_base_t base, std::int32_t id, void* data) {
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_SCAN_DONE: post({Event::Kind::ScanDone}); break;
        case WIFI_EVENT_STA_DISCONNECTED:
            post({Event::Kind::Disconnected, static_cast<wifi_event_sta_disconnected_t*>(data)->reason});
            break;
        case WIFI_EVENT_AP_STACONNECTED:
        case WIFI_EVENT_AP_STADISCONNECTED: post({Event::Kind::ApClients}); break;
        default: break;
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP) post({Event::Kind::GotIp});
        else if (id == IP_EVENT_STA_LOST_IP) post({Event::Kind::LostIp});
    }
}

// A wrong password shows up as a failed or timed-out handshake; an absent network as
// "no AP found". Everything else is treated as an unreachable or unstable network.
DropReason classify(std::uint8_t reason) {
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_802_1X_AUTH_FAILED: return DropReason::AuthFailed;
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD: return DropReason::NotFound;
    default: return DropReason::Other;
    }
}

template <std::size_t N>
void copy_bytes(std::uint8_t (&dst)[N], const std::string& src) {
    std::memcpy(dst, src.data(), std::min(src.size(), N));
}

void warn(const char* what, esp_err_t err) {
    if (err != ESP_OK) ESP_LOGW(kTag, "%s: %s", what, esp_err_to_name(err));
}

void start_ap() {
    State& s = state();
    wifi_config_t cfg = {};
    copy_bytes(cfg.ap.ssid, s.wifi.ap.ssid);
    cfg.ap.ssid_len = static_cast<std::uint8_t>(std::min<std::size_t>(s.wifi.ap.ssid.size(), 32));
    copy_bytes(cfg.ap.password, s.wifi.ap.password);
    cfg.ap.channel = 1;
    cfg.ap.max_connection = 4;
    cfg.ap.authmode = s.wifi.ap.password.size() >= 8 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    warn("AP mode", esp_wifi_set_mode(WIFI_MODE_APSTA));
    warn("AP config", esp_wifi_set_config(WIFI_IF_AP, &cfg));
    ESP_LOGI(kTag, "access point '%s' up", s.wifi.ap.ssid.c_str());
}

void connect(const WifiAction& action) {
    State& s = state();
    if (action.network < 0 || static_cast<std::size_t>(action.network) >= s.wifi.networks.size()) return;
    const config::Network& net = s.wifi.networks[static_cast<std::size_t>(action.network)];
    wifi_config_t cfg = {};
    copy_bytes(cfg.sta.ssid, net.ssid);
    copy_bytes(cfg.sta.password, net.password);
    // With a password saved, never fall back to an open network of the same name.
    cfg.sta.threshold.authmode = net.password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    if (action.channel) {
        cfg.sta.channel = action.channel;
        std::memcpy(cfg.sta.bssid, action.bssid.data(), 6);
        cfg.sta.bssid_set = true;
    }
    warn("station config", esp_wifi_set_config(WIFI_IF_STA, &cfg));
    warn("connect", esp_wifi_connect());
    ESP_LOGI(kTag, "joining '%s' (channel %u)", net.ssid.c_str(), static_cast<unsigned>(action.channel));
}

void run(const WifiActions& actions) {
    for (const WifiAction& action : actions) {
        switch (action.kind) {
        case WifiAction::Kind::StartScan: {
            wifi_scan_config_t scan = {};
            // If this fails the state machine's scan timeout takes over.
            warn("scan", esp_wifi_scan_start(&scan, false));
            break;
        }
        case WifiAction::Kind::Connect: connect(action); break;
        case WifiAction::Kind::Disconnect: warn("disconnect", esp_wifi_disconnect()); break;
        case WifiAction::Kind::StartAp: start_ap(); break;
        case WifiAction::Kind::StopAp:
            warn("AP off", esp_wifi_set_mode(WIFI_MODE_STA));
            ESP_LOGI(kTag, "access point down");
            break;
        }
    }
}

std::vector<ScanHit> scan_results() {
    std::uint16_t count = kScanCap;
    std::vector<wifi_ap_record_t> records(kScanCap);
    if (esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) count = 0;
    std::vector<ScanHit> hits;
    hits.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        ScanHit hit;
        hit.ssid = reinterpret_cast<const char*>(records[i].ssid);
        hit.rssi = records[i].rssi;
        hit.channel = records[i].primary;
        std::memcpy(hit.bssid.data(), records[i].bssid, 6);
        hits.push_back(std::move(hit));
    }
    return hits;
}

int ap_client_count() {
    wifi_sta_list_t list = {};
    return esp_wifi_ap_get_sta_list(&list) == ESP_OK ? list.num : 0;
}

void copy_text(char* dst, std::size_t cap, const std::string& src) {
    const std::size_t n = std::min(src.size(), cap - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void refresh_status() {
    State& s = state();
    const WifiFsm& fsm = *s.fsm;
    Status next;
    switch (fsm.phase()) {
    case WifiFsm::Phase::Idle: next.link = LinkState::Off; break;
    case WifiFsm::Phase::Scanning: next.link = LinkState::Scanning; break;
    case WifiFsm::Phase::Connecting:
    case WifiFsm::Phase::Backoff: next.link = LinkState::Connecting; break;
    case WifiFsm::Phase::Up: next.link = LinkState::Up; break;
    case WifiFsm::Phase::ApWait: next.link = LinkState::AccessPoint; break;
    }
    next.ap_active = fsm.ap_active();
    next.ap_clients = static_cast<std::uint8_t>(std::min(fsm.ap_clients(), 255));
    if (fsm.network() >= 0) copy_text(next.ssid, sizeof next.ssid, s.wifi.networks[static_cast<std::size_t>(fsm.network())].ssid);
    if (const int bad = fsm.auth_failed_network(); bad >= 0) {
        next.wifi_auth_failed = true;
        copy_text(next.wifi_auth_failed_ssid, sizeof next.wifi_auth_failed_ssid, s.wifi.networks[static_cast<std::size_t>(bad)].ssid);
    }
    esp_netif_t* netif = next.link == LinkState::Up ? s.sta : next.ap_active ? s.ap : nullptr;
    esp_netif_ip_info_t ip = {};
    if (netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0)
        esp_ip4addr_ntoa(&ip.ip, next.ip, sizeof next.ip);
    int rssi = 0;
    if (next.link == LinkState::Up && esp_wifi_sta_get_rssi(&rssi) == ESP_OK)
        next.rssi = static_cast<std::int8_t>(std::clamp(rssi, -127, 0));

    const bool up = next.link == LinkState::Up;
    if (up != s.link_up) {
        s.link_up = up;
        if (up) ESP_LOGI(kTag, "link up, address %s", next.ip);
        else ESP_LOGI(kTag, "link down");
        if (s.hooks.link_changed) s.hooks.link_changed(up);
    }
    const std::lock_guard lock(s.status_mutex);
    s.status = next;
}

void task(void*) {
    State& s = state();
    run(s.fsm->start(now_ms()));
    refresh_status();
    for (;;) {
        Event event;
        if (xQueueReceive(s.queue, &event, pdMS_TO_TICKS(500)) == pdTRUE) {
            const std::uint32_t now = now_ms();
            switch (event.kind) {
            case Event::Kind::ScanDone: {
                const std::vector<ScanHit> hits = scan_results();
                run(s.fsm->on_scan_done(hits, now));
                break;
            }
            case Event::Kind::Disconnected:
                ESP_LOGI(kTag, "station disconnected, reason %u", static_cast<unsigned>(event.reason));
                run(s.fsm->on_disconnected(classify(event.reason), now));
                break;
            case Event::Kind::GotIp: run(s.fsm->on_got_ip(now)); break;
            case Event::Kind::LostIp: run(s.fsm->on_lost_ip(now)); break;
            case Event::Kind::ApClients: s.fsm->on_ap_clients(ap_client_count()); break;
            case Event::Kind::Stop:
                warn("stop", esp_wifi_stop());
                {
                    const std::lock_guard lock(s.status_mutex);
                    s.status = Status{};
                }
                vTaskDelete(nullptr);
                return;
            }
        }
        const std::uint32_t now = now_ms();
        if (s.hooks.broker_health) {
            const BrokerHealth health = s.hooks.broker_health();
            run(s.fsm->on_broker(health.required, health.ok, now));
        }
        run(s.fsm->tick(now));
        refresh_status();
    }
}

bool ok(const char* what, esp_err_t err) {
    if (err == ESP_OK) return true;
    ESP_LOGE(kTag, "%s: %s", what, esp_err_to_name(err));
    return false;
}

}  // namespace

bool wifi_start(const config::Settings& settings, WifiHooks hooks) {
    State& s = state();
    if (s.queue) return false;  // already started
    s.wifi = settings.wifi;
    s.hostname = settings.station.name;
    s.hooks = hooks;
    std::vector<std::string> ssids;
    for (const config::Network& net : s.wifi.networks) ssids.push_back(net.ssid);
    s.fsm.emplace(std::move(ssids));

    if (!ok("netif", esp_netif_init())) return false;
    const esp_err_t loop = esp_event_loop_create_default();
    if (loop != ESP_ERR_INVALID_STATE && !ok("event loop", loop)) return false;  // may exist already
    s.sta = esp_netif_create_default_wifi_sta();
    s.ap = esp_netif_create_default_wifi_ap();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (!ok("wifi init", esp_wifi_init(&init))) return false;
    // Credentials live in the settings document only, not a second time in the driver's NVS.
    warn("storage", esp_wifi_set_storage(WIFI_STORAGE_RAM));
    if (!ok("wifi events", esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &on_event, nullptr, nullptr))) return false;
    if (!ok("ip events", esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, &on_event, nullptr, nullptr))) return false;
    if (s.sta) warn("hostname", esp_netif_set_hostname(s.sta, s.hostname.c_str()));
    if (!ok("mode", esp_wifi_set_mode(WIFI_MODE_STA))) return false;
    if (!ok("wifi start", esp_wifi_start())) return false;

    s.queue = xQueueCreate(16, sizeof(Event));
    if (!s.queue || xTaskCreate(&task, "cuf_wifi", 6144, nullptr, 5, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "no memory for the Wi-Fi task");
        return false;
    }
    return true;
}

void wifi_stop() { post({Event::Kind::Stop}); }

void wifi_fill(Status& status) {
    State& s = state();
    const std::lock_guard lock(s.status_mutex);
    const BrokerState broker = status.broker;
    const bool control = status.control_enabled;
    status = s.status;
    status.broker = broker;
    status.control_enabled = control;
}

}  // namespace cuf::net::detail
