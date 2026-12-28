// SPDX-License-Identifier: GPL-3.0-or-later
// Device side of USB set-up: NVS staging for CUF1 and the console line reader. Ported from
// an earlier Arduino-based CUFSonde build; the protocol logic is in provision_core.cpp (CUF1)
// and provision_cuf2.cpp (CUF2, line assembly).
#include "cuf/net_provision.hpp"

#include <cstdio>
#include <string>

#include <unistd.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "cuf/config_store.hpp"
#include "cuf/net_errand.hpp"
#include "provision_core.hpp"
#include "provision_cuf2.hpp"

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#elif CONFIG_ESP_CONSOLE_UART
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#endif

namespace cuf::net {

namespace {

constexpr char kTag[] = "provision";
constexpr std::size_t kMaxLine = kCuf1MaxLine;  // staged CUF1 line
constexpr std::uint32_t kTaskStack = 3072;  // of the console task, which only collects lines
// Stack a request runs on. A CUF2 PUT runs the same merge, validation and NVS write as
// PUT /api/config does on the HTTP server task, which has 8192; the line, the JSON tree and
// the reply are on the heap. What was left is logged after every PUT.
constexpr std::uint32_t kRequestStack = 8192;
// Driver receive buffer. The task empties it every 100 ms at most and 115200 baud brings
// 1.2 kB in that time, so 4 kB holds a line of kConsoleMaxLine while it arrives; the line
// itself is collected on the heap. A line damaged by an overrun fails its checksum.
constexpr int kRxBuffer = 4096;

ConfigAccess* g_access = nullptr;  // set once before the task starts

// Staged line and "applied" mark in NVS namespace "cufprov" (same name as the fork used).
class NvsProvisionStore final : public ProvisionStore {
public:
    NvsProvisionStore() : open_(nvs_open("cufprov", NVS_READWRITE, &handle_) == ESP_OK) {}
    ~NvsProvisionStore() override {
        if (open_) nvs_close(handle_);
    }
    bool usable() const { return open_; }

    bool has_pending() override {
        std::size_t size = 0;
        return open_ && nvs_get_blob(handle_, "pending", nullptr, &size) == ESP_OK && size > 0;
    }
    std::string pending() override {
        std::size_t size = 0;
        if (!open_ || nvs_get_blob(handle_, "pending", nullptr, &size) != ESP_OK || size == 0 || size > kMaxLine) return {};
        std::string line(size, '\0');
        if (nvs_get_blob(handle_, "pending", line.data(), &size) != ESP_OK) return {};
        return line;
    }
    bool stage(std::string_view line) override {
        return open_ && nvs_set_blob(handle_, "pending", line.data(), line.size()) == ESP_OK && nvs_commit(handle_) == ESP_OK;
    }
    bool applied() override {
        std::uint8_t value = 0;
        return open_ && nvs_get_u8(handle_, "applied", &value) == ESP_OK && value != 0;
    }
    bool finish(bool applied, bool drop_pending) override {
        if (!open_) return false;
        nvs_set_u8(handle_, "applied", applied ? 1 : 0);
        if (drop_pending) nvs_erase_key(handle_, "pending");
        return nvs_commit(handle_) == ESP_OK;
    }

private:
    nvs_handle_t handle_ = 0;
    bool open_;
};

bool save_settings(const config::Settings& settings) { return config::save(settings); }

// Console input through the driver, so a whole request line arriving at once is buffered.
bool console_open() {
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = kRxBuffer;
    if (usb_serial_jtag_driver_install(&cfg) != ESP_OK) return false;
    usb_serial_jtag_vfs_use_driver();
    return true;
#elif CONFIG_ESP_CONSOLE_UART
    const auto port = static_cast<uart_port_t>(CONFIG_ESP_CONSOLE_UART_NUM);
    if (uart_driver_install(port, kRxBuffer, 0, 0, nullptr, 0) != ESP_OK) return false;
    uart_vfs_dev_use_driver(port);
    return true;
#else
    return false;
#endif
}

int console_read(char* buffer, std::size_t size) {
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    return usb_serial_jtag_read_bytes(buffer, size, pdMS_TO_TICKS(1000));
#elif CONFIG_ESP_CONSOLE_UART
    return uart_read_bytes(static_cast<uart_port_t>(CONFIG_ESP_CONSOLE_UART_NUM), buffer, size, pdMS_TO_TICKS(100));
#else
    (void)buffer;
    (void)size;
    return -1;
#endif
}

// Writes one reply line with a single write() to the console: the console driver holds its
// output lock for the whole call, so a log line of another task comes before or after the
// reply, not inside it. (printf would hand a long line over in pieces.)
void say(std::string text) {
    text += '\n';
    std::fflush(stdout);
    const int fd = fileno(stdout);
    std::size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n <= 0) break;
        done += static_cast<std::size_t>(n);
    }
}

void answer(std::string_view line, bool overflow) {
    switch (classify_line(line, overflow, g_access != nullptr)) {
    case LineKind::Ignore: return;
    case LineKind::Cuf2:
        say(handle_cuf2_line(*g_access, line, overflow));
        if (line.substr(0, 16).find(" PUT ") != std::string_view::npos)
            ESP_LOGI(kTag, "USB set-up task stack left %u B", static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        return;
    case LineKind::Cuf1: break;
    }
    LineReply reply;
    {
        NvsProvisionStore store;
        if (!store.usable()) reply.text = line.rfind("!CUF", 0) == 0 ? "CUF1 ERR storage" : "";
        else reply = handle_provision_line(store, line);
    }
    if (reply.text.empty()) return;
    say(std::move(reply.text));
    if (reply.reboot) {
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    }
}

void handle(std::string_view line, bool overflow) {
    if (line.find("!CUF") == std::string_view::npos) return;  // neither protocol; a terminal's stray input
    if (run_errand("cuf_usb", kRequestStack, [&] { answer(line, overflow); })) return;
    ESP_LOGE(kTag, "no memory to answer on USB");
    say(line.find("!CUF2") != std::string_view::npos ? "CUF2 ERR busy" : "CUF1 ERR storage");
}

void task(void*) {
    static LineAssembler lines;  // not on the task stack; its buffer is on the heap
    static char chunk[128];
    for (;;) {
        const int got = console_read(chunk, sizeof chunk);
        if (got < 0) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        lines.feed(chunk, static_cast<std::size_t>(got), &handle);
    }
}

}  // namespace

bool provision_apply_pending(config::Settings& settings) {
    NvsProvisionStore store;
    if (!store.usable()) return false;
    switch (apply_pending_provision(store, settings, &save_settings)) {
    case BootApply::Applied:
        ESP_LOGI(kTag, "USB settings applied");
        return true;
    case BootApply::Rejected: ESP_LOGW(kTag, "staged USB settings were not usable and were dropped"); break;
    case BootApply::SaveFailed: ESP_LOGE(kTag, "staged USB settings could not be saved; kept for the next boot"); break;
    case BootApply::Nothing: break;
    }
    return false;
}

void provision_console_start(ConfigAccess* access) {
    if (!console_open()) {
        ESP_LOGW(kTag, "no console input; USB setup is not available in this build");
        return;
    }
    g_access = access;
    if (xTaskCreate(&task, "cuf_prov", kTaskStack, nullptr, 3, nullptr) != pdPASS) ESP_LOGE(kTag, "no memory for the USB setup task");
}

}  // namespace cuf::net
