// SPDX-License-Identifier: GPL-3.0-or-later
// SX127x on an ESP32: Sx127xCore (the register-level driver) on the ESP-IDF SPI master
// driver. ESP-IDF builds only; host tests use Sx127xCore with a simulated chip.
#pragma once

#include <cstdint>
#include <memory>

#include "cuf/board_radio.hpp"
#include "cuf/sx127x_core.hpp"

namespace cuf {

struct Sx127xConfig {
    RadioPins pins = kRadioPinsTtgo;

    // ESP-IDF spi_host_device_t. -1: SPI3_HOST, the controller rdz used for the radio on every
    // board. A display or SD card on the same pins must use the same controller.
    int spiHost = -1;

    // Use the already configured host. The owner must keep it alive until the radio is gone.
    bool joinSpiBus = false;

    // SPI clock. Its harmonics must stay off the sonde channels: 1 MHz puts one on every whole
    // MHz (403.000 MHz ...), and on a T-Beam 1.x each FIFO read then cost about one wrong bit
    // of a weak signal. 8 MHz has harmonics at 400 and 408 MHz only. rdz used 10 MHz, which
    // this board cannot read without inputDelayNs (measured 2026-12-27: 0 errors in 4000
    // write/read pairs from 0.5 to 8 MHz, all wrong at 10 MHz with delay 0 or 10 ns).
    std::uint32_t clockHz = 8000000;

    // ESP-IDF spi_device_interface_config_t::input_delay_ns: time from the clock edge to
    // valid data on MISO, used by the driver to place its sampling point.
    int inputDelayNs = 25;

    // Added to every tuned frequency (see Sx127xCore::setFrequencyCorrectionHz()).
    std::int32_t frequencyCorrectionHz = 0;

    // FreeRTOS mutex (SemaphoreHandle_t) taken around every SPI transfer, or nullptr.
    // Needed only when something drives the same pins without going through the ESP-IDF SPI
    // master driver (rdz's own DMA display driver did). Devices that are added to the same
    // controller with spi_bus_add_device() are kept apart by ESP-IDF and need no mutex.
    void *busLock = nullptr;
};

class Sx127x final : public Sx127xCore {
public:
    // Sets up the SPI controller (or joins the bus designated by joinSpiBus),
    // adds the radio as a device on it and prepares the reset pin. Does not talk to the chip.
    // Returns nullptr if the SPI set-up fails (logged).
    static std::unique_ptr<Sx127x> create(const Sx127xConfig &config);

    ~Sx127x() override;

    // begin() with the retries rdz startupRadio() made: up to `attempts` times, 500 ms apart.
    // Ok when the chip answered and is in FSK standby.
    RadioStatus start(int attempts = 10);

private:
    explicit Sx127x(std::unique_ptr<RegisterBus> bus);

    std::unique_ptr<RegisterBus> bus_;
};

}  // namespace cuf
