// SPDX-License-Identifier: GPL-3.0-or-later
#include "ota_update.hpp"
#include "ota_verify.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

namespace cuf::ota {
namespace {

constexpr char kTarget[] = CONFIG_CUF_TARGET_NAME;
#if CONFIG_CUF_OTA_NIGHTLY
#define CUF_RELEASE_CHANNEL "dev"
constexpr Channel kRunningChannel = Channel::Dev;
#else
#define CUF_RELEASE_CHANNEL "prod"
constexpr Channel kRunningChannel = Channel::Prod;
#endif
#define CUF_STRINGIFY_VALUE(x) #x
#define CUF_STRINGIFY(x) CUF_STRINGIFY_VALUE(x)
constexpr char kReleaseTag[] = "CUF-OTA2 " CONFIG_CUF_TARGET_NAME " " CUF_RELEASE_CHANNEL " "
                               CUF_STRINGIFY(CONFIG_CUF_OTA_SEQUENCE) "\n";
#if CUF_HAS_RELEASE_KEY
extern const char kPublicKey[] asm("_binary_cuf_release_key_start");
#else
const char kPublicKey[] = "";
#endif

constexpr char kBase[] = "https://github.com/j0uni/cufsonde/releases/";
constexpr char kNext[] = "next2";
constexpr char kPages[] = "pages2";
constexpr char kBad[] = "bad2";
constexpr std::uint32_t kStack = 8192;  // ESP-IDF stack sizes are in bytes.
constexpr unsigned kTlsFree = 48 * 1024;
constexpr unsigned kTlsBlock = 18 * 1024;
constexpr unsigned kPageRetryS = 15 * 60;
constexpr unsigned kTaskRetryS = 60;
constexpr unsigned kAutoRetryS = 60 * 60;  // a lost connection must not cost a whole check interval
constexpr std::size_t kHashBytes = 32;
constexpr unsigned kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

using State = UpdateStatus::State;
enum class Job { Recover, Check, Firmware, Pages };
struct Work {
    Job job;
    Channel channel;
    bool automatic = false;
    Manifest release{};
};

struct Runtime {
    std::mutex mutex;
    Callbacks cb{};
    nvs_handle_t nvs = 0;
    bool supported = false;
    bool active = false;
    bool recover = false;
    bool storage_error = false;
    bool restart = false;
    bool manual_install = false;
    bool auto_install = false;
    std::optional<Channel> manual_check;
    std::optional<Channel> retry_check;
    std::optional<Manifest> offer;
    std::optional<Manifest> pages;
    std::optional<Manifest> next;
    std::array<CheckTime, 2> checks;
    Settings settings{};
    unsigned first_s = 0;
    std::uint64_t pages_due = 0;
    std::uint64_t retry_at = 0;
    std::uint64_t uptime_s = 0;
    bool no_release = false;
    std::optional<int> progress;
    State state = State::Idle;
    Error error = Error::None;
    Work work{};
} g;

std::uint64_t utc() {
    const std::time_t now = std::time(nullptr);
    return now >= 1704067200 ? static_cast<std::uint64_t>(now) : 0;  // 2024-01-01 or later
}

CheckTime& check_time(Channel channel) { return g.checks[static_cast<std::size_t>(channel)]; }
const char* check_key(Channel channel) { return channel == Channel::Prod ? "prod_check" : "dev_check"; }

bool persist(const char* key, const Manifest* data) {
    if (!g.nvs) return false;
    const auto err = data ? nvs_set_blob(g.nvs, key, data, sizeof *data) : nvs_erase_key(g.nvs, key);
    return (err == ESP_OK && nvs_commit(g.nvs) == ESP_OK) || (!data && err == ESP_ERR_NVS_NOT_FOUND);
}

bool load(const char* key, std::optional<Manifest>& result) {
    Manifest value{};
    std::size_t size = sizeof value;
    const auto err = nvs_get_blob(g.nvs, key, &value, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) return true;
    if (err != ESP_OK || size != sizeof value) return false;
    result = value;
    return true;
}

bool same_build(const Manifest& release) {
    return release.channel == kRunningChannel && release.sequence == CONFIG_CUF_OTA_SEQUENCE &&
           std::strcmp(release.version, esp_app_get_description()->version) == 0;
}

bool digest_matches(const esp_partition_t* part, const File& file) {
    if (!part || !file.size || file.size > part->size) return false;
    Sha256 sha;
    sha.begin();
    std::uint8_t buffer[1024];
    for (std::size_t at = 0; at < file.size;) {
        const auto n = std::min<std::size_t>(sizeof buffer, file.size - at);
        if (esp_partition_read(part, at, buffer, n) != ESP_OK || !sha.update(buffer, n)) return false;
        at += n;
        if ((at & 0x7fff) == 0) vTaskDelay(1);
    }
    Digest sum{};
    return sha.finish(sum) && std::strcmp(file.sha, sum) == 0;
}

// A slot can be reused for pages. Keep the failed digests in NVS independently
// of the contents of either app slot. If the journal cannot be read, fail closed.
Error history(const File& file, bool record) {
    if (!g.nvs) return Error::Storage;
    std::size_t n = 0;
    const auto err = nvs_get_blob(g.nvs, kBad, nullptr, &n);
    if (err == ESP_ERR_NVS_NOT_FOUND) n = 0;
    else if (err != ESP_OK || n % kHashBytes != 0) return Error::Storage;

    std::array<std::uint8_t, kHashBytes> digest{};
    const auto hex = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t i = 0; i < digest.size(); ++i) {
        digest[i] = static_cast<std::uint8_t>(hex(file.sha[2 * i]) * 16 + hex(file.sha[2 * i + 1]));
    }
    const auto capacity = n + (record ? digest.size() : 0);
    if (!capacity) return Error::None;
    const std::unique_ptr<std::uint8_t[]> bad(new (std::nothrow) std::uint8_t[capacity]);
    if (!bad || (n && nvs_get_blob(g.nvs, kBad, bad.get(), &n) != ESP_OK)) return Error::Storage;
    for (std::size_t i = 0; i < n; i += digest.size()) {
        if (std::equal(digest.begin(), digest.end(), bad.get() + i)) {
            return record ? Error::None : Error::Rollback;
        }
    }
    if (!record) return Error::None;
    std::copy(digest.begin(), digest.end(), bad.get() + n);
    return nvs_set_blob(g.nvs, kBad, bad.get(), capacity) == ESP_OK &&
                   nvs_commit(g.nvs) == ESP_OK ? Error::None : Error::Storage;
}

bool tls_heap(unsigned stack = 0) {
    return heap_caps_get_free_size(kInternal) >= kTlsFree + stack &&
           heap_caps_get_largest_free_block(kInternal) >= kTlsBlock;
}

class Client {
public:
    ~Client() { close(); }

