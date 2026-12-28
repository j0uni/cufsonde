// SPDX-License-Identifier: GPL-3.0-or-later
// Display and button wiring per board. Pure data, no ESP-IDF includes (host-testable).
//
// Every pin below is copied from rdz_ttgo_sonde's RX_FSK/src/ (Hansi Reiser
// DL9RDZ and contributors, GPL-2.0-or-later); the comment at each profile names the lines.
// CUFSonde has run on the T-Beam 1.x and LoRa32 v2.1 only.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace cuf {

enum class DisplayKind : std::uint8_t {
    None,
    Ssd1306I2c,  // 128x64 monochrome OLED
    TftSpi,      // 320x240 colour TFT with MIPI-DCS commands (ILI9341, ILI9342, ST7789)
};

inline constexpr std::int8_t kNoPin = -1;

struct BoardUiProfile {
    std::string_view name;
    DisplayKind display = DisplayKind::None;

    // SSD1306 on I2C.
    std::int8_t oled_sda = kNoPin;
    std::int8_t oled_scl = kNoPin;
    std::int8_t oled_rst = kNoPin;
    std::uint8_t oled_addr = 0x3C;  // Startup.cpp:23

    // TFT on SPI.
    std::int8_t tft_mosi = kNoPin;
    std::int8_t tft_sclk = kNoPin;
    std::int8_t tft_miso = kNoPin;  // not used by the display; needed when the bus is shared
    std::int8_t tft_cs = kNoPin;
    std::int8_t tft_dc = kNoPin;
    std::int8_t tft_rst = kNoPin;
    std::uint8_t tft_madctl = 0;     // memory access control byte for 320x240 landscape
    bool tft_invert = false;         // send "display inversion on"
    std::uint32_t tft_spi_hz = 0;

    // Display power or backlight enable, driven to power_level at start.
    std::int8_t power_gpio = kNoPin;
    bool power_level = false;

    // Push buttons to ground (pressed = low). GPIO 34..39 have no internal pull-up.
    std::array<std::int8_t, 2> button_gpio{kNoPin, kNoPin};

    // The pin a GPS module of the board sends to (rdz `gps_rxd`). It is only listened to.
    std::int8_t gps_rx = kNoPin;

    // SD card slot (rdz `sd.*`), only where it has a bus of its own: a card that is busy
    // must not hold up the radio.
    std::int8_t sd_cs = kNoPin;
    std::int8_t sd_miso = kNoPin;
    std::int8_t sd_mosi = kNoPin;
    std::int8_t sd_sclk = kNoPin;

    constexpr int button_count() const {
        return (button_gpio[0] != kNoPin ? 1 : 0) + (button_gpio[1] != kNoPin ? 1 : 0);
    }
};

// Old default TFT clock: Sonde.cpp:110 (tft_spifreq = SPI_DEFAULT_FREQ, 40 MHz on ESP32 in
// Arduino_GFX 1.7.0 Arduino_DataBus.h).
inline constexpr std::uint32_t kTftSpiHz = 40'000'000;

// MADCTL values the old firmware ended up with at its default tft_orient=1 (Sonde.cpp:105,
// DisplayTFT.cpp:64), from Arduino_GFX 1.7.0 setRotation(1):
inline constexpr std::uint8_t kMadctlIli9341 = 0x28;  // Arduino_ILI9341.cpp: MV | BGR
inline constexpr std::uint8_t kMadctlSt7789 = 0x60;   // Arduino_ST7789.cpp: MX | MV | RGB
// ILI9342 is 320x240 natively. Rotation 1 of Arduino_ILI9342.cpp (MV | MY | BGR) describes a
// 240x320 layout, which does not fit the fixed 320x240 screens here, so the M5Stack profiles
// use the unrotated BGR value. INFERRED, not from the old source: check on hardware; 0xC8
// (MX | MY | BGR, Arduino_GFX rotation 0) is the 180 degree alternative.
inline constexpr std::uint8_t kMadctlIli9342 = 0x08;

