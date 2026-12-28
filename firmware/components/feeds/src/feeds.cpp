// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/feeds.hpp"

#include <array>
#include <cmath>
#include <ctime>
#include <mutex>
#include <new>
#include <type_traits>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "cuf/feed_text.hpp"

#include "app_server.hpp"
#include "chasemapper.hpp"
#include "sd_log.hpp"

namespace cuf {

namespace {

constexpr char kTag[] = "cuf.feeds";
constexpr std::uint32_t kIdleMs = 3000;      // the app gets a line at least this often
constexpr std::uint32_t kForgetMs = 60000;   // it is told of a silent sonde for this long
constexpr std::uint32_t kOwnMs = 10000;      // the receiver's way: a point every ten seconds
constexpr double kOwnStepDeg = 0.0001;       // if it has moved about 10 m
constexpr std::time_t kClockSet = 1600000000;

std::uint32_t nowMs() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }

}  // namespace

struct Feeds::Impl {
    static_assert(std::is_trivially_copyable_v<FeedFrame>, "queue items are copied byte by byte");

    FeedConfig config;
    PositionSink positionSink;
    QueueHandle_t queue = nullptr;
    AppServer app;
    ChaseSender chase;
    SdLog *sd = nullptr;

    mutable std::mutex mutex;  // status, own
    OutputStatus status;
    struct Own {
        bool known = false;
        double lat = 0, lon = 0;
    } own;

    // The task's own.
    FeedFrame frame{};
    bool heard = false;
    std::uint32_t heardMs = 0;
    std::uint32_t saidMs = 0;
    Own logged;
    std::uint32_t loggedMs = 0;
    bool appFailed = false;
    std::array<char, 1024> text{};

    std::string_view made(std::size_t length) const { return {text.data(), length}; }
    PacketFields fields(RxResult result) const { return {frame.fix, frame.meta, result, frame.launchsite.view(), {}}; }

    void deliver() {
        const std::uint32_t now = nowMs();
        heard = true;
        heardMs = saidMs = now;
        if (config.app) app.send(made(encodeAppLine(text, fields(frame.result), false)), now);
        if (frame.result == RxResult::Ok) chase.send(made(encodeChasemapper(text, frame.fix, frame.meta.frequencyHz)), now);
        if (config.sd) sd->frame(logFolder(frame.fix), logName(frame.fix), made(encodeCsvRow(text, frame.fix, frame.result)), now);
    }

    void idle(std::uint32_t now) {
        if (!config.app || now - saidMs < kIdleMs) return;
        saidMs = now;
        const bool recent = heard && now - heardMs < kForgetMs;
        app.send(made(recent ? encodeAppLine(text, fields(RxResult::Timeout), true) : encodeAppIdle(text)), now);
    }

    void logOwn(std::uint32_t now) {
        const std::time_t clock = std::time(nullptr);
        if (!sd || sd->state() != SdFeed::Ok || clock < kClockSet || (logged.known && now - loggedMs < kOwnMs)) return;
        Own here;
        {
            const std::lock_guard lock(mutex);
            here = own;
        }
        const bool moved = !logged.known || std::fabs(here.lat - logged.lat) > kOwnStepDeg || std::fabs(here.lon - logged.lon) > kOwnStepDeg;
        if (!here.known || !moved) return;
        logged = here;
        loggedMs = now;
        sd->own(made(encodeOwnCsvRow(text, clock, here.lat, here.lon)));
    }

    void report() {
        OutputStatus now;
        if (config.app) now.app = appFailed ? AppFeed::Failed : app.connected() ? AppFeed::Connected : AppFeed::Waiting;
        if (!config.chaseHost.empty()) now.chasemapper = chase.failed() ? ChaseFeed::NoHost : ChaseFeed::On;
        if (sd) sd->report(now);
        const std::lock_guard lock(mutex);
        status = now;
    }

    void loop() {
        if (config.app) appFailed = !app.start(config.hostName);
        if (!config.chaseHost.empty()) chase.start(config.chaseHost, config.chasePort);
        for (;;) {
            if (xQueueReceive(queue, &frame, pdMS_TO_TICKS(100)) == pdTRUE) deliver();
            const std::uint32_t now = nowMs();
            app.poll(positionSink);
            idle(now);
            if (sd) sd->poll(now);
            logOwn(now);
            report();
        }
    }

    static void entry(void *self) { static_cast<Impl *>(self)->loop(); }
};

bool Feeds::start(const FeedConfig &config, PositionSink positionSink) {
    if (impl_ || sd_) return true;
    if (config.sdPins.present()) {
        sd_ = new (std::nothrow) SdLog;
        if (!sd_) return false;
        sd_->start(config.sdPins, config.sd);
    }
    // With only file browsing enabled, mount on the first HTTP request.
    if (!config.any()) return true;
    Impl *impl = new (std::nothrow) Impl;
    if (!impl) {
        delete sd_;
        sd_ = nullptr;
        return false;
    }
    impl->config = config;
    impl->positionSink = std::move(positionSink);
    impl->config.sd = config.sd && sd_;
    if (impl->config.sd) impl->sd = sd_;
    impl->queue = xQueueCreate(4, sizeof(FeedFrame));
    if (impl->queue == nullptr || xTaskCreate(&Impl::entry, "cuf_feeds", 5120, impl, 2, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "no memory");
        if (impl->queue != nullptr) vQueueDelete(impl->queue);
        delete impl;
        delete sd_;
        sd_ = nullptr;
        return false;
    }
    impl_ = impl;
    return true;
}

void Feeds::post(const FeedFrame &frame) {
    if (impl_ == nullptr || impl_->queue == nullptr || (frame.fix.serial.empty() && frame.fix.id.empty())) return;
    xQueueSend(impl_->queue, &frame, 0);
}

void Feeds::ownPosition(double lat, double lon) {
    if (impl_ == nullptr || !impl_->config.sd) return;
    const std::lock_guard lock(impl_->mutex);
    impl_->own = {true, lat, lon};
}

OutputStatus Feeds::status() const {
    if (impl_ == nullptr) return {};
    const std::lock_guard lock(impl_->mutex);
    return impl_->status;
}

SdRead Feeds::listFiles(std::string_view path, const SdEntrySink &send, bool &more) {
    return sd_ ? sd_->list(path, send, more, nowMs()) : SdRead::Missing;
}

SdRead Feeds::downloadFile(std::string_view path, const SdDataSink &send) {
    return sd_ ? sd_->download(path, send, nowMs()) : SdRead::Missing;
}

}  // namespace cuf
