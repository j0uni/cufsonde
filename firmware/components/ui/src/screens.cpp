// SPDX-License-Identifier: GPL-3.0-or-later
#include "cuf/ui/screens.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>

namespace cuf::ui {

namespace {

constexpr std::string_view kAbsent = "--";

// Small fixed text builder; appending past the end truncates.
class Line {
public:
    Line& add(std::string_view text) {
        for (const char c : text) {
            if (size_ < sizeof(data_)) data_[size_++] = c;
        }
        return *this;
    }
    Line& add(char c) { return add(std::string_view{&c, 1}); }
    Line& add_uint(unsigned long long value, int min_digits = 1) {
        char digits[20];
        int n = 0;
        do {
            digits[n++] = static_cast<char>('0' + value % 10);
            value /= 10;
        } while (value != 0 && n < 20);
        for (int pad = min_digits - n; pad > 0; --pad) add('0');
        while (n > 0) add(digits[--n]);
        return *this;
    }
    // Fixed-point decimal without printf, so it does not depend on the libc float support.
    Line& add_fixed(double value, int decimals, bool always_sign = false) {
        if (!std::isfinite(value) || std::fabs(value) > 1e9) return add(kAbsent);
        double scale = 1.0;
        for (int i = 0; i < decimals; ++i) scale *= 10.0;
        const auto scaled = static_cast<unsigned long long>(std::llround(std::fabs(value) * scale));
        const auto divisor = static_cast<unsigned long long>(scale);
        if (value < 0 && scaled != 0) {
            add('-');
        } else if (always_sign) {
            add('+');
        }
        add_uint(scaled / divisor);
        if (decimals > 0) {
            add('.');
            add_uint(scaled % divisor, decimals);
        }
        return *this;
    }
    std::string_view view() const { return {data_, size_}; }

private:
    char data_[40]{};
    std::size_t size_ = 0;
};

Line frequency_mhz(std::optional<std::uint32_t> hz, int decimals) {
    Line line;
    if (!hz) return line.add(decimals == 3 ? "---.---" : "---.-");
    return line.add_fixed(*hz / 1e6, decimals);
}

Line coordinate(std::optional<double> degrees, char positive, char negative) {
    Line line;
    if (!degrees || !std::isfinite(*degrees)) return line.add(kAbsent);
    line.add_fixed(std::fabs(*degrees), 5);
    return line.add(*degrees < 0 ? negative : positive);
}

Line with_unit(std::string_view prefix, std::optional<float> value, int decimals, std::string_view unit,
               bool always_sign = false) {
    Line line;
    line.add(prefix);
    if (!value || !std::isfinite(*value)) return line.add(kAbsent);
    return line.add_fixed(*value, decimals, always_sign).add(unit);
}

Line age(std::optional<std::uint32_t> seconds) {
    Line line;
    if (!seconds) return line.add(kAbsent);
    if (*seconds < 100) return line.add_uint(*seconds).add("s ago");
    if (*seconds < 6000) return line.add_uint(*seconds / 60).add('m').add_uint(*seconds % 60, 2).add('s');
    return line.add(">99m");
}

// "78% 128mA 5h20m" on the battery, "78% 3.92V +450mA" otherwise; at most 17 characters.
Line battery(const StatusView& v) {
    Line line;
    if (v.battery_percent) line.add_fixed(*v.battery_percent, 0).add("% ");
    if (v.battery_min_left) {
        if (v.battery_ma) line.add_fixed(std::abs(*v.battery_ma), 0).add("mA ");
        return line.add_uint(static_cast<unsigned>(*v.battery_min_left) / 60).add('h')
            .add_uint(static_cast<unsigned>(*v.battery_min_left) % 60, 2).add('m');
    }
    if (!v.battery_v) return line.add(kAbsent);
    line.add_fixed(*v.battery_v, 2).add('V');
    if (v.battery_ma && *v.battery_ma != 0) line.add(' ').add_fixed(*v.battery_ma, 0, true).add("mA");
    return line;
}

std::string_view wifi_word(WifiState state) {
    switch (state) {
        case WifiState::Off: return "off";
        case WifiState::Connecting: return "connecting";
        case WifiState::Connected: return "connected";
        case WifiState::AccessPoint: return "access point";
    }
    return "off";
}

std::string_view mqtt_word(MqttState state) {
    switch (state) {
        case MqttState::Off: return "off";
        case MqttState::Connecting: return "connecting";
        case MqttState::Connected: return "connected";
    }
    return "off";
}

// Coordinates are designed on a 128x64 grid and stretched to the canvas; text uses an
// integer scale so glyphs stay sharp.
class Layout {
public:
    explicit Layout(Canvas& canvas)
        : canvas_(canvas), w_(canvas.width()), h_(canvas.height()), s_(std::max(1, std::min(w_ / 128, h_ / 64))) {}