    Error open(std::string url, std::size_t& size, const auto& busy) {
        for (unsigned followed = 0; ; ++followed) {
            if (busy()) return Error::Busy;
            if (!allowed_url(url)) return Error::Redirect;
            if (!tls_heap()) return Error::Memory;
            esp_http_client_config_t config{};
            config.url = url.c_str();
            config.crt_bundle_attach = esp_crt_bundle_attach;
            config.disable_auto_redirect = true;
            config.timeout_ms = 8000;
            config.buffer_size = 1792;
            config.buffer_size_tx = 2048;
            config.user_data = this;
            config.event_handler = &Client::header;
            client_ = esp_http_client_init(&config);
            if (!client_ || esp_http_client_open(client_, 0) != ESP_OK) return Error::Network;
            const auto length = esp_http_client_fetch_headers(client_);
            if (busy()) return Error::Busy;
            const int code = esp_http_client_get_status_code(client_);
            if (code == 200 && length > 0 && length <= 4 * 1024 * 1024 &&
                !esp_http_client_is_chunked_response(client_)) {
                size = static_cast<std::size_t>(length);
                return Error::None;
            }
            if (code == 404) return Error::Missing;
            if (code != 301 && code != 302 && code != 303 && code != 307 && code != 308) return Error::Network;
            if (followed == 5 || location_.empty() || bad_location_) return Error::Redirect;
            if (location_.front() == '/' && !location_.starts_with("//")) {
                location_.insert(0, url.substr(0, url.find('/', sizeof "https://" - 1)));
            }
            url = std::move(location_);
            close();
        }
    }

