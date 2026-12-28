// SPDX-License-Identifier: GPL-3.0-or-later
// Boot sequence and the receiver-side callbacks of cuf::app::App. See app.hpp.
#include "app.hpp"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <new>
#include <type_traits>

#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "cuf/board.hpp"
#include "cuf/config_store.hpp"
#include "cuf/core.hpp"
#include "cuf/decoders/rs92.hpp"
#include "cuf/local_update.hpp"
#include "cuf/net_provision.hpp"
#include "cuf/radio_factory.hpp"
#if CONFIG_CUF_RADIO_SX127X
#include "cuf/sx127x.hpp"
#endif

#include "convert.hpp"

namespace cuf::app {

namespace {

constexpr char kTag[] = "cuf";
constexpr char kWebRoot[] = "/www";
constexpr char kWebPartition[] = "storage";

const char *resetName(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_POWERON: return "power_on";
        case ESP_RST_EXT: return "button";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "crash";
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT: return "watchdog";
        case ESP_RST_BROWNOUT: return "brownout";
        default: return "other";
    }
}

bool fileExists(const char *path) {
    if (std::FILE *f = std::fopen(path, "rb")) {
        std::fclose(f);
        return true;
    }
    return false;
}

}  // namespace

std::uint64_t App::uptimeMs() { return static_cast<std::uint64_t>(esp_timer_get_time() / 1000); }

// ---- boot ---------------------------------------------------------------------------------

void App::boot() {
    const bool recoverBoard = beginBoardBoot();
    trial_ = ota::image_on_trial();
    logBanner();
    loadSettings();

    net::provision_console_start(this);

    detectBoard(board_, settings_.board, settings_.station.gps, recoverBoard);
    if (settings_.station.gps && board_.ui->gps_rx != kNoPin) gps_.start(board_.ui->gps_rx);

    startAprs();
    startUpdater();

    // The event queue exists before anything can report into it.
    if (!startEventTask()) {
        ESP_LOGE(kTag, "events: no memory for the event task; no MQTT telemetry, no live stream");
    }

    bringUpRadio();
    describeDevice();
    startReceiver();
    startNetwork();
    startFeeds();
    startHttp();
    startUi();
    finishBoardBoot();
    booted_.store(true);

    ESP_LOGI(kTag, "boot done: heap free %u B, largest block %u B, lowest so far %u B",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DEFAULT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_DEFAULT)));
}

void App::logBanner() {
    const esp_app_desc_t *desc = esp_app_get_description();
    const BoardProfile &profile = board_profile();
    esp_chip_info_t chip{};
    esp_chip_info(&chip);
    std::uint32_t flashBytes = 0;
    esp_flash_get_size(nullptr, &flashBytes);
    ESP_LOGI(kTag, "%s %s, target %s", kProductName, desc->version, profile.target.data());
    ESP_LOGI(kTag, "radio %s, crystal %u MHz, chip rev %u, %u cores, flash %" PRIu32 " MB",
             to_string(profile.radio).data(), static_cast<unsigned>(profile.xtal_mhz),
             static_cast<unsigned>(chip.revision), static_cast<unsigned>(chip.cores),
             flashBytes / (1024U * 1024U));
}

void App::loadSettings() {
    storeOk_ = config::store_init();
    settings_ = config::load();  // defaults when nothing valid is stored or NVS is unusable
    const bool provisioned = storeOk_ && net::provision_apply_pending(settings_);
    if (!storeOk_) {
        ESP_LOGE(kTag, "settings: storage (NVS) unusable; running on defaults, changes will not be kept");
    } else {
        ESP_LOGI(kTag, "settings: station '%s', %u channel(s), %u Wi-Fi network(s), MQTT %s%s",
                 settings_.station.name.c_str(), static_cast<unsigned>(settings_.channels.size()),
                 static_cast<unsigned>(settings_.wifi.networks.size()), settings_.mqtt.enabled ? "on" : "off",
                 provisioned ? " (USB setup applied)" : "");
    }
}

void App::bringUpRadio() {
#if CONFIG_CUF_RADIO_SX127X
    if (!board_.radioPins) return;
    Sx127xConfig config;
    config.pins = *board_.radioPins;
    if (config.pins.sharing == RadioBusSharing::Display) {
        if (board_.tftBus == SPI_HOST_MAX || config.pins.sck != board_.ui->tft_sclk ||
            config.pins.mosi != board_.ui->tft_mosi || config.pins.miso != board_.ui->tft_miso) {
            ESP_LOGE(kTag, "radio: shared TFT bus is unavailable");
            return;
        }
        config.spiHost = board_.tftBus;
        config.joinSpiBus = true;
    }
    // The station's own crystal error on top of the build-time correction.
    config.frequencyCorrectionHz = CONFIG_CUF_RADIO_FREQ_CORRECTION_HZ + settings_.radio.freq_offset_hz;
    std::unique_ptr<Sx127x> radio = Sx127x::create(config);
    const int attempts = board_.ui == &board_.customUi ? 1 : 10;
    if (radio && radio->start(attempts) == RadioStatus::Ok) {
        ESP_LOGI(kTag, "radio: SX127x ready on the '%.*s' pins, correction %d Hz",
                 static_cast<int>(config.pins.board.size()), config.pins.board.data(),
                 static_cast<int>(config.frequencyCorrectionHz));
        radio_ = std::move(radio);
    } else {
        ESP_LOGE(kTag, "radio: SX127x did not answer on the '%.*s' pins; running without receiver",
                 static_cast<int>(config.pins.board.size()), config.pins.board.data());
    }
#else
    radio_ = makeBoardRadio();
    if (!radio_) ESP_LOGW(kTag, "radio: no driver for this build's radio chip yet; running without receiver");
#endif
}