    int w() const { return w_; }
    int h() const { return h_; }
    int small() const { return s_; }
    int big() const { return 2 * s_; }
    int x(int grid) const { return grid * w_ / 128; }
    int y(int grid) const { return grid * h_ / 64; }

    void clear() { canvas_.fill_rect(0, 0, w_, h_, colour::kBlack); }

    // Text starting at px, cut to what fits before limit_px. Returns the pixel after it.
    int left(int px, int py, std::string_view text, int scale, Rgb c, int limit_px = -1) {
        if (limit_px < 0 || limit_px > w_) limit_px = w_;
        text = fit(text, limit_px - px, scale);
        if (text.empty()) return px;
        canvas_.text(px, py, text, scale, c);
        return px + text_width(text, scale);
    }

    // Text ending at right_px, cut to what fits after limit_px. Returns its left pixel.
    int right(int right_px, int py, std::string_view text, int scale, Rgb c, int limit_px = 0) {
        text = fit(text, right_px - limit_px, scale);
        if (text.empty()) return right_px;
        const int px = right_px - text_width(text, scale);
        canvas_.text(px, py, text, scale, c);
        return px;
    }

    void centre(int py, std::string_view text, int scale, Rgb c) {
        text = fit(text, w_, scale);
        if (!text.empty()) canvas_.text((w_ - text_width(text, scale)) / 2, py, text, scale, c);
    }

    // Filled label with dark text, ending at the right edge. Returns its left pixel.
    int badge_right(int py, std::string_view text, Rgb fill) {
        const int tw = text_width(text, s_);
        const int bw = tw + 2 * s_;
        const int px = w_ - bw;
        canvas_.fill_rect(px, py, bw, text_height(s_), fill);
        canvas_.text(px + s_, py, text, s_, colour::kBlack);
        return px;
    }

    void rect(int px, int py, int pw, int ph, Rgb c) { canvas_.fill_rect(px, py, pw, ph, c); }

private:
    static std::string_view fit(std::string_view text, int available_px, int scale) {
        if (available_px <= 0) return {};
        // n characters need (6n - 1) * scale pixels.
        const auto max_chars = static_cast<std::size_t>((available_px / scale + 1) / kGlyphCellW);
        return text.substr(0, std::min(text.size(), max_chars));
    }

