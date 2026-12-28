// SPDX-License-Identifier: GPL-3.0-or-later
// CUFSonde hardware bring-up test. Prints one line per check on the console:
//   radio chip answers on SPI, RSSI sweep 400-406 MHz with peaks, RS41-profile listening on
//   the strongest peak (bytes after a sync word are real sonde data), OLED status screen.
#include <array>
#include <cinttypes>
#include <cstdio>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"

#include "board_detect.hpp"
#include "test_tx.hpp"
#include "cuf/decoders/rs41.hpp"
#include "cuf/rx_session.hpp"
#include "cuf/board.hpp"
#include "cuf/radio_factory.hpp"
#include "cuf/sx127x.hpp"
#include "esp_random.h"
#include "esp_timer.h"
#include "cuf/receiver_task.hpp"
#include "cuf/spectrum.hpp"
#include "cuf/ui.hpp"

namespace {
constexpr char kTag[] = "bench";

// 0: the driver default. Another value repeats the tests with that SPI clock.
constexpr std::uint32_t kBenchSpiHz = 0;

cuf::ui::StatusView g_view;  // written by the main task, read by the UI task (plain values)
cuf::Spectrum g_spectrum;

cuf::RadioProfile rs41Profile() {
    // decoder.hpp table: RS41 4800 bit/s, RX 6300 Hz, AFC 12500 Hz, 8-byte sync, 312 B frame.
    cuf::RadioProfile p;
    p.bitRate = 4800;
    p.rxBandwidthHz = 6300;
    p.afcBandwidthHz = 12500;
    p.sync = cuf::SyncWord{0x08, 0x6D, 0x53, 0x88, 0x44, 0x69, 0x48, 0x1F};
    p.preamblePattern = cuf::PreamblePattern::OneZero;
    p.preamble = {.enabled = true, .lengthBits = 16, .toleranceQuarterBits = 8};
    p.afc = cuf::AfcMode::Auto;
    p.autoGain = true;
    p.frameLength = 312;
    return p;
}

void probeOpMode();
void peekRadio(const char* when);

void listen(cuf::Radio& radio, cuf::Clock& clock, std::uint32_t hz, std::uint32_t ms) {
    const int c = static_cast<int>(radio.configure(rs41Profile()));
    const int f = static_cast<int>(radio.setFrequency(hz));
    const int r = static_cast<int>(radio.startReceive());
    if (c != 0 || f != 0 || r != 0) {
        ESP_LOGE(kTag, "RS41 listen: configure=%d setFrequency=%d startReceive=%d", c, f, r);
        probeOpMode();
        return;
    }
    std::array<std::uint8_t, 64> buf{};
    std::size_t total = 0;
    unsigned frames = 0;
    bool preamble = false;
    float rssi = 0;
    const std::uint32_t start = clock.nowMs();
    float rssiMin = 0, rssiMax = -200;
    bool peeked = false;
    while (clock.nowMs() - start < ms) {
        (void)peeked;
        const std::size_t n = radio.read(buf);
        const cuf::RxStatus st = radio.status();
        preamble = preamble || st.preambleDetected;
        if (n > 0 && total == 0) {
            std::printf("BENCH first bytes after sync:");
            for (std::size_t i = 0; i < n && i < 16; ++i) std::printf(" %02X", buf[i]);
            std::printf("\n");
        }
        total += n;
        if (st.frameComplete && n == 0) {
            ++frames;
            radio.startReceive();
        }
        rssi = radio.rssiDbm();
        rssiMin = rssi < rssiMin ? rssi : rssiMin;
        rssiMax = rssi > rssiMax ? rssi : rssiMax;
        if (n == 0) clock.sleepMs(5);
    }
    const auto afc = radio.afcHz();
    radio.standby();
    std::printf("BENCH rs41-listen %.3f MHz %" PRIu32 " ms: preamble=%d bytes=%u frames=%u rssi=%.1f dBm afc=%ld Hz\n",
                hz / 1e6, ms, preamble ? 1 : 0, static_cast<unsigned>(total), frames, static_cast<double>(rssi),
                afc ? static_cast<long>(*afc) : 0L);
    std::printf("BENCH rs41-listen rssi min %.1f max %.1f dBm\n", static_cast<double>(rssiMin), static_cast<double>(rssiMax));
    g_view.rssi_dbm = rssi;
}

// Raw chip identification on the TTGO/T-Beam radio pins, used when the SX127x driver gets no
// answer: SX127x RegVersion (0x42, expects 0x12) and the SX126x device string at 0x0320.
void probeAt(int hz, int posttrans) {
    spi_device_interface_config_t dev = {};
    dev.mode = 0; dev.clock_speed_hz = hz; dev.spics_io_num = 18; dev.queue_size = 1;
    dev.cs_ena_posttrans = static_cast<std::uint8_t>(posttrans);
    spi_device_handle_t h = nullptr;
    const esp_err_t e2 = spi_bus_add_device(SPI3_HOST, &dev, &h);
    if (!h) { std::printf("BENCH probe %d Hz: add_device %s\n", hz, esp_err_to_name(e2)); return; }
    auto xfer = [&](std::uint8_t a, std::uint8_t d) {
        spi_transaction_t t = {};
        t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        t.length = 16; t.tx_data[0] = a; t.tx_data[1] = d;
        const esp_err_t e = spi_device_polling_transmit(h, &t);
        if (e != ESP_OK) std::printf("BENCH probe xfer err %s\n", esp_err_to_name(e));
        return t.rx_data[1];
    };
    const unsigned ver = xfer(0x42, 0);
    const unsigned op0 = xfer(0x01, 0);
    xfer(0x81, 0x00); xfer(0x81, 0x00);
    vTaskDelay(pdMS_TO_TICKS(10));
    const unsigned opSleep = xfer(0x01, 0);
    xfer(0x81, 0x01);
    vTaskDelay(pdMS_TO_TICKS(100));
    const unsigned opStby = xfer(0x01, 0);
    const unsigned irq1 = xfer(0x3E, 0);
    std::printf("BENCH probe %d Hz post=%d: version=0x%02X opmode before=0x%02X sleep=0x%02X standby=0x%02X irq1=0x%02X\n",
                hz, posttrans, ver, op0, opSleep, opStby, irq1);
    spi_bus_remove_device(h);
}

void probeRadioChip() {
    spi_bus_config_t bus = {};
    bus.mosi_io_num = 27; bus.miso_io_num = 19; bus.sclk_io_num = 5;
    bus.quadwp_io_num = -1; bus.quadhd_io_num = -1;
    std::printf("BENCH probe: bus=%s\n", esp_err_to_name(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_DISABLED)));
    probeAt(1000000, 0);
    probeAt(1000000, 2);
    probeAt(10000000, 0);
    probeAt(10000000, 2);
}
// Reads RegOpMode over a second SPI device on the radio's chip select while the driver's own
// device exists: shows what the chip reports after a mode write.
void probeOpMode() {
    spi_device_interface_config_t dev = {};
    dev.mode = 0; dev.clock_speed_hz = 1000000; dev.spics_io_num = 18; dev.queue_size = 1;
    spi_device_handle_t h = nullptr;
    if (spi_bus_add_device(SPI3_HOST, &dev, &h) != ESP_OK) { std::printf("BENCH opmode probe: no device\n"); return; }
    auto xfer = [&](std::uint8_t a, std::uint8_t d) {
        spi_transaction_t t = {};
        t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        t.length = 16; t.tx_data[0] = a; t.tx_data[1] = d;
        spi_device_polling_transmit(h, &t);
        return static_cast<unsigned>(t.rx_data[1]);
    };
    const unsigned now = xfer(0x01, 0);
    xfer(0x81, 0x01);
    vTaskDelay(pdMS_TO_TICKS(5));
    const unsigned stby = xfer(0x01, 0);
    xfer(0x81, 0x05);
    const unsigned rx0 = xfer(0x01, 0);
    const unsigned rx1 = xfer(0x01, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    const unsigned rx5 = xfer(0x01, 0);
    const unsigned irq1 = xfer(0x3E, 0);
    std::printf("BENCH opmode probe: found=0x%02X standby=0x%02X rx immediately=0x%02X 0x%02X after 5 ms=0x%02X irq1=0x%02X frf=%02X%02X%02X\n",
                now, stby, rx0, rx1, rx5, irq1, xfer(0x06, 0), xfer(0x07, 0), xfer(0x08, 0));
    xfer(0x81, 0x01);
    spi_bus_remove_device(h);
}
// Read-only look at the chip while the driver is receiving.
void peekRadio(const char* when) {
    spi_device_interface_config_t dev = {};
    dev.mode = 0; dev.clock_speed_hz = 1000000; dev.spics_io_num = 18; dev.queue_size = 1;
    spi_device_handle_t h = nullptr;
    if (spi_bus_add_device(SPI3_HOST, &dev, &h) != ESP_OK) return;
    auto rd = [&](std::uint8_t a) {
        spi_transaction_t t = {};
        t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        t.length = 16; t.tx_data[0] = a;
        spi_device_polling_transmit(h, &t);
        return static_cast<unsigned>(t.rx_data[1]);
    };
    std::printf("BENCH peek (%s): opmode=0x%02X irq1=0x%02X irq2=0x%02X lna=0x%02X rxconfig=0x%02X rssi=-%.1f rxbw=0x%02X afcbw=0x%02X preamble=0x%02X sync=0x%02X pkt1=0x%02X pkt2=0x%02X len=0x%02X bitrate=%02X%02X\n",
                when, rd(0x01), rd(0x3E), rd(0x3F), rd(0x0C), rd(0x0D), rd(0x11) / 2.0, rd(0x12), rd(0x13), rd(0x1F), rd(0x27),
                rd(0x30), rd(0x31), rd(0x32), rd(0x02), rd(0x03));
    spi_bus_remove_device(h);
}
// ---- diagnostics: SPI integrity per clock, chip registers while receiving ----

// Writes random bytes to the eight sync value registers and reads them back.
void diagSpiClock(int hz, int inputDelayNs, int rounds) {
    spi_device_interface_config_t dev = {};
    dev.mode = 0; dev.clock_speed_hz = hz; dev.spics_io_num = 18; dev.queue_size = 1;
    dev.cs_ena_posttrans = 2;
    dev.input_delay_ns = inputDelayNs;
    spi_device_handle_t h = nullptr;
    const esp_err_t e = spi_bus_add_device(SPI3_HOST, &dev, &h);
    if (e != ESP_OK) { std::printf("BENCH spi %d Hz delay %d ns: add_device %s\n", hz, inputDelayNs, esp_err_to_name(e)); return; }
    int actualKhz = 0;
    spi_device_get_actual_freq(h, &actualKhz);
    auto xfer = [&](std::uint8_t a, std::uint8_t d) {
        spi_transaction_t t = {};
        t.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
        t.length = 16; t.tx_data[0] = a; t.tx_data[1] = d;
        spi_device_polling_transmit(h, &t);
        return static_cast<std::uint8_t>(t.rx_data[1]);
    };
    xfer(0x81, 0x00); xfer(0x81, 0x00); vTaskDelay(pdMS_TO_TICKS(5)); xfer(0x81, 0x01); vTaskDelay(pdMS_TO_TICKS(20));
    const unsigned version = xfer(0x42, 0);
    unsigned errors = 0, bitErrors = 0, firstWrote = 0, firstRead = 0;
    const std::int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < rounds; ++i) {
        const std::uint8_t reg = static_cast<std::uint8_t>(0x28 + (i & 7));
        const std::uint8_t v = static_cast<std::uint8_t>(esp_random());
        xfer(static_cast<std::uint8_t>(reg | 0x80), v);
        const std::uint8_t r = xfer(reg, 0);
        if (r != v) {
            if (errors == 0) { firstWrote = v; firstRead = r; }
            ++errors;
            bitErrors += static_cast<unsigned>(__builtin_popcount(static_cast<unsigned>(r ^ v)));
        }
    }
    const std::int64_t us = esp_timer_get_time() - t0;
    std::printf("BENCH spi %d Hz (actual %d kHz) delay %d ns: version=0x%02X, %d write+read pairs, %u wrong (%u bits), first wrong wrote 0x%02X read 0x%02X, %.1f us per transfer\n",
                hz, actualKhz, inputDelayNs, version, rounds, errors, bitErrors, firstWrote, firstRead, us / (2.0 * rounds));
    spi_bus_remove_device(h);
}

