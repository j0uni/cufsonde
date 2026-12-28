// SPDX-License-Identifier: GPL-3.0-or-later
// See board_detect.hpp. I2C addresses, chip ids and the power controller registers are those
// of rdz_ttgo_sonde (RX_FSK/src/Startup.cpp, RX_FSK/src/pmu.cpp, Hansi Reiser DL9RDZ and
// contributors, GPL-2.0-or-later); the code is new. Run on a T-Beam 1.x.
#include "board_detect.hpp"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "cuf/ui.hpp"

namespace cuf::app {

namespace {

constexpr char kTag[] = "cuf.board";

#if CONFIG_CUF_RADIO_SX127X
constexpr const RadioPins &kBuildRadioPins =
#if CONFIG_CUF_RADIO_PINS_M5_CORE2
    kRadioPinsM5Core2;
#elif CONFIG_CUF_RADIO_PINS_M5_CORE_GRAY
    kRadioPinsM5CoreGray;
#elif CONFIG_CUF_RADIO_PINS_CYD_TFT_BUS
    kRadioPinsCydTftBus;
#elif CONFIG_CUF_RADIO_PINS_CYD_EXTERNAL
    kRadioPinsCydExternal;
#else
    kRadioPinsTtgo;
#endif
#endif

#if CONFIG_CUF_UI_BOARD_TTGO_LORA32_V21 && CONFIG_CUF_RADIO_PINS_TTGO

// Startup.cpp:20-23 and pmu.h.
constexpr std::uint8_t kAxpAddress = 0x34;     // AXP192 and AXP2101
constexpr std::uint8_t kBm8563Address = 0x51;  // RTC: M5Stack Core2
constexpr std::uint8_t kBmm150Address = 0x10;  // magnetometer: M5Stack Core Gray
constexpr std::uint8_t kOledAddress = 0x3C;

// pmu.cpp: register 0x03 reads 0x03 on an AXP192 and 0x4A on an AXP2101.
constexpr std::uint8_t kAxpChipIdReg = 0x03;
constexpr std::uint8_t kAxp192ChipId = 0x03;
constexpr std::uint8_t kAxp2101ChipId = 0x4A;

// AXP192, T-Beam 1.0/1.1: LDO2 is the LoRa supply; output enable is bit 2 of register 0x12
// (pmu.cpp "LDO23_DC123_EXT_CTL", enableLDO2()).
constexpr std::uint8_t kAxp192OutputCtl = 0x12;
constexpr std::uint8_t kAxp192Ldo2Bit = 2;

// AXP2101, T-Beam 1.2: ALDO2 is the LoRa supply; voltage in bits 4..0 of register 0x93 in
// 100 mV steps from 500 mV, enable is bit 1 of register 0x90 (pmu.cpp AXP2101PMU::init()).
constexpr std::uint8_t kAxp2101LdoOnOff0 = 0x90;
constexpr std::uint8_t kAxp2101Aldo2Voltage = 0x93;
constexpr std::uint8_t kAxp2101Aldo2Bit = 1;
constexpr std::uint8_t kAxp2101Aldo3v3 = (3300 - 500) / 100;

constexpr int kTimeoutMs = 50;

bool answers(i2c_master_bus_handle_t bus, std::uint8_t address) {
    return i2c_master_probe(bus, address, kTimeoutMs) == ESP_OK;
}

// The old firmware asked twice: "T-Beam 1.0 sometimes has no working I2C after power up".
bool answersRetry(i2c_master_bus_handle_t bus, std::uint8_t address) {
    if (answers(bus, address)) return true;
    vTaskDelay(pdMS_TO_TICKS(400));
    return answers(bus, address);
}

class Pmu {
public:
    Pmu(i2c_master_bus_handle_t bus) {
        i2c_device_config_t cfg{};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = kAxpAddress;
        cfg.scl_speed_hz = 100000;
        if (i2c_master_bus_add_device(bus, &cfg, &dev_) != ESP_OK) dev_ = nullptr;
    }
    ~Pmu() {
        if (dev_) i2c_master_bus_rm_device(dev_);
    }
    Pmu(const Pmu &) = delete;
    Pmu &operator=(const Pmu &) = delete;

