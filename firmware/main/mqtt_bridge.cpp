// SPDX-License-Identifier: GPL-3.0-or-later
// The event task of the application: everything that leaves the device because something
// happened. MQTT packets and uptime reports (cuf/telemetry.hpp encodes, cuf/net.hpp sends),
// the live events of the HTTP API, and the authenticated MQTT control commands coming in.
//
// The receiver task only puts items on the queue; a slow broker or browser can therefore
// never hold up the radio. When the queue is full the item is dropped and counted.
#include <ctime>
#include <type_traits>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cuf/core.hpp"
#include "cuf/telemetry.hpp"

#include "app.hpp"
#include "chip_temp.hpp"

namespace cuf::app {

namespace {
constexpr char kTag[] = "cuf.events";
constexpr std::uint64_t kHeapLogMs = 10 * 60 * 1000;
}  // namespace

static_assert(std::is_trivially_copyable_v<SondeKey>, "event queue items are copied byte by byte");

bool App::startEventTask() {
    static_assert(std::is_trivially_copyable_v<Event>);
    events_ = xQueueCreate(kEventQueueLength, sizeof(Event));
    if (events_ == nullptr) return false;
    if (xTaskCreate(&App::eventTaskEntry, kEventTaskName, kEventTaskStack, this, kEventTaskPriority, nullptr) !=
        pdPASS) {
        vQueueDelete(events_);
        events_ = nullptr;
        return false;
    }
    return true;
}

// Any task. Never waits.
bool App::enqueue(const Event &event) {
    if (events_ != nullptr && xQueueSend(events_, &event, 0) == pdTRUE) return true;
    droppedEvents_.fetch_add(1);
    return false;
}

// Any task. Several changes before the event task runs give one `state` event.
void App::requestState() {
    if (statePending_.exchange(true)) return;
    Event event;
    event.kind = Event::Kind::State;
    if (!enqueue(event)) statePending_.store(false);
}

// Any task. The scan retunes about once a second, so this event is a small one.
void App::requestReceiver() {
    if (receiverPending_.exchange(true)) return;
    Event event;
    event.kind = Event::Kind::Receiver;
    if (!enqueue(event)) receiverPending_.store(false);
}

void App::eventTaskEntry(void *self) { static_cast<App *>(self)->eventLoop(); }

void App::eventLoop() {
    TickType_t lastSecond = xTaskGetTickCount();
    for (;;) {
        Event event;
        if (xQueueReceive(events_, &event, pdMS_TO_TICKS(250)) == pdTRUE) handle(event);
        if (xTaskGetTickCount() - lastSecond >= pdMS_TO_TICKS(1000)) {
            lastSecond = xTaskGetTickCount();
            everySecond();
        }
    }
}

void App::handle(const Event &event) {
    const auto now = uptimeMs();
    const auto rxNow = static_cast<std::uint32_t>(now);
    const bool watched = http_ && http_->watched();  // no browser: do not build documents
    switch (event.kind) {
        case Event::Kind::Frame: {
            noteFrame(event);
            publishPacket(event);
            const FeedFrame frame{event.fix, event.meta, event.result, event.launchsite};
            feeds_.post(frame);
            aprsFrame(frame);
            [[fallthrough]];
        }
        case Event::Kind::Slot:
            if (watched && !event.key.empty()) emit(http::EventKind::Sonde, hub_.sondeJson(event.key, rxNow));
            break;
        case Event::Kind::State:
            statePending_.store(false);
            emitState();
            break;
        case Event::Kind::Receiver:
            receiverPending_.store(false);
            if (watched) emit(http::EventKind::Receiver, hub_.receiverJson(rxNow));
            break;
        case Event::Kind::Settings:
            if (watched) emit(http::EventKind::Position, hub_.positionJson(now));
            emitState();
            break;
        case Event::Kind::Spectrum: {
            if (!watched) break;
            std::string json;
            {
                const std::lock_guard lock(spectrumMutex_);
                if (spectrum_) json = spectrumJson(*spectrum_, rxNow);
            }
            emit(http::EventKind::Spectrum, json);
            break;
        }
        case Event::Kind::Restart:
            ESP_LOGW(kTag, "restart requested over the API");
            vTaskDelay(pdMS_TO_TICKS(500));  // the HTTP response goes out first
            if (networkStarted_) net::net_stop();
            esp_restart();
            break;
    }
}

// The HTTP server numbers its events itself, one per publish() call; seq_ follows it so the
// "seq" of /api/state is the id of the latest event.
void App::emit(http::EventKind kind, const std::string &json) {
    if (!http_ || json.empty()) return;
    seq_.fetch_add(1);
    http_->publish(kind, json);
}

void App::emitState() {
    if (!http_ || !http_->watched()) return;
    emit(http::EventKind::State, hub_.stateJson(uptimeMs(), seq_.load() + 1));
}

void App::publishPacket(const Event &event) {
    std::string user;
    {
        const std::lock_guard lock(settingsMutex_);
        if (!settings_.mqtt.enabled) return;
        user = settings_.mqtt.user;
    }
    const PacketFields fields{event.fix, event.meta, event.result, event.launchsite.view(), user};
    const std::size_t length = encodePacket(packet_, fields);
    if (length == 0) {
        ESP_LOGW(kTag, "packet of %s does not fit %u bytes, not sent", event.key.c_str(),
                 static_cast<unsigned>(packet_.size()));
        return;
    }
    net::publish_packet(std::string_view(packet_.data(), length));  // false: broker not connected
}

void App::publishUptime() {
    std::string user;
    std::optional<double> lat, lon;
    {
        const std::lock_guard lock(settingsMutex_);
        user = settings_.mqtt.user;
        lat = settings_.station.lat;
        lon = settings_.station.lon;
    }
    const UptimeFields fields{uptimeMs(), static_cast<std::int64_t>(std::time(nullptr)), user, lat, lon,
                              kProductName, esp_app_get_description()->version,
                              batteryNow_.volts, batteryNow_.percent, batteryNow_.milliamps, batteryNow_.minutesLeft, cpuC_, powerChipC_};
    std::array<char, 448> payload{};
    const std::size_t length = encodeUptime(payload, fields);
    if (length > 0) net::publish_uptime(std::string_view(payload.data(), length));
}

// Event task, once a second: the GPS reading to the browsers and, if it is wanted, to MQTT.
void App::reportPosition(bool brokerConnected) {
    const std::uint64_t now = uptimeMs();
    const GnssReading own = gps_.reading();
    hub_.setGps(own);
    if (own.state == GnssState::Fix && own.hasPosition) feeds_.ownPosition(own.latitudeDeg, own.longitudeDeg);
    if (http_ && http_->watched()) {
        std::string position = hub_.positionJson(now);
        if (position != lastPosition_) {
            emit(http::EventKind::Position, position);
            lastPosition_ = std::move(position);
        }
    }
    std::uint32_t intervalS = 0;
    std::string user;
    {
        const std::lock_guard lock(settingsMutex_);
        intervalS = settings_.mqtt.position_interval_s;
        user = settings_.mqtt.user;
    }
    // 200 ms of slack: this runs about once a second, not exactly.
    if (!brokerConnected || intervalS == 0 || now - lastGpsReportMs_ + 200 < std::uint64_t(intervalS) * 1000) return;
    lastGpsReportMs_ = now;
    // Not retained: a broker should not keep the last place of somebody who has switched off.
    net::publish("gps", hub_.gpsPacket(now, std::time(nullptr), user), 0, false);
}

// Event task. Reads battery and temperatures every 5 s. The pages hear at once of what matters and
// once a minute of the rest (current and temperature are never quite the same).
void App::checkHealth(std::uint64_t nowMs) {
    if (!booted_.load() || (healthReadMs_ != 0 && nowMs - healthReadMs_ < 4900)) return;
    healthReadMs_ = nowMs;
    if (const std::optional<float> warm = readChipTemperature()) {
        cpuC_ = warm;
        cpuReadMs_ = nowMs;
    } else if (nowMs - cpuReadMs_ > 5 * 60 * 1000) {
        cpuC_.reset();  // the ESP32 does not answer every time
    }
    if (const std::optional<BatteryReading> reading = readBattery(board_)) {
        batteryMissed_ = false;
        int capacity = 0;
        {
            const std::lock_guard lock(settingsMutex_);
            capacity = settings_.station.battery_mah;
        }
        batteryNow_ = battery_.update(*reading, static_cast<std::uint32_t>(nowMs), capacity);
        powerChipC_ = reading->chipC;
    } else {
        // One lost answer is nothing; after two the old values are not shown any more.
        if (batteryMissed_) {
            batteryNow_ = {};
            powerChipC_.reset();
        }
        batteryMissed_ = true;
    }
    const BatteryView &a = batteryNow_, &b = batteryShown_;
    const bool matters = a.measured != b.measured || a.present != b.present || a.external != b.external ||
                         a.charging != b.charging || a.percent != b.percent || a.minutesLeft != b.minutesLeft;
    if (!matters && nowMs - healthShownMs_ < 60000) return;
    healthShownMs_ = nowMs;
    batteryShown_ = batteryNow_;
    hub_.setBattery(batteryNow_);
    hub_.setTemperatures(cpuC_, powerChipC_);
    requestState();
}

void App::everySecond() {
    const std::uint64_t now = uptimeMs();
    updateUpdater(now);
    checkHealth(now);

    if (networkStarted_) {
        const net::Status status = net::status();
        if (hub_.setNet(toNetView(status))) requestState();

        // Uptime report: at once when the broker connection comes up, then every
        // mqtt.report_interval_s (read each time, so a new interval applies without restart).
        const bool connected = status.broker == net::BrokerState::Connected;
        std::uint32_t intervalS = 60;
        {
            const std::lock_guard lock(settingsMutex_);
            intervalS = settings_.mqtt.report_interval_s;
        }
        if (connected && (!brokerWasConnected_ || now - lastUptimeReportMs_ >= std::uint64_t(intervalS) * 1000)) {
            publishUptime();
            lastUptimeReportMs_ = now;
        }
        reportPosition(connected);
        brokerWasConnected_ = connected;
    }

    if (!uploading_.load()) {
        findingEverySecond(static_cast<std::uint32_t>(now));
        updateFeeds();
        updateAprs();
        updatePrediction();
    }

    const std::uint32_t drops = droppedEvents_.load();
    if (drops != reportedDrops_) {
        ESP_LOGW(kTag, "%u event(s) dropped: the event queue was full", static_cast<unsigned>(drops - reportedDrops_));
        reportedDrops_ = drops;
    }
    if (now - lastHeapLogMs_ >= kHeapLogMs) {
        lastHeapLogMs_ = now;
        const ReceiverState rx = hub_.receiverState();
        ESP_LOGI(kTag, "receiver %s on %.3f MHz; heap free %u B, lowest %u B, event task stack left %u B, %u sonde(s) heard",
                 rx.mode == RxMode::Spectrum ? "spectrum" : rx.mode == RxMode::Receive ? "receive" : "scan",
                 static_cast<double>(rx.frequencyHz) / 1e6,
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DEFAULT)),
                 static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_DEFAULT)),
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                 static_cast<unsigned>(hub_.sondeCount()));
    }
}

// MQTT task. True publishes "accepted" on <prefix>cuf/ack: the command is in the receiver's
// queue, not yet carried out.
bool App::onMqttControl(net::ControlCommand command, void *self) {
    App &app = *static_cast<App *>(self);
    const Routed routed = routeMqtt(command);
    return routed.kind == Routed::Kind::Receiver && app.post(routed.command);
}

}  // namespace cuf::app
