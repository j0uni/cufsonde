// SPDX-License-Identifier: GPL-3.0-or-later
// cuf::app::App: finding sondes (docs/DEVELOPMENT.md). The list round and the sweep run inside
// the receiver; this file keeps the channel book (stored channels + channels of the SondeHub
// import) and runs the import.
#include "app.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>

#include "esp_log.h"

#include "convert.hpp"

namespace cuf::app {

namespace {

constexpr char kTag[] = "cuf";
constexpr std::uint32_t kExpiryCheckMs = 30000;

std::string_view importResultName(net::NearbyImportStatus::Result result) {
    using R = net::NearbyImportStatus::Result;
    switch (result) {
        case R::Never: return "";
        case R::Ok: return "ok";
        case R::NoNetwork: return "no network";
        case R::NoPosition: return "no station position";
        case R::HttpError: return "http error";
        case R::ParseError: return "bad answer";
    }
    return "";
}

}  // namespace

void App::pushChannels() {
    if (receiver_) receiver_->setChannels(book_.list());
    hub_.setChannels(book_.storedCount(), book_.found());
}

void App::applyFinding(bool settingsChanged) {
    {
        const std::lock_guard lock(bookMutex_);
        book_.setStored(toChannels(settings_));
        // No import any more: its channels go at once, not when they expire.
        if (!settings_.scan.imports()) book_.clearFound();
        pushChannels();
    }
    if (settingsChanged) startImport();
}

void App::startImport() {
    const config::ScanImport &cfg = settings_.scan.import;
    const bool on = settings_.scan.imports();
    if (!networkStarted_ || !on) {
        if (importRunning_) import_.stop();
        importRunning_ = false;
        hub_.setImport("", 0, 0);
        return;
    }
    net::NearbyImportConfig config;
    config.lat = settings_.station.lat.value_or(91.0);
    config.lon = settings_.station.lon.value_or(181.0);
    config.distanceKm = cfg.distance_km;
    config.maxAgeH = cfg.max_age_h;
    config.intervalMin = cfg.interval_min;
    import_.start(config, [this](std::span<const net::NearbySonde> sondes) { onNearby(sondes); },
                  [this]() -> std::optional<std::pair<double, double>> {
                      const auto position = hub_.receiverPosition(uptimeMs());
                      if (!position) return {};
                      return std::pair{position->latitudeDeg, position->longitudeDeg};
                  });
    importRunning_ = true;
    ESP_LOGI(kTag, "import: SondeHub, sondes within %d km heard in the last %d h, every %d min", cfg.distance_km,
             cfg.max_age_h, cfg.interval_min);
}

// Import task.
void App::onNearby(std::span<const net::NearbySonde> sondes) {
    const auto now = static_cast<std::uint32_t>(uptimeMs());
    bool changed = false;
    std::size_t usable = 0;
    {
        const std::lock_guard lock(bookMutex_);
        for (const net::NearbySonde &s : sondes) {
            if (!decodable_[static_cast<std::size_t>(s.type)]) continue;
            ++usable;
            changed = book_.note(s.frequencyHz, s.type, s.serial.view(), now) || changed;
        }
        if (changed) pushChannels();
    }
    ESP_LOGI(kTag, "import: %u sonde(s) nearby, %u this build can decode%s", static_cast<unsigned>(sondes.size()),
             static_cast<unsigned>(usable), changed ? ", channel list updated" : "");
    if (changed) requestState();
}

// Event task: a frame on an imported channel keeps that channel in the list.
void App::noteFrame(const Event &event) {
    if (event.frequencyHz == 0 || event.key.empty()) return;
    const std::lock_guard lock(bookMutex_);
    if (event.channel < 0 || static_cast<std::size_t>(event.channel) < book_.storedCount()) return;
    if (!book_.note(event.frequencyHz, event.channelType, event.key.view(), static_cast<std::uint32_t>(uptimeMs()))) return;
    pushChannels();
    ESP_LOGI(kTag, "import: %s heard on %.3f MHz (%s)", event.key.c_str(),
             static_cast<double>(event.frequencyHz) / 1e6, apiTypeName(event.channelType).data());
    requestState();
}

// The orbit data is wanted while an RS92 is listened for: on the list or in the sweep.
void App::updateFeeds() {
    bool rs92 = false;
    const ReceiverState now = hub_.receiverState();
    {
        const std::lock_guard lock(settingsMutex_);
        if (settings_.scan.rs92_orbits && networkStarted_ && receiver_) {
            rs92 = now.tuning == Tuning::Manual && now.type == SondeType::Rs92;  // on any frequency
            if (settings_.scan.mode == config::ScanMode::Sweep) {
                const auto &types = settings_.scan.sweep.types;
                rs92 = rs92 || std::find(types.begin(), types.end(), config::SondeKind::Rs92) != types.end();
            } else {
                const std::lock_guard book(bookMutex_);
                for (const Channel &ch : book_.list()) rs92 = rs92 || (ch.active && ch.type == SondeType::Rs92);
            }
        }
    }
    orbits_.want(rs92);
    if (hub_.setFeeds(feeds_.status(), board_.ui->sd_cs != kNoPin, orbits_.status())) requestState();
}

// A server is asked only while somebody looks at a page, and about a sonde that is being heard.
void App::updatePrediction() {
    config::Prediction settings;
    {
        const std::lock_guard lock(settingsMutex_);
        settings = settings_.prediction;
    }
    StateHub::Flying flying;
    if (networkStarted_ && http_ && http_->watched()) flying = hub_.flying(static_cast<std::uint32_t>(uptimeMs()));
    if (flying.flight) flying.flight->utc = std::time(nullptr);
    predictor_.want(settings, flying.serial, flying.flight);
    auto status = predictor_.status();
    if (status->version == predictionShown_) return;
    predictionShown_ = status->version;
    hub_.setPrediction(std::move(status));
    requestState();
}

void App::findingEverySecond(std::uint32_t nowMs) {
    if (nowMs - lastExpiryMs_ >= kExpiryCheckMs) {
        lastExpiryMs_ = nowMs;
        std::uint32_t maxAgeMs = 0;
        {
            // Two fetches at least, or a long interval would empty the list between them.
            const std::lock_guard lock(settingsMutex_);
            maxAgeMs = std::max(ChannelBook::kExpiryMs,
                                static_cast<std::uint32_t>(settings_.scan.import.interval_min) * 2U * 60000U);
        }
        const std::lock_guard lock(bookMutex_);
        if (book_.expire(nowMs, maxAgeMs)) {
            pushChannels();
            ESP_LOGI(kTag, "import: channel(s) not seen for a while dropped, %u left", static_cast<unsigned>(book_.foundCount()));
            requestState();
        }
    }
    bool running = false;
    {
        const std::lock_guard lock(settingsMutex_);
        running = importRunning_;
    }
    if (!running) return;
    const net::NearbyImportStatus status = import_.status();
    if (status.result == importShown_.result && status.lastTryMs == importShown_.lastTryMs &&
        status.count == importShown_.count) {
        return;
    }
    if (status.result != net::NearbyImportStatus::Result::Ok && status.result != importShown_.result) {
        ESP_LOGW(kTag, "import: %s (HTTP %d)", importResultName(status.result).data(), status.httpStatus);
    }
    importShown_ = status;
    hub_.setImport(importResultName(status.result), status.count, status.lastTryMs);
    requestState();
}

}  // namespace cuf::app
