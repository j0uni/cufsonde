// SPDX-License-Identifier: GPL-3.0-or-later
// Memory while a file is loaded (some seconds): about 21 kB for unpacking, 9 kB for the TLS
// connection, 6 kB of stack and 7 kB for the table, which stays and is brought up to date in
// place. Loading ends before the rest of the firmware runs short.
#include "cuf/orbits.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <new>
#include <span>
#include <string_view>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cuf/gps/eph_source.hpp"
#include "cuf/gunzip.hpp"
#include "cuf/net.hpp"

namespace cuf {

namespace {

constexpr char kTag[] = "cuf.orbits";
constexpr char kUrl[] = "https://noaa-cors-pds.s3.amazonaws.com/rinex/$Y/$D/brdc$D0.$yn.gz";
constexpr std::uint32_t kRefreshMs = 2 * 3600 * 1000;  // new orbits are sent every two hours
constexpr std::uint32_t kRetryMs = 3 * 60 * 1000;
constexpr std::uint32_t kLimitMs = 90000;       // for one file
constexpr std::size_t kLimitBytes = 400000;     // a day packed is about 70 kB
constexpr std::int64_t kClockSet = 1600000000;
constexpr std::int64_t kGpsStart = 315964800;  // GPS time runs ahead of UTC by some seconds, no matter here
constexpr std::int64_t kDay = 86400;
constexpr std::size_t kRangeBytes = 2048;       // asked for at a time; half when memory is short
constexpr std::size_t kRangeRoom = 9 * 1024;    // free before a range is asked for
constexpr int kConnections = 3;                 // for one file
constexpr std::size_t kConnectBytes = 28 * 1024;  // free before the TLS handshake is tried
constexpr std::size_t kKeepBytes = 8 * 1024;      // always left for the rest of the firmware
constexpr int kEnough = 28;                     // of 31 or 32 satellites

std::uint32_t nowMs() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }

int count(const gps::EphemerisTable &table) {
    return static_cast<int>(std::count_if(table.eph.begin() + 1, table.eph.begin() + 33, [](const auto &e) { return e.prn != 0; }));
}

// The bytes of one file, asked for in small ranges over one connection. A server packs a whole
// answer into TLS records of up to 16 kB, and each has to fit in memory at once.
class Download {
public:
    explicit Download(const char *url) {
        std::snprintf(agent_.data(), agent_.size(), "CUFSonde/%s", esp_app_get_description()->version);
        esp_http_client_config_t cfg = {};
        cfg.url = url;
        cfg.user_agent = agent_.data();
        cfg.timeout_ms = 10000;
        cfg.disable_auto_redirect = true;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        client_ = esp_http_client_init(&cfg);
    }
    ~Download() {
        if (client_ == nullptr) return;
        esp_http_client_close(client_);
        esp_http_client_cleanup(client_);
    }
    Download(const Download &) = delete;
    Download &operator=(const Download &) = delete;

    // The number of bytes put into `out`; 0 at the end, after kLimitMs and when it failed.
    std::size_t read(std::span<std::uint8_t> out) {
        while (client_ != nullptr && at_ < kLimitBytes && nowMs() - started_ < kLimitMs) {
            if (left_ == 0 && !ask()) return 0;
            const int n = esp_http_client_read(client_, reinterpret_cast<char *>(out.data()), static_cast<int>(std::min(out.size(), left_)));
            if (n > 0) {
                left_ -= static_cast<std::size_t>(n);
                at_ += static_cast<std::size_t>(n);
                return static_cast<std::size_t>(n);
            }
            hangUp();
        }
        return 0;
    }
    std::size_t total() const { return at_; }
    int httpStatus() const { return http_; }
    bool shortOfMemory() const { return short_; }

private:
    void hangUp() {
        esp_http_client_close(client_);
        connected_ = false;
        left_ = 0;
    }

    // Asks for the next range. The connection is made again when the server has ended it.
    bool ask() {
        const std::size_t room = heap_caps_get_free_size(MALLOC_CAP_DEFAULT);
        if (room < kRangeRoom) {
            short_ = true;
            return false;
        }
        const std::size_t size = room < kRangeRoom + 2 * kRangeBytes ? kRangeBytes / 2 : kRangeBytes;
        std::array<char, 40> range;
        std::snprintf(range.data(), range.size(), "bytes=%u-%u", static_cast<unsigned>(at_), static_cast<unsigned>(at_ + size - 1));
        esp_http_client_set_header(client_, "Range", range.data());
        for (;;) {
            if (!connected_) {
                if (connections_++ == kConnections) return false;
                if (heap_caps_get_free_size(MALLOC_CAP_DEFAULT) < kConnectBytes) {
                    short_ = true;
                    return false;
                }
            }
            if (const esp_err_t err = esp_http_client_open(client_, 0); err != ESP_OK) {
                ESP_LOGW(kTag, "no connection: %s", esp_err_to_name(err));
            } else if (const std::int64_t length = esp_http_client_fetch_headers(client_); length >= 0) {
                connected_ = true;
                http_ = esp_http_client_get_status_code(client_);
                if (http_ != 206 || length == 0 || length > static_cast<std::int64_t>(size)) return false;
                left_ = static_cast<std::size_t>(length);
                return true;
            }
            hangUp();
        }
    }