void diagSpi() {
    spi_bus_config_t bus = {};
    bus.mosi_io_num = 27; bus.miso_io_num = 19; bus.sclk_io_num = 5;
    bus.quadwp_io_num = -1; bus.quadhd_io_num = -1;
    const esp_err_t e = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_DISABLED);
    std::printf("BENCH spi bus: %s\n", esp_err_to_name(e));
    for (const int ns : {0, 25, 50}) diagSpiClock(8000000, ns, 20000);
    for (const int ns : {0, 25, 50}) diagSpiClock(80000000 / 12, ns, 20000);
    diagSpiClock(1000000, 0, 4000);
    spi_bus_free(SPI3_HOST);
}

void dumpRegs(cuf::Sx127x& r, const char* when) {
    std::printf("BENCH regs (%s):", when);
    for (unsigned reg = 0x01; reg <= 0x44; ++reg) {
        if (reg % 16 == 0 || reg == 1) std::printf("\nBENCH regs %02X:", reg);
        std::printf(" %02X", r.debugReadRegister(static_cast<std::uint8_t>(reg)));
    }
    std::printf("\n");
}

void diagReceive(cuf::Sx127x& r, cuf::Clock& clock) {
    const int c = static_cast<int>(r.configure(rs41Profile()));
    const int f = static_cast<int>(r.setFrequency(403000000));
    const int s = static_cast<int>(r.startReceive());
    std::printf("BENCH diag rs41: configure=%d setFrequency=%d startReceive=%d\n", c, f, s);
    for (const std::uint32_t ms : {0u, 2u, 5u, 10u, 20u, 50u, 100u, 300u, 1000u}) {
        static std::uint32_t waited = 0;
        if (ms > waited) { clock.sleepMs(ms - waited); waited = ms; }
        std::printf("BENCH diag rs41 +%u ms: opmode=0x%02X irq1=0x%02X irq2=0x%02X rssi=-%.1f dBm lna=0x%02X\n",
                    static_cast<unsigned>(ms), r.debugReadRegister(0x01), r.debugReadRegister(0x3E), r.debugReadRegister(0x3F),
                    r.debugReadRegister(0x11) / 2.0, r.debugReadRegister(0x0C));
    }
    dumpRegs(r, "RS41 profile, receiving on 403.000 MHz");
    auto live = [&](const char* what) {
        float lo = 0, hi = -200;
        for (int i = 0; i < 60; ++i) {
            const float v = r.rssiDbm();
            lo = v < lo ? v : lo; hi = v > hi ? v : hi;
            clock.sleepMs(5);
        }
        std::printf("BENCH diag %s: opmode=0x%02X irq1=0x%02X rssi over 300 ms %.1f..%.1f dBm lna=0x%02X\n", what,
                    r.debugReadRegister(0x01), r.debugReadRegister(0x3E), static_cast<double>(lo), static_cast<double>(hi),
                    r.debugReadRegister(0x0C));
    };
    live("rs41 as configured (RxConfig 0x1E)");
    for (const unsigned rxConfig : {0x00u, 0x08u, 0x10u, 0x18u, 0x0Eu, 0x1Eu, 0x9Eu}) {
        r.debugWriteRegister(0x01, 0x01);
        clock.sleepMs(5);
        r.debugWriteRegister(0x0D, static_cast<std::uint8_t>(rxConfig));
        r.debugWriteRegister(0x01, 0x05);
        clock.sleepMs(20);
        char what[48];
        std::snprintf(what, sizeof what, "RxConfig 0x%02X, opmode 0x05", rxConfig);
        live(what);
    }
    r.debugWriteRegister(0x01, 0x01);
    clock.sleepMs(5);
    r.debugWriteRegister(0x01, 0x09);
    clock.sleepMs(5);
    r.debugWriteRegister(0x01, 0x0D);
    clock.sleepMs(20);
    live("RxConfig 0x1E, opmode 0x0D (low-frequency bit set)");
    r.debugWriteRegister(0x01, 0x09);
    clock.sleepMs(5);
    r.debugWriteRegister(0x0D, 0x08);
    r.debugWriteRegister(0x01, 0x0D);
    clock.sleepMs(20);
    live("RxConfig 0x08, opmode 0x0D");
    r.debugWriteRegister(0x01, 0x01);
    // RSSI against frequency in 1 kHz steps through the device's own interference near 403.02 MHz:
    // shows tuning and the 6.3 kHz filter on a real carrier.
    r.configure(rs41Profile());
    std::printf("BENCH diag tune (kHz from 403.000: RSSI dBm / FEI Hz):");
    for (int k = -6; k <= 40; ++k) {
        r.setFrequency(static_cast<std::uint32_t>(403000000 + k * 1000));
        r.startReceive();
        clock.sleepMs(30);
        float sum = 0;
        for (int i = 0; i < 16; ++i) { sum += r.rssiDbm(); clock.sleepMs(2); }
        const auto fei = r.feiHz();
        std::printf(" %d:%.0f/%ld", k, static_cast<double>(sum / 16), fei ? static_cast<long>(*fei) : 0L);
    }
    std::printf("\n");
    r.standby();
}
// ---- loop-back test with the board's own test transmitter (test_tx.hpp) -------------------

