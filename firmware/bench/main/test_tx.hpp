// SPDX-License-Identifier: GPL-3.0-or-later
// Bench only: a weak 403 MHz test signal made by the ESP32 itself, so that the receive chain
// (radio settings, preamble and sync detection, FIFO, decoder) can be proven without a sonde.
//
// An I2S data pin sends a continuous 7.27 Mbit/s bit stream that is a 1-bit synthesis of a
// 3 MHz square wave. Its spectrum repeats every 7.27 MHz, and the copy at 55 * 7.27 + 3 = 403 MHz
// (about 43 dB below the pin level) is what the radio hears through the board itself or a
// short wire on the pin. Shifting the 3 MHz shifts the copy by the same amount, which gives
// FSK. Both crystals (ESP32 and radio) add their error, so the frequency is searched for.
#pragma once

#include <cstdint>
#include <span>

namespace bench {

enum class TxMode : std::uint8_t { Off, Carrier, Frames };

// Starts the generator task and the I2S output on `gpio`. False if I2S cannot be set up.
bool testTxStart(int gpio);

// Frames: 40 bytes 0xAA, `sync`, `payload`, 60 bytes 0xAA, repeated; bytes MSB first, a 1 bit
// is the higher frequency (SX127x convention), 4800 bit/s, +-2400 Hz.
// offsetHz moves the whole signal away from the nominal 403.000 MHz.
void testTxSet(TxMode mode, std::int32_t offsetHz, std::span<const std::uint8_t> sync = {},
               std::span<const std::uint8_t> payload = {});

std::uint32_t testTxFramesSent();

// Share of real time the generator needs; near or above 100 the signal has gaps.
unsigned testTxLoadPercent();

}  // namespace bench
