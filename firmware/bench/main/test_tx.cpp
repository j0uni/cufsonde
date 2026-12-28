// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_tx.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <vector>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace bench {
namespace {

// I2S bit clock = 80 MHz / kClockDivider = 7.2727 MHz. 55 * 7.2727 MHz + 3 MHz = 403 MHz.
// With 8 MHz (3/8 of the clock) the 7th and 9th harmonic of the 1-bit wave fall back next to
// the carrier, only 17 dB down, and every frame had 14-22 wrong bytes; with 33/80 of the clock
// the first harmonics that do so are the 79th and 81st.
constexpr std::uint32_t kClockDivider = 11;
constexpr std::uint32_t kBaseHz = 3000000;
constexpr std::int32_t kDeviationHz = 2400;
constexpr std::uint32_t kBitRate = 4800;       // 80e6 / (11 * 4800) = 1515 5/33 samples per bit
constexpr std::uint32_t kBitSamples = 1515, kBitNumerator = 5, kBitDenominator = 33;
constexpr std::size_t kWords = 1024;           // 32768 samples = 4.5 ms per write

i2s_chan_handle_t g_tx = nullptr;
std::atomic<std::uint32_t> g_generation{0};
std::atomic<std::uint32_t> g_frames{0};
std::atomic<std::uint32_t> g_busyUs{0};   // time spent synthesising
std::atomic<std::uint32_t> g_buffers{0};  // buffers synthesised (4096 us of signal each)

// Written by testTxSet() before g_generation changes, read by the task after it sees the change.
TxMode g_mode = TxMode::Off;
std::int32_t g_offsetHz = 0;
std::vector<std::uint8_t> g_bits;  // one frame cycle, one byte per bit

std::uint32_t increment(std::int32_t hz) {
    return static_cast<std::uint32_t>(((static_cast<std::uint64_t>(hz) * kClockDivider) << 32) / 80000000u);
}

void task(void*) {
    static std::array<std::uint32_t, kWords> buffer;
    std::uint32_t seen = ~0u;
    TxMode mode = TxMode::Off;
    std::uint32_t incLow = 0, incHigh = 0, inc = 0, phase = 0;
    std::size_t bit = 0;
    std::uint32_t left = 0, third = 0;
    for (;;) {
        const std::uint32_t now = g_generation.load();
        if (now != seen) {
            seen = now;
            mode = g_mode;
            const std::int32_t centre = static_cast<std::int32_t>(kBaseHz) + g_offsetHz;
            incLow = increment(centre - kDeviationHz);
            incHigh = increment(centre + kDeviationHz);
            inc = increment(centre);
            bit = 0;
            left = 0;
        }
        const std::int64_t t0 = esp_timer_get_time();
        if (mode == TxMode::Off) {
            buffer.fill(0);
        } else if (mode == TxMode::Carrier) {
            for (std::uint32_t& word : buffer) {
                std::uint32_t w = 0;
                for (int i = 0; i < 32; ++i) {
                    phase += inc;
                    w = (w << 1) | (phase >> 31);
                }
                word = w;
            }
        } else {
            const std::size_t count = g_bits.size();
            const std::uint8_t* bits = g_bits.data();
            for (std::uint32_t& word : buffer) {
                std::uint32_t w = 0;
                if (left >= 32) {
                    // the usual case: the whole word lies inside one data bit
                    left -= 32;
                    for (int i = 0; i < 32; ++i) {
                        phase += inc;
                        w = (w << 1) | (phase >> 31);
                    }
                } else {
                    for (int i = 0; i < 32; ++i) {
                        if (left == 0) {
                            inc = bits[bit] ? incHigh : incLow;
                            if (++bit == count) {
                                bit = 0;
                                g_frames.fetch_add(1, std::memory_order_relaxed);
                            }
                            left = kBitSamples;
                            third += kBitNumerator;
                            if (third >= kBitDenominator) {
                                third -= kBitDenominator;
                                ++left;
                            }
                        }
                        --left;
                        phase += inc;
                        w = (w << 1) | (phase >> 31);
                    }
                }
                word = w;
            }
        }
        if (mode != TxMode::Off) {
            const std::int64_t t1 = esp_timer_get_time();
            g_busyUs.fetch_add(static_cast<std::uint32_t>(t1 - t0), std::memory_order_relaxed);
            g_buffers.fetch_add(1, std::memory_order_relaxed);
        }
        std::size_t written = 0;
        i2s_channel_write(g_tx, buffer.data(), sizeof buffer, &written, portMAX_DELAY);
    }
}

}  // namespace

bool testTxStart(int gpio) {
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = 6;
    chan.dma_frame_num = 500;
    chan.auto_clear = false;
    if (i2s_new_channel(&chan, &g_tx, nullptr) != ESP_OK) return false;
    i2s_std_config_t cfg = {};
    cfg.clk_cfg.sample_rate_hz = 113636;  // 80 MHz / 11 / 64
    cfg.clk_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
    cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_128;  // 14.545 MHz = 160 MHz / 11
    cfg.slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    cfg.gpio_cfg.bclk = I2S_GPIO_UNUSED;
    cfg.gpio_cfg.ws = I2S_GPIO_UNUSED;
    cfg.gpio_cfg.dout = static_cast<gpio_num_t>(gpio);
    cfg.gpio_cfg.din = I2S_GPIO_UNUSED;
    esp_err_t err = i2s_channel_init_std_mode(g_tx, &cfg);
    if (err == ESP_OK) err = i2s_channel_enable(g_tx);
    if (err != ESP_OK) {
        std::printf("BENCH testtx: I2S set-up failed: %s\n", esp_err_to_name(err));
        return false;
    }
    gpio_set_drive_capability(static_cast<gpio_num_t>(gpio), GPIO_DRIVE_CAP_3);
    return xTaskCreatePinnedToCore(task, "bench_tx", 4096, nullptr, 10, nullptr, 1) == pdPASS;
}

void testTxSet(TxMode mode, std::int32_t offsetHz, std::span<const std::uint8_t> sync,
               std::span<const std::uint8_t> payload) {
    // Stop the task's use of g_bits before changing it.
    g_mode = TxMode::Off;
    g_generation.fetch_add(1);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (mode == TxMode::Frames) {
        g_bits.clear();
        const auto add = [](std::uint8_t byte) {
            for (int b = 7; b >= 0; --b) g_bits.push_back((byte >> b) & 1);
        };
        for (int i = 0; i < 40; ++i) add(0xAA);
        for (const std::uint8_t b : sync) add(b);
        for (const std::uint8_t b : payload) add(b);
        for (int i = 0; i < 60; ++i) add(0xAA);
    }
    g_offsetHz = offsetHz;
    g_mode = mode;
    g_generation.fetch_add(1);
    vTaskDelay(pdMS_TO_TICKS(20));
}

std::uint32_t testTxFramesSent() { return g_frames.load(); }

unsigned testTxLoadPercent() {
    const std::uint32_t buffers = g_buffers.load();
    return buffers == 0 ? 0 : static_cast<unsigned>(g_busyUs.load() / (buffers * 45.056));
}

}  // namespace bench
