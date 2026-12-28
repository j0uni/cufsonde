// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/ui/canvas.hpp"

#include <algorithm>

#include "font5x7.hpp"

namespace cuf::ui {

namespace {

struct Clip {
    int x0, y0, x1, y1;  // half-open
    bool empty() const { return x0 >= x1 || y0 >= y1; }
};

Clip clip_rect(int x, int y, int w, int h, int cx0, int cy0, int cx1, int cy1) {
    // Widen before adding so huge arguments cannot overflow.
    const long long x1 = static_cast<long long>(x) + w;
    const long long y1 = static_cast<long long>(y) + h;
    return {std::max(x, cx0), std::max(y, cy0),
            static_cast<int>(std::min<long long>(x1, cx1)),
            static_cast<int>(std::min<long long>(y1, cy1))};
}

}  // namespace

void Canvas::text(int x, int y, std::string_view text, int scale, Rgb colour) {
    if (scale < 1) return;
    for (const char ch : text) {
        int code = static_cast<unsigned char>(ch);
        if (code < detail::kFontFirst || code > detail::kFontLast) code = '?';
        const std::uint8_t* glyph = &detail::kFont5x7[static_cast<std::size_t>(code - detail::kFontFirst) * 5];
        for (int col = 0; col < 5; ++col) {
            const unsigned bits = glyph[col];
            // Vertical runs of set pixels become one rectangle each.
            for (int row = 0; row < 8;) {
                if (!((bits >> row) & 1U)) {
                    ++row;
                    continue;
                }
                int end = row;
                while (end < 8 && ((bits >> end) & 1U)) ++end;
                fill_rect(x + col * scale, y + row * scale, scale, (end - row) * scale, colour);
                row = end;
            }
        }
        x += kGlyphCellW * scale;
    }
}

MonoCanvas::MonoCanvas(std::span<std::uint8_t> buffer, int width, int height)
    : buffer_(buffer), width_(width), height_(height) {
    if (width_ < 0 || height_ < 0 || buffer_.size() < static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) / 8) {
        width_ = 0;
        height_ = 0;
    }
}

void MonoCanvas::clear() { std::fill(buffer_.begin(), buffer_.end(), std::uint8_t{0}); }

bool MonoCanvas::pixel(int x, int y) const {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) return false;
    return (buffer_[static_cast<std::size_t>(x + (y / 8) * width_)] >> (y % 8)) & 1U;
}

void MonoCanvas::fill_rect(int x, int y, int w, int h, Rgb colour) {
    const Clip c = clip_rect(x, y, w, h, 0, 0, width_, height_);
    if (c.empty()) return;
    const bool on = colour.r >= 64 || colour.g >= 64 || colour.b >= 64;
    for (int py = c.y0; py < c.y1; ++py) {
        const auto mask = static_cast<std::uint8_t>(1U << (py % 8));
        std::uint8_t* row = &buffer_[static_cast<std::size_t>((py / 8) * width_)];
        for (int px = c.x0; px < c.x1; ++px) {
            if (on) {
                row[px] = static_cast<std::uint8_t>(row[px] | mask);
            } else {
                row[px] = static_cast<std::uint8_t>(row[px] & ~mask);
            }
        }
    }
}

Rgb565BandCanvas::Rgb565BandCanvas(std::span<std::uint16_t> buffer, int width, int height, int band_height)
    : buffer_(buffer), width_(width), height_(height), band_height_(band_height) {
    if (width_ < 0 || height_ < 0 || band_height_ < 1 ||
        buffer_.size() < static_cast<std::size_t>(width_) * static_cast<std::size_t>(band_height_)) {
        width_ = 0;
        height_ = 0;
        band_height_ = 1;
    }
}

void Rgb565BandCanvas::begin_band(int y) {
    band_y_ = y;
    std::fill(buffer_.begin(), buffer_.end(), std::uint16_t{0});
}

int Rgb565BandCanvas::band_rows() const {
    return std::clamp(height_ - band_y_, 0, band_height_);
}

std::uint16_t Rgb565BandCanvas::raw_pixel(int x, int y) const {
    if (x < 0 || x >= width_ || y < band_y_ || y >= band_y_ + band_rows()) return 0;
    return buffer_[static_cast<std::size_t>((y - band_y_) * width_ + x)];
}

void Rgb565BandCanvas::fill_rect(int x, int y, int w, int h, Rgb colour) {
    const Clip c = clip_rect(x, y, w, h, 0, band_y_, width_, band_y_ + band_rows());
    if (c.empty()) return;
    const std::uint16_t value = wire(colour);
    for (int py = c.y0; py < c.y1; ++py) {
        std::uint16_t* row = &buffer_[static_cast<std::size_t>((py - band_y_) * width_)];
        std::fill(row + c.x0, row + c.x1, value);
    }
}

std::uint32_t hash_bytes(std::span<const std::uint8_t> bytes) {
    std::uint32_t hash = 2166136261U;
    for (const std::uint8_t b : bytes) {
        hash ^= b;
        hash *= 16777619U;
    }
    return hash;
}

}  // namespace cuf::ui
