// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/predictor.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cuf/net.hpp"

namespace cuf::prediction {

namespace {

constexpr char kTag[] = "cuf.predict";
constexpr char kOpenMeteo[] = "https://api.open-meteo.com/v1/forecast";
constexpr std::uint32_t kPathMs = 60 * 1000;         // a path is asked again every minute
constexpr std::uint32_t kWindMs = 60 * 60 * 1000;    // the forecast is hourly
constexpr std::uint32_t kWindRetryMs = 5 * 60 * 1000;
constexpr double kWindDegrees = 0.3;                 // or when the sonde has drifted this far
constexpr std::uint32_t kLimitMs = 30000;
constexpr std::size_t kLimitBytes = 500000;
constexpr std::int64_t kClockSet = 1600000000;

std::uint32_t nowMs() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }

}  // namespace

void Predictor::want(const config::Prediction &settings, const std::string &serial, const std::optional<Flight> &flight) {
    using Kind = config::PredictionKind;
    const bool server = settings.kind == Kind::Tawhiri || settings.kind == Kind::OpenMeteo;
    const std::lock_guard lock(mutex_);
    // An answer of a server that is no longer chosen goes; one about a silent sonde stays.
    if (asked_ && !(asked_->settings == settings)) {
        asked_.reset();
        auto none = std::make_shared<Status>();
        none->version = status_->version + 1;
        status_ = std::move(none);
    }
    if (!server || !flight || (!flight->rising() && !flight->falling())) {
        question_.reset();
        return;
    }
    question_ = Question{settings, serial, *flight};
    if (running_ || !due(*question_)) return;
    running_ = xTaskCreate(&Predictor::entry, "cuf_predict", 7168, this, tskIDLE_PRIORITY + 1, nullptr) == pdPASS;
    if (!running_) ESP_LOGW(kTag, "no memory for the task");
}

std::shared_ptr<const Status> Predictor::status() const {
    const std::lock_guard lock(mutex_);
    return status_;
}

// Holds mutex_.
bool Predictor::due(const Question &q) const {
    if (net::status().link != net::LinkState::Up || std::time(nullptr) < kClockSet) return false;
    if (!asked_ || asked_->serial != q.serial) return true;
    const std::uint32_t since = nowMs() - status_->askedMs;
    if (q.settings.kind == config::PredictionKind::Tawhiri) return since >= kPathMs;
    if (status_->state != State::Ok) return since >= kWindRetryMs;
    return since >= kWindMs || (since >= kPathMs && (std::abs(q.flight.lat - asked_->flight.lat) > kWindDegrees ||
                                                     std::abs(q.flight.lon - asked_->flight.lon) > 2 * kWindDegrees));
}

void Predictor::entry(void *self) {
    static_cast<Predictor *>(self)->loop();
    vTaskDelete(nullptr);
}

// One question, then the task ends: its stack is needed for a few seconds a minute only.
void Predictor::loop() {
    std::optional<Question> q;
    {
        const std::lock_guard lock(mutex_);
        q = question_;
        if (!q) {
            running_ = false;
            return;
        }
        asked_ = q;
    }
    Status answer = ask(*q);
    ESP_LOGI(kTag, "%s: %s, stack low mark %u", q->serial.c_str(), answer.state == State::Ok ? "ok" : answer.error.c_str(),
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    const std::lock_guard lock(mutex_);
    running_ = false;
    if (!asked_) return;  // the settings have changed meanwhile
    answer.version = status_->version + 1;
    status_ = std::make_shared<const Status>(std::move(answer));
}

Status Predictor::ask(const Question &q) {
    const bool path = q.settings.kind == config::PredictionKind::Tawhiri;
    Status out;
    out.state = State::Failed;
    out.serial = q.serial;
    out.askedMs = nowMs();
    out.rising = q.flight.rising();
    out.error = "no answer";

    const std::string url = path ? tawhiriUrl(q.settings.url, q.flight)
                                 : openMeteoUrl(q.settings.url.empty() ? std::string_view(kOpenMeteo) : q.settings.url, q.flight.lat, q.flight.lon);
    std::array<char, 48> agent;
    std::snprintf(agent.data(), agent.size(), "CUFSonde/%s", esp_app_get_description()->version);
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.user_agent = agent.data();
    cfg.timeout_ms = 15000;
    cfg.disable_auto_redirect = true;
    cfg.buffer_size_tx = 2048;  // the question to Open-Meteo is one long line
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    const std::lock_guard turn(net::download_turn());
    const esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) return out;

    if (const esp_err_t err = esp_http_client_open(client, 0); err != ESP_OK) {
        ESP_LOGW(kTag, "no connection: %s", esp_err_to_name(err));
    } else if (esp_http_client_fetch_headers(client) >= 0 || esp_http_client_is_chunked_response(client)) {
        const int http = esp_http_client_get_status_code(client);
        if (http != 200) {
            out.error = "HTTP " + std::to_string(http);
        } else {
            PathReader paths;
            WindReader winds;
            std::array<char, 512> part;
            std::size_t total = 0;
            int n = 0;
            while (total < kLimitBytes && nowMs() - out.askedMs < kLimitMs &&
                   (n = esp_http_client_read(client, part.data(), static_cast<int>(part.size()))) > 0) {
                total += static_cast<std::size_t>(n);
                const std::string_view text(part.data(), static_cast<std::size_t>(n));
                if (path) paths.feed(text);
                else winds.feed(text);
            }
            const bool ok = path ? paths.finish() : winds.finish();
            if (ok) {
                out.state = State::Ok;
                out.error.clear();
                out.path = paths.path();
                out.seconds = path ? paths.seconds() : 0;
                out.winds = winds.winds();
                out.ground = winds.ground();
            } else {
                out.error = "bad answer";
            }
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return out;
}

}  // namespace cuf::prediction
