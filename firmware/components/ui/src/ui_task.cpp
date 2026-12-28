// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/ui.hpp"

#include <array>
#include <atomic>
#include <memory>
#include <new>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "cuf/ui/display.hpp"
#include "display_backends.hpp"

namespace cuf::ui {

namespace {

constexpr char kTag[] = "cuf.ui";
constexpr std::uint32_t kSampleMs = 10;
constexpr std::size_t kSpectrumBins = 320;  // one per pixel column of the widest display

struct UiState {
    UiConfig config;
    const BoardUiProfile* board = nullptr;
    std::unique_ptr<Display> display;
    std::array<GestureClassifier, 2> buttons;
    ScreenSelector selector;
    StatusView view;
    SpectrumView spectrum;
    std::array<std::int8_t, kSpectrumBins> bins{};
    Screen screen = Screen::Scanner;
};

std::atomic<bool> g_started{false};

std::uint32_t now_ms() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }

void setup_button(std::int8_t pin) {
    gpio_config_t cfg{};
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
#if CONFIG_IDF_TARGET_ESP32
    // GPIO 34..39 are input-only without pull resistors; such boards have an external one
    // (same rule as RX_FSK/src/Keyboard.cpp keyboardInit).
    if (pin >= 34) cfg.pull_up_en = GPIO_PULLUP_DISABLE;
#endif
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    if (const esp_err_t err = gpio_config(&cfg); err != ESP_OK) {
        ESP_LOGW(kTag, "button GPIO %d: %s", pin, esp_err_to_name(err));
    }
}

void refresh(UiState& ui) {
    ui.config.fill_view(ui.config.ctx, ui.view);
    ui.screen = ui.selector.select(ui.view.mode);
    ui.spectrum = SpectrumView{};
    if (ui.screen == Screen::Spectrum && ui.config.fill_spectrum) {
        const std::size_t count = ui.config.fill_spectrum(ui.config.ctx, ui.bins, ui.spectrum);
        ui.spectrum.rssi_dbm = std::span<const std::int8_t>(ui.bins).first(count < ui.bins.size() ? count : ui.bins.size());
    }
    if (ui.display) {
        ui.display->present(
            [](Canvas& canvas, void* ctx) {
                const auto& state = *static_cast<const UiState*>(ctx);
                render(canvas, state.screen, state.view, state.spectrum);
            },
            &ui);
    }
}

// Returns true when a gesture was handled.
bool poll_buttons(UiState& ui, std::uint32_t now) {
    bool any = false;
    for (std::uint8_t i = 0; i < ui.buttons.size(); ++i) {
        const std::int8_t pin = ui.board->button_gpio[i];
        if (pin == kNoPin) continue;
        const bool pressed = gpio_get_level(static_cast<gpio_num_t>(pin)) == 0;
        const auto gesture = ui.buttons[i].update(pressed, now);
        if (!gesture) continue;
        const ButtonEvent event{i, *gesture};
        const UiCommand command = command_for(event, ui.view.mode);
        ui.selector.on_command(command);
        if (ui.config.button_queue) xQueueSend(ui.config.button_queue, &event, 0);
        if (ui.config.on_button) ui.config.on_button(ui.config.ctx, event, command);
        any = true;
    }
    return any;
}

void ui_task(void* arg) {
    UiState& ui = *static_cast<UiState*>(arg);
    const bool has_buttons = ui.board->button_count() > 0;
    const std::uint32_t refresh_ms = ui.config.refresh_ms < 50 ? 50 : ui.config.refresh_ms;
    std::uint32_t last_refresh = now_ms() - refresh_ms;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        const std::uint32_t now = now_ms();
        const bool gesture = has_buttons && poll_buttons(ui, now);
        if (gesture || now - last_refresh >= refresh_ms) {
            refresh(ui);
            last_refresh = now;
        }
        // Buttons need the 10 ms sampling; without them the task only wakes to redraw.
        const std::uint32_t period_ms = has_buttons ? kSampleMs : refresh_ms;
        const TickType_t ticks = pdMS_TO_TICKS(period_ms);
        xTaskDelayUntil(&wake, ticks > 0 ? ticks : 1);
    }
}

}  // namespace

std::unique_ptr<Display> make_display(const BoardUiProfile& board, const UiConfig& config) {
    switch (board.display) {
        case DisplayKind::None: return nullptr;
        case DisplayKind::Ssd1306I2c:
            // Heltec v2 class: the display supply is switched by a GPIO (old "power_pout").
            if (board.power_gpio != kNoPin) {
                const auto pin = static_cast<gpio_num_t>(board.power_gpio);
                gpio_reset_pin(pin);
                gpio_set_direction(pin, GPIO_MODE_OUTPUT);
                gpio_set_level(pin, board.power_level ? 1 : 0);
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            return detail::make_ssd1306(board, config.i2c_bus);
        case DisplayKind::TftSpi: return detail::make_tft(board, config.tft_bus, config.tft_bus_shared);
    }
    return nullptr;
}

const BoardUiProfile& default_board_ui() {
#if CONFIG_CUF_UI_BOARD_TTGO_LORA32_V21
    return board_ui::kTtgoLora32V21;
#elif CONFIG_CUF_UI_BOARD_TTGO_V1_HELTEC
    return board_ui::kTtgoV1Heltec;
#elif CONFIG_CUF_UI_BOARD_TBEAM_07
    return board_ui::kTBeam07;
#elif CONFIG_CUF_UI_BOARD_TBEAM_1X
    return board_ui::kTBeam1x;
#elif CONFIG_CUF_UI_BOARD_M5_CORE_GRAY
    return board_ui::kM5CoreGray;
#elif CONFIG_CUF_UI_BOARD_M5_CORE2
    return board_ui::kM5Core2;
#elif CONFIG_CUF_UI_BOARD_CYD_ILI9341
    return board_ui::kCydIli9341;
#elif CONFIG_CUF_UI_BOARD_CYD_ST7789
    return board_ui::kCydSt7789;
#else
    return board_ui::kNone;
#endif
}

esp_err_t ui_start(const UiConfig& config) {
    if (!config.fill_view) return ESP_ERR_INVALID_ARG;
    if (g_started.exchange(true)) return ESP_ERR_INVALID_STATE;

    auto* ui = new (std::nothrow) UiState{};
    if (!ui) {
        g_started = false;
        return ESP_ERR_NO_MEM;
    }
    ui->config = config;
    ui->board = config.board ? config.board : &default_board_ui();
    ui->display = make_display(*ui->board, config);
    for (const std::int8_t pin : ui->board->button_gpio) {
        if (pin != kNoPin) setup_button(pin);
    }
    ESP_LOGI(kTag, "%s: display %s, %d button(s)", ui->board->name.data(),
             ui->display ? "ready" : "none", ui->board->button_count());

    if (!ui->display && ui->board->button_count() == 0) {
        delete ui;
        g_started = false;
        return ESP_ERR_NOT_FOUND;
    }
    if (xTaskCreate(ui_task, "cuf_ui", 4096, ui, 2, nullptr) != pdPASS) {
        delete ui;
        g_started = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

}  // namespace cuf::ui