    int read(std::uint8_t* out, std::size_t n) {
        return esp_http_client_read(client_, reinterpret_cast<char*>(out), static_cast<int>(n));
    }

    void close() {
        if (client_) {
            esp_http_client_cleanup(client_);
            client_ = nullptr;
        }
        location_.clear();
        bad_location_ = false;
    }

private:
    static esp_err_t header(esp_http_client_event_t* e) {
        if (e->event_id != HTTP_EVENT_ON_HEADER || strcasecmp(e->header_key, "Location") != 0) return ESP_OK;
        auto& self = *static_cast<Client*>(e->user_data);
        const std::size_t n = std::strlen(e->header_value);
        if (!self.location_.empty() || !n || n > kUrlMax) self.bad_location_ = true;
        else self.location_.assign(e->header_value, n);
        return ESP_OK;
    }

    esp_http_client_handle_t client_ = nullptr;
    std::string location_;
    bool bad_location_ = false;
};

class DevicePort final : public Port {
public:
    explicit DevicePort(const Work& work) : work_(work) {}

    bool busy() override {
        if (g.cb.busy(g.cb.context)) return true;
        if (work_.job == Job::Pages) return false;  // belongs to the confirmed image
        const Settings live = g.cb.settings(g.cb.context);
        return live.channel != work_.channel || (work_.automatic && !live.automatic);
    }

    Error open(Asset asset, std::size_t& size) override {
        constexpr const char* names[] = {"manifest.txt", "manifest.sig", "firmware.bin", "webui.bin"};
        std::string url = kBase;
        if (work_.job == Job::Pages && work_.channel == Channel::Dev) {
            // The fixed nightly release can change before this firmware is confirmed.
            url += "download/nightly-pages-";
            url += work_.release.pages.sha;
            url += "/webui.bin";
        } else {
            if (work_.job == Job::Pages) {
                url += "download/v";
                url += work_.release.version;
                url += '/';
            } else {
                url += work_.channel == Channel::Prod ? "latest/download/" : "download/nightly/";
            }
            url += kTarget;
            url += '-';
            url += names[static_cast<unsigned>(asset)];
        }
        return client_.open(std::move(url), size, [this] { return busy(); });
    }

    int read(std::uint8_t* out, std::size_t n) override { return client_.read(out, std::min<std::size_t>(n, 1024)); }
    void close() override { client_.close(); }

    bool signature(const std::uint8_t* line, std::size_t n, const std::uint8_t* sig, std::size_t s) override {
        // Read through a volatile pointer so the release script can find this tag even with LTO.
        const char* const volatile tag = kReleaseTag;
        return tag[0] == 'C' && verify_manifest_signature(kPublicKey, line, n, sig, s);
    }

    void hash_begin() override { sha_.begin(); }
    bool hash_update(const std::uint8_t* out, std::size_t n) override { return sha_.update(out, n); }
    bool hash_finish(Digest& sum) override { return sha_.finish(sum); }

