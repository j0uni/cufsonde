/*
 * Functions for using SX127x in FSK mode (mainly receive)
 * Copyright (C) 2019 Hansi Reiser, dl9rdz
 *
 * Partially based on the SX1278 libraray for managing Semtech modules
 *  Copyright (C) 2015 Wireless Open Source
 *  http://wirelessopensource.com
 *
 *  SPDX-License-Identifier:    LGPL-2.1-or-later
 *
 * Ported for CUFSonde 0.2 from rdz_ttgo_sonde RX_FSK/src/SX1278FSK.cpp: the SPI set-up of
 * SX1278FSK::setup() and the register transfer of transferRegister(). The FIFO burst read,
 * the optional reset pin and the delay are new.
 */
#include "cuf/sx127x.hpp"

#include <algorithm>
#include <array>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "cuf/sx127x_regs.hpp"

namespace cuf {

namespace {

const char *const kTag = "sx127x";

class SpiRegisterBus final : public RegisterBus {
public:
    SpiRegisterBus(spi_host_device_t host, bool ownsBus, spi_device_handle_t device,
                   int resetPin, int csPin, SemaphoreHandle_t lock)
        : host_(host), ownsBus_(ownsBus), device_(device), resetPin_(resetPin), csPin_(csPin), lock_(lock) {}

    ~SpiRegisterBus() override {
        spi_bus_remove_device(device_);
        if (ownsBus_) {
            spi_bus_free(host_);
        } else {
            // Removing the device releases its GPIO. The TFT may still clock this bus.
            const auto cs = static_cast<gpio_num_t>(csPin_);
            gpio_set_level(cs, 1);
            gpio_set_direction(cs, GPIO_MODE_OUTPUT);
        }
    }

    std::uint8_t read(std::uint8_t reg) override {
        return transfer(static_cast<std::uint8_t>(reg & 0x7F), 0x00);
    }

    void write(std::uint8_t reg, std::uint8_t value) override {
        transfer(static_cast<std::uint8_t>(reg | 0x80), value);  // bit 7 set: write
    }

    void readFifo(std::span<std::uint8_t> out) override {
        while (!out.empty()) {
            const std::size_t n = std::min(out.size(), sx127x::kFifoLevelBytes);
            // A shared TFT bus uses DMA. Align the buffers and leave room for the final
            // word of DMA RX; only clock the requested bytes out of the chip's FIFO.
            constexpr std::size_t kBufferBytes = (sx127x::kFifoLevelBytes + 4) / 4 * 4;
            alignas(4) std::array<std::uint8_t, kBufferBytes> tx{};  // address 0x00, read
            alignas(4) std::array<std::uint8_t, kBufferBytes> rx{};
            spi_transaction_t t = {};
            t.length = 8 * (n + 1);
            t.tx_buffer = tx.data();
            t.rx_buffer = rx.data();
            take();
            spi_device_polling_transmit(device_, &t);
            give();
            std::copy_n(rx.begin() + 1, n, out.begin());
            out = out.subspan(n);
        }
    }

    void reset() override {
        if (resetPin_ < 0) {
            return;
        }
        // Datasheet: hold NRESET low for more than 100 us, then wait 5 ms.
        gpio_set_level(static_cast<gpio_num_t>(resetPin_), 0);
        delayUs(1000);
        gpio_set_level(static_cast<gpio_num_t>(resetPin_), 1);
        delayUs(6000);
    }

    void delayUs(std::uint32_t us) override {
        // vTaskDelay(n) blocks for n-1 to n ticks, so sleep the whole ticks that fit and
        // spin for the rest (below one tick for the short waits the driver uses).
        const std::int64_t end = esp_timer_get_time() + us;
        const std::uint32_t tickUs = portTICK_PERIOD_MS * 1000;
        if (us >= tickUs) {
            vTaskDelay(us / tickUs);
        }
        const std::int64_t left = end - esp_timer_get_time();
        if (left > 0) {
            esp_rom_delay_us(static_cast<std::uint32_t>(left));
        }
    }

private:
    // Transfers one register (address and data byte); returns the byte sent by the chip.
    std::uint8_t transfer(std::uint8_t address, std::uint8_t data) {
        spi_transaction_t t = {};
        t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        t.length = 16;
        t.tx_data[0] = address;
        t.tx_data[1] = data;
        take();
        spi_device_polling_transmit(device_, &t);
        give();
        return t.rx_data[1];
    }