// Creates the decoders and tells the hub what this device is.
void App::describeDevice() {
    decoders_ = std::make_unique<DecoderSet>(toBandwidths(settings_));
    if (auto *rs92 = static_cast<Rs92Decoder *>(decoders_->decoderFor(SondeType::Rs92)); rs92 && settings_.station.alt_m) {
        rs92->setAlt2d(static_cast<int>(*settings_.station.alt_m));  // for a fix from three satellites
    }

    const esp_app_desc_t *desc = esp_app_get_description();
    const BoardProfile &profile = board_profile();
    DeviceInfo device;
    device.name = kProductName;
    device.version = desc->version;
    device.target = std::string(profile.target);
    device.build = ota::running_build();
    device.trial = trial_;
    device.radio = std::string(to_string(profile.radio));
    device.radioOk = radio_ != nullptr;
    if (board_.ui != &board_ui::kUnknown) device.board = board_.ui->name;
    if (board_.recovered) {
        if (device.board.empty()) device.board = "Automatic recovery";
        else device.board += " (automatic recovery)";
    }
    char id[12];
    std::snprintf(id, sizeof id, "%08" PRIx32, esp_random());
    device.bootId = id;
    device.reset = resetName(esp_reset_reason());
    ESP_LOGI(kTag, "started after: %s", device.reset.c_str());

    std::string names;
    for (std::size_t i = 0; i < kSondeTypeCount; ++i) {
        const auto type = static_cast<SondeType>(i);
        decodable_[i] = decoders_->canDecode(type);
        if (!decodable_[i]) continue;
        device.decoders.push_back(type);
        if (!names.empty()) names += ' ';
        names += apiTypeName(type);
    }
    if (names.empty()) ESP_LOGW(kTag, "decoders: none in this build; channels are listed but not received");
    else ESP_LOGI(kTag, "decoders: %s", names.c_str());

    hub_.setDevice(std::move(device));
    hub_.setConfig(settings_);
}

void App::startReceiver() {
    if (!radio_) return;
    DecoderProvider &decoders = *this;
    receiver_ = std::make_unique<ReceiverTask>(*radio_, decoders, toReceiverSettings(settings_));
    receiver_->setObserver(this);
    const std::vector<Channel> channels = toChannels(settings_);
    {
        const std::lock_guard lock(bookMutex_);
        book_.setStored(channels);
        pushChannels();
    }
    if (receiver_->start(ReceiverTask::Config{})) {
        ESP_LOGI(kTag, "receiver: running, %u channel(s), scan %s, import %s, follow %s (%d m)",
                 static_cast<unsigned>(channels.size()), config::to_string(settings_.scan.mode).data(),
                 settings_.scan.imports() ? "on" : "off", config::to_string(settings_.scan.follow).data(),
                 settings_.scan.altitude_m);
    } else {
        ESP_LOGE(kTag, "receiver: task could not be started; running without receiver");
        receiver_.reset();
    }
}

void App::startNetwork() {
    networkStarted_ = net::net_start(settings_, &App::onMqttControl, this);
    if (!networkStarted_) {
        ESP_LOGE(kTag, "network: Wi-Fi could not be started; no web UI, no MQTT");
        return;
    }
    ESP_LOGI(kTag, "network: Wi-Fi started (%u saved network(s), access point '%s' as fallback), MQTT %s",
             static_cast<unsigned>(settings_.wifi.networks.size()), settings_.wifi.ap.ssid.c_str(),
             settings_.mqtt.enabled ? "on" : "off");
    // UTC for the "time" key of the uptime report, as the old firmware did (pool.ntp.org,
    // never waited for). Without Internet the clock stays at 1970 and nothing else cares.
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    if (const esp_err_t err = esp_netif_sntp_init(&sntp); err != ESP_OK) {
        ESP_LOGW(kTag, "network: time sync not started (%s)", esp_err_to_name(err));
    }
    const std::lock_guard lock(settingsMutex_);
    startImport();
}

