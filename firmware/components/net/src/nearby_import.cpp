// SPDX-License-Identifier: GPL-3.0-or-later
// SondeHub import, the ESP-IDF side: one low-priority task that asks ImportSchedule when to
// fetch, does the HTTPS request with esp_http_client and streams the body into
// SondehubParser. All decisions (when, what URL, which sondes are kept) are in
// nearby_core.cpp. The request follows rdz_ttgo_sonde's ShFreqImport::shImportSendRequest()
// (Hansi Reiser DL9RDZ and contributors, GPL-2.0-or-later), over TLS instead of plain HTTP.
//
// Privacy: the URL carries the station position rounded to 0.01 degrees, the distance and
// the maximum age; the headers carry "CUFSonde/<version>". Nothing else is sent, redirects
// are not followed.
//
// Memory: the task that waits has a small stack. A fetch runs on one of 8 kB, because of the TLS
// handshake (ESP-IDF's own https_request example and its MQTT task do the same within 8192 and
// 6144 bytes); it is taken once no other download is open. The 512-byte body buffer and the
// 24-sonde table (1.2 kB) are on the heap, not on the stack. The lowest free stack is logged
// after every fetch. Everything is given back when the request ends.
#include <limits>
#include <array>
#include <cstdio>
#include <mutex>
#include <new>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cuf/net.hpp"
#include "cuf/net_errand.hpp"
#include "cuf/net_nearby.hpp"

namespace cuf::net {

namespace {

constexpr char kTag[] = "nearby";
constexpr std::uint32_t kTaskStackBytes = 3072;
constexpr std::uint32_t kFetchStackBytes = 8192;
constexpr UBaseType_t kTaskPriority = tskIDLE_PRIORITY + 1;  // the handshake must not disturb the receiver
constexpr int kTimeoutMs = 10'000;                           // connect and each read
constexpr std::uint32_t kTotalLimitMs = 60'000;              // a body that only trickles in
constexpr std::uint32_t kPollMs = 1000;

std::uint32_t now_ms() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }

using Result = NearbyImportStatus::Result;

struct Outcome {
    Result result = Result::HttpError;
    int http_status = 0;
};

}  // namespace

struct NearbyImport::Impl {
    // Lock order: sink_mutex before mutex.
    std::mutex sink_mutex;  // held while the sink runs and while it is replaced
    mutable std::mutex mutex;
    NearbyImportConfig config;
    PositionSource position;
    Sink sink;
    ImportSchedule schedule;
    NearbyImportStatus status;
    std::uint32_t generation = 0;  // start() and stop() count up; an older fetch is dropped
    bool configured = false;
    bool enabled = false;
    bool task_alive = false;
    TaskHandle_t task = nullptr;
    std::array<char, 512> chunk{};  // used by the task only

    bool current(std::uint32_t gen) {
        const std::lock_guard lock(mutex);
        return enabled && generation == gen;
    }