    // Register value, or -1.
    int read(std::uint8_t reg) {
        std::uint8_t value = 0;
        if (!dev_ || i2c_master_transmit_receive(dev_, &reg, 1, &value, 1, kTimeoutMs) != ESP_OK) return -1;
        return value;
    }
    bool write(std::uint8_t reg, std::uint8_t value) {
        const std::uint8_t frame[2] = {reg, value};
        return dev_ && i2c_master_transmit(dev_, frame, sizeof frame, kTimeoutMs) == ESP_OK;
    }

private:
    i2c_master_dev_handle_t dev_ = nullptr;
};

// Makes sure the radio has power on a T-Beam 1.x. Only an output that is off is touched.
void radioRailOn(Pmu &pmu, PmuKind kind) {
    if (kind == PmuKind::Axp192) {
        const int ctl = pmu.read(kAxp192OutputCtl);
        if (ctl < 0) {
            ESP_LOGW(kTag, "AXP192: output control not readable, radio supply left as it is");
        } else if (ctl & (1 << kAxp192Ldo2Bit)) {
            ESP_LOGI(kTag, "AXP192: radio supply (LDO2) is on");
        } else if (pmu.write(kAxp192OutputCtl, static_cast<std::uint8_t>(ctl | (1 << kAxp192Ldo2Bit)))) {
            ESP_LOGW(kTag, "AXP192: radio supply (LDO2) was off, switched on");
            vTaskDelay(pdMS_TO_TICKS(20));
        } else {
            ESP_LOGE(kTag, "AXP192: radio supply (LDO2) is off and could not be switched on");
        }
    } else if (kind == PmuKind::Axp2101) {
        const int ctl = pmu.read(kAxp2101LdoOnOff0);
        if (ctl < 0) {
            ESP_LOGW(kTag, "AXP2101: LDO control not readable, radio supply left as it is");
        } else if (ctl & (1 << kAxp2101Aldo2Bit)) {
            ESP_LOGI(kTag, "AXP2101: radio supply (ALDO2) is on");
        } else {
            const int voltage = pmu.read(kAxp2101Aldo2Voltage);
            const bool ok = voltage >= 0 &&
                            pmu.write(kAxp2101Aldo2Voltage, static_cast<std::uint8_t>((voltage & 0xE0) | kAxp2101Aldo3v3)) &&
                            pmu.write(kAxp2101LdoOnOff0, static_cast<std::uint8_t>(ctl | (1 << kAxp2101Aldo2Bit)));
            if (ok) {
                ESP_LOGW(kTag, "AXP2101: radio supply (ALDO2) was off, set to 3.3 V and switched on");
                vTaskDelay(pdMS_TO_TICKS(20));
            } else {
                ESP_LOGE(kTag, "AXP2101: radio supply (ALDO2) is off and could not be switched on");
            }
        }
    }
}

void refine(BoardChoice &choice) {
    const BoardUiProfile &base = *choice.ui;
    i2c_master_bus_config_t cfg{};
    cfg.i2c_port = -1;
    cfg.sda_io_num = static_cast<gpio_num_t>(base.oled_sda);
    cfg.scl_io_num = static_cast<gpio_num_t>(base.oled_scl);
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt = 7;
    cfg.flags.enable_internal_pullup = 1;
    i2c_master_bus_handle_t bus = nullptr;
    if (const esp_err_t err = i2c_new_master_bus(&cfg, &bus); err != ESP_OK) {
        ESP_LOGW(kTag, "I2C on SDA %d SCL %d not available (%s): board not probed", base.oled_sda,
                 base.oled_scl, esp_err_to_name(err));
        return;
    }
    choice.i2c = bus;

    const bool pmuAnswers = answersRetry(bus, kAxpAddress);
    const bool core2 = answers(bus, kBm8563Address);
    const bool coreGray = answers(bus, kBmm150Address);
    choice.oledAnswered = answers(bus, kOledAddress);

    if (core2 || coreGray) {
        ESP_LOGW(kTag, "I2C chip 0x%02x answers: this looks like an M5Stack Core%s, but the build is for %s; "
                       "radio and display are on other pins there, build with that board's profile",
                 core2 ? kBm8563Address : kBmm150Address, core2 ? "2" : " Gray", base.name.data());
        return;
    }
    if (!pmuAnswers) return;

    Pmu pmu(bus);
    const int id = pmu.read(kAxpChipIdReg);
    if (id == kAxp192ChipId) choice.pmu = PmuKind::Axp192;
    else if (id == kAxp2101ChipId) choice.pmu = PmuKind::Axp2101;
    else {
        ESP_LOGW(kTag, "I2C 0x34 answers with unknown chip id %d: not treated as a T-Beam", id);
        return;
    }
    choice.ui = &board_ui::kTBeam1x;
    choice.detected = true;
    radioRailOn(pmu, choice.pmu);
    // The OLED of a T-Beam hangs on a supply that may just have come up.
    if (!choice.oledAnswered) {
        vTaskDelay(pdMS_TO_TICKS(100));
        choice.oledAnswered = answers(bus, kOledAddress);
    }
}

#endif  // TTGO LoRa32 v2.1 build

}  // namespace

BoardChoice detectBoard() {
    BoardChoice choice;
    choice.ui = &ui::default_board_ui();
#if CONFIG_CUF_RADIO_SX127X
    choice.radioPins = &kBuildRadioPins;
#endif
#if CONFIG_CUF_UI_BOARD_TTGO_LORA32_V21 && CONFIG_CUF_RADIO_PINS_TTGO
    refine(choice);
#endif
    const char *pmu = choice.pmu == PmuKind::Axp192 ? ", AXP192" : choice.pmu == PmuKind::Axp2101 ? ", AXP2101" : "";
    ESP_LOGI(kTag, "board: %s (%s%s%s)", choice.ui->name.data(),
             choice.detected ? "detected" : "build profile", pmu,
             choice.i2c == nullptr ? "" : choice.oledAnswered ? ", OLED answers" : ", no OLED answer");
    return choice;
}

}  // namespace cuf::app
