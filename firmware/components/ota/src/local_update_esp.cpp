// SPDX-License-Identifier: GPL-3.0-or-later
// Flash side of the local firmware update (cuf/local_update.hpp).
#include "cuf/local_update.hpp"

#include "sdkconfig.h"

#include <algorithm>
#include <memory>
#include <new>
#include <mutex>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "mbedtls/sha256.h"

#if !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE is off: this build directory has an older sdkconfig. Delete <build>/sdkconfig and build again"
#endif

namespace cuf::ota {

namespace {

constexpr char kTag[] = "cuf_update";
std::mutex flash_mutex;
// Both upload paths share the slot. Once selected, the written image belongs
// to the upcoming boot and the slot must no longer be used for staging.
bool boot_scheduled = false;

// The linker puts this section right behind the application description, at a fixed place in
// the image. check_image() of the running firmware reads it from an uploaded file.
extern const TargetMark kMark;
__attribute__((section(".rodata_custom_desc"), used)) const TargetMark kMark = {
    kTargetMagic, CONFIG_CUF_TARGET_NAME, {}};

class SlotSink final : public ImageSink {
public:
    explicit SlotSink(const BeforeActivate& authorize) : authorize_(authorize) {}
    std::size_t capacity() override { return slot_ ? slot_->size : 0; }
    InstallError begin() override {
        // Erases as the data arrives instead of the whole slot at once.
        const esp_err_t err = esp_ota_begin(slot_, OTA_WITH_SEQUENTIAL_WRITES, &handle_);
        if (err == ESP_OK) return InstallError::None;
        ESP_LOGE(kTag, "cannot start writing: %s", esp_err_to_name(err));
        return err == ESP_ERR_OTA_ROLLBACK_INVALID_STATE ? InstallError::Busy : InstallError::Flash;
    }
    bool write(std::span<const std::uint8_t> data) override {
        return esp_ota_write(handle_, data.data(), data.size()) == ESP_OK;
    }
    void abort() override { esp_ota_abort(handle_); }
    bool finish() override { return esp_ota_end(handle_) == ESP_OK; }
    bool activate() override {
        if (authorize_ && !authorize_()) return false;
        boot_scheduled = esp_ota_set_boot_partition(slot_) == ESP_OK;
        return boot_scheduled;
    }

private:
    const esp_partition_t* slot_ = esp_ota_get_next_update_partition(nullptr);
    esp_ota_handle_t handle_ = 0;
    const BeforeActivate& authorize_;
};

// Collects webui.bin in the inactive app slot. The slot is not made bootable: the boot choice
// stays with the running image, and the next firmware upload overwrites it.
class PagesSink final : public ImageSink {
public:
    PagesSink(const PagesInfo& info, const std::function<void(bool)>& mount, const BeforeActivate& authorize)
        : info_(info), mount_(mount), authorize_(authorize) {}

    std::size_t capacity() override {
        return slot_ && pages_ ? std::min<std::size_t>(slot_->size, pages_->size + kPagesHeadBytes) : 0;
    }
    InstallError begin() override {
        return image_on_trial() ? InstallError::Busy : InstallError::None;
    }
    bool write(std::span<const std::uint8_t> data) override {
        // Whole sectors arrive, except for the last piece.
        if (esp_partition_erase_range(slot_, at_, slot_->erase_size) != ESP_OK ||
            esp_partition_write(slot_, at_, data.data(), data.size()) != ESP_OK) {
            return false;
        }
        at_ += data.size();
        return true;
    }
    void abort() override {}
    bool finish() override { return matches(slot_, kPagesHeadBytes); }
    bool activate() override {
        if (authorize_ && !authorize_()) return false;
        mount_(false);
        const bool ok = copy() && matches(pages_, 0);
        mount_(true);
        return ok;
    }

private:
    static constexpr std::size_t kBlock = 64 * 1024;  // fastest erase of the flash chip