    Canvas& canvas_;
    int w_;
    int h_;
    int s_;
};

// Bottom line shared by the scanner and receive screens. Left: the link symbol (signal bars,
// only while the receiver is on a network as a station) and the address the web pages are at;
// "AP" and the address while it runs its own access point. Right: battery ("+" while it is
// charged; volts when the charge is not known), else "M" while the
// MQTT broker is connected.
void status_line(Layout& l, const StatusView& v) {
    const int py = l.y(56);
    const int s = l.small();
    int right_edge = l.w();
    if (v.battery_percent) {
        Line text;
        if (v.battery_charging) text.add('+');
        text.add_fixed(*v.battery_percent, 0).add('%');
        const Rgb c = v.battery_charging ? colour::kGreen : *v.battery_percent < 15 ? colour::kAmber : colour::kGrey;
        right_edge = l.right(l.w(), py, text.view(), s, c) - 2 * s;
    } else if (v.battery_v) {
        right_edge = l.right(l.w(), py, with_unit("", v.battery_v, 2, "V").view(), s, colour::kGrey) - 2 * s;
    }
    int px = 0;
    switch (v.wifi) {
        case WifiState::Off: l.left(0, py, "no WiFi", s, colour::kGrey, right_edge); return;
        case WifiState::Connecting: l.left(0, py, "WiFi..", s, colour::kGrey, right_edge); return;
        case WifiState::Connected:
            // Four bars rising to the right, as tall as the text.
            for (int i = 0; i < 4; ++i) l.rect(2 * i * s, py + (6 - 2 * i) * s, s, (1 + 2 * i) * s, colour::kGreen);
            px = 8 * s;
            break;
        case WifiState::AccessPoint: px = l.left(0, py, "AP", s, colour::kAmber, right_edge) + 3 * s; break;
    }
    px = l.left(px, py, v.ip.empty() ? kAbsent : v.ip.view(), s, colour::kWhite, right_edge);
    if (v.mqtt == MqttState::Connected && px + (kGlyphCellW + 3) * s <= right_edge) {
        l.right(right_edge, py, "M", s, colour::kGrey, px + 3 * s);
    }
}

// Large frequency on the left; two short texts stacked on its right.
void frequency_block(Layout& l, const StatusView& v, std::string_view upper, Rgb upper_colour) {
    const int py = l.y(10);
    const int end = l.left(0, py, frequency_mhz(v.frequency_hz, 3).view(), l.big(), colour::kWhite);
    const int limit = end + l.small();
    l.right(l.w(), py, upper, l.small(), upper_colour, limit);
    l.right(l.w(), l.y(19), with_unit("", v.rssi_dbm, 0, "dBm").view(), l.small(), colour::kWhite, limit);
}

void draw_scanner(Layout& l, const StatusView& v) {
    int right_edge = l.w();
    if (v.scan_index && v.scan_count) {
        Line pos;
        pos.add_uint(*v.scan_index).add('/').add_uint(*v.scan_count);
        right_edge = l.right(l.w(), 0, pos.view(), l.small(), colour::kGrey) - kGlyphCellW * l.small();
    }
    l.left(0, 0, "SCAN", l.small(), colour::kCyan, right_edge);
    frequency_block(l, v, v.sonde_type.empty() ? std::string_view{"MHz"} : v.sonde_type.view(), colour::kGrey);

    if (v.serial.empty()) {
        l.left(0, l.y(28), "No sonde heard", l.small(), colour::kGrey);
    } else {
        const int end = l.left(0, l.y(28), "Last ", l.small(), colour::kGrey);
        l.left(end + l.small(), l.y(28), v.serial.view(), l.small(), colour::kWhite);
        const int age_end = l.left(0, l.y(37), "Heard ", l.small(), colour::kGrey);
        l.left(age_end + l.small(), l.y(37), age(v.last_heard_s).view(), l.small(), colour::kWhite);
        l.left(0, l.y(46), with_unit("Alt ", v.altitude_m, 0, "m").view(), l.small(), colour::kWhite);
    }
    status_line(l, v);
}

// Nothing to listen to: say so and say where channels are added. The address is the one the
// receiver has now (its own access point after a fresh installation).
void draw_no_channels(Layout& l, const StatusView& v) {
    l.left(0, 0, "No channels", l.small(), colour::kCyan);
    l.left(0, l.y(10), "Add a frequency:", l.small(), colour::kWhite);
    const bool reachable = (v.wifi == WifiState::AccessPoint || v.wifi == WifiState::Connected) && !v.ip.empty();
    if (reachable) {
        if (!v.ssid.empty()) {
            const int end = l.left(0, l.y(19), "WiFi ", l.small(), colour::kGrey);
            l.left(end, l.y(19), v.ssid.view(), l.small(), colour::kWhite, l.w());
        }
        Line url;
        url.add("http://").add(v.ip.view());
        l.left(0, l.y(28), url.view(), l.small(), colour::kWhite, l.w());
        l.left(0, l.y(37), "page QRG, or USB", l.small(), colour::kGrey);
    } else {
        l.left(0, l.y(19), "over USB set-up", l.small(), colour::kWhite);
        l.left(0, l.y(28), "(no network yet)", l.small(), colour::kGrey);
    }
    status_line(l, v);
}

void draw_receive(Layout& l, const StatusView& v) {
    int right_edge = l.w();
    if (v.tuning == Tuning::Lock) right_edge = l.badge_right(0, "LOCK", colour::kGreen);
    if (v.tuning == Tuning::Manual) right_edge = l.badge_right(0, "MAN", colour::kAmber);
    right_edge -= l.small() * 2;
    int px = l.left(0, 0, v.sonde_type.empty() ? kAbsent : v.sonde_type.view(), l.small(), colour::kCyan, right_edge);
    px += kGlyphCellW * l.small();
    l.left(px, 0, v.serial.empty() ? kAbsent : v.serial.view(), l.small(), colour::kWhite, right_edge);

    frequency_block(l, v, "MHz", colour::kGrey);

    const int gap = kGlyphCellW * l.small();
    int end = l.left(0, l.y(28), coordinate(v.latitude_deg, 'N', 'S').view(), l.small(), colour::kWhite);
    l.right(l.w(), l.y(28), with_unit("", v.altitude_m, 0, "m").view(), l.small(), colour::kWhite, end + gap);
    end = l.left(0, l.y(37), coordinate(v.longitude_deg, 'E', 'W').view(), l.small(), colour::kWhite);
    l.right(l.w(), l.y(37), with_unit("V", v.vertical_ms, 1, "m/s", true).view(), l.small(), colour::kWhite, end + gap);
    end = l.left(0, l.y(46), with_unit("H", v.horizontal_ms, 1, "m/s").view(), l.small(), colour::kWhite);
    l.right(l.w(), l.y(46), age(v.last_heard_s).view(), l.small(), colour::kGrey, end + gap);
    status_line(l, v);
}

void draw_spectrum(Layout& l, const SpectrumView& sp) {
    const int end = l.left(0, 0, "SPECTRUM", l.small(), colour::kCyan);
    const int top = l.y(10);
    const int bottom = l.y(54);
    const int plot_h = bottom - top;
    const std::size_t bins = sp.rssi_dbm.size();
    const int span_db = static_cast<int>(sp.top_dbm) - static_cast<int>(sp.floor_dbm);

    if (bins == 0 || span_db <= 0 || plot_h <= 0) {
        l.centre(top + plot_h / 2 - text_height(l.small()) / 2, "no data", l.small(), colour::kGrey);
    } else {
        int peak = sp.rssi_dbm[0];
        for (int px = 0; px < l.w(); ++px) {
            // Each column shows the strongest of the bins it covers.
            const std::size_t first = static_cast<std::size_t>(px) * bins / static_cast<std::size_t>(l.w());
            const std::size_t last = std::max(first + 1, static_cast<std::size_t>(px + 1) * bins / static_cast<std::size_t>(l.w()));
            int level = sp.rssi_dbm[first];
            for (std::size_t i = first + 1; i < last && i < bins; ++i) level = std::max<int>(level, sp.rssi_dbm[i]);
            peak = std::max(peak, level);
            const int bar = std::clamp((level - sp.floor_dbm) * plot_h / span_db, 0, plot_h);
            if (bar > 0) l.rect(px, bottom - bar, 1, bar, colour::kGreen);
        }
        Line peak_text;
        peak_text.add_fixed(peak, 0).add("dBm");
        l.right(l.w(), 0, peak_text.view(), l.small(), colour::kWhite, end + kGlyphCellW * l.small());
    }
    l.rect(0, bottom, l.w(), 1, colour::kGrey);

    // Frequency of the left and right edge.
    std::optional<std::uint32_t> stop_hz;
    if (sp.start_hz && sp.step_hz && bins > 0) {
        stop_hz = *sp.start_hz + static_cast<std::uint32_t>(bins) * *sp.step_hz;
    }
    const int py = l.y(56);
    const int left_end = l.left(0, py, frequency_mhz(sp.start_hz, 1).view(), l.small(), colour::kGrey);
    l.right(l.w(), py, frequency_mhz(stop_hz, 1).view(), l.small(), colour::kGrey, left_end + l.small());
}

void draw_info(Layout& l, const StatusView& v) {
    const int end = l.left(0, 0, "CUFSonde", l.small(), colour::kCyan);
    l.right(l.w(), 0, v.version.empty() ? kAbsent : v.version.view(), l.small(), colour::kGrey,
            end + kGlyphCellW * l.small());

    const auto row = [&l](int grid_y, std::string_view label, std::string_view value) {
        const int label_end = l.left(0, l.y(grid_y), label, l.small(), colour::kGrey);
        l.left(label_end + kGlyphCellW * l.small(), l.y(grid_y), value.empty() ? kAbsent : value, l.small(),
               colour::kWhite);
    };
    row(10, "WiFi", wifi_word(v.wifi));
    row(19, "SSID", v.ssid.view());
    row(28, "IP", v.ip.view());
    row(37, "MQTT", mqtt_word(v.mqtt));
    row(46, "Batt", battery(v).view());

    Line mode;
    switch (v.mode) {
        case Mode::Scan: mode.add("scan"); break;
        case Mode::Receive: mode.add("receive"); break;
        case Mode::Spectrum: mode.add("spectrum"); break;
    }
    if (v.tuning == Tuning::Lock) mode.add(" LOCK");
    if (v.tuning == Tuning::Manual) mode.add(" MAN");
    row(56, "Mode", mode.view());
}

}  // namespace

void render(Canvas& canvas, Screen screen, const StatusView& view, const SpectrumView& spectrum) {
    Layout layout(canvas);
    layout.clear();
    if (canvas.width() < 64 || canvas.height() < 32) return;
    switch (screen) {
        case Screen::Scanner: view.no_channels ? draw_no_channels(layout, view) : draw_scanner(layout, view); break;
        case Screen::Receive: view.no_channels ? draw_no_channels(layout, view) : draw_receive(layout, view); break;
        case Screen::Spectrum: draw_spectrum(layout, spectrum); break;
        case Screen::Info: draw_info(layout, view); break;
    }
}

}  // namespace cuf::ui
