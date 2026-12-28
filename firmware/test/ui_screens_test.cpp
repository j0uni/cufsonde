// SPDX-License-Identifier: GPL-3.0-or-later
// Host test: status screens on a fake canvas for 128x64 mono and 320x240 colour, the two
// pixel formats, and the board display/button table.
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "cuf/board_ui.hpp"
#include "cuf/ui/canvas.hpp"
#include "cuf/ui/screens.hpp"
#include "cuf/ui/status_view.hpp"

using namespace cuf::ui;

namespace {

struct TextCall {
    int x, y, w, h;
    std::string text;
};

// Records every text and checks that nothing is drawn outside the screen. Glyphs are also
// painted through the real font code so the fill_rect path is covered.
class FakeCanvas final : public Canvas {
public:
    FakeCanvas(int w, int h) : w_(w), h_(h), lit_(static_cast<std::size_t>(w * h), false) {}
    int width() const override { return w_; }
    int height() const override { return h_; }
    void fill_rect(int x, int y, int w, int h, Rgb c) override {
        assert(w > 0 && h > 0);
        assert(x >= 0 && y >= 0 && x + w <= w_ && y + h <= h_);
        const bool on = !(c == colour::kBlack);
        for (int py = y; py < y + h; ++py) {
            for (int px = x; px < x + w; ++px) lit_[static_cast<std::size_t>(py * w_ + px)] = on;
        }
    }
    void text(int x, int y, std::string_view s, int scale, Rgb c) override {
        assert(!s.empty());
        texts.push_back({x, y, text_width(s, scale), text_height(scale), std::string(s)});
        Canvas::text(x, y, s, scale, c);
    }
    bool has(std::string_view needle) const {
        return std::any_of(texts.begin(), texts.end(), [&](const TextCall& t) { return t.text == needle; });
    }
    bool contains(std::string_view needle) const {
        return std::any_of(texts.begin(), texts.end(),
                           [&](const TextCall& t) { return t.text.find(needle) != std::string::npos; });
    }
    std::size_t lit_count() const { return static_cast<std::size_t>(std::count(lit_.begin(), lit_.end(), true)); }
    // Every text lies inside the screen and no two texts overlap.
    void check_layout() const {
        for (std::size_t i = 0; i < texts.size(); ++i) {
            const TextCall& a = texts[i];
            assert(a.x >= 0 && a.y >= 0 && a.x + a.w <= w_ && a.y + a.h <= h_);
            for (std::size_t j = i + 1; j < texts.size(); ++j) {
                const TextCall& b = texts[j];
                const bool apart = a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y;
                if (!apart) std::fprintf(stderr, "overlap: '%s' and '%s'\n", a.text.c_str(), b.text.c_str());
                assert(apart);
            }
        }
    }

    std::vector<TextCall> texts;

private:
    int w_, h_;
    std::vector<bool> lit_;
};

StatusView full_view() {
    StatusView v;
    v.mode = Mode::Receive;
    v.tuning = Tuning::Lock;
    v.frequency_hz = 403'000'000;
    v.sonde_type = "RS41";
    v.serial = "W1234567";
    v.latitude_deg = 60.123456;
    v.longitude_deg = 24.987654;
    v.altitude_m = 12345.4F;
    v.vertical_ms = -12.34F;
    v.horizontal_ms = 23.45F;
    v.rssi_dbm = -95.4F;
    v.last_heard_s = 3;
    v.scan_index = 3;
    v.scan_count = 12;
    v.wifi = WifiState::Connected;
    v.mqtt = MqttState::Connected;
    v.ssid = "fieldnet";
    v.ip = "192.168.1.20";
    v.battery_v = 4.12F;
    v.version = "0.2.0-dev";
    return v;
}

// Longest values every field can take, to provoke overflow and overlap.
StatusView worst_view() {
    StatusView v = full_view();
    v.frequency_hz = 1'680'999'999;
    v.sonde_type = "MP3H1XYZ";
    v.serial = "ABCDEFGHIJKLMNOP";
    v.latitude_deg = -89.999999;
    v.longitude_deg = -179.999999;
    v.altitude_m = 39999.0F;
    v.vertical_ms = -123.4F;
    v.horizontal_ms = 123.4F;
    v.rssi_dbm = -127.0F;
    v.last_heard_s = 5999;
    v.scan_index = 999;
    v.scan_count = 999;
    v.mqtt = MqttState::Connecting;
    v.wifi = WifiState::Off;
    v.ssid = "an-ssid-of-thirty-two-characters";
    v.ip = "255.255.255.255";
    v.battery_v = 12.34F;
    v.battery_percent = 100;
    v.battery_ma = -1999;
    v.battery_charging = true;
    v.version = "0.2.0-dev-abcdef0";
    return v;
}

constexpr std::array<std::array<int, 2>, 2> kSizes{{{128, 64}, {320, 240}}};
constexpr std::array<Screen, 4> kScreens{Screen::Scanner, Screen::Receive, Screen::Spectrum, Screen::Info};

}  // namespace

