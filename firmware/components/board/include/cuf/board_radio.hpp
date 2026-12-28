// SPDX-License-Identifier: GPL-3.0-or-later
// Radio wiring of the boards rdz_ttgo_sonde (its RX_FSK/ folder) supports. Every
// number is taken from that source tree; nothing here is from schematics or guessed.
//
// Kconfig provides the default. The application can choose another entry at boot.
//
// Facts that hold for all entries:
//   - SPI controller: rdz used SPI3_HOST (VSPI) for the radio on every board
//     (RX_FSK/src/SX1278FSK.cpp:42 and :50), 10 MHz, mode 0.
//   - Reset: rdz never drove the radio's reset line (the only code that did, GPIO26 on the
//     M5 Core Gray, is inside "#if 0" in rdz_ttgo_sonde's RX_FSK.ino), so no reset pin is
//     listed.
//   - DIO: rdz did not use any DIO line; the driver polls registers.
//
// SX126x boards have no entry: the first one is not chosen yet.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace cuf {

// What else is wired to the radio's SPI pins on that board.
enum class RadioBusSharing : std::uint8_t {
    None,
    Display,  // the TFT is on the same pins
    SdCard,   // the SD card slot is on the same pins
};

struct RadioPins {
    std::string_view board;
    std::int8_t sck;
    std::int8_t miso;
    std::int8_t mosi;
    std::int8_t cs;
    std::int8_t reset;  // -1: not driven
    RadioBusSharing sharing;

    friend constexpr bool operator==(const RadioPins &, const RadioPins &) = default;
};

// TTGO LoRa32 v2.1 (BOARD_TTGO_LORA_2), T-Beam 0.7 and 1.x, TTGO v1 / Heltec v1/v2: all run
// with the defaults of RX_FSK/src/Sonde.cpp:90-93, "config.sx1278_ss = SS; ..._miso = MISO;
// ..._mosi = MOSI; ..._sck = SCK", and Startup.cpp does not change them for these boards
// (Startup.cpp:34-94 and :133-145). SS/MISO/MOSI/SCK are the Arduino core's names for the
// PlatformIO board that rdz_ttgo_sonde is built for, its platformio.ini: "board =
// ttgo-lora32-v21" (variant ttgo-lora32-v21new, pins_arduino.h: SS = 18, MOSI = 27,
// MISO = 19, SCK = 5; Arduino-ESP32 3.3.0 copy checked 2026-12-27).
inline constexpr RadioPins kRadioPinsTtgo{
    .board = "ttgo", .sck = 5, .miso = 19, .mosi = 27, .cs = 18, .reset = -1,
    .sharing = RadioBusSharing::None};

// M5Stack Core2 with an external SX127x module: RX_FSK/src/Startup.cpp:108-111. The TFT is
// on the same pins (Startup.cpp:100-101 oled_sda 23, oled_scl 18; SpiLocks.cpp:21-22).
inline constexpr RadioPins kRadioPinsM5Core2{
    .board = "m5-core2", .sck = 18, .miso = 38, .mosi = 23, .cs = 33, .reset = -1,
    .sharing = RadioBusSharing::Display};

// M5Stack Core Gray with an external SX127x module: RX_FSK/src/Startup.cpp:128-131. TFT on
// the same pins (Startup.cpp:118-119; SpiLocks.cpp:21-22).
inline constexpr RadioPins kRadioPinsM5CoreGray{
    .board = "m5-core-gray", .sck = 18, .miso = 19, .mosi = 23, .cs = 5, .reset = -1,
    .sharing = RadioBusSharing::Display};

// CYD E32R28T, radio wired to the TFT's SPI pins: RX_FSK/src/Startup.cpp:202-207 (TFT on
// 13/14, Startup.cpp:194-195). rdz found out which of the two CYD wirings is present by
// reading RegVersion through these pins (Startup.cpp:181-187).
inline constexpr RadioPins kRadioPinsCydTftBus{
    .board = "cyd-tft-bus", .sck = 14, .miso = 12, .mosi = 13, .cs = 27, .reset = -1,
    .sharing = RadioBusSharing::Display};

// CYD E32R28T, radio on the external SPI connector: RX_FSK/src/Startup.cpp:202 and :208-211.
// The SD card slot is on the same pins (Startup.cpp:213-216).
inline constexpr RadioPins kRadioPinsCydExternal{
    .board = "cyd-external", .sck = 18, .miso = 19, .mosi = 23, .cs = 27, .reset = -1,
    .sharing = RadioBusSharing::SdCard};

inline constexpr std::array<RadioPins, 5> kRadioPinTable{
    kRadioPinsTtgo, kRadioPinsM5Core2, kRadioPinsM5CoreGray, kRadioPinsCydTftBus,
    kRadioPinsCydExternal};

const RadioPins &default_radio_pins();

}  // namespace cuf
