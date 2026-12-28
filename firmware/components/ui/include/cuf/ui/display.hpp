// SPDX-License-Identifier: GPL-3.0-or-later
// A physical display. The screen code never sees the panel: it draws into the Canvas that
// present() hands to the callback, and the backend decides how often the callback runs
// (once for the OLED frame buffer, once per band for the TFT).
#pragma once

#include <memory>

#include "cuf/board_ui.hpp"
#include "cuf/ui/canvas.hpp"

namespace cuf::ui {

class Display {
public:
    using DrawFn = void (*)(Canvas& canvas, void* ctx);

    virtual ~Display() = default;
    virtual int width() const = 0;
    virtual int height() const = 0;
    // Renders one frame through `draw` and sends what changed since the last frame.
    // `draw` must produce the same picture every time it is called within one present().
    // Returns false when the panel could not be written (already logged).
    virtual bool present(DrawFn draw, void* ctx) = 0;
};

// Brings up the display of a board profile. Returns nullptr when the profile has no display
// or the panel did not answer (logged). `shared_i2c_bus` is an i2c_master_bus_handle_t the
// OLED should use instead of creating its own bus (boards with a PMU on the same pins), or
// nullptr.
std::unique_ptr<Display> make_display(const BoardUiProfile& board, void* shared_i2c_bus = nullptr);

}  // namespace cuf::ui