constexpr std::uint8_t kRs41Sync[] = {0x08, 0x6D, 0x53, 0x88, 0x44, 0x69, 0x48, 0x1F};
constexpr std::uint8_t kRs41Frame[] = {
#include "rs41_frame.inc"
};

// Mean RSSI in the RS41 filter on each frequency; returns the strongest.
std::uint32_t rssiScan(cuf::Sx127x& r, cuf::Clock& clock, const char* what, std::uint32_t centre, int stepHz, int steps,
                       float* bestDbm) {
    r.configure(rs41Profile());
    std::uint32_t best = centre;
    float bestLevel = -200;
    std::printf("BENCH loop %s (kHz from %.3f MHz: dBm):", what, centre / 1e6);
    for (int k = -steps; k <= steps; ++k) {
        const std::uint32_t hz = static_cast<std::uint32_t>(static_cast<std::int64_t>(centre) + static_cast<std::int64_t>(k) * stepHz);
        r.setFrequency(hz);
        r.startReceive();
        clock.sleepMs(25);
        float sum = 0;
        for (int i = 0; i < 8; ++i) { sum += r.rssiDbm(); clock.sleepMs(2); }
        const float level = sum / 8;
        if (level > bestLevel) { bestLevel = level; best = hz; }
        std::printf(" %.1f:%.0f", k * stepHz / 1000.0, static_cast<double>(level));
    }
    std::printf("\nBENCH loop %s: strongest %.3f MHz %.1f dBm\n", what, best / 1e6, static_cast<double>(bestLevel));
    r.standby();
    if (bestDbm) *bestDbm = bestLevel;
    return best;
}

