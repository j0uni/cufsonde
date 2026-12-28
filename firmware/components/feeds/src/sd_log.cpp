// SPDX-License-Identifier: GPL-3.0-or-later
// The mount options follow rdz_ttgo_sonde's conn-sdcard.cpp (Hansi Reiser DL9RDZ and
// contributors, GPL-2.0-or-later): 4 MHz, a pull-up on the card's output and no wait for that
// line before a command.
#include "sd_log.hpp"

#include <algorithm>
#include <array>
#include <ctime>
#include <strings.h>

#include "diskio_sdmmc.h"

#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

#include "cuf/feed_text.hpp"

namespace cuf {

namespace {

constexpr char kTag[] = "cuf.sd";
constexpr char kRoot[] = "/sd";
constexpr std::uint32_t kRetryMs = 60000;
constexpr std::uint32_t kSyncMs = 5000;
constexpr std::uint32_t kMeasureMs = 10 * 60000;

bool append(FIL &file, std::string_view row) {
    UINT written = 0;
    return f_lseek(&file, f_size(&file)) == FR_OK &&
           f_write(&file, row.data(), row.size(), &written) == FR_OK && written == row.size();
}

bool openLog(FIL &file, const std::string &path, std::string_view header) {
    if (f_open(&file, path.c_str(), FA_OPEN_APPEND | FA_READ | FA_WRITE) != FR_OK) return false;
    if (f_size(&file) != 0 || append(file, header)) return true;
    f_close(&file);
    return false;
}

bool uniformCase(std::string_view name) {
    return name.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string_view::npos ||
           name.find_first_of("abcdefghijklmnopqrstuvwxyz") == std::string_view::npos;
}

bool visible(const FF_DIR &directory, const FILINFO &info) {
    const std::string_view name(info.fname);
    if (name.find('/') != std::string_view::npos || (info.fattrib & (AM_HID | AM_SYS)) ||
        !validSdPath("/" + std::string(name)) || name.empty()) return false;
    // FatFs substitutes the short name if a long name cannot fit in its UTF-8 output buffer.
    // In that case the true name might be hidden. Skip ambiguous entries with an LFN block.
    if (directory.blk_ofs != UINT32_MAX) {
        if (!info.altname[0]) return false;
        if (strcasecmp(info.fname, info.altname) == 0) {
            const auto dot = name.find('.');
            const auto extension = dot == std::string_view::npos ? std::string_view{} : name.substr(dot + 1);
            if (uniformCase(name.substr(0, dot)) && uniformCase(extension)) return false;
        }
    }
    return true;
}

std::optional<std::int64_t> fileTime(const FILINFO &info) {
    if (!info.fdate) return {};
    std::tm time{};
    time.tm_year = (info.fdate >> 9) + 80;
    time.tm_mon = ((info.fdate >> 5) & 15) - 1;
    time.tm_mday = info.fdate & 31;
    time.tm_hour = info.ftime >> 11;
    time.tm_min = (info.ftime >> 5) & 63;
    time.tm_sec = (info.ftime & 31) * 2;
    const auto seconds = std::mktime(&time);
    return seconds < 0 ? std::nullopt : std::optional<std::int64_t>(seconds);
}

SdRead statusOf(FRESULT result) {
    if (result == FR_OK) return SdRead::Ok;
    if (result == FR_NO_FILE || result == FR_NO_PATH || result == FR_INVALID_NAME) return SdRead::Missing;
    return SdRead::Error;
}

}  // namespace

void SdLog::start(const SdPins &pins, bool logging) {
    pins_ = pins;
    logging_ = logging;
    if (pins.present()) state_ = SdFeed::NoCard;
}

bool SdLog::mount() {
    if (!busReady_) {
        spi_bus_config_t bus{};
        bus.mosi_io_num = pins_.mosi;
        bus.miso_io_num = pins_.miso;
        bus.sclk_io_num = pins_.sclk;
        bus.quadwp_io_num = -1;
        bus.quadhd_io_num = -1;
        bus.max_transfer_sz = 4096;
        if (const esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO); err != ESP_OK) {
            ESP_LOGE(kTag, "SPI bus: %s", esp_err_to_name(err));
            return false;
        }
        gpio_pullup_en(static_cast<gpio_num_t>(pins_.miso));
        busReady_ = true;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 4000;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = SPI2_HOST;
    slot.gpio_cs = static_cast<gpio_num_t>(pins_.cs);
    slot.wait_for_miso = -1;
    esp_vfs_fat_sdmmc_mount_config_t options{};
    options.format_if_mount_failed = false;
    options.max_files = 2;
    if (const esp_err_t err = esp_vfs_fat_sdspi_mount(kRoot, &host, &slot, &options, &card_); err != ESP_OK) {
        if (!tried_) ESP_LOGW(kTag, "no usable card (%s); it has to be formatted as FAT32", esp_err_to_name(err));
        card_ = nullptr;
        return false;
    }
    drive_ = {static_cast<char>('0' + ff_diskio_get_pdrv_card(card_)), ':'};
    ESP_LOGI(kTag, "card ready");
    return true;
}

void SdLog::closeFile() {
    if (!path_.empty()) f_close(&file_);
    dirty_ = false;
    path_.clear();
}

void SdLog::closeReader() {
    if (reader_) f_close(reader_);
    reader_ = nullptr;
}

void SdLog::fail(const char *what) {
    ESP_LOGW(kTag, "%s failed", what);
    closeReader();
    closeFile();
    esp_vfs_fat_sdcard_unmount(kRoot, card_);
    card_ = nullptr;
    ++generation_;
    freeMb_.reset();
    state_ = SdFeed::Failed;
}

bool SdLog::ready(std::uint32_t nowMs) {
    if (state_ == SdFeed::Ok) return true;
    if (state_ == SdFeed::Off || (tried_ && nowMs - triedMs_ < kRetryMs)) return false;
    const bool mounted = mount();
    tried_ = true;
    triedMs_ = nowMs;
    state_ = mounted ? SdFeed::Ok : SdFeed::NoCard;
    measuredMs_ = nowMs - kMeasureMs;
    return mounted;
}

void SdLog::poll(std::uint32_t nowMs) {
    const std::lock_guard lock(mutex_);
    if (!ready(nowMs)) return;
    if (dirty_ && nowMs - syncedMs_ >= kSyncMs) sync(nowMs);
    if (state_ == SdFeed::Ok && nowMs - measuredMs_ >= kMeasureMs) {
        measuredMs_ = nowMs;
        std::uint64_t total = 0, free = 0;
        if (esp_vfs_fat_info(kRoot, &total, &free) == ESP_OK) freeMb_ = static_cast<std::uint32_t>(free >> 20);
    }
}

SdFeed SdLog::state() const {
    const std::lock_guard lock(mutex_);
    return state_;
}

void SdLog::report(OutputStatus &out) const {
    const std::lock_guard lock(mutex_);
    out.sd = state_;
    out.sdFreeMb = freeMb_;
}

void SdLog::sync(std::uint32_t nowMs) {
    syncedMs_ = nowMs;
    dirty_ = false;
    if (f_sync(&file_) != FR_OK) fail("writing");
}

void SdLog::frame(const std::string &folder, const std::string &name, std::string_view row, std::uint32_t nowMs) {
    const std::lock_guard lock(mutex_);
    if (state_ != SdFeed::Ok || row.empty()) return;
    const std::string path = drive_ + folder + "/" + name;
    if (path != path_) {
        // A download can reopen at its last offset. FatFs forbids opening a log
        // for writing while a separate reader of the same file is open.
        closeReader();
        closeFile();
        const auto created = f_mkdir((drive_ + folder).c_str());
        if (created != FR_OK && created != FR_EXIST) return fail("making a folder");
        if (!openLog(file_, path, kCsvHeader)) return fail("opening a file");
        path_ = path;
        syncedMs_ = nowMs;
        ESP_LOGI(kTag, "logging to %s", path.c_str());
    }
    if (!append(file_, row)) return fail("writing");
    dirty_ = true;
}

void SdLog::own(std::string_view row) {
    const std::lock_guard lock(mutex_);
    if (state_ != SdFeed::Ok || row.empty()) return;
    closeReader();
    FIL file{};
    if (!openLog(file, drive_ + "/mypos.csv", kOwnCsvHeader)) return fail("opening mypos.csv");
    const bool ok = append(file, row);
    if (f_close(&file) != FR_OK || !ok) fail("writing mypos.csv");
}

SdRead SdLog::startRead(std::uint32_t nowMs, std::string &root, std::uint32_t &generation) {
    const std::lock_guard lock(mutex_);
    if ((logging_ && state_ != SdFeed::Ok) || !ready(nowMs)) return SdRead::Missing;
    root = drive_;
    generation = generation_;
    return SdRead::Ok;
}

SdRead SdLog::scanFolder(const std::string &path, std::uint32_t generation,
                         const std::function<bool(const FILINFO &)> &visit) {
    FF_DIR directory{};
    {
        const std::lock_guard lock(mutex_);
        if (generation != generation_) return SdRead::Error;
        const auto result = f_opendir(&directory, path.c_str());
        if (result == FR_DISK_ERR) fail("opening directory");
        if (result != FR_OK) return statusOf(result);
    }
    SdRead status = SdRead::Ok;
    for (;;) {
        FILINFO info{};
        {
            const std::lock_guard lock(mutex_);
            if (generation != generation_) return SdRead::Error;
            const auto result = f_readdir(&directory, &info);
            if (result == FR_DISK_ERR) fail("reading directory");
            if (result != FR_OK) {
                status = SdRead::Error;
                break;
            }
        }
        if (!info.fname[0] || (visible(directory, info) && !visit(info))) break;
    }
    const std::lock_guard lock(mutex_);
    if (generation == generation_) f_closedir(&directory);
    return status;
}

SdRead SdLog::visiblePath(std::string_view path, std::string &fatPath, std::uint32_t generation, FILINFO &info) {
    if (!validSdPath(path)) return SdRead::Missing;
    fatPath += '/';
    info.fattrib = AM_DIR;
    path.remove_prefix(1);
    while (!path.empty()) {
        const auto slash = path.find('/');
        const auto component = path.substr(0, slash);
        bool found = false;
        // An f_stat lookup can match the short alias of a dot file and return the alias.
        // Match the name from f_readdir instead, holding the card lock for one entry at a time.
        const auto status = scanFolder(fatPath, generation, [&](const FILINFO &entry) {
            if (component != entry.fname) return true;
            info = entry;
            found = true;
            return false;
        });
        if (status != SdRead::Ok) return status;
        if (!found) return SdRead::Missing;
        fatPath.append(component);
        if (slash == std::string_view::npos) break;
        if (!(info.fattrib & AM_DIR)) return SdRead::Missing;
        fatPath += '/';
        path.remove_prefix(slash + 1);
    }
    return SdRead::Ok;
}

SdRead SdLog::list(std::string_view path, const SdEntrySink &send, bool &more, std::uint32_t nowMs) {
    more = false;
    std::string fatPath;
    std::uint32_t generation = 0;
    FILINFO info{};
    auto status = startRead(nowMs, fatPath, generation);
    if (status != SdRead::Ok) return status;
    status = visiblePath(path, fatPath, generation, info);
    if (status != SdRead::Ok) return status;
    if (!(info.fattrib & AM_DIR)) return SdRead::Missing;

    std::size_t count = 0;
    bool connected = true;
    status = scanFolder(fatPath, generation, [&](const FILINFO &entry) {
        if (count == kMaxSdEntries) {
            more = true;
            return false;
        }
        ++count;
        connected = send({entry.fname, entry.fsize, bool(entry.fattrib & AM_DIR), fileTime(entry)});
        return connected;
    });
    return connected ? status : SdRead::Disconnected;
}

SdRead SdLog::download(std::string_view path, const SdDataSink &send, std::uint32_t nowMs) {
    FIL reader{};
    FILINFO info{};
    std::string fatPath;
    std::uint32_t generation = 0;
    auto status = startRead(nowMs, fatPath, generation);
    if (status != SdRead::Ok) return status;
    status = visiblePath(path, fatPath, generation, info);
    if (status != SdRead::Ok) return status;
    if (info.fattrib & AM_DIR) return SdRead::Missing;
    {
        const std::lock_guard lock(mutex_);
        if (generation != generation_) return SdRead::Error;
        if (!path_.empty() && strcasecmp(fatPath.c_str(), path_.c_str()) == 0) info.fsize = f_size(&file_);
    }

    std::array<char, 1024> buffer;
    FSIZE_t offset = 0;
    while (offset < info.fsize) {
        UINT got = 0;
        {
            const std::lock_guard lock(mutex_);
            if (generation != generation_) return SdRead::Error;
            FIL *file = &reader;
            auto result = FR_OK;
            if (!path_.empty() && strcasecmp(fatPath.c_str(), path_.c_str()) == 0) {
                file = &file_;  // use the writer's read access instead of opening the file twice
            } else if (!reader_) {
                result = f_open(&reader, fatPath.c_str(), FA_READ);
                if (result == FR_OK) reader_ = &reader;
            }
            if (result == FR_OK && f_tell(file) != offset) result = f_lseek(file, offset);
            const auto size = static_cast<UINT>(std::min<FSIZE_t>(buffer.size(), info.fsize - offset));
            if (result == FR_OK) result = f_read(file, buffer.data(), size, &got);
            if (result == FR_DISK_ERR) fail("reading file");
            if (result != FR_OK || got != size) {
                status = SdRead::Error;
                break;
            }
        }
        if (!send({buffer.data(), got})) {
            status = SdRead::Disconnected;
            break;
        }
        offset += got;
    }
    const std::lock_guard lock(mutex_);
    if (generation == generation_) closeReader();
    return status;
}

}  // namespace cuf
