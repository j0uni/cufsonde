// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/radio_factory.hpp"

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_CUF_RADIO_SX127X
#include "cuf/board_radio.hpp"
#include "cuf/sx127x.hpp"
#endif

namespace cuf {

namespace {
const char *const kTag = "radio";
}

#if CONFIG_CUF_RADIO_SX127X

std::unique_ptr<Radio> makeBoardRadio() {
    Sx127xConfig config;
    config.pins = default_radio_pins();
    config.frequencyCorrectionHz = CONFIG_CUF_RADIO_FREQ_CORRECTION_HZ;
    std::unique_ptr<Sx127x> radio = Sx127x::create(config);
    if (!radio) {
        return nullptr;
    }
    if (radio->start() != RadioStatus::Ok) {
        ESP_LOGE(kTag, "SX127x did not answer on the '%.*s' pins",
                 static_cast<int>(config.pins.board.size()), config.pins.board.data());
        return nullptr;
    }
    return radio;
}

#else

std::unique_ptr<Radio> makeBoardRadio() {
    ESP_LOGW(kTag, "no driver for this build's radio chip yet");
    return nullptr;
}

#endif

}  // namespace cuf