    Outcome fetch(const NearbyImportConfig& config_now, std::uint32_t gen, NearestSet& nearest) {
        Outcome out;
        char url[128];
        if (nearby_url(config_now, url) == 0) {
            out.result = Result::NoPosition;
            return out;
        }
        char agent[48];
        std::snprintf(agent, sizeof agent, "CUFSonde/%s", esp_app_get_description()->version);

        esp_http_client_config_t cfg = {};
        cfg.url = url;
        cfg.method = HTTP_METHOD_GET;
        cfg.user_agent = agent;
        cfg.timeout_ms = kTimeoutMs;
        cfg.disable_auto_redirect = true;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.keep_alive_enable = false;
        const esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (!client) return out;
        esp_http_client_set_header(client, "Accept", "application/json");

        const std::uint32_t started = now_ms();
        const esp_err_t err = esp_http_client_open(client, 0);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "no connection: %s", esp_err_to_name(err));
            esp_http_client_cleanup(client);
            return out;
        }
        const std::int64_t length = esp_http_client_fetch_headers(client);
        out.http_status = esp_http_client_get_status_code(client);
        if (length < 0 || out.http_status != 200) {
            ESP_LOGW(kTag, "HTTP status %d", out.http_status);
        } else if (length > static_cast<std::int64_t>(kNearbyBodyLimit)) {
            ESP_LOGW(kTag, "answer of %lld bytes refused", static_cast<long long>(length));
            out.result = Result::ParseError;
        } else {
            SondehubParser parser([&nearest](const NearbySonde& sonde) { nearest.add(sonde); });
            std::size_t total = 0;
            bool complete = true;
            for (;;) {
                const int n = esp_http_client_read(client, chunk.data(), static_cast<int>(chunk.size()));
                if (n <= 0) break;  // end of the body, time-out or error: the parser knows which
                total += static_cast<std::size_t>(n);
                if (total > kNearbyBodyLimit || now_ms() - started > kTotalLimitMs || !current(gen)) {
                    complete = false;
                    break;
                }
                parser.feed(std::string_view(chunk.data(), static_cast<std::size_t>(n)));
            }
            const bool ok = complete && parser.finish();
            out.result = ok ? Result::Ok : Result::ParseError;
            ESP_LOGI(kTag, "%u bytes, %u usable sondes%s", static_cast<unsigned>(total),
                     static_cast<unsigned>(parser.count()), ok ? "" : ", answer incomplete");
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return out;
    }

    // One round of the task loop. False: the task has to end.
    bool round() {
        const bool up = cuf::net::status().link == LinkState::Up;
        NearbyImportConfig config_now;
        std::uint32_t gen = 0;
        {
            const std::lock_guard lock(mutex);
            if (!enabled) {
                task_alive = false;
                task = nullptr;
                return false;
            }
            const std::uint32_t now = now_ms();
            schedule.link(up, now);
            config_now = config;
            if (position) {
                const auto where = position();
                const auto unknown = std::numeric_limits<double>::quiet_NaN();
                config_now.lat = where ? where->first : unknown;
                config_now.lon = where ? where->second : unknown;
            }
            const bool hasPosition = nearby_position_valid(config_now);
            if (up && hasPosition && status.result == Result::NoPosition) schedule.request_now();
            const ImportSchedule::Step step = schedule.poll(hasPosition, now);
            if (step == ImportSchedule::Step::Idle) return true;
            status.lastTryMs = now;
            if (step != ImportSchedule::Step::Fetch) {
                status.result = step == ImportSchedule::Step::NoNetwork ? Result::NoNetwork : Result::NoPosition;
                status.httpStatus = 0;
                return true;
            }
            gen = generation;
        }
        const std::lock_guard turn(download_turn());
        const bool ran = run_errand("cuf_fetch", kFetchStackBytes, [&] { fetch_and_deliver(config_now, gen); });
        if (!ran) {
            ESP_LOGE(kTag, "no memory for a fetch");
            const std::lock_guard lock(mutex);
            if (enabled && generation == gen) {
                status.result = Result::HttpError;
                status.httpStatus = 0;
                schedule.done(false, now_ms());
            }
        }
        return true;
    }

    // On the large stack.
    void fetch_and_deliver(const NearbyImportConfig &config_now, std::uint32_t gen) {
        Outcome outcome;
        NearestSet* nearest = new (std::nothrow) NearestSet(config_now.lat, config_now.lon);
        if (nearest) {
            outcome = fetch(config_now, gen, *nearest);
        } else {
            ESP_LOGE(kTag, "no memory");
        }
        const bool ok = outcome.result == Result::Ok;
        const std::span<const NearbySonde> sondes = (ok && nearest) ? nearest->sorted() : std::span<const NearbySonde>{};
        {
            // The sink runs without `mutex`, so it may call status() and fetchNow().
            const std::lock_guard sink_lock(sink_mutex);
            bool deliver = false;
            {
                const std::lock_guard lock(mutex);
                if (enabled && generation == gen) {
                    status.result = outcome.result;
                    status.httpStatus = outcome.http_status;
                    if (ok) status.count = static_cast<std::uint32_t>(sondes.size());
                    schedule.done(ok, now_ms());
                    deliver = ok;
                }
            }
            if (deliver && sink) sink(sondes);
        }
        delete nearest;
        ESP_LOGI(kTag, "fetch %s (HTTP %d), task stack low mark %u bytes free", ok ? "ok" : "failed",
                 outcome.http_status, static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    }

    static void entry(void* arg) {
        // The task keeps the state alive, whatever happens to the NearbyImport object.
        auto* holder = static_cast<std::shared_ptr<Impl>*>(arg);
        while ((*holder)->round()) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kPollMs));
        delete holder;
        vTaskDelete(nullptr);
    }
};

NearbyImport::NearbyImport() : impl_(new (std::nothrow) Impl) {}

NearbyImport::~NearbyImport() { stop(); }

void NearbyImport::start(const NearbyImportConfig& config, Sink sink, PositionSource position) {
    if (!impl_) return;
    Impl& s = *impl_;
    const std::lock_guard sink_lock(s.sink_mutex);
    const std::lock_guard lock(s.mutex);
    const bool changed = !s.enabled || !s.configured || !nearby_same_query(s.config, config);
    s.config = config;
    s.position = std::move(position);
    s.sink = std::move(sink);
    s.schedule.configure(config.intervalMin, changed, now_ms());
    s.configured = true;
    s.enabled = true;
    if (changed) ++s.generation;
    if (s.task_alive) {
        xTaskNotifyGive(s.task);
        return;
    }
    auto* holder = new (std::nothrow) std::shared_ptr<Impl>(impl_);
    if (!holder || xTaskCreate(&Impl::entry, "cuf_nearby", kTaskStackBytes, holder, kTaskPriority, &s.task) != pdPASS) {
        ESP_LOGE(kTag, "no memory for the import task");
        delete holder;
        s.task = nullptr;
        s.enabled = false;
        return;
    }
    s.task_alive = true;
}

void NearbyImport::stop() {
    if (!impl_) return;
    Impl& s = *impl_;
    const std::lock_guard sink_lock(s.sink_mutex);
    const std::lock_guard lock(s.mutex);
    if (!s.enabled) return;
    s.enabled = false;
    ++s.generation;
    s.sink = nullptr;
    s.position = nullptr;
    if (s.task_alive) xTaskNotifyGive(s.task);
}

void NearbyImport::fetchNow() {
    if (!impl_) return;
    Impl& s = *impl_;
    const std::lock_guard lock(s.mutex);
    if (!s.enabled) return;
    s.schedule.request_now();
    if (s.task_alive) xTaskNotifyGive(s.task);
}

NearbyImportStatus NearbyImport::status() const {
    if (!impl_) return {};
    const std::lock_guard lock(impl_->mutex);
    return impl_->status;
}

}  // namespace cuf::net