    InstallError write(Asset asset, std::size_t size, const ImageReader& reader) override {
        if (asset == Asset::Firmware) {
            ImageInfo info;
            const auto result = install_image(size, reader, info, [&] {
                if (busy() || info.version != work_.release.version) return false;
                intent_ = persist(kNext, &work_.release);
                storage_error_ = !intent_;
                return intent_ && !busy();
            });
            if (result != InstallError::None && intent_) storage_error_ = !persist(kNext, nullptr);
            return result;
        }

        bool paused = false;
        PagesInfo info;
        const auto result = install_pages_file(size, reader, g.cb.mount_pages, info, [&] {
            if (busy()) return false;
            paused = g.cb.serve_pages(g.cb.context, false);
            return paused && !busy();
        });
        if (paused) g.cb.serve_pages(g.cb.context, true);
        return result;
    }

    void progress(unsigned percent) override {
        const std::lock_guard lock(g.mutex);
        g.progress = percent;
        if (percent == 100) g.state = State::Installing;
    }

    bool storage_error() const { return storage_error_; }

private:
    const Work& work_;
    Client client_;
    Sha256 sha_;
    bool intent_ = false;
    bool storage_error_ = false;
};

Error recover(const Manifest& release, std::optional<Manifest>& pages) {
    const bool running = same_build(release) && digest_matches(esp_ota_get_running_partition(), release.firmware);
    if (running) {
        if (!persist(kPages, &release)) return Error::Storage;
        pages = release;
    } else {
        const auto err = history(release.firmware, true);
        if (err != Error::None) return err;
    }
    if (!persist(kNext, nullptr)) return Error::Storage;
    return running ? Error::None : Error::Rollback;
}

Error inspect(const Manifest& release) {
    const esp_partition_t* slot = esp_ota_get_next_update_partition(nullptr);
    const auto* pages = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "storage");
    if (!slot || !pages || release.firmware.size > slot->size || release.pages.size > slot->size ||
        release.pages.size > pages->size + kPagesHeadBytes) return Error::TooLarge;
    if (release.firmware.size < kImageHeadBytes || release.pages.size <= kPagesHeadBytes ||
        (release.pages.size - kPagesHeadBytes) % kPagesBlock != 0) return Error::Manifest;
    return Error::None;
}

// Caller holds the mutex.
void retry_later(Error result, Channel channel) {
    if (!passing(result)) return;
    g.state = State::Failed;
    g.retry_check = channel;
    g.retry_at = g.uptime_s + kAutoRetryS;
}

void run_worker() {
    const Work work = [] {
        const std::lock_guard lock(g.mutex);
        return g.work;
    }();
    DevicePort port(work);
    Manifest offer{};
    std::optional<Manifest> recovered;
    Error result = Error::None;
    switch (work.job) {
        case Job::Recover:
            result = recover(work.release, recovered);
            break;
        case Job::Check:
            result = read_release(port, kTarget, work.channel, offer);
            if (result != Error::None) break;
            result = inspect(offer);
            if (result != Error::None) break;
            if (!newer(offer, kRunningChannel, CONFIG_CUF_OTA_SEQUENCE) ||
                digest_matches(esp_ota_get_running_partition(), offer.firmware)) {
                offer = {};
                break;
            }
            result = history(offer.firmware, false);
            if (result == Error::None && digest_matches(esp_ota_get_last_invalid_partition(), offer.firmware)) {
                const auto save = history(offer.firmware, true);
                result = save == Error::None ? Error::Rollback : save;
            }
            if (result == Error::None && port.busy()) result = Error::Busy;
            break;
        case Job::Firmware:
            result = download(port, Asset::Firmware, work.release.firmware);
            if (port.storage_error()) result = Error::Storage;
            break;
        case Job::Pages:
            result = download(port, Asset::Pages, work.release.pages);
            if (result == Error::None && !persist(kPages, nullptr)) result = Error::Storage;
            break;
    }
    {
        const std::lock_guard lock(g.mutex);
        g.progress.reset();
        g.error = result;
        g.state = State::Idle;
        switch (work.job) {
            case Job::Recover:
                g.recover = result == Error::Storage;
                if (g.recover) g.retry_at = g.uptime_s + kTaskRetryS;
                if (recovered) g.pages = recovered;
                break;
            case Job::Check:
                if (work.channel != g.settings.channel) {
                    g.error = Error::None;
                    break;
                }
                if (result == Error::None && offer.sequence) {
                    g.offer = offer;
                    g.auto_install = work.automatic;
                }
                g.no_release = result == Error::Missing;
                if (result == Error::Busy) {
                    if (work.automatic) g.retry_check = work.channel;
                    else g.manual_check = work.channel;
                }
                if (work.automatic) retry_later(result, work.channel);
                break;
            case Job::Firmware:
                if (result == Error::None) {
                    g.restart = true;
                    g.offer.reset();
                }
                if (result != Error::Busy) g.manual_install = g.auto_install = false;
                // A new check first: the nightly files may have changed meanwhile.
                if (work.automatic) retry_later(result, work.channel);
                break;
            case Job::Pages:
                if (result == Error::None) g.pages.reset();
                g.pages_due = g.uptime_s + (result == Error::Busy ? 1 : kPageRetryS);
                break;
        }
        g.active = false;
    }
}