// The web UI is a read-only LittleFS image in the `storage` partition (scripts/fw-package.py
// --fs-dir firmware/www). Settings are in NVS; only a new image from POST /api/pages is ever
// written here, with the filesystem unmounted.
void App::mountPages(bool mounted) {
    if (!mounted) {
        if (esp_littlefs_mounted(kWebPartition)) esp_vfs_littlefs_unregister(kWebPartition);
        return;
    }
    esp_vfs_littlefs_conf_t fs{};
    fs.base_path = kWebRoot;
    fs.partition_label = kWebPartition;
    fs.format_if_mount_failed = false;
    fs.read_only = true;
    if (const esp_err_t err = esp_vfs_littlefs_register(&fs); err != ESP_OK) {
        ESP_LOGW(kTag, "web files: '%s' partition has no usable filesystem (%s); the API works, pages do not",
                 kWebPartition, esp_err_to_name(err));
    } else if (fileExists("/www/index.html.gz") || fileExists("/www/index.html")) {
        ESP_LOGI(kTag, "web files: mounted read-only at %s", kWebRoot);
    } else {
        ESP_LOGW(kTag, "web files: filesystem mounted but it holds no index.html; the API works, pages do not");
    }
}

void App::startHttp() {
    if (!networkStarted_) return;
    mountPages(true);
    http::ServerConfig config;
    config.static_root = kWebRoot;  // also when there are no pages yet: they can be uploaded
    auto server = std::make_unique<http::Server>(*this, config);
    if (const esp_err_t err = server->start(); err != ESP_OK) {
        ESP_LOGE(kTag, "http: server not started (%s); no web UI, no API", esp_err_to_name(err));
        return;
    }
    http_ = std::move(server);
    ESP_LOGI(kTag, "http: API and web UI on port %u", static_cast<unsigned>(config.port));
}

void App::startUi() {
    ui::UiConfig config;
    config.board = board_.ui;
    config.ctx = this;
    config.fill_view = &App::fillView;
    config.fill_spectrum = &App::fillSpectrum;
    config.on_button = &App::onButton;
    config.i2c_bus = board_.i2c;
    config.tft_bus = board_.tftBus;
    config.tft_bus_shared = radio_ && board_.radioPins && board_.radioPins->sharing == RadioBusSharing::Display;
    switch (const esp_err_t err = ui::ui_start(config)) {
        case ESP_OK: ESP_LOGI(kTag, "display: started on '%s'", board_.ui->name.data()); break;
        case ESP_ERR_NOT_FOUND:
            ESP_LOGW(kTag, "display: none found for '%s' and no buttons; running headless", board_.ui->name.data());
            break;
        default: ESP_LOGE(kTag, "display: not started (%s); running headless", esp_err_to_name(err)); break;
    }
}

// ---- commands -----------------------------------------------------------------------------

bool App::post(const ReceiverCommand &command) { return receiver_ && receiver_->post(command); }

// ---- receiver observer: on the receiver task, between two radio operations ------------------

static_assert(std::is_trivially_copyable_v<SondeFix> && std::is_trivially_copyable_v<RxMeta>,
              "event queue items are copied byte by byte");

void App::onFrame(const FrameReport &report) {
    lastUpdateFrameMs_.store(report.timeMs == 0 ? 1 : report.timeMs, std::memory_order_relaxed);
    Event event;
    event.kind = Event::Kind::Frame;
    event.key = hub_.onFrame(report);
    event.fix = report.fix;
    event.meta = report.meta;
    event.result = report.result;
    event.launchsite = report.config.launchsite;
    event.channel = report.channel;
    event.frequencyHz = report.config.frequencyHz;
    event.channelType = report.config.type;
    enqueue(event);
}

void App::onWindow(int channel, const ChannelState &state) {
    const SondeKey key = hub_.onWindow(channel, state, static_cast<std::uint32_t>(uptimeMs()));
    if (key.empty()) return;
    Event event;
    event.kind = Event::Kind::Slot;
    event.key = key;
    enqueue(event);
}

void App::onState(const ReceiverState &state) {
    hub_.onReceiverState(state);
    requestReceiver();
}

void App::onChannelSkipped(int channel, const Channel &config) {
    ESP_LOGW(kTag, "receiver: channel %d (%.3f MHz %s) skipped, no decoder for it in this build", channel + 1,
             static_cast<double>(config.frequencyHz) / 1e6, apiTypeName(config.type).data());
}

void App::onSpectrum(const Spectrum &spectrum) {
    {
        const std::lock_guard lock(spectrumMutex_);
        if (!spectrum_) spectrum_.reset(new (std::nothrow) Spectrum);
        if (!spectrum_) return;
        *spectrum_ = spectrum;
    }
    Event event;
    event.kind = Event::Kind::Spectrum;
    enqueue(event);
}

// The receiver asks between two windows, so nothing is being decoded.
Decoder *App::decoderFor(SondeType type) {
    Decoder *decoder = decoders_ ? decoders_->decoderFor(type) : nullptr;
    if (type == SondeType::Rs92 && decoder != nullptr) {
        static_cast<Rs92Decoder *>(decoder)->setEphemeris(orbits_.table(), &orbits_.tableMutex());
    }
    return decoder;
}

}  // namespace cuf::app