int main() {
    int checks = 0;

    // Spectrum test data: noise with one carrier.
    std::array<std::int8_t, 60> bins{};
    bins.fill(-118);
    bins[30] = -70;
    const SpectrumView spectrum{.rssi_dbm = bins, .start_hz = 400'000'000, .step_hz = 100'000};

    for (const auto& size : kSizes) {
        const int w = size[0];
        const int h = size[1];

        {  // Receive screen with every value known.
            FakeCanvas c(w, h);
            render(c, Screen::Receive, full_view());
            c.check_layout();
            assert(c.has("LOCK") && !c.has("MAN"));
            assert(c.has("RS41") && c.has("W1234567"));
            assert(c.has("403.000") && c.has("MHz"));
            assert(c.has("60.12346N") && c.has("24.98765E"));
            assert(c.has("12345m") && c.has("V-12.3m/s") && c.has("H23.5m/s"));
            assert(c.has("-95dBm") && c.has("3s ago"));
            assert(c.has("192.168.1.20") && c.has("4.12V") && !c.has("AP"));
            ++checks;
        }
        {  // Bottom line: the address is always there; link bars only on a network.
            StatusView v = full_view();
            v.ip = "192.168.100.200";  // the longest address fits beside the battery voltage
            FakeCanvas sta(w, h);
            render(sta, Screen::Scanner, v);
            sta.check_layout();
            assert(sta.has("192.168.100.200") && sta.has("4.12V"));
            v.battery_percent = 100;
            v.battery_charging = true;
            FakeCanvas charge(w, h);
            render(charge, Screen::Scanner, v);
            charge.check_layout();
            assert(charge.has("192.168.100.200") && charge.has("+100%") && !charge.has("4.12V"));
            v.battery_charging = false;
            v.battery_percent = 7;
            v.battery_ma = -128;
            FakeCanvas low(w, h);
            render(low, Screen::Info, v);
            low.check_layout();
            assert(low.has("7% 4.12V -128mA"));
            v.battery_percent = 78;
            v.battery_min_left = 1330;
            FakeCanvas left(w, h);
            render(left, Screen::Info, v);
            left.check_layout();
            assert(left.has("78% 128mA 22h10m"));
            v.battery_percent.reset();
            v.battery_v.reset();
            FakeCanvas mqtt(w, h);
            render(mqtt, Screen::Scanner, v);
            mqtt.check_layout();
            assert(mqtt.has("192.168.100.200") && mqtt.has("M"));
            v.mqtt = MqttState::Off;
            FakeCanvas plain(w, h);
            render(plain, Screen::Scanner, v);
            assert(!plain.has("M"));
            v.wifi = WifiState::AccessPoint;
            v.ip = "192.168.4.1";
            FakeCanvas ap(w, h);
            render(ap, Screen::Scanner, v);
            ap.check_layout();
            assert(ap.has("AP") && ap.has("192.168.4.1"));
            v.wifi = WifiState::Connecting;
            FakeCanvas joining(w, h);
            render(joining, Screen::Scanner, v);
            assert(joining.has("WiFi..") && !joining.has("192.168.4.1"));
            ++checks;
        }
        {  // MAN instead of LOCK; neither when the receiver was not tuned by either.
            StatusView v = full_view();
            v.tuning = Tuning::Manual;
            FakeCanvas man(w, h);
            render(man, Screen::Receive, v);
            man.check_layout();
            assert(man.has("MAN") && !man.has("LOCK"));
            v.tuning = Tuning::None;
            FakeCanvas none(w, h);
            render(none, Screen::Receive, v);
            assert(!none.has("MAN") && !none.has("LOCK"));
            ++checks;
        }
        {  // Unknown values are shown as absent, never as a number.
            StatusView v;
            v.mode = Mode::Receive;
            FakeCanvas c(w, h);
            render(c, Screen::Receive, v);
            c.check_layout();
            assert(c.has("---.---"));
            assert(std::count_if(c.texts.begin(), c.texts.end(), [](const TextCall& t) { return t.text == "--"; }) >= 7);
            assert(c.has("H--") && c.has("V--"));
            for (const TextCall& t : c.texts) {
                assert(t.text.find('0') == std::string::npos);  // no zero stands in for a missing value
            }
            assert(c.has("no WiFi"));
            ++checks;
        }
        {  // Southern/western positions and a climbing sonde.
            StatusView v = full_view();
            v.latitude_deg = -33.5;
            v.longitude_deg = -70.25;
            v.vertical_ms = 5.0F;
            FakeCanvas c(w, h);
            render(c, Screen::Receive, v);
            assert(c.has("33.50000S") && c.has("70.25000W") && c.has("V+5.0m/s"));
            ++checks;
        }
        {  // Scanner: with and without a heard sonde.
            StatusView v = full_view();
            v.mode = Mode::Scan;
            v.tuning = Tuning::None;
            FakeCanvas c(w, h);
            render(c, Screen::Scanner, v);
            c.check_layout();
            assert(c.has("SCAN") && c.has("3/12") && c.has("403.000") && c.has("RS41"));
            assert(c.has("W1234567") && c.has("3s ago") && c.has("Alt 12345m"));
            assert(!c.has("LOCK") && !c.has("MAN"));

            StatusView empty;
            FakeCanvas e(w, h);
            render(e, Screen::Scanner, empty);
            e.check_layout();
            assert(e.has("SCAN") && e.has("---.---") && e.has("No sonde heard") && e.has("--dBm") == false);
            assert(e.has("--"));
            ++checks;

            // No channel configured: both screens say how to add one, with the address the
            // receiver has, and without an empty frequency.
            StatusView fresh;
            fresh.no_channels = true;
            fresh.wifi = WifiState::AccessPoint;
            fresh.ssid = "CUFSonde";
            fresh.ip = "192.168.4.1";
            for (const Screen screen : {Screen::Scanner, Screen::Receive}) {
                FakeCanvas n(w, h);
                render(n, screen, fresh);
                n.check_layout();
                assert(n.has("No channels") && n.has("Add a frequency:") && n.has("CUFSonde"));
                assert(n.has("http://192.168.4.1") && !n.contains("---.---"));
                ++checks;
            }
            fresh.wifi = WifiState::Off;
            fresh.ip = "";
            FakeCanvas off(w, h);
            render(off, Screen::Scanner, fresh);
            off.check_layout();
            assert(off.has("No channels") && off.has("over USB set-up") && !off.contains("http://"));
            ++checks;
        }
        {  // Spectrum: bars and axis labels with data, a clear message without.
            FakeCanvas c(w, h);
            render(c, Screen::Spectrum, full_view(), spectrum);
            c.check_layout();
            assert(c.has("SPECTRUM") && c.has("400.0") && c.has("406.0") && c.has("-70dBm"));
            FakeCanvas e(w, h);
            render(e, Screen::Spectrum, full_view());
            e.check_layout();
            assert(e.has("no data") && e.has("---.-"));
            assert(c.lit_count() > e.lit_count());
            ++checks;
        }
        {  // Info screen.
            FakeCanvas c(w, h);
            render(c, Screen::Info, full_view());
            c.check_layout();
            assert(c.has("CUFSonde") && c.has("0.2.0-dev") && c.has("connected") && c.has("fieldnet"));
            assert(c.has("192.168.1.20") && c.has("4.12V") && c.has("receive LOCK"));
            StatusView empty;
            FakeCanvas e(w, h);
            render(e, Screen::Info, empty);
            e.check_layout();
            assert(e.has("off") && e.has("scan"));
            assert(std::count_if(e.texts.begin(), e.texts.end(), [](const TextCall& t) { return t.text == "--"; }) == 4);
            ++checks;
        }
        // Longest possible values: still in bounds, no overlap, badge kept.
        for (const Screen s : kScreens) {
            StatusView v = worst_view();
            FakeCanvas c(w, h);
            render(c, s, v, spectrum);
            c.check_layout();
            if (s == Screen::Receive) assert(c.has("LOCK"));
            v.tuning = Tuning::Manual;
            FakeCanvas m(w, h);
            render(m, s, v, spectrum);
            m.check_layout();
            if (s == Screen::Receive) assert(m.has("MAN"));
            ++checks;
        }
        {  // Values that are not numbers are treated as absent.
            StatusView v = full_view();
            v.altitude_m = std::numeric_limits<float>::quiet_NaN();
            v.latitude_deg = std::numeric_limits<double>::infinity();
            FakeCanvas c(w, h);
            render(c, Screen::Receive, v);
            c.check_layout();
            assert(c.has("--") && !c.contains("nan") && !c.contains("inf"));
            ++checks;
        }
    }

    {  // Mono canvas: SSD1306 page layout, clipping, dark colours are off.
        std::array<std::uint8_t, 128 * 64 / 8> buf{};
        MonoCanvas c(buf, 128, 64);
        c.fill_rect(0, 9, 1, 1, colour::kWhite);
        assert(buf[128] == 0x02);  // x 0, page 1, bit 1
        assert(c.pixel(0, 9) && !c.pixel(1, 9));
        c.fill_rect(120, 60, 100, 100, colour::kGreen);  // clipped at the edges
        c.fill_rect(-50, -50, 52, 52, colour::kAmber);
        assert(c.pixel(127, 63) && c.pixel(1, 1) && !c.pixel(2, 2) && !c.pixel(119, 59));
        c.fill_rect(0, 0, 128, 64, colour::kBlack);
        assert(std::all_of(buf.begin(), buf.end(), [](std::uint8_t b) { return b == 0; }));

        // A full screen renders and differs between LOCK and MAN.
        render(c, Screen::Receive, full_view());
        const std::uint32_t lock_hash = hash_bytes(buf);
        assert(std::any_of(buf.begin(), buf.end(), [](std::uint8_t b) { return b != 0; }));
        StatusView v = full_view();
        v.tuning = Tuning::Manual;
        render(c, Screen::Receive, v);
        assert(hash_bytes(buf) != lock_hash);
        render(c, Screen::Receive, full_view());
        assert(hash_bytes(buf) == lock_hash);  // same view, same frame: no redraw needed

        // The glyph 'L' at the origin: left column lit for 7 rows, bottom row 5 wide.
        c.clear();
        c.text(0, 0, "L", 1, colour::kWhite);
        for (int y = 0; y < 7; ++y) assert(c.pixel(0, y));
        for (int x = 0; x < 5; ++x) assert(c.pixel(x, 6));
        assert(!c.pixel(1, 0) && !c.pixel(5, 6) && !c.pixel(0, 7));
        ++checks;
    }
    {  // Colour canvas in bands: every band of a frame together equals a whole-frame render.
        constexpr int kW = 320, kH = 240, kBand = 24;
        std::vector<std::uint16_t> whole_buf(kW * kH);
        Rgb565BandCanvas whole(whole_buf, kW, kH, kH);
        whole.begin_band(0);
        render(whole, Screen::Receive, full_view());

        std::vector<std::uint16_t> band_buf(kW * kBand);
        Rgb565BandCanvas band(band_buf, kW, kH, kBand);
        std::size_t coloured = 0;
        for (int y = 0; y < kH; y += kBand) {
            band.begin_band(y);
            assert(band.band_rows() == kBand);
            render(band, Screen::Receive, full_view());
            for (int row = y; row < y + kBand; ++row) {
                for (int x = 0; x < kW; ++x) {
                    assert(band.raw_pixel(x, row) == whole.raw_pixel(x, row));
                    if (band.raw_pixel(x, row) != 0) ++coloured;
                }
            }
        }
        assert(coloured > 1000);
        // Wire format: RGB565, high byte first.
        assert(Rgb565BandCanvas::wire({255, 0, 0}) == 0x00F8);
        assert(Rgb565BandCanvas::wire({0, 0, 255}) == 0x1F00);
        assert(Rgb565BandCanvas::wire(colour::kWhite) == 0xFFFF);
        // The LOCK badge is green: some pixel of the top row band has the green value.
        band.begin_band(0);
        render(band, Screen::Receive, full_view());
        bool green = false;
        for (int x = 0; x < kW; ++x) green = green || band.raw_pixel(x, 2) == Rgb565BandCanvas::wire(colour::kGreen);
        assert(green);
        // A band past the bottom has no rows and draws nothing.
        band.begin_band(kH);
        assert(band.band_rows() == 0);
        render(band, Screen::Receive, full_view());
        ++checks;
    }
    {  // Board table: pins are consistent with the display kind; the S3 default has nothing.
        using cuf::DisplayKind;
        assert(cuf::board_ui::kNone.display == DisplayKind::None && cuf::board_ui::kNone.button_count() == 0);
        for (const cuf::BoardUiProfile* p : cuf::kBoardUiProfiles) {
            assert(!p->name.empty());
            if (p->display == DisplayKind::Ssd1306I2c) {
                assert(p->oled_sda >= 0 && p->oled_scl >= 0 && p->oled_sda != p->oled_scl && p->tft_cs < 0);
            } else if (p->display == DisplayKind::TftSpi) {
                assert(p->tft_mosi >= 0 && p->tft_sclk >= 0 && p->tft_cs >= 0 && p->tft_dc >= 0);
                assert(p->tft_spi_hz > 0 && p->tft_madctl != 0 && p->oled_sda < 0);
            }
            for (const std::int8_t pin : p->button_gpio) assert(pin >= -1 && pin <= 39);
        }
        assert(cuf::board_ui::kTtgoLora32V21.oled_sda == 21 && cuf::board_ui::kTtgoLora32V21.oled_scl == 22);
        assert(cuf::board_ui::kTtgoV1Heltec.oled_rst == 16 && cuf::board_ui::kTtgoV1Heltec.button_gpio[0] == 0);
        assert(cuf::board_ui::kTBeam1x.button_gpio[0] == 38 && cuf::board_ui::kTBeam07.button_gpio[0] == 39);
        assert(cuf::board_ui::kM5CoreGray.button_count() == 2);
        ++checks;
    }

    std::printf("ui screens: %d checks passed\n", checks);
    return 0;
}