void worker(void*) {
    run_worker();
    vTaskDelete(nullptr);
}

bool launch(Work work) {
    if (work.job != Job::Recover && !tls_heap(kStack)) {
        g.error = Error::Memory;
        g.state = State::Failed;
        g.retry_at = g.uptime_s + kTaskRetryS;
        return false;
    }
    g.work = work;
    g.progress.reset();
    g.active = true;
    g.state = work.job == Job::Check ? State::Checking :
              work.job == Job::Recover ? State::Installing : State::Downloading;
    g.error = Error::None;
    if (xTaskCreate(worker, "cuf_update", kStack, nullptr, 1, nullptr) == pdPASS) return true;
    g.active = false;
    g.state = State::Failed;
    g.error = Error::Memory;
    g.retry_at = g.uptime_s + kTaskRetryS;
    return false;
}

bool save_check(Channel channel, std::uint64_t epoch) {
    return g.nvs && nvs_set_u64(g.nvs, check_key(channel), epoch) == ESP_OK && nvs_commit(g.nvs) == ESP_OK;
}

void start_check(Channel channel, bool automatic, std::uint64_t now) {
    if (!launch({Job::Check, channel, automatic})) return;
    g.no_release = false;
    g.offer.reset();
    g.auto_install = false;
    g.manual_check.reset();
    g.retry_check.reset();
    auto& last = check_time(channel);
    last = {g.uptime_s, now};
    if (now && !save_check(channel, now)) g.storage_error = true;
}

}  // namespace

void start(Callbacks callbacks) {
    const std::lock_guard lock(g.mutex);
    g.cb = callbacks;
    g.supported = kPublicKey[0] != '\0';
    if (!g.supported) return;
    g.first_s = 300 + esp_random() % 601;
    g.storage_error = nvs_open("cuf_update", NVS_READWRITE, &g.nvs) != ESP_OK;
    if (g.storage_error) return;
    g.storage_error = !load(kNext, g.next) || !load(kPages, g.pages);
    if (g.pages && !same_build(*g.pages)) g.pages.reset();
    g.recover = g.next.has_value();
    for (const auto channel : {Channel::Prod, Channel::Dev}) {
        nvs_get_u64(g.nvs, check_key(channel), &check_time(channel).utc_s);
    }
}

Reply request(Command command, Channel channel) {
    const std::lock_guard lock(g.mutex);
    if (!g.supported) return Reply::Unsupported;
    if (g.active || g.restart || g.recover || g.manual_install || g.manual_check == channel) return Reply::Busy;
    if (command == Command::Install) {
        if (!g.offer || g.offer->channel != channel) return Reply::NoRelease;
        g.manual_install = true;
    } else {
        g.manual_check = channel;
    }
    g.retry_at = 0;
    return Reply::Accepted;
}