    std::array<char, 48> agent_;
    esp_http_client_handle_t client_ = nullptr;
    const std::uint32_t started_ = nowMs();
    std::size_t at_ = 0, left_ = 0;  // bytes read; bytes to come of the range asked for
    int connections_ = 0, http_ = 0;
    bool connected_ = false, short_ = false;
};

enum class Outcome { Ok, Failed, NoMemory };

// Puts the latest orbits of that day's file into `table`. What came before a failure stays: it
// is from the right server and newer than what it replaced.
Outcome fetchDay(std::int64_t utcSeconds, gps::EphemerisTable &table, std::mutex &mutex) {
    const auto clock = static_cast<std::time_t>(utcSeconds);
    std::tm day{};
    gmtime_r(&clock, &day);
    std::array<char, 128> url;
    gps::eph_format_path(url.data(), url.size(), kUrl, day.tm_year + 1900, day.tm_yday + 1, day.tm_year % 100);

    gps::RinexStream records([&](const gps::EPHEM_t &e) {
        const std::lock_guard lock(mutex);
        gps::keep_latest(table, e);
    });
    const std::lock_guard turn(net::download_turn());
    Download file(url.data());
    const GunzipResult result = gunzip([&](std::span<std::uint8_t> out) { return file.read(out); },
                                       [&](std::string_view text) {
                                           records.feed(text);
                                           return true;
                                       },
                                       [](std::size_t size) { return heap_caps_get_free_size(MALLOC_CAP_DEFAULT) >= size + kKeepBytes; });
    records.finish();
    const Outcome outcome = result == GunzipResult::Ok && records.headerSeen()                      ? Outcome::Ok
                            : file.shortOfMemory() || result == GunzipResult::NoMemory ? Outcome::NoMemory
                                                                                       : Outcome::Failed;
    ESP_LOGI(kTag, "day %d: %u bytes, HTTP status %d, %s", day.tm_yday + 1, static_cast<unsigned>(file.total()), file.httpStatus(),
             outcome == Outcome::Ok ? "ok" : outcome == Outcome::NoMemory ? "not enough free memory" : "not complete");
    return outcome;
}

}  // namespace

void Orbits::want(bool wanted) {
    const std::lock_guard lock(mutex_);
    if (wanted == wanted_) return;
    wanted_ = wanted;
    if (!wanted) {
        status_.state = OrbitState::Off;
        return;
    }
    status_.state = OrbitState::Waiting;
    if (running_) return;
    running_ = xTaskCreate(&Orbits::entry, "cuf_orbits", 6144, this, tskIDLE_PRIORITY + 1, nullptr) == pdPASS;
    if (!running_) {
        ESP_LOGE(kTag, "no memory for the task");
        wanted_ = false;  // the next call tries again
        status_.state = OrbitState::Failed;
    }
}

OrbitStatus Orbits::status() const {
    const std::lock_guard lock(mutex_);
    return status_;
}

const gps::EphemerisTable *Orbits::table() const {
    const std::lock_guard lock(mutex_);
    return loaded_ ? table_.get() : nullptr;
}

void Orbits::entry(void *self) {
    static_cast<Orbits *>(self)->loop();
    vTaskDelete(nullptr);
}

void Orbits::loop() {
    bool tried = false, ok = false;
    std::uint32_t triedMs = 0;
    for (;; vTaskDelay(pdMS_TO_TICKS(1000))) {
        const std::uint32_t now = nowMs();
        {
            const std::lock_guard lock(mutex_);
            if (!wanted_) {
                running_ = false;
                return;
            }
        }
        if (tried && now - triedMs < (ok ? kRefreshMs : kRetryMs)) continue;
        if (net::status().link != net::LinkState::Up || std::time(nullptr) < kClockSet) continue;
        ok = download();
        tried = true;
        triedMs = nowMs();
        ESP_LOGI(kTag, "task stack low mark %u bytes free", static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    }
}

bool Orbits::download() {
    if (!table_) {
        auto *table = new (std::nothrow) gps::EphemerisTable{};
        const std::lock_guard lock(mutex_);
        table_.reset(table);
    }
    bool complete = false;
    if (table_) {
        const std::int64_t today = std::time(nullptr);
        const Outcome outcome = fetchDay(today, *table_, tableMutex_);
        complete = outcome == Outcome::Ok;
        // In the first hours of a day its file does not have every satellite yet, or is not there.
        if (outcome != Outcome::NoMemory && (!complete || count(*table_) < kEnough)) {
            if (fetchDay(today - kDay, *table_, tableMutex_) == Outcome::Ok) complete = true;
        }
        if (complete) {  // a satellite out of service gets no new orbits
            const std::lock_guard lock(tableMutex_);
            gps::drop_older(*table_, static_cast<double>(today - kGpsStart - kDay));
        }
    }
    const int satellites = table_ ? count(*table_) : 0;
    const bool ok = complete && satellites >= 4;
    if (ok) ESP_LOGI(kTag, "orbits of %d satellites", satellites);
    else ESP_LOGW(kTag, "no orbits; RS92 sondes stay without a position");
    const std::lock_guard lock(mutex_);
    if (wanted_) status_.state = ok ? OrbitState::Ok : OrbitState::Failed;
    if (ok) {
        status_.satellites = satellites;
        status_.loadedMs = nowMs();
        loaded_ = true;
    }
    return ok;
}

}  // namespace cuf
