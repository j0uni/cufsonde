// SPDX-License-Identifier: GPL-3.0-or-later
// 320x240 SPI TFT (ILI9341, ILI9342, ST7789) through ESP-IDF's esp_lcd SPI panel IO.
//
// Only commands of the MIPI display command set are used (reset, sleep out, pixel format,
// memory access control, inversion, display on, column/row address, memory write). All three
// controllers understand them, so one small backend serves them and no vendor panel driver
// has to be downloaded. Gamma and power registers stay at their reset values.
#include <cstdint>
#include <span>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cuf/ui.hpp"
#include "display_backends.hpp"

namespace cuf::ui {

namespace {

constexpr char kTag[] = "cuf.tft";
constexpr int kWidth = 320;
constexpr int kHeight = 240;
// A band fits one DMA descriptor. At 40 MHz a 3840-byte burst takes 768 us.
constexpr int kBandRows = 6;
constexpr int kBandBytes = kWidth * kBandRows * sizeof(std::uint16_t);
constexpr int kBands = kHeight / kBandRows;

void set_output(std::int8_t pin, bool level);

class TftDisplay final : public Display {
public:
    TftDisplay(esp_lcd_panel_io_handle_t io, std::uint16_t* buffer, std::int8_t cs, bool shared)
        : io_(io), buffer_(buffer), cs_(cs), shared_(shared) {}
    ~TftDisplay() override {
        esp_lcd_panel_io_del(io_);
        set_output(cs_, true);
        heap_caps_free(buffer_);
    }

    int width() const override { return kWidth; }
    int height() const override { return kHeight; }

    bool present(DrawFn draw, void* ctx) override {
        const std::span<std::uint16_t> pixels(buffer_, static_cast<std::size_t>(kWidth) * kBandRows);
        Rgb565BandCanvas canvas(pixels, kWidth, kHeight, kBandRows);
        bool ok = true;
        for (int band = 0; band < kBands; ++band) {
            const int y = band * kBandRows;
            canvas.begin_band(y);
            draw(canvas, ctx);
            const std::uint32_t hash =
                hash_bytes({reinterpret_cast<const std::uint8_t*>(buffer_), pixels.size_bytes()});
            if (sent_[band] && hash == sent_hash_[band]) continue;
            sent_[band] = send_band(y);
            sent_hash_[band] = hash;
            ok = ok && sent_[band];
            // The SPI driver arbitrates one band at a time. Leave a tick between bands
            // on a shared bus so pending RX traffic can drain its FIFO during a full redraw.
            if (shared_) vTaskDelay(1);
        }
        return ok;
    }

private:
    bool send_band(int y) {
        const int last_x = kWidth - 1;
        const int last_y = y + kBandRows - 1;
        const std::uint8_t columns[4] = {0, 0, static_cast<std::uint8_t>(last_x >> 8), static_cast<std::uint8_t>(last_x)};
        const std::uint8_t rows[4] = {static_cast<std::uint8_t>(y >> 8), static_cast<std::uint8_t>(y),
                                      static_cast<std::uint8_t>(last_y >> 8), static_cast<std::uint8_t>(last_y)};
        esp_err_t err = esp_lcd_panel_io_tx_param(io_, LCD_CMD_CASET, columns, sizeof(columns));
        if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(io_, LCD_CMD_RASET, rows, sizeof(rows));
        if (err == ESP_OK) {
            err = esp_lcd_panel_io_tx_color(io_, LCD_CMD_RAMWR, buffer_,
                                            static_cast<std::size_t>(kWidth) * kBandRows * sizeof(std::uint16_t));
        }
        // tx_color queues the pixels and returns. An empty tx_param waits until they are out,
        // so the buffer can be drawn into again.
        const esp_err_t drained = esp_lcd_panel_io_tx_param(io_, -1, nullptr, 0);
        if (err == ESP_OK) err = drained;
        if (err != ESP_OK) ESP_LOGW(kTag, "rows %d..%d not sent: %s", y, last_y, esp_err_to_name(err));
        return err == ESP_OK;
    }