    // The part behind the image is erased too: old directory blocks there could be newer than
    // the image's own and would win.
    bool copy() {
        const std::unique_ptr<std::uint8_t[]> buffer(new (std::nothrow) std::uint8_t[kPagesBlock]);
        if (!buffer) return false;
        for (std::size_t at = 0; at < pages_->size; at += kBlock) {
            if (esp_partition_erase_range(pages_, at, std::min<std::size_t>(kBlock, pages_->size - at)) != ESP_OK) {
                return false;
            }
        }
        for (std::size_t at = 0; at < info_.size; at += kPagesBlock) {
            if (esp_partition_read(slot_, kPagesHeadBytes + at, buffer.get(), kPagesBlock) != ESP_OK ||
                esp_partition_write(pages_, at, buffer.get(), kPagesBlock) != ESP_OK) {
                return false;
            }
        }
        return true;
    }
    bool matches(const esp_partition_t* from, std::size_t offset) const {
        const std::unique_ptr<std::uint8_t[]> buffer(new (std::nothrow) std::uint8_t[kPagesBlock]);
        if (!buffer) return false;
        std::array<std::uint8_t, 32> sum{};
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        bool ok = mbedtls_sha256_starts(&sha, 0) == 0;
        for (std::size_t at = 0; ok && at < info_.size; at += kPagesBlock) {
            ok = esp_partition_read(from, offset + at, buffer.get(), kPagesBlock) == ESP_OK &&
                 mbedtls_sha256_update(&sha, buffer.get(), kPagesBlock) == 0;
        }
        ok = ok && mbedtls_sha256_finish(&sha, sum.data()) == 0;
        mbedtls_sha256_free(&sha);
        return ok && sum == info_.sha256;
    }

    const PagesInfo& info_;
    const std::function<void(bool)>& mount_;
    const BeforeActivate& authorize_;
    const esp_partition_t* slot_ = esp_ota_get_next_update_partition(nullptr);
    const esp_partition_t* pages_ =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "storage");
    std::size_t at_ = 0;
};

}  // namespace

InstallError install_image(std::size_t size, const ImageReader& read, ImageInfo& info,
                           const BeforeActivate& authorize) {
    const std::unique_lock lock(flash_mutex, std::try_to_lock);
    if (!lock || boot_scheduled) return InstallError::Busy;
    // Read through a volatile pointer so that the linker keeps the mark in the image.
    const TargetMark* const volatile mark = &kMark;
    SlotSink sink(authorize);
    ESP_LOGW(kTag, "firmware upload, %u bytes", static_cast<unsigned>(size));
    const InstallError error = install(size, read, CONFIG_IDF_FIRMWARE_CHIP_ID, mark->target, sink, info);
    if (error == InstallError::None) {
        ESP_LOGW(kTag, "installed %s build %s, runs after a restart", info.version.c_str(), info.build.c_str());
    } else {
        ESP_LOGE(kTag, "not installed: %s", describe(error).data());
    }
    return error;
}

InstallError install_pages_file(std::size_t size, const ImageReader& read, const std::function<void(bool)>& mount,
                                PagesInfo& info, const BeforeActivate& authorize) {
    const std::unique_lock lock(flash_mutex, std::try_to_lock);
    if (!lock || boot_scheduled) return InstallError::Busy;
    PagesSink sink(info, mount, authorize);
    ESP_LOGW(kTag, "web page upload, %u bytes", static_cast<unsigned>(size));
    const InstallError error = install_pages(size, read, sink, info);
    if (error == InstallError::None) {
        ESP_LOGW(kTag, "installed web pages %s", info.build.c_str());
    } else {
        ESP_LOGE(kTag, "web pages not installed: %s", describe_pages(error).data());
    }
    return error;
}

std::string running_build() {
    char hex[9] = {};
    esp_app_get_elf_sha256(hex, sizeof hex);
    return hex;
}

bool image_on_trial() {
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

bool confirm_image() { return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK; }

}  // namespace cuf::ota