bool poll(Settings settings, std::uint64_t uptime_ms, bool on_trial) {
    if (!g.supported) return false;
    const bool busy = g.cb.busy(g.cb.context);
    const bool online = g.cb.online(g.cb.context);
    const auto now = utc();
    const std::lock_guard lock(g.mutex);
    if (!g.active) {
        if (g.offer && g.offer->channel != settings.channel) {
            g.offer.reset();
            g.manual_install = g.auto_install = false;
        }
        if (g.manual_check && *g.manual_check != settings.channel) g.manual_check.reset();
        if (g.retry_check && (*g.retry_check != settings.channel || !settings.automatic)) g.retry_check.reset();
        if (g.settings.channel != settings.channel) {
            g.error = Error::None;
            g.no_release = false;
        }
    }
    g.settings = settings;
    g.uptime_s = uptime_ms / 1000;
    if (!settings.automatic) g.auto_install = false;
    if (g.active) return false;
    if (g.restart) {
        g.state = busy ? State::Waiting : State::Installing;
        return !busy;
    }

    auto& last = check_time(settings.channel);
    if (now && last.uptime_s && !last.utc_s) {
        const auto elapsed = g.uptime_s - *last.uptime_s;
        if (now > elapsed) {
            last.utc_s = now - elapsed;
            if (!save_check(settings.channel, last.utc_s)) g.storage_error = true;
        }
    }
    const bool clock_ready = now || !last.utc_s || last.uptime_s;
    const bool scheduled = settings.automatic && (g.retry_check == settings.channel ||
                           (clock_ready && check_in(settings, last, g.uptime_s, now, g.first_s) == 0));
    const bool check = g.manual_check == settings.channel || scheduled;
    const bool install = g.offer && g.offer->channel == settings.channel && (g.manual_install || g.auto_install);
    const bool pages = g.pages && g.uptime_s >= g.pages_due;
    if (g.storage_error) {
        g.state = State::Failed;
        g.error = Error::Storage;
        return false;
    }
    if ((on_trial || busy || (!online && !g.recover)) && (g.recover || g.pages || check || install)) {
        g.state = State::Waiting;
        return false;
    }
    if (g.uptime_s < g.retry_at) return false;
    if (g.recover) launch({Job::Recover, kRunningChannel, false, *g.next});
    else if (install) launch({Job::Firmware, settings.channel, !g.manual_install, *g.offer});
    else if (g.manual_check == settings.channel) start_check(settings.channel, false, now);
    else if (pages) launch({Job::Pages, g.pages->channel, false, *g.pages});
    else if (scheduled) start_check(settings.channel, true, now);
    else {
        g.state = g.error != Error::None && g.error != Error::Missing && g.error != Error::Busy ? State::Failed :
                  g.pages ? State::Waiting : g.offer ? State::Available : State::Idle;
    }
    return false;
}

UpdateStatus status() {
    const std::lock_guard lock(g.mutex);
    UpdateStatus out{};
    out.supported = g.supported;
    if (!g.supported) return out;
    out.state = g.state;
    out.noRelease = g.no_release;
    out.pagesPending = g.pages.has_value() || (g.recover && g.next && same_build(*g.next));
    out.progress = g.progress;
    if (g.offer && g.offer->channel == g.settings.channel) out.available = g.offer->version;
    if (g.error != Error::Busy) out.error = describe(g.error);
    const auto now = utc();
    const auto last = check_time(g.settings.channel);
    out.checkedAge = age(last, g.uptime_s, now);
    if (g.settings.automatic && (now || !last.utc_s || last.uptime_s)) {
        out.nextCheck = check_in(g.settings, last, g.uptime_s, now, g.first_s);
        if (g.retry_check == g.settings.channel) {
            out.nextCheck = g.retry_at > g.uptime_s ? static_cast<std::uint32_t>(g.retry_at - g.uptime_s) : 0;
        }
    }
    return out;
}

}  // namespace cuf::ota