void loopTest(cuf::Sx127x& r, cuf::Clock& clock) {
    if (!bench::testTxStart(25)) {
        std::printf("BENCH loop: test transmitter could not be started\n");
        return;
    }
    float off = 0, on = 0;
    rssiScan(r, clock, "transmitter off", 403000000, 2000, 15, &off);
    bench::testTxSet(bench::TxMode::Carrier, 0);
    std::uint32_t carrier = rssiScan(r, clock, "carrier on, coarse", 403000000, 2000, 15, &on);
    carrier = rssiScan(r, clock, "carrier on, fine", carrier, 500, 8, &on);
    std::printf("BENCH loop carrier: found at %.4f MHz, %.1f dBm (off: %.1f dBm)\n", carrier / 1e6, static_cast<double>(on),
                static_cast<double>(off));
    if (on < off + 6) {
        std::printf("BENCH loop: carrier not heard clearly; put a 10-20 cm wire on GPIO25 near the antenna\n");
    }
    // Send frames so that they are centred on 403.000 MHz as the radio sees it.
    std::int32_t offset = static_cast<std::int32_t>(403000000 - static_cast<std::int64_t>(carrier));
    bench::testTxSet(bench::TxMode::Frames, offset, kRs41Sync, kRs41Frame);
    std::printf("BENCH loop frames: transmitter offset %ld Hz\n", static_cast<long>(offset));

    // 1. radio alone: bytes after the sync word against the bytes sent
    for (int attempt = 0; attempt < 8; ++attempt) {
        r.configure(rs41Profile());
        r.setFrequency(403000000);
        r.startReceive();
        std::array<std::uint8_t, 312> got{};
        std::size_t n = 0;
        bool preamble = false;
        const std::uint32_t start = clock.nowMs();
        while (n < got.size() && clock.nowMs() - start < 2500) {
            const std::size_t k = r.read(std::span<std::uint8_t>(got).subspan(n));
            preamble = preamble || r.status().preambleDetected;
            n += k;
            if (k == 0) clock.sleepMs(3);
        }
        unsigned wrongBytes = 0, wrongBits = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (got[i] != kRs41Frame[i]) { ++wrongBytes; wrongBits += static_cast<unsigned>(__builtin_popcount(got[i] ^ kRs41Frame[i])); }
        }
        const auto afc = r.afcHz();
        std::printf("BENCH loop raw %d: preamble=%d bytes=%u of 312, wrong bytes=%u (bits %u), rssi=%.1f dBm, afc=%ld Hz, first:", attempt,
                    preamble ? 1 : 0, static_cast<unsigned>(n), wrongBytes, wrongBits, static_cast<double>(r.rssiDbm()),
                    afc ? static_cast<long>(*afc) : 0L);
        for (std::size_t i = 0; i < n && i < 8; ++i) std::printf(" %02X", got[i]);
        std::printf("\n");
        std::printf("BENCH loop raw %d wrong bit positions:", attempt);
        for (std::size_t i = 0; i < n; ++i) {
            const unsigned x = static_cast<unsigned>(got[i] ^ kRs41Frame[i]);
            for (int b = 0; b < 8; ++b) {
                if (x & (0x80u >> b)) std::printf(" %u%s", static_cast<unsigned>(i * 8 + b), (kRs41Frame[i] & (0x80u >> b)) ? "(1>0)" : "(0>1)");
            }
        }
        std::printf("\n");
        r.standby();
        // The RSSI plateau is as wide as the AFC filter, so the carrier search is only good to
        // a few kHz. The AFC value of a received frame says how far off the signal was: move
        // the transmitter by that much (first three frames only).
        if (attempt < 3 && n == got.size() && afc) {
            offset -= *afc;
            bench::testTxSet(bench::TxMode::Frames, offset, kRs41Sync, kRs41Frame);
            std::printf("BENCH loop frames: transmitter offset now %ld Hz\n", static_cast<long>(offset));
        }
    }

    // 2. the firmware's own path: RxSession and the RS41 decoder
    static cuf::Rs41Decoder decoder;
    unsigned okCount = 0;
    cuf::RxSession session(r, decoder, clock);
    const cuf::RxResult opened = session.open(403000000);
    std::printf("BENCH loop decode: open=%u\n", static_cast<unsigned>(opened));
    for (int i = 0; i < 6; ++i) {
        const cuf::RxResult result = session.receive();
        if (result == cuf::RxResult::Ok) ++okCount;
        const cuf::SondeFix& fix = decoder.fix();
        const auto corrected = decoder.lastCorrectedBytes();
        std::printf("BENCH loop decode %d: result=%u (0 ok, 1 timeout, 2 error, 4 no position) serial='%s' frame=%ld lat=%.5f lon=%.5f alt=%.1f sats=%d corrected=%ld overruns=%lu\n",
                    i, static_cast<unsigned>(result), fix.serial.c_str(), fix.frame ? static_cast<long>(*fix.frame) : -1L,
                    fix.latitudeDeg.value_or(0), fix.longitudeDeg.value_or(0), static_cast<double>(fix.altitudeM.value_or(0)),
                    fix.satellites ? *fix.satellites : -1, corrected ? static_cast<long>(*corrected) : -1L,
                    static_cast<unsigned long>(session.overruns()));
    }
    session.close();
    std::printf("BENCH loop decode summary: %u ok of 6 windows, last rssi %.1f dBm afc %ld Hz\n", okCount,
                static_cast<double>(session.meta().rssiDbm.value_or(0)), static_cast<long>(session.meta().afcHz.value_or(0)));
    std::printf("BENCH loop generator load before stop: %u %%\n", bench::testTxLoadPercent());
    bench::testTxSet(bench::TxMode::Off, 0);
    std::printf("BENCH loop done: %lu frame cycles sent, generator load %u %%\n",
                static_cast<unsigned long>(bench::testTxFramesSent()), bench::testTxLoadPercent());
}
// How long the RSSI register reads 0 after reception starts (rssiDbm() gave 0.0).
void diagRssiStart(cuf::Sx127x& r) {
    for (int round = 0; round < 3; ++round) {
        r.configure(rs41Profile());
        r.setFrequency(403000000);
        r.startReceive();
        const std::int64_t t0 = esp_timer_get_time();
        unsigned zeros = 0, first = 0;
        const float atStart = r.rssiDbm();
        std::int64_t firstUs = -1;
        while (esp_timer_get_time() - t0 < 20000) {
            const unsigned raw = r.debugReadRegister(0x11);
            if (raw == 0) { ++zeros; } else if (firstUs < 0) { firstUs = esp_timer_get_time() - t0; first = raw; }
        }
        std::printf("BENCH rssi start %d: %u zero reads, first value 0x%02X (-%.1f dBm) after %lld us, rssiDbm() at start %.1f, now %.1f\n", round, zeros,
                    first, first / 2.0, static_cast<long long>(firstUs), static_cast<double>(atStart), static_cast<double>(r.rssiDbm()));
        r.standby();
        std::printf("BENCH rssi in standby after receiving: raw 0x%02X\n", r.debugReadRegister(0x11));
    }
}
}  // namespace