    void take() {
        if (lock_) {
            while (xSemaphoreTake(lock_, portMAX_DELAY) != pdPASS) {
            }
        }
    }

    void give() {
        if (lock_) {
            xSemaphoreGive(lock_);
        }
    }

    spi_host_device_t host_;
    bool ownsBus_;
    spi_device_handle_t device_;
    int resetPin_;
    int csPin_;
    SemaphoreHandle_t lock_;
};

}  // namespace

std::unique_ptr<Sx127x> Sx127x::create(const Sx127xConfig &config) {
    const spi_host_device_t host =
        config.spiHost < 0 ? SPI3_HOST : static_cast<spi_host_device_t>(config.spiHost);
    const RadioPins &pins = config.pins;
    ESP_LOGI(kTag, "SPI host %d: sck=%d miso=%d mosi=%d cs=%d reset=%d", static_cast<int>(host),
             pins.sck, pins.miso, pins.mosi, pins.cs, pins.reset);

    if (pins.reset >= 0) {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << pins.reset;
        io.mode = GPIO_MODE_OUTPUT;
        gpio_set_level(static_cast<gpio_num_t>(pins.reset), 1);
        if (gpio_config(&io) != ESP_OK) {
            ESP_LOGE(kTag, "reset pin %d cannot be an output", pins.reset);
            return nullptr;
        }
    }

    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = pins.mosi;
    buscfg.miso_io_num = pins.miso;
    buscfg.sclk_io_num = pins.sck;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.data4_io_num = -1;
    buscfg.data5_io_num = -1;
    buscfg.data6_io_num = -1;
    buscfg.data7_io_num = -1;
    const bool ownsBus = !config.joinSpiBus;
    if (ownsBus) {
        const esp_err_t err = spi_bus_initialize(host, &buscfg, SPI_DMA_DISABLED);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "SPI bus set-up failed: %s", esp_err_to_name(err));
            return nullptr;
        }
    }

    spi_device_interface_config_t devcfg = {};
    devcfg.mode = 0;
    devcfg.clock_speed_hz = static_cast<int>(config.clockHz);
    devcfg.input_delay_ns = config.inputDelayNs;
    devcfg.spics_io_num = pins.cs;
    devcfg.cs_ena_posttrans = 2;  // SX127x needs 100 ns NSS hold time
    devcfg.queue_size = 1;
    spi_device_handle_t device = nullptr;
    const esp_err_t err = spi_bus_add_device(host, &devcfg, &device);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "SPI device set-up failed: %s", esp_err_to_name(err));
        if (ownsBus) {
            spi_bus_free(host);
        }
        return nullptr;
    }

    auto bus = std::make_unique<SpiRegisterBus>(host, ownsBus, device, pins.reset, pins.cs,
                                                static_cast<SemaphoreHandle_t>(config.busLock));
    std::unique_ptr<Sx127x> radio(new Sx127x(std::move(bus)));
    radio->setFrequencyCorrectionHz(config.frequencyCorrectionHz);
    return radio;
}

// The base class only keeps the reference; the bus is not used before construction ends.
Sx127x::Sx127x(std::unique_ptr<RegisterBus> bus) : Sx127xCore(*bus), bus_(std::move(bus)) {}

Sx127x::~Sx127x() = default;

RadioStatus Sx127x::start(int attempts) {
    for (int i = 1; i <= attempts; i++) {
        if (begin() == RadioStatus::Ok) {
            ESP_LOGI(kTag, "SX127x ready (attempt %d)", i);
            return RadioStatus::Ok;
        }
        ESP_LOGW(kTag, "SX127x not ready (attempt %d of %d)", i, attempts);
        if (i < attempts) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    return RadioStatus::HardwareError;
}

}  // namespace cuf
