// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/gnss.hpp"

#include <array>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace cuf {

namespace {

constexpr char kTag[] = "cuf.gps";
constexpr uart_port_t kPort = UART_NUM_1;  // 0 is the console
// 9600 is the usual one; other firmware may have stored another speed in the module.
constexpr std::array<int, 5> kSpeeds{9600, 38400, 115200, 57600, 4800};
constexpr std::uint32_t kTryMs = 3000;    // a module speaks once a second
constexpr std::uint32_t kLostMs = 15000;  // silent this long: look for the speed again

std::uint32_t nowMs() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }

}  // namespace

bool Gnss::start(int rxGpio) {
    uart_config_t config{};
    config.baud_rate = kSpeeds[0];
    config.data_bits = UART_DATA_8_BITS;
    config.parity = UART_PARITY_DISABLE;
    config.stop_bits = UART_STOP_BITS_1;
    config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    config.source_clk = UART_SCLK_DEFAULT;
    esp_err_t err = uart_driver_install(kPort, 1024, 0, 0, nullptr, 0);
    if (err == ESP_OK) {
        err = uart_param_config(kPort, &config);
        if (err == ESP_OK) err = uart_set_pin(kPort, UART_PIN_NO_CHANGE, rxGpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
        if (err != ESP_OK) uart_driver_delete(kPort);
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "serial line on GPIO%d not available (%s)", rxGpio, esp_err_to_name(err));
        return false;
    }
    {
        const std::lock_guard lock(mutex_);
        running_ = true;
    }
    if (xTaskCreate(&Gnss::taskEntry, "cuf_gps", 3072, this, 2, nullptr) != pdPASS) {
        uart_driver_delete(kPort);
        const std::lock_guard lock(mutex_);
        running_ = false;
        return false;
    }
    ESP_LOGI(kTag, "listening on GPIO%d", rxGpio);
    return true;
}

GnssReading Gnss::reading() const {
    const std::lock_guard lock(mutex_);
    return running_ ? reader_.reading(nowMs()) : GnssReading{};
}

void Gnss::taskEntry(void *self) { static_cast<Gnss *>(self)->loop(); }

void Gnss::loop() {
    std::size_t speed = 0;
    bool found = false;
    std::uint32_t since = nowMs();  // of the latest good sentence, or of the present try
    for (;;) {
        std::array<char, 64> chunk;
        const int count = uart_read_bytes(kPort, chunk.data(), chunk.size(), pdMS_TO_TICKS(100));
        const std::uint32_t now = nowMs();
        bool good = false;
        if (count > 0) {
            const std::lock_guard lock(mutex_);
            for (int i = 0; i < count; ++i) good = reader_.feed(chunk[static_cast<std::size_t>(i)], now) || good;
        }
        if (good) {
            if (!found) ESP_LOGI(kTag, "the module speaks at %d baud", kSpeeds[speed]);
            found = true;
            since = now;
        } else if (now - since > (found ? kLostMs : kTryMs)) {
            if (found) ESP_LOGW(kTag, "the module has gone silent");
            found = false;
            speed = (speed + 1) % kSpeeds.size();
            uart_set_baudrate(kPort, static_cast<std::uint32_t>(kSpeeds[speed]));
            uart_flush_input(kPort);
            since = now;
        }
    }
}

}  // namespace cuf
