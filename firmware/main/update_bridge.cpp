// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.hpp"

#include "esp_log.h"
#include "esp_system.h"

#include "cuf/local_update.hpp"
#include "cuf/ota.hpp"

namespace cuf::app {

namespace {
constexpr char kTag[] = "cuf.events";
constexpr std::uint64_t kTrialMs = 60 * 1000;           // an updated image must run this long
constexpr std::uint64_t kTrialLimitMs = 5 * 60 * 1000;  // and be reachable by then
ota::Settings updateSettings(const config::Update& config) {
    return {config.channel == config::UpdateChannel::Prod ? ota::Channel::Prod : ota::Channel::Dev,
            config.automatic, static_cast<unsigned>(config.interval_days)};
}
}  // namespace

void App::startUpdater() {
    ota::start({
        .busy = [](void* context) {
            auto* app = static_cast<App*>(context);
            const auto heard = app->lastUpdateFrameMs_.load(std::memory_order_relaxed);
            return app->hub_.receiverState().tuning == Tuning::AutoLock ||
                   (heard && static_cast<std::uint32_t>(uptimeMs() - heard) < 30'000);
        },
        .online = [](void*) { return net::status().link == net::LinkState::Up; },
        .settings = [](void* context) {
            auto* app = static_cast<App*>(context);
            const std::lock_guard lock(app->settingsMutex_);
            return updateSettings(app->settings_.update);
        },
        .mount_pages = &App::mountPages,
        .serve_pages = [](void* context, bool serve) {
            auto* app = static_cast<App*>(context);
            if (!app->http_) return false;
            if (serve) {
                if (app->http_->start() == ESP_OK) return true;
                app->updateHttpNeedsStart_.store(true);
                return false;
            }
            // Static requests must close their files before the filesystem is unmounted.
            app->http_->stop();
            return true;
        },
        .context = this,
    });
    hub_.setUpdateStatus(ota::status());
}

void App::updateUpdater(std::uint64_t nowMs) {
    checkTrial(nowMs);
    if (!booted_.load()) return;
    if (updateHttpNeedsStart_.load() && http_ && http_->start() == ESP_OK) {
        updateHttpNeedsStart_.store(false);
    }
    ota::Settings settings;
    {
        const std::lock_guard lock(settingsMutex_);
        settings = updateSettings(settings_.update);
    }
    if (ota::poll(settings, nowMs, trial_)) {
        if (networkStarted_) net::net_stop();
        esp_restart();
    }
    auto status = ota::status();
    // Age changes do not need a full state event every second.
    if (status.checkedAge) *status.checkedAge = *status.checkedAge / 30 * 30;
    if (status.nextCheck) *status.nextCheck = (*status.nextCheck + 29) / 30 * 30;
    if (hub_.setUpdateStatus(status)) requestState();
}

http::Result App::updateCommand(http::ControlKind command) {
    ota::Channel channel;
    {
        const std::lock_guard lock(settingsMutex_);
        channel = updateSettings(settings_.update).channel;
    }
    const auto request = command == http::ControlKind::UpdateCheck ? ota::Command::Check : ota::Command::Install;
    switch (ota::request(request, channel)) {
        case ota::Reply::Accepted: return {};
        case ota::Reply::Unsupported:
            return {http::ResultCode::NotSupported, "This build cannot update itself.", {}};
        case ota::Reply::Busy:
            return {http::ResultCode::Busy, "An update is already in progress. Try again later.", {}};
        case ota::Reply::NoRelease:
            return {http::ResultCode::Invalid, "Check for an update before installing.", {}};
    }
    return {};
}

// First start of an updated firmware. It is kept once it has run a minute and can be reached
// over Wi-Fi, which is what the next update needs. Otherwise a restart brings the previous
// firmware back (the bootloader does that for any restart before the confirmation).
void App::checkTrial(std::uint64_t nowMs) {
    if (!trial_ || nowMs < kTrialMs) return;
    const net::Status status = net::status();
    // Until booted_ is set the other members belong to the start-up; one that hangs counts too.
    if (booted_.load() && networkStarted_ && http_ && http_->running() && (status.link == net::LinkState::Up || status.ap_active)) {
        if (!ota::confirm_image()) return;  // tried again in a second
        trial_ = false;
        ESP_LOGW(kTag, "updated firmware confirmed");
        hub_.endTrial();
        requestState();
    } else if (nowMs >= kTrialLimitMs) {
        ESP_LOGE(kTag, "updated firmware has no network: back to the previous one");
        if (networkStarted_) net::net_stop();
        esp_restart();
    }
}

}  // namespace cuf::app