namespace board_ui {

// No display, no buttons: ESP32-S3 target until its board is named.
inline constexpr BoardUiProfile kNone{.name = "none"};
inline constexpr BoardUiProfile kUnknown{.name = "unknown"};

// TTGO LoRa32 v2.1_1.6. OLED on the general defaults SDA 21 / SCL 22 (Sonde.cpp:85-86), no
// reset line because GPIO16 is flash CS on v1.6 (Sonde.cpp:94-95). No buttons: both are set
// to -1 in Startup.cpp:36-37.
inline constexpr BoardUiProfile kTtgoLora32V21{
    .name = "TTGO LoRa32 v2.1_1.6",
    .display = DisplayKind::Ssd1306I2c,
    .oled_sda = 21,
    .oled_scl = 22,
    .sd_cs = 13,  // Startup.cpp:40-43
    .sd_miso = 2,
    .sd_mosi = 15,
    .sd_sclk = 14,
};

// TTGO v1 / Heltec v1/v2 (26 MHz crystal class). Startup.cpp:134-139: OLED SDA 4, SCL 15,
// RST 16, button on GPIO0, GPIO21 pulled low for Heltec v2 display power (Startup.cpp:373-376,
// value without +128 means low). The second button there is touch pad T4 (GPIO13), which this
// firmware does not read.
inline constexpr BoardUiProfile kTtgoV1Heltec{
    .name = "TTGO v1 / Heltec v1/v2",
    .display = DisplayKind::Ssd1306I2c,
    .oled_sda = 4,
    .oled_scl = 15,
    .oled_rst = 16,
    .power_gpio = 21,
    .power_level = false,
    .button_gpio = {0, kNoPin},
};

// T-Beam 0.7 with OLED. Button GPIO39 (Startup.cpp:46); OLED on the defaults SDA 21 / SCL 22
// (Sonde.cpp:85-86, config.txt:19). Second button is touch pad T4 (Startup.cpp:47), not read.
// The ILI9225 TFT variant (Startup.cpp:50-59) is 220x176 and not supported.
inline constexpr BoardUiProfile kTBeam07{
    .name = "T-Beam 0.7",
    .display = DisplayKind::Ssd1306I2c,
    .oled_sda = 21,
    .oled_scl = 22,
    .button_gpio = {39, kNoPin},
    .gps_rx = 12,  // Startup.cpp:48
};

// T-Beam 1.0/1.1/1.2 with OLED. Button GPIO38 (Startup.cpp:64); OLED probed and used on
// SDA 21 / SCL 22 (Startup.cpp:71-74, 89-91). Second button is touch pad GPIO15 or the PMU
// power key (Startup.cpp:65-68), neither is read here. The ILI9225 TFT variant
// (Startup.cpp:76-87) is not supported.
inline constexpr BoardUiProfile kTBeam1x{
    .name = "T-Beam 1.0/1.1/1.2",
    .display = DisplayKind::Ssd1306I2c,
    .oled_sda = 21,
    .oled_scl = 22,
    .button_gpio = {38, kNoPin},
    .gps_rx = 34,  // Startup.cpp:69; the power chip must switch the module on
};

// M5Stack Core Gray, ILI9342. Startup.cpp:114-123: buttons 39 and 38, data 23, clock 18,
// RST 33, RS/DC 27, CS 14, backlight GPIO32 high (32+128). Display shares the radio's SPI bus
// (DisplayTFT.cpp:34-38; radio MISO 19 from Startup.cpp:129) and is inverted
// (DisplayTFT.cpp:66-67).
inline constexpr BoardUiProfile kM5CoreGray{
    .name = "M5Stack Core Gray",
    .display = DisplayKind::TftSpi,
    .tft_mosi = 23,
    .tft_sclk = 18,
    .tft_miso = 19,
    .tft_cs = 14,
    .tft_dc = 27,
    .tft_rst = 33,
    .tft_madctl = kMadctlIli9342,
    .tft_invert = true,
    .tft_spi_hz = kTftSpiHz,
    .power_gpio = 32,
    .power_level = true,
    .button_gpio = {39, 38},
    .gps_rx = 16,  // Startup.cpp:126, the M5Stack GPS module
};

// M5Stack Core2, ILI9342. Startup.cpp:96-104: no GPIO buttons (255), data 23, clock 18, no
// reset pin, RS/DC 15, CS 5; shares the radio's SPI bus (radio MISO 38, Startup.cpp:109) and
// is inverted (DisplayTFT.cpp:34-38, 66-67). Display power and backlight come from the AXP192
// PMU, which is set up before the panel starts.
inline constexpr BoardUiProfile kM5Core2{
    .name = "M5Stack Core2",
    .display = DisplayKind::TftSpi,
    .tft_mosi = 23,
    .tft_sclk = 18,
    .tft_miso = 38,
    .tft_cs = 5,
    .tft_dc = 15,
    .tft_madctl = kMadctlIli9342,
    .tft_invert = true,
    .tft_spi_hz = kTftSpiHz,
    .gps_rx = 13,  // Startup.cpp:106, the M5Stack GPS module
};

// CYD (USB-C) E32R28T with ILI9341. Startup.cpp:194-199, 217-218: data 13, clock 14, no
// reset, RS/DC 2, CS 15, backlight GPIO21 high (21+128), button GPIO0, no second button.
// MISO 12 from the old probe (Startup.cpp:150). The old firmware shared this bus with the
// radio only when it found the radio there (Startup.cpp:181-212).
inline constexpr BoardUiProfile kCydIli9341{
    .name = "CYD E32R28T (ILI9341)",
    .display = DisplayKind::TftSpi,
    .tft_mosi = 13,
    .tft_sclk = 14,
    .tft_miso = 12,
    .tft_cs = 15,
    .tft_dc = 2,
    .tft_madctl = kMadctlIli9341,
    .tft_spi_hz = kTftSpiHz,
    .power_gpio = 21,
    .power_level = true,
    .button_gpio = {0, kNoPin},
    .gps_rx = 35,  // Startup.cpp:200, a module on the expansion connector
};

// Same board sold with an ST7789 panel (Startup.cpp:168-193 tells them apart by display ID).
inline constexpr BoardUiProfile kCydSt7789{
    .name = "CYD E32R28T (ST7789)",
    .display = DisplayKind::TftSpi,
    .tft_mosi = 13,
    .tft_sclk = 14,
    .tft_miso = 12,
    .tft_cs = 15,
    .tft_dc = 2,
    .tft_madctl = kMadctlSt7789,
    .tft_spi_hz = kTftSpiHz,
    .power_gpio = 21,
    .power_level = true,
    .button_gpio = {0, kNoPin},
    .gps_rx = 35,  // Startup.cpp:200, a module on the expansion connector
};

}  // namespace board_ui

// Named build profiles.
inline constexpr std::array<const BoardUiProfile*, 9> kBoardUiProfiles{
    &board_ui::kNone,       &board_ui::kTtgoLora32V21, &board_ui::kTtgoV1Heltec,
    &board_ui::kTBeam07,    &board_ui::kTBeam1x,       &board_ui::kM5CoreGray,
    &board_ui::kM5Core2,    &board_ui::kCydIli9341,    &board_ui::kCydSt7789,
};

}  // namespace cuf
