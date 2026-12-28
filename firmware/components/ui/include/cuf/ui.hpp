// SPDX-License-Identifier: GPL-3.0-or-later
// Entry point of the display and button task. The app fills a StatusView on request and
// receives button gestures; everything else (panel, layout, debounce) stays inside ui.
//
//   cuf::ui::UiConfig cfg;
//   cfg.ctx = &app;
//   cfg.fill_view = [](void* ctx, cuf::ui::StatusView& v) { static_cast<App*>(ctx)->fill(v); };
//   cfg.on_button = [](void* ctx, cuf::ui::ButtonEvent e, cuf::ui::UiCommand c) { ... };
//   cuf::ui::ui_start(cfg);
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "cuf/board_ui.hpp"
#include "cuf/ui/buttons.hpp"
#include "cuf/ui/screens.hpp"
#include "cuf/ui/status_view.hpp"

namespace cuf::ui {

struct UiConfig {
    // Display and button wiring; nullptr = the profile chosen in Kconfig (default_board_ui()).
    const BoardUiProfile* board = nullptr;

    // Passed back to every callback. All callbacks run in the UI task.
    void* ctx = nullptr;

    // Required. Fill `view` with the current state; called every refresh and after a button
    // gesture. Must not block for long.
    void (*fill_view)(void* ctx, StatusView& view) = nullptr;

    // Optional, called while the spectrum screen is shown. Write up to bins.size() RSSI
    // values (dBm, low frequency first) and the axis into `axis` (its rssi_dbm span is set
    // by the UI); return how many were written.
    std::size_t (*fill_spectrum)(void* ctx, std::span<std::int8_t> bins, SpectrumView& axis) = nullptr;

    // Optional. A finished gesture and what it asks for in the current mode. The UI has
    // already switched its own screen; the app changes the receiver mode.
    void (*on_button)(void* ctx, ButtonEvent event, UiCommand command) = nullptr;

    // Optional queue of ButtonEvent items (xQueueCreate(n, sizeof(cuf::ui::ButtonEvent))).
    // Sent without waiting; an event is dropped when the queue is full.
    QueueHandle_t button_queue = nullptr;

    std::uint32_t refresh_ms = 500;

    // Existing I2C bus for the OLED (boards with a PMU on the same pins); nullptr = own bus.
    i2c_master_bus_handle_t i2c_bus = nullptr;

    // The application prepares the TFT bus before adding the TFT or a radio on the same pins.
    spi_host_device_t tft_bus = SPI_HOST_MAX;
    bool tft_bus_shared = false;
};

// The board startup owns this bus for the life of the app. A failed initialization returns
// SPI_HOST_MAX. Probe the CYD panel before adding the runtime devices.
spi_host_device_t prepare_tft_bus(const BoardUiProfile& board);
bool probe_st7789(spi_host_device_t host, const BoardUiProfile& board);

// Profile selected by CONFIG_CUF_UI_BOARD_*.
const BoardUiProfile& default_board_ui();

// Starts the UI task once. ESP_ERR_INVALID_ARG without fill_view, ESP_ERR_INVALID_STATE when
// already started, ESP_ERR_NOT_FOUND when the board has neither a working display nor a
// button (nothing is started then), ESP_ERR_NO_MEM when the task could not be created.
esp_err_t ui_start(const UiConfig& config);

}  // namespace cuf::ui
