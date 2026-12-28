// SPDX-License-Identifier: GPL-3.0-or-later
// cuf::http::Provider of the application (docs/API.md). Runs on the HTTP server task.
#include <vector>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "cuf/config_store.hpp"
#include "cuf/local_update.hpp"

#include "app.hpp"
#include "config_apply.hpp"
#include "convert.hpp"

namespace cuf::app {

namespace {
constexpr char kTag[] = "cuf.api";
}

std::string App::state_json() { return hub_.stateJson(uptimeMs(), seq_.load()); }

SdRead App::list_files(std::string_view path, const SdEntrySink &send, bool &more) {
    return feeds_.listFiles(path, send, more);
}

SdRead App::download_file(std::string_view path, const SdDataSink &send) {
    return feeds_.downloadFile(path, send);
}

bool App::dynamic_kml(const SdDataSink &send) {
    return hub_.writeKml(uptimeMs(), send);
}

std::string App::config_json() {
    const std::lock_guard lock(settingsMutex_);
    return config::to_json(settings_, config::Secrets::Redact);
}

bool App::write_allowed(std::string_view bearer_token) {
    const std::lock_guard lock(settingsMutex_);
    return settings_.http.token.empty() || http::constant_time_equal(bearer_token, settings_.http.token);
}

bool App::token_configured() {
    const std::lock_guard lock(settingsMutex_);
    return !settings_.http.token.empty();
}

namespace {

http::Result refused(ota::InstallError error, std::string_view message) {
    http::Result out;
    out.message = message;
    switch (error) {
        case ota::InstallError::TooLarge: out.code = http::ResultCode::TooLarge; break;
        case ota::InstallError::Busy:
        case ota::InstallError::Flash: out.code = http::ResultCode::Busy; break;
        default: out.code = http::ResultCode::Invalid; break;
    }
    return out;
}

}  // namespace

// While a file is taken in and written, the receiver, the import and everything else that needs
// memory or the network rests. Reception goes on afterwards, unless the receiver restarts.
class App::Quiet {
public:
    explicit Quiet(App &app) : app_(app) {
        app_.uploading_.store(true);
        {
            const std::lock_guard lock(app_.settingsMutex_);
            importWas_ = app_.importRunning_;
            app_.importRunning_ = false;
        }
        if (importWas_) app_.import_.stop();
        receiverWas_ = app_.receiver_ && app_.receiver_->running();
        if (receiverWas_) app_.receiver_->stop();
        ESP_LOGI(kTag, "reception paused for an upload; heap free %u B",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DEFAULT)));
    }
    ~Quiet() {
        if (restarting_) return;
        if (receiverWas_ && !app_.receiver_->start()) {
            ESP_LOGE(kTag, "receiver: no memory to go on, restarting");
            Event event;
            event.kind = Event::Kind::Restart;
            app_.enqueue(event);
            return;
        }
        if (importWas_) {
            const std::lock_guard lock(app_.settingsMutex_);
            app_.startImport();
        }
        app_.uploading_.store(false);
    }
    Quiet(const Quiet &) = delete;
    Quiet &operator=(const Quiet &) = delete;
    void restarting() { restarting_ = true; }

private:
    App &app_;
    bool importWas_ = false, receiverWas_ = false, restarting_ = false;
};

http::FirmwareResult App::install_firmware(std::size_t size, const http::BodyReader &read) {
    http::FirmwareResult out;
    ota::ImageInfo info;
    Quiet quiet(*this);
    const ota::InstallError error = ota::install_image(size, read, info);
    out.version = info.version;
    out.build = info.build;
    if (error == ota::InstallError::None) {
        Event event;
        event.kind = Event::Kind::Restart;
        quiet.restarting();
        // The image is already the next one to start, so the restart must not get lost.
        for (int i = 0; i < 50 && !enqueue(event); ++i) vTaskDelay(pdMS_TO_TICKS(100));
        return out;
    }
    out.result = refused(error, ota::describe(error));
    if (error == ota::InstallError::WrongTarget) {
        out.result.message += " (" + info.target + ", this is " + CONFIG_CUF_TARGET_NAME + ")";
    }
    return out;
}

// The HTTP task calls this and serves the files, so none is open meanwhile.
http::FirmwareResult App::install_pages(std::size_t size, const http::BodyReader &read) {
    http::FirmwareResult out;
    ota::PagesInfo info;
    const Quiet quiet(*this);
    const ota::InstallError error = ota::install_pages_file(size, read, &App::mountPages, info);
    out.build = info.build;
    if (error != ota::InstallError::None) out.result = refused(error, ota::describe_pages(error));
    return out;
}

// Called for PUT /api/config (HTTP task) and for the CUF2 PUT of USB set-up (console task).
// Validate, store in one NVS write, then hand the parts that can change at run time to
// their owners. Nothing is stored and nothing is applied unless the whole patch is good.
http::ConfigResult App::apply_config(std::string_view patch) {
    http::ConfigResult out;
    ConfigChange change;
    {
        const std::lock_guard lock(settingsMutex_);
        std::function<bool(const config::Settings &)> save;
        if (storeOk_) save = [](const config::Settings &next) { return config::save(next); };
        out = storePatch(patch, settings_, save, change);
        if (!change.any()) return out;  // refused, not stored, or nothing differs

        if (receiver_ && change.receiver) receiver_->setSettings(toReceiverSettings(settings_));
        hub_.setConfig(settings_);
        if (change.channels || change.finding) applyFinding(change.finding);
        else {
            const std::lock_guard book(bookMutex_);
            hub_.setChannels(book_.storedCount(), book_.found());
        }
    }
    ESP_LOGI(kTag, "settings changed%s%s%s", change.channels ? ", channel list applied" : "",
             change.receiver ? ", receiver settings applied" : "",
             change.restart ? ", restart needed for the rest" : "");
    Event event;
    event.kind = Event::Kind::Settings;
    enqueue(event);
    return out;
}

std::string App::console_config_json() { return config_json(); }

net::ConfigReply App::console_apply_config(std::string_view patch) {
    if (!booted_.load()) {
        net::ConfigReply busy;
        busy.code = net::ConfigReply::Code::Busy;
        return busy;
    }
    return toConsoleReply(apply_config(patch));
}

http::Result App::control(const http::ControlCommand &command) {
    Routed routed;
    {
        const std::lock_guard lock(settingsMutex_);
        const std::vector<Channel> channels = toChannels(settings_);
        routed = routeHttp(command, RouteContext{channels, decodable_});
    }
    switch (routed.kind) {
        case Routed::Kind::Update:
            return updateCommand(command.kind);
        case Routed::Kind::Invalid:
            return {http::ResultCode::Invalid, std::move(routed.message), std::move(routed.field)};
        case Routed::Kind::Restart: {
            Event event;
            event.kind = Event::Kind::Restart;
            if (!enqueue(event)) return {http::ResultCode::Busy, "receiver is busy, try again", {}};
            return {};
        }
        case Routed::Kind::Receiver:
            if (!receiver_) return {http::ResultCode::Busy, "no radio: the receiver is not running", {}};
            if (!post(routed.command)) return {http::ResultCode::Busy, "receiver is busy, try again", {}};
            return {};
        case Routed::Kind::Nothing: break;
    }
    return {};
}

std::optional<std::string> App::spectrum_json() {
    const std::lock_guard lock(spectrumMutex_);
    if (!spectrum_ || spectrum_->sequence == 0) return std::nullopt;
    return spectrumJson(*spectrum_, static_cast<std::uint32_t>(uptimeMs()));
}

}  // namespace cuf::app
