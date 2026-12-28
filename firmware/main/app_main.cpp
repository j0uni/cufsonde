// SPDX-License-Identifier: GPL-3.0-or-later
// CUFSonde firmware entry point. Everything is in cuf::app::App (app.hpp).
#include <cstdlib>
#include <new>

#include "esp_log.h"

#include "app.hpp"

// The library's version asks the throwing one, which ends the program in a build without
// exceptions. With these, `new (std::nothrow)` gives null when memory is short.
void *operator new(std::size_t size, const std::nothrow_t &) noexcept { return std::malloc(size != 0 ? size : 1); }
void *operator new[](std::size_t size, const std::nothrow_t &) noexcept { return std::malloc(size != 0 ? size : 1); }

extern "C" void app_main() {
    // Lives for ever: the tasks it starts hold pointers into it.
    auto *app = new (std::nothrow) cuf::app::App();
    if (app == nullptr) {
        ESP_LOGE("cuf", "no memory for the application; nothing started");
        return;
    }
    app->boot();
}
