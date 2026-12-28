// SPDX-License-Identifier: GPL-3.0-or-later
// 128x64 SSD1306 OLED on I2C through ESP-IDF's esp_lcd SSD1306 panel driver.
#include <array>
#include <cstdint>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_ssd1306.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "display_backends.hpp"

namespace cuf::ui::detail {

namespace {

constexpr char kTag[] = "cuf.oled";
constexpr int kWidth = 128;
constexpr int kHeight = 64;

class Ssd1306Display final : public Display {
public:
    Ssd1306Display(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel) : io_(io), panel_(panel) {}
    ~Ssd1306Display() override {
        esp_lcd_panel_del(panel_);
        esp_lcd_panel_io_del(io_);
    }

    int width() const override { return kWidth; }
    int height() const override { return kHeight; }

    bool present(DrawFn draw, void* ctx) override {
        MonoCanvas canvas(frame_, kWidth, kHeight);
        canvas.clear();
        draw(canvas, ctx);
        const std::uint32_t hash = hash_bytes(frame_);
        if (sent_ && hash == sent_hash_) return true;
        const esp_err_t err = esp_lcd_panel_draw_bitmap(panel_, 0, 0, kWidth, kHeight, frame_.data());
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "frame not sent: %s", esp_err_to_name(err));
            sent_ = false;
            return false;
        }
        sent_ = true;
        sent_hash_ = hash;
        return true;
    }

private:
    esp_lcd_panel_io_handle_t io_;
    esp_lcd_panel_handle_t panel_;
    std::array<std::uint8_t, kWidth * kHeight / 8> frame_{};
    std::uint32_t sent_hash_ = 0;
    bool sent_ = false;
};

}  // namespace

std::unique_ptr<Display> make_ssd1306(const BoardUiProfile& board, void* shared_i2c_bus) {
    auto bus = static_cast<i2c_master_bus_handle_t>(shared_i2c_bus);
    const bool own_bus = bus == nullptr;
    if (own_bus) {
        i2c_master_bus_config_t bus_cfg{};
        bus_cfg.i2c_port = -1;
        bus_cfg.sda_io_num = static_cast<gpio_num_t>(board.oled_sda);
        bus_cfg.scl_io_num = static_cast<gpio_num_t>(board.oled_scl);
        bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        bus_cfg.glitch_ignore_cnt = 7;
        bus_cfg.flags.enable_internal_pullup = 1;
        if (const esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus); err != ESP_OK) {
            ESP_LOGE(kTag, "I2C bus on SDA %d SCL %d: %s", board.oled_sda, board.oled_scl, esp_err_to_name(err));
            return nullptr;
        }
    }

    esp_lcd_panel_io_handle_t io = nullptr;
    esp_lcd_panel_handle_t panel = nullptr;
    const auto fail = [&](const char* what, esp_err_t err) -> std::unique_ptr<Display> {
        ESP_LOGW(kTag, "%s: %s", what, esp_err_to_name(err));
        if (panel) esp_lcd_panel_del(panel);
        if (io) esp_lcd_panel_io_del(io);
        if (own_bus) i2c_del_master_bus(bus);
        return nullptr;
    };

    // The panel's reset line, where there is one, must be released before it answers.
    if (board.oled_rst != kNoPin) {
        const auto rst = static_cast<gpio_num_t>(board.oled_rst);
        gpio_reset_pin(rst);
        gpio_set_direction(rst, GPIO_MODE_OUTPUT);
        gpio_set_level(rst, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(rst, 1);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (const esp_err_t err = i2c_master_probe(bus, board.oled_addr, 100); err != ESP_OK) {
        return fail("no OLED answered on I2C", err);
    }

    esp_lcd_panel_io_i2c_config_t io_cfg{};
    io_cfg.dev_addr = board.oled_addr;
    io_cfg.scl_speed_hz = 400'000;
    io_cfg.control_phase_bytes = 1;
    io_cfg.dc_bit_offset = 6;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    if (const esp_err_t err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io); err != ESP_OK) {
        return fail("panel IO", err);
    }

    esp_lcd_panel_ssd1306_config_t ssd1306_cfg{};
    ssd1306_cfg.height = kHeight;
    esp_lcd_panel_dev_config_t panel_cfg{};
    panel_cfg.reset_gpio_num = -1;  // done above
    panel_cfg.bits_per_pixel = 1;
    panel_cfg.vendor_config = &ssd1306_cfg;
    if (const esp_err_t err = esp_lcd_new_panel_ssd1306(io, &panel_cfg, &panel); err != ESP_OK) {
        return fail("panel", err);
    }
    if (const esp_err_t err = esp_lcd_panel_init(panel); err != ESP_OK) return fail("panel init", err);
    // Same orientation as the old firmware: u8g2's default for this panel is segment remap
    // 0xA1 and COM scan 0xC8, which esp_lcd calls mirror x and mirror y.
    if (const esp_err_t err = esp_lcd_panel_mirror(panel, true, true); err != ESP_OK) return fail("orientation", err);
    if (const esp_err_t err = esp_lcd_panel_disp_on_off(panel, true); err != ESP_OK) return fail("display on", err);

    ESP_LOGI(kTag, "SSD1306 128x64 on SDA %d SCL %d", board.oled_sda, board.oled_scl);
    return std::make_unique<Ssd1306Display>(io, panel);
}

}  // namespace cuf::ui::detail
