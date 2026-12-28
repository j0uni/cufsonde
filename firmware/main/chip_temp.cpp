// SPDX-License-Identifier: GPL-3.0-or-later
#include "chip_temp.hpp"

#include <cstdint>

#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#elif CONFIG_IDF_TARGET_ESP32
// In the radio library of ESP-IDF, which uses it itself, but in no header: the Arduino core
// reads it the same way. Whole degrees Fahrenheit.
extern "C" std::uint8_t temprature_sens_read();
#endif

namespace cuf::app {

std::optional<float> readChipTemperature() {
#if SOC_TEMP_SENSOR_SUPPORTED
    static temperature_sensor_handle_t sensor = nullptr;
    if (sensor == nullptr) {
        const temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&config, &sensor) != ESP_OK) {
            sensor = nullptr;
            return std::nullopt;
        }
        temperature_sensor_enable(sensor);
    }
    float celsius = 0;
    if (temperature_sensor_get_celsius(sensor, &celsius) != ESP_OK) return std::nullopt;
    return celsius;
#elif CONFIG_IDF_TARGET_ESP32
    const std::uint8_t raw = temprature_sens_read();
    // 128: no measurement, as while the radio sleeps between two beacons.
    if (raw == 128 || raw == 0 || raw == 255) return std::nullopt;
    return (static_cast<float>(raw) - 32.0F) / 1.8F;
#else
    return std::nullopt;
#endif
}

}  // namespace cuf::app
