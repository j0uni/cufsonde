// SPDX-License-Identifier: GPL-3.0-or-later
// Display and buttons: the three callbacks of cuf::ui::UiConfig. They run on the UI task.
#include <algorithm>
#include <cmath>

#include "app.hpp"

namespace cuf::app {

void App::fillView(void *self, ui::StatusView &view) {
    App &app = *static_cast<App *>(self);
    app.hub_.fillView(view, static_cast<std::uint32_t>(uptimeMs()));
}

// The display has fewer or more columns than the sweep has bins: each column shows the
// strongest bin that falls into it.
std::size_t App::fillSpectrum(void *self, std::span<std::int8_t> bins, ui::SpectrumView &axis) {
    App &app = *static_cast<App *>(self);
    int floorDbm = -125;
    {
        const std::lock_guard lock(app.settingsMutex_);
        floorDbm = app.settings_.spectrum.noise_floor_dbm;
    }
    axis.floor_dbm = static_cast<std::int8_t>(std::clamp(floorDbm, -128, 0));

    const std::lock_guard lock(app.spectrumMutex_);
    if (!app.spectrum_ || app.spectrum_->sequence == 0 || bins.empty()) return 0;
    const Spectrum &sp = *app.spectrum_;
    const std::size_t have = std::min<std::size_t>(sp.bins, sp.dbm.size());
    if (have == 0) return 0;
    const std::size_t columns = std::min(bins.size(), have);
    for (std::size_t c = 0; c < columns; ++c) {
        const std::size_t first = c * have / columns;
        const std::size_t last = std::max(first + 1, (c + 1) * have / columns);
        float level = sp.dbm[first];
        for (std::size_t i = first + 1; i < last && i < have; ++i) level = std::max(level, sp.dbm[i]);
        bins[c] = static_cast<std::int8_t>(std::clamp(std::lround(level), -128L, 0L));
    }
    axis.start_hz = sp.binCentreHz(0);
    axis.step_hz = static_cast<std::uint32_t>(std::uint64_t(sp.binHz) * have / columns);
    return columns;
}

void App::onButton(void *self, ui::ButtonEvent, ui::UiCommand command) {
    App &app = *static_cast<App *>(self);
    const Routed routed = routeButton(command);
    if (routed.kind == Routed::Kind::Receiver) app.post(routed.command);
}

}  // namespace cuf::app