    esp_lcd_panel_io_handle_t io_;
    std::uint16_t* buffer_;
    std::int8_t cs_;
    bool shared_;
    std::uint32_t sent_hash_[kBands]{};
    bool sent_[kBands]{};
};

void set_output(std::int8_t pin, bool level) {
    const auto gpio = static_cast<gpio_num_t>(pin);
    gpio_reset_pin(gpio);
    gpio_set_level(gpio, level ? 1 : 0);
    gpio_set_direction(gpio, GPIO_MODE_OUTPUT);
}

esp_err_t open_panel_io(spi_host_device_t host, const BoardUiProfile& board, int clock_hz,
                        esp_lcd_panel_io_handle_t& io) {
    esp_lcd_panel_io_spi_config_t cfg{};
    cfg.cs_gpio_num = board.tft_cs;
    cfg.dc_gpio_num = board.tft_dc;
    cfg.pclk_hz = clock_hz;
    cfg.trans_queue_depth = 1;
    cfg.lcd_cmd_bits = 8;
    cfg.lcd_param_bits = 8;
    return esp_lcd_new_panel_io_spi(static_cast<esp_lcd_spi_bus_handle_t>(host), &cfg, &io);
}

}  // namespace

spi_host_device_t prepare_tft_bus(const BoardUiProfile& board) {
    constexpr auto host = SPI2_HOST;
    set_output(board.tft_cs, true);
    spi_bus_config_t cfg{};
    cfg.mosi_io_num = board.tft_mosi;
    cfg.miso_io_num = board.tft_miso;
    cfg.sclk_io_num = board.tft_sclk;
    cfg.quadwp_io_num = -1;
    cfg.quadhd_io_num = -1;
    cfg.data4_io_num = -1;
    cfg.data5_io_num = -1;
    cfg.data6_io_num = -1;
    cfg.data7_io_num = -1;
    cfg.max_transfer_sz = kBandBytes;
    if (const esp_err_t err = spi_bus_initialize(host, &cfg, SPI_DMA_CH_AUTO); err != ESP_OK) {
        ESP_LOGE(kTag, "SPI bus: %s", esp_err_to_name(err));
        return SPI_HOST_MAX;
    }
    return host;
}

bool probe_st7789(spi_host_device_t host, const BoardUiProfile& board) {
    esp_lcd_panel_io_handle_t io = nullptr;
    if (open_panel_io(host, board, 1'000'000, io) != ESP_OK) return false;
    alignas(4) std::uint8_t id[4]{};
    // rdz Startup.cpp uses Read Display ID (0x04), with a leading dummy byte.
    const esp_err_t err = esp_lcd_panel_io_rx_param(io, 0x04, id, sizeof id);
    esp_lcd_panel_io_del(io);
    set_output(board.tft_cs, true);
    return err == ESP_OK && id[2] == 0xD9;
}

std::unique_ptr<Display> detail::make_tft(const BoardUiProfile& board, spi_host_device_t host, bool shared) {
    if (host == SPI_HOST_MAX) return nullptr;

    esp_lcd_panel_io_handle_t io = nullptr;
    esp_err_t err = open_panel_io(host, board, static_cast<int>(board.tft_spi_hz), io);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "panel IO: %s", esp_err_to_name(err));
        return nullptr;
    }

    auto* buffer = static_cast<std::uint16_t*>(heap_caps_malloc(kBandBytes, MALLOC_CAP_DMA));
    if (!buffer) {
        ESP_LOGE(kTag, "no memory for the %d byte band buffer", kBandBytes);
        esp_lcd_panel_io_del(io);
        set_output(board.tft_cs, true);
        return nullptr;
    }
    auto display = std::make_unique<TftDisplay>(io, buffer, board.tft_cs, shared);

    // Reset: by pin where the board has one, by command otherwise (same choice and 150 ms
    // waits as Arduino_GFX's ILI9341 tftInit, which the old firmware used).
    if (board.tft_rst != kNoPin) {
        set_output(board.tft_rst, true);
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(static_cast<gpio_num_t>(board.tft_rst), 0);
        vTaskDelay(pdMS_TO_TICKS(150));
        gpio_set_level(static_cast<gpio_num_t>(board.tft_rst), 1);
    } else {
        err = esp_lcd_panel_io_tx_param(io, LCD_CMD_SWRESET, nullptr, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(150));
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(io, LCD_CMD_SLPOUT, nullptr, 0);
    vTaskDelay(pdMS_TO_TICKS(150));
    const std::uint8_t pixel_format = 0x55;  // 16 bits per pixel
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(io, LCD_CMD_COLMOD, &pixel_format, 1);
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, &board.tft_madctl, 1);
    if (err == ESP_OK) {
        err = esp_lcd_panel_io_tx_param(io, board.tft_invert ? LCD_CMD_INVON : LCD_CMD_INVOFF, nullptr, 0);
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "panel setup: %s", esp_err_to_name(err));
        return nullptr;
    }

    // Black frame first, then display and backlight on, so no random memory is shown.
    display->present([](Canvas&, void*) {}, nullptr);
    err = esp_lcd_panel_io_tx_param(io, LCD_CMD_DISPON, nullptr, 0);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "display on: %s", esp_err_to_name(err));
        return nullptr;
    }
    if (board.power_gpio != kNoPin) set_output(board.power_gpio, board.power_level);

    ESP_LOGI(kTag, "TFT 320x240 on MOSI %d SCLK %d CS %d DC %d, %u Hz", board.tft_mosi, board.tft_sclk,
             board.tft_cs, board.tft_dc, static_cast<unsigned>(board.tft_spi_hz));
    return display;
}

}  // namespace cuf::ui
