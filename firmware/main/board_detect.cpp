// SPDX-License-Identifier: GPL-3.0-or-later
// See board_detect.hpp. I2C addresses, chip ids and the power controller registers are those
// of rdz_ttgo_sonde (RX_FSK/src/Startup.cpp, RX_FSK/src/pmu.cpp, Hansi Reiser DL9RDZ and
// contributors, GPL-2.0-or-later); the code is new.
#include "board_detect.hpp"

#include <array>
#include <atomic>
#include <span>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "cuf/sx127x_regs.hpp"
#include "cuf/ui.hpp"

namespace cuf::app {

namespace {

constexpr char kTag[] = "cuf.board";

// RTC memory survives a panic or watchdog reset without a flash write on every boot.
constexpr std::uint64_t kBootTimeoutUs = 20'000'000;
RTC_NOINIT_ATTR volatile std::uint32_t bootRecord;
std::atomic<bool> bootPending{false};
esp_timer_handle_t bootTimer = nullptr;

void bootTimedOut(void *) {
    if (!bootPending.exchange(false)) return;
    bootRecord = markBoardBootTimeout(bootRecord);
    ESP_LOGE(kTag, "Boot did not finish in 20 seconds, restarting");
    esp_restart();
}

#if CONFIG_CUF_RADIO_SX127X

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

// The GPS module of a T-Beam: LDO3 on an AXP192 (bit 3), ALDO3 on an AXP2101 (voltage in
// register 0x94, enable bit 2 of 0x90; pmu.cpp "GNSS VDD 3300mV on ALDO3").
constexpr std::uint8_t kAxp192Ldo3Bit = 3;
constexpr std::uint8_t kAxp2101Aldo3Voltage = 0x94;
constexpr std::uint8_t kAxp2101Aldo3Bit = 2;

constexpr int kTimeoutMs = 50;

bool answers(i2c_master_bus_handle_t bus, std::uint8_t address) {
    return i2c_master_probe(bus, address, kTimeoutMs) == ESP_OK;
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
    // Consecutive registers.
    bool read(std::uint8_t reg, std::span<std::uint8_t> out) {
        return dev_ && i2c_master_transmit_receive(dev_, &reg, 1, out.data(), out.size(), kTimeoutMs) == ESP_OK;
    }
    bool write(std::uint8_t reg, std::uint8_t value) {
        const std::uint8_t frame[2] = {reg, value};
        return dev_ && i2c_master_transmit(dev_, frame, sizeof frame, kTimeoutMs) == ESP_OK;
    }
    bool update(std::uint8_t reg, int mask, int bits) {
        const int value = read(reg);
        if (value < 0) return false;
        const int desired = (value & ~mask) | bits;
        return desired == value || write(reg, static_cast<std::uint8_t>(desired));
    }

private:
    i2c_master_dev_handle_t dev_ = nullptr;
};

// Battery registers, as XPowersLib and pmu.cpp use them. AXP192: 0x00 bit 7 ACIN present, bit 5
// VBUS present; 0x01 bit 6 charging, bit 5 battery present; 0x82 ADC enable, bit 7 battery
// voltage, bit 6 battery current; results from 0x78: voltage 8+4 bits of 1.1 mV, charge and
// discharge current 8+5 bits of 0.5 mA; 0x5E its own temperature, 8+4 bits of 0.1 degrees from
// -144.7.
constexpr std::uint8_t kAxp192AdcEnable = 0x82;
constexpr std::uint8_t kAxp192BatteryResults = 0x78;
constexpr std::uint8_t kAxp192Temperature = 0x5E;
// AXP2101: 0x00 bit 5 VBUS good, bit 3 battery present; 0x01 bits 6..5 = 1 charging; 0x30 ADC
// enable, bit 0 battery voltage, bit 1 temperature sensor of the battery, bit 4 temperature of the
// chip, whose result is 0x3C, 6+8 bits, 22 + (7274 - n) / 20 degrees; 0x34 voltage 6+8 bits of 1 mV; 0xA4
// charge in percent. It does not measure the battery current.
constexpr std::uint8_t kAxp2101AdcEnable = 0x30;
constexpr std::uint8_t kAxp2101Voltage = 0x34;
constexpr std::uint8_t kAxp2101Percent = 0xA4;
constexpr std::uint8_t kAxp2101Temperature = 0x3C;

// Switches the measurements on. The T-Beam 1.2 has no temperature sensor on its battery, and the
// AXP2101 does not charge while it waits for one (pmu.cpp).
bool startBattery(Pmu &pmu, const BoardChoice &board) {
    const bool core2 = board.ui == &board_ui::kM5Core2;
    if (board.pmu == PmuKind::Axp192) {
        const int channels = core2 ? 0xF0 : 0xC0;
        return pmu.update(kAxp192AdcEnable, channels, channels);
    }
    return pmu.update(kAxp2101AdcEnable, core2 ? 0x11 : 0x13, 0x11);
}

std::optional<BatteryReading> batteryOf(Pmu &pmu, PmuKind kind) {
    const int status = pmu.read(0x00);
    const int mode = pmu.read(0x01);
    if (status < 0 || mode < 0) return std::nullopt;
    BatteryReading out;
    std::array<std::uint8_t, 2> warm{};
    if (kind == PmuKind::Axp192) {
        if (pmu.read(kAxp192Temperature, warm)) out.chipC = static_cast<float>(warm[0] << 4 | (warm[1] & 0x0F)) * 0.1F - 144.7F;
        out.external = (status & 0xA0) != 0;
        out.present = (mode & 0x20) != 0;
        out.charging = out.present && (mode & 0x40) != 0;
        std::array<std::uint8_t, 6> raw{};
        if (!out.present || !pmu.read(kAxp192BatteryResults, raw)) return out;
        out.volts = static_cast<float>(raw[0] << 4 | (raw[1] & 0x0F)) * 0.0011F;
        const int in = raw[2] << 5 | (raw[3] & 0x1F);
        const int from = raw[4] << 5 | (raw[5] & 0x1F);
        out.milliamps = static_cast<float>(in - from) * 0.5F;
    } else {
        if (pmu.read(kAxp2101Temperature, warm)) out.chipC = 22.0F + static_cast<float>(7274 - ((warm[0] & 0x3F) << 8 | warm[1])) / 20.0F;
        out.external = (status & 0x20) != 0;
        out.present = (status & 0x08) != 0;
        out.charging = out.present && (mode & 0x60) == 0x20;
        std::array<std::uint8_t, 2> raw{};
        if (!out.present || !pmu.read(kAxp2101Voltage, raw)) return out;
        out.volts = static_cast<float>((raw[0] & 0x3F) << 8 | raw[1]) * 0.001F;
        if (const int percent = pmu.read(kAxp2101Percent); percent >= 0 && percent <= 100) out.percent = percent;
    }
    return out;
}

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

// Switches the supply of a T-Beam's GPS module, which feeds nothing else.
void gpsRail(Pmu &pmu, PmuKind kind, bool on) {
    const bool old = kind == PmuKind::Axp192;
    const std::uint8_t reg = old ? kAxp192OutputCtl : kAxp2101LdoOnOff0;
    const int mask = 1 << (old ? kAxp192Ldo3Bit : kAxp2101Aldo3Bit);
    const int ctl = pmu.read(reg);
    bool ok = ctl >= 0;
    if (ok && ((ctl & mask) != 0) != on) {
        if (on && !old) {
            const int voltage = pmu.read(kAxp2101Aldo3Voltage);
            ok = voltage >= 0 && pmu.write(kAxp2101Aldo3Voltage, static_cast<std::uint8_t>((voltage & 0xE0) | kAxp2101Aldo3v3));
        }
        ok = ok && pmu.write(reg, static_cast<std::uint8_t>(on ? ctl | mask : ctl & ~mask));
    }
    if (ok) ESP_LOGI(kTag, "GPS supply is %s", on ? "on" : "off");
    else ESP_LOGW(kTag, "GPS supply could not be switched %s", on ? "on" : "off");
}

// Core2 uses LDO2 for the LCD and DCDC3 for the backlight. LDO3 feeds the buzzer.
void core2Power(Pmu &pmu, PmuKind chip) {
    bool ok;
    if (chip == PmuKind::Axp192) {
        constexpr int kLdo3v3 = (3300 - 1800) / 100;
        constexpr int kDcdc3v3 = (3300 - 700) / 25;
        constexpr int kLcdAndBoost = (1 << 1) | (1 << 2) | (1 << 6);
        ok = pmu.update(0x28, 0xF0, kLdo3v3 << 4) &&  // LDO2
             pmu.update(0x27, 0x7F, kDcdc3v3) &&     // DCDC3
             pmu.update(0x91, 0xF0, kLdo3v3 << 4) && // GPIO0 LDO voltage
             pmu.update(kAxp192OutputCtl, kLcdAndBoost, kLcdAndBoost);
    } else {
        // Core2 v1.1 uses ALDO4 for the panel supply and ALDO2 for panel and touch reset.
        constexpr int kPanelRails = (1 << 3) | (1 << 1);
        ok = pmu.update(0x95, 0x1F, kAxp2101Aldo3v3) &&
             pmu.update(kAxp2101Aldo2Voltage, 0x1F, kAxp2101Aldo3v3) &&
             pmu.update(kAxp2101LdoOnOff0, kPanelRails, kPanelRails);
    }
    if (ok) vTaskDelay(pdMS_TO_TICKS(20));
    ESP_LOG_LEVEL(ok ? ESP_LOG_INFO : ESP_LOG_WARN, kTag, "Core2 panel supplies %s", ok ? "ready" : "not ready");
}

i2c_master_bus_handle_t openCommonI2c() {
    i2c_master_bus_config_t cfg{};
    cfg.i2c_port = -1;
    cfg.sda_io_num = GPIO_NUM_21;
    cfg.scl_io_num = GPIO_NUM_22;
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt = 7;
    cfg.flags.enable_internal_pullup = 1;
    i2c_master_bus_handle_t bus = nullptr;
    if (const esp_err_t err = i2c_new_master_bus(&cfg, &bus); err != ESP_OK) {
        ESP_LOGW(kTag, "I2C on GPIO 21/22 not available (%s)", esp_err_to_name(err));
        return nullptr;
    }
    return bus;
}

BoardProbes probeCommon(i2c_master_bus_handle_t bus) {
    BoardProbes probes;
    if (!bus) return probes;
    // The common 21/22 probe is open drain. Check the Core markers before letting an AXP
    // identify a T-Beam: Core2 also has an AXP, but its rails mean different things. Retry
    // the markers before any PMU writes or push-pull outputs in case I2C is slow to start.
    for (int attempt = 0; attempt < 2; ++attempt) {
        probes.core2 = answers(bus, kBm8563Address);
        probes.coreGray = !probes.core2 && answers(bus, kBmm150Address);
        if (probes.core2 || probes.coreGray || attempt == 1) break;
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    if (!probes.coreGray && answers(bus, kAxpAddress)) {
        Pmu pmu(bus);
        const int id = pmu.read(kAxpChipIdReg);
        if (id == kAxp192ChipId) probes.pmu = PmuKind::Axp192;
        else if (id == kAxp2101ChipId) probes.pmu = PmuKind::Axp2101;
        else ESP_LOGW(kTag, "Unknown AXP chip ID %d", id);
    }
    if (!probes.core2 && !probes.coreGray && probes.pmu == PmuKind::None)
        probes.oled = answers(bus, kOledAddress);
    return probes;
}

void idleChipSelect(int pin) {
    const auto gpio = static_cast<gpio_num_t>(pin);
    gpio_reset_pin(gpio);
    gpio_set_level(gpio, 1);
    gpio_set_direction(gpio, GPIO_MODE_OUTPUT);
}

bool probeCydRadio(spi_host_device_t host) {
    spi_device_interface_config_t cfg{};
    cfg.clock_speed_hz = 1'000'000;
    cfg.spics_io_num = kRadioPinsCydTftBus.cs;
    cfg.queue_size = 1;
    spi_device_handle_t dev = nullptr;
    if (spi_bus_add_device(host, &cfg, &dev) != ESP_OK) return false;

    spi_transaction_t t{};
    t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
    t.length = 16;
    t.tx_data[0] = sx127x::kRegVersion;
    const bool found = spi_device_polling_transmit(dev, &t) == ESP_OK && t.rx_data[1] == sx127x::kChipVersion;
    spi_bus_remove_device(dev);
    idleChipSelect(kRadioPinsCydTftBus.cs);
    return found;
}

void prepareSelectedTft(BoardChoice &choice) {
    if (choice.ui->display != DisplayKind::TftSpi) return;
    if (choice.radioPins && choice.radioPins->sharing == RadioBusSharing::Display)
        idleChipSelect(choice.radioPins->cs);
    choice.tftBus = ui::prepare_tft_bus(*choice.ui);
}

#endif  // CONFIG_CUF_RADIO_SX127X

}  // namespace

bool beginBoardBoot() {
    const esp_reset_reason_t reset = esp_reset_reason();
    const bool fault = reset == ESP_RST_PANIC || reset == ESP_RST_INT_WDT ||
                       reset == ESP_RST_TASK_WDT || reset == ESP_RST_WDT;
    const auto attempt = nextBoardBoot(bootRecord, fault ? BootReset::Fault :
                                                   reset == ESP_RST_SW ? BootReset::Restart : BootReset::Normal);
    bootRecord = attempt.record;
    bootPending = true;

    // The timer task also runs when the boot task is stuck waiting on a driver.
    esp_timer_create_args_t timer{};
    timer.callback = bootTimedOut;
    timer.name = "cuf.boot";
    esp_err_t err = esp_timer_create(&timer, &bootTimer);
    if (err == ESP_OK) err = esp_timer_start_once(bootTimer, kBootTimeoutUs);
    if (err != ESP_OK) ESP_LOGW(kTag, "Boot deadline unavailable: %s", esp_err_to_name(err));
    return attempt.useAuto;
}

void finishBoardBoot() {
    if (!bootPending.exchange(false)) return;
    bootRecord = 0;
    if (bootTimer) {
        esp_timer_stop(bootTimer);
        esp_timer_delete(bootTimer);
        bootTimer = nullptr;
    }
}

std::optional<BatteryReading> readBattery([[maybe_unused]] const BoardChoice &board) {
#if CONFIG_CUF_RADIO_SX127X
    if (board.pmu == PmuKind::None || board.i2c == nullptr) return std::nullopt;
    static Pmu pmu(board.i2c);
    static bool started = false;
    if (!started) {
        started = startBattery(pmu, board);
        return std::nullopt;  // the first results come a moment later
    }
    return batteryOf(pmu, board.pmu);
#else
    return std::nullopt;
#endif
}

void detectBoard(BoardChoice &choice, const config::Board &requested, [[maybe_unused]] bool gps, bool recovery) {
    using enum config::BoardType;
    config::Board board = requested;
    board.type = boardTypeForBoot(requested.type, recovery);
    const BoardProfiles build{
        .ui = &ui::default_board_ui(),
#if CONFIG_CUF_RADIO_SX127X
        .radioPins = default_radio_pins(),
#else
        .radioPins = std::nullopt,
#endif
    };
    BoardProbes probes;
    choice.recovered = recovery;
    if (recovery) ESP_LOGW(kTag, "Three consecutive boots did not finish, using automatic board selection");

#if CONFIG_CUF_RADIO_SX127X
    // CYD and T-Beam 0.7 have no reliable markers. Only an explicit setting can select
    // their distinct pins. Auto uses the TTGO common wiring only after an OLED answers
    // or a T-Beam PMU is identified. With no marker, leave the pins alone for setup.
    if (board.type == TBeam || board.type == M5Core2 ||
        (board.type == Auto && (probesDefaultBoard(build) || build.ui == &board_ui::kTBeam1x ||
                                build.ui == &board_ui::kM5Core2))) {
        choice.i2c = openCommonI2c();
        probes = probeCommon(choice.i2c);
    }
    if (board.type == Cyd) {
        // Select lines idle before driving the TFT bus. Probe the display and the radio as
        // separate devices on that bus. The radio shares CS 27 between the two CYD wirings.
        idleChipSelect(kRadioPinsCydTftBus.cs);
        idleChipSelect(5);  // CYD SD slot, on the external radio pins
        choice.tftBus = ui::prepare_tft_bus(board_ui::kCydIli9341);
        if (choice.tftBus != SPI_HOST_MAX) {
            probes.cydSt7789 = ui::probe_st7789(choice.tftBus, board_ui::kCydIli9341);
            probes.cydRadioOnTft = probeCydRadio(choice.tftBus);
        }
    }
#endif

    static_cast<BoardProfiles &>(choice) = chooseBoard(board, build, probes, choice.customUi);
#if CONFIG_CUF_RADIO_SX127X
    if (choice.pmu != PmuKind::None) {
        Pmu pmu(choice.i2c);
        if (choice.ui == &board_ui::kM5Core2) {
            core2Power(pmu, choice.pmu);
        } else if (choice.ui == &board_ui::kTBeam1x) {
            radioRailOn(pmu, choice.pmu);
            gpsRail(pmu, choice.pmu, gps);
        }
    }
    if (choice.i2c && choice.pmu == PmuKind::None && choice.ui->display != DisplayKind::Ssd1306I2c) {
        i2c_del_master_bus(choice.i2c);
        choice.i2c = nullptr;
    }
    if (board.type != Cyd) prepareSelectedTft(choice);
#endif
    if (!build.radioPins && board.type != Auto)
        ESP_LOGW(kTag, "Board setting '%s' needs an SX127x build", config::to_string(board.type).data());
    if (choice.ui == &board_ui::kUnknown)
        ESP_LOGW(kTag, "No board marker answered. Select your board in Settings or USB setup.");
    const char *pmu = choice.pmu == PmuKind::Axp192 ? ", AXP192" : choice.pmu == PmuKind::Axp2101 ? ", AXP2101" : "";
    ESP_LOGI(kTag, "board: %s (%s%s)", choice.ui->name.data(),
             choice.detected ? "detected" : board.type == Auto ? "automatic" : "settings", pmu);
}

}  // namespace cuf::app