extern "C" void app_main() {
    const cuf::BoardProfile& board = cuf::board_profile();
    std::printf("BENCH start target=%s radio=%s xtal=%u MHz\n", board.target.data(),
                cuf::to_string(board.radio).data(), static_cast<unsigned>(board.xtal_mhz));

    g_view.version = "bench";
    g_view.mode = cuf::ui::Mode::Spectrum;
    const cuf::app::BoardChoice choice = cuf::app::detectBoard();
    std::printf("BENCH board: %s pmu=%d oled=%d detected=%d\n", choice.ui->name.data(), static_cast<int>(choice.pmu),
                choice.oledAnswered ? 1 : 0, choice.detected ? 1 : 0);
    cuf::ui::UiConfig ui;
    ui.board = choice.ui;
    ui.i2c_bus = choice.i2c;
    ui.fill_view = [](void*, cuf::ui::StatusView& v) { v = g_view; };
    ui.on_button = [](void*, cuf::ui::ButtonEvent e, cuf::ui::UiCommand) {
        std::printf("BENCH button %u gesture %u\n", static_cast<unsigned>(e.button), static_cast<unsigned>(e.gesture));
    };
    const esp_err_t uiResult = cuf::ui::ui_start(ui);
    std::printf("BENCH ui_start: %s\n", esp_err_to_name(uiResult));

    diagSpi();
    cuf::Sx127xConfig radioConfig;
    if (kBenchSpiHz != 0) radioConfig.clockHz = kBenchSpiHz;
    std::printf("BENCH radio SPI clock %lu Hz, input delay %d ns\n", static_cast<unsigned long>(radioConfig.clockHz), radioConfig.inputDelayNs);
    std::unique_ptr<cuf::Sx127x> radio = cuf::Sx127x::create(radioConfig);
    if (!radio || radio->start() != cuf::RadioStatus::Ok) {
        std::printf("BENCH radio: NOT FOUND (no answer on SPI)\n");
        for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    const cuf::RadioCaps caps = radio->capabilities();
    std::printf("BENCH radio: OK continuous=%d maxFrame=%u afc=%d\n", caps.continuousStream ? 1 : 0,
                static_cast<unsigned>(caps.maxFrameLength), caps.automaticAfc ? 1 : 0);

    cuf::RtosClock clock;
    diagRssiStart(*radio);
    loopTest(*radio, clock);
    cuf::SpectrumSweeper sweeper;
    const cuf::SpectrumSettings settings;  // 400 MHz start, 5 kHz steps, 121 bins of 50 kHz
    for (unsigned round = 1;; ++round) {
        const cuf::RadioStatus st = sweeper.run(*radio, clock, settings, g_spectrum);
        if (st != cuf::RadioStatus::Ok) {
            std::printf("BENCH sweep %u: radio error %d\n", round, static_cast<int>(st));
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        float lo = 0, hi = -200;
        for (unsigned i = 0; i < g_spectrum.bins; ++i) {
            lo = g_spectrum.dbm[i] < lo ? g_spectrum.dbm[i] : lo;
            hi = g_spectrum.dbm[i] > hi ? g_spectrum.dbm[i] : hi;
        }
        std::printf("BENCH sweep %u: %u bins in %" PRIu32 " ms, floor %.1f dBm, max %.1f dBm, peak %.3f MHz %.1f dBm, %u peaks:",
                    round, static_cast<unsigned>(g_spectrum.bins), g_spectrum.durationMs, static_cast<double>(lo),
                    static_cast<double>(hi), g_spectrum.peakHz / 1e6, static_cast<double>(g_spectrum.peakDbm),
                    static_cast<unsigned>(g_spectrum.peakCount));
        for (unsigned i = 0; i < g_spectrum.peakCount; ++i) {
            std::printf(" %.3f/%.0f", g_spectrum.peaks[i].frequencyHz / 1e6, static_cast<double>(g_spectrum.peaks[i].dbm));
        }
        std::printf("\n");
        if (round % 5 == 1) {
            std::printf("BENCH bins dBm:");
            for (unsigned i = 0; i < g_spectrum.bins; ++i) std::printf(" %.0f", static_cast<double>(g_spectrum.dbm[i]));
            std::printf("\n");
        }
        // Bin centres are too coarse for the 6.3 kHz RS41 filter: use the strongest 5 kHz step,
        // and always try 403.000 MHz as well.
        g_view.sonde_type = "RS41";
        // Crystal error on these boards can be several kHz and the RS41 filter is 6.3 kHz wide:
        // step around the nominal frequency.
        for (const int offset : {0, 3000, -3000, 6000, -6000, 9000, -9000, 12000, -12000}) {
            const std::uint32_t target = static_cast<std::uint32_t>(403000000 + offset);
            g_view.frequency_hz = target;
            listen(*radio, clock, target, 2500);
        }
    }
}
