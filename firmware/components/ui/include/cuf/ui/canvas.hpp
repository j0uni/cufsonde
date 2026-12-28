// SPDX-License-Identifier: GPL-3.0-or-later
// Drawing surface the status screens render into, plus the two pixel formats the displays
// need. No ESP-IDF includes: the same code runs in the host tests.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace cuf::ui {

struct Rgb {
    std::uint8_t r = 0, g = 0, b = 0;
    constexpr bool operator==(const Rgb&) const = default;
};

namespace colour {
inline constexpr Rgb kBlack{0, 0, 0};
inline constexpr Rgb kWhite{255, 255, 255};
inline constexpr Rgb kGrey{160, 160, 160};
inline constexpr Rgb kGreen{0, 220, 90};
inline constexpr Rgb kAmber{255, 180, 0};
inline constexpr Rgb kCyan{80, 200, 255};
}  // namespace colour

// Font cell: 5x7 glyph (descenders use an eighth row) in a 6x8 cell, times an integer scale.
inline constexpr int kGlyphCellW = 6;
inline constexpr int kGlyphCellH = 8;

// Pixel width of a text without the trailing gap column; 0 for an empty text.
constexpr int text_width(std::size_t chars, int scale) {
    return chars == 0 ? 0 : (static_cast<int>(chars) * kGlyphCellW - 1) * scale;
}
constexpr int text_width(std::string_view text, int scale) { return text_width(text.size(), scale); }
constexpr int text_height(int scale) { return kGlyphCellH * scale; }

class Canvas {
public:
    virtual ~Canvas() = default;
    virtual int width() const = 0;
    virtual int height() const = 0;
    // Fills a rectangle. Implementations clip to their own area.
    virtual void fill_rect(int x, int y, int w, int h, Rgb colour) = 0;
    // Draws text with its top-left corner at (x, y). The default paints the built-in font
    // through fill_rect; characters outside 0x20..0x7E are drawn as '?'.
    virtual void text(int x, int y, std::string_view text, int scale, Rgb colour);
};

// 1 bit per pixel in SSD1306 page layout: byte = x + (y / 8) * width, bit = y % 8.
// Any colour that is not dark turns the pixel on.
class MonoCanvas final : public Canvas {
public:
    // buffer must hold width * height / 8 bytes; height must be a multiple of 8.
    MonoCanvas(std::span<std::uint8_t> buffer, int width, int height);
    int width() const override { return width_; }
    int height() const override { return height_; }
    void fill_rect(int x, int y, int w, int h, Rgb colour) override;
    void clear();
    bool pixel(int x, int y) const;

private:
    std::span<std::uint8_t> buffer_;
    int width_;
    int height_;
};

// RGB565 in wire byte order (high byte first) for one horizontal band of a larger screen.
// The screen is drawn once per band, so a 320x240 panel needs only a small buffer.
class Rgb565BandCanvas final : public Canvas {
public:
    // buffer must hold width * band_height pixels.
    Rgb565BandCanvas(std::span<std::uint16_t> buffer, int width, int height, int band_height);
    int width() const override { return width_; }
    int height() const override { return height_; }
    void fill_rect(int x, int y, int w, int h, Rgb colour) override;

    // Selects the band starting at row y and fills it with black.
    void begin_band(int y);
    int band_y() const { return band_y_; }
    int band_rows() const;  // rows of the current band that are on the screen
    // Pixel of the current band as stored (wire byte order); y is a screen row.
    std::uint16_t raw_pixel(int x, int y) const;
    static constexpr std::uint16_t wire(Rgb c) {
        const auto v = static_cast<std::uint16_t>(((c.r & 0xF8) << 8) | ((c.g & 0xFC) << 3) | (c.b >> 3));
        return static_cast<std::uint16_t>((v << 8) | (v >> 8));
    }

private:
    std::span<std::uint16_t> buffer_;
    int width_;
    int height_;
    int band_height_;
    int band_y_ = 0;
};

// FNV-1a, used to skip sending a frame or band that did not change.
std::uint32_t hash_bytes(std::span<const std::uint8_t> bytes);

}  // namespace cuf::ui
