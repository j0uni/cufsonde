// SPDX-License-Identifier: GPL-3.0-or-later
// The settings are one JSON blob in the default NVS partition.
//
// Why NVS and not a file on the LittleFS "storage" partition: that partition holds the web
// UI image and is rewritten as a whole when the UI is updated, which would take the
// settings with it; NVS survives firmware and UI updates. NVS replaces a blob by writing
// the new chunks before it drops the old ones, so a power cut leaves the old or the new
// document, never a mix. The partition is 20 kB (four usable 4 kB pages), which is why the
// document is capped at kMaxJsonBytes. Two copies at the cap (10,752 bytes), a staged CUF1
// line (2,425 bytes) and PHY calibration (1,904 bytes) total 15,081 of 16,128 usable entry
// bytes before NVS overhead. JSON escaping can take a valid configuration over the cap.
// If the document exceeds the cap or the new blob does not fit, the save fails and keeps
// the previous settings.
#include "cuf/config_store.hpp"

#include <cstdint>
#include <cstdio>

#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace cuf::config {

namespace {
constexpr char kTag[] = "config";
constexpr char kNamespace[] = "cufcfg";
constexpr char kKey[] = "settings";

class Nvs {
public:
    explicit Nvs(nvs_open_mode_t mode) : open_(nvs_open(kNamespace, mode, &handle_) == ESP_OK) {}
    ~Nvs() {
        if (open_) nvs_close(handle_);
    }
    Nvs(const Nvs&) = delete;
    Nvs& operator=(const Nvs&) = delete;
    explicit operator bool() const { return open_; }
    nvs_handle_t operator*() const { return handle_; }

private:
    nvs_handle_t handle_ = 0;
    bool open_;
};
}  // namespace

bool store_init() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "NVS unusable (%s), erasing it; settings return to defaults", esp_err_to_name(err));
        if (nvs_flash_erase() != ESP_OK) return false;
        err = nvs_flash_init();
    }
    if (err != ESP_OK) ESP_LOGE(kTag, "NVS init failed: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

// Defaults for this board. The name ends with its address, so that new receivers on one network
// or one broker do not carry the same name.
static Settings fresh() {
    Settings settings;
    std::uint8_t mac[6]{};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        char tail[8];
        std::snprintf(tail, sizeof tail, "-%02x%02x", mac[4], mac[5]);
        settings.station.name += tail;
    }
    return settings;
}

Settings load() {
    const Nvs nvs(NVS_READONLY);
    if (!nvs) return fresh();  // first boot: namespace does not exist yet
    std::size_t size = 0;
    if (nvs_get_blob(*nvs, kKey, nullptr, &size) != ESP_OK || size == 0 || size > kMaxJsonBytes) return fresh();
    std::string text(size, '\0');
    if (nvs_get_blob(*nvs, kKey, text.data(), &size) != ESP_OK) return fresh();
    text.resize(size);
    ParseResult parsed = from_json(text);
    if (!parsed.settings) {
        // The reason names a field, never a value, so no secret reaches the log.
        ESP_LOGE(kTag, "stored settings rejected (%s), using defaults", parsed.error.c_str());
        return fresh();
    }
    return std::move(*parsed.settings);
}

bool save(const Settings& settings, std::string* error) {
    auto fail = [error](std::string reason) {
        ESP_LOGE(kTag, "settings not saved: %s", reason.c_str());
        if (error) *error = std::move(reason);
        return false;
    };
    if (auto problem = validate(settings)) return fail(*problem);
    const auto text = encode_for_store(settings);
    if (!text) return fail("settings: document larger than " + std::to_string(kMaxJsonBytes) + " bytes");
    const Nvs nvs(NVS_READWRITE);
    if (!nvs) return fail("storage: cannot open NVS");
    esp_err_t err = nvs_set_blob(*nvs, kKey, text->data(), text->size());
    if (err == ESP_OK) err = nvs_commit(*nvs);
    if (err != ESP_OK) return fail(std::string("storage: ") + esp_err_to_name(err));
    ESP_LOGI(kTag, "settings saved (%u bytes)", static_cast<unsigned>(text->size()));
    return true;
}

}  // namespace cuf::config
