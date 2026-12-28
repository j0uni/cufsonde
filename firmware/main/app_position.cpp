// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.hpp"

#include "esp_log.h"

namespace cuf::app {

namespace {
constexpr char kTag[] = "cuf";
}

void App::startFeeds() {
    const config::Outputs &out = settings_.outputs;
    const BoardUiProfile &board = *board_.ui;
    FeedConfig config;
    config.app = out.rdz_app && networkStarted_;
    config.hostName = settings_.station.name;
    if (out.chasemapper.enabled && networkStarted_) config.chaseHost = out.chasemapper.host;
    config.chasePort = out.chasemapper.port;
    config.sd = out.sd_card;
    config.sdPins = {board.sd_cs, board.sd_miso, board.sd_mosi, board.sd_sclk};
    if (out.sd_card && !config.sdPins.present()) ESP_LOGW(kTag, "outputs: this board has no SD card slot");
    if (!feeds_.start(config, [this](const AppPosition &position) { onAppPosition(position); })) ESP_LOGE(kTag, "outputs: no memory; app, Chasemapper and SD card are off");
}

void App::onAppPosition(const AppPosition &position) {
    hub_.setAppPosition(position, uptimeMs());
    requestState();
}

}  // namespace cuf::app
