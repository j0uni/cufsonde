// SPDX-License-Identifier: GPL-3.0-or-later
// What the status screens show. A plain copyable value the app fills from its own state;
// it does not depend on core, radio or decoder types. A value that is not known stays
// std::nullopt (or an empty text) and is drawn as "--", never as zero.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace cuf::ui {

// Fixed-capacity text, truncating on assignment, so a StatusView can be copied between tasks.
template <std::size_t N>
class FixedText {
public:
    constexpr FixedText() = default;
    constexpr FixedText(std::string_view text) { assign(text); }  // NOLINT: implicit on purpose
    constexpr FixedText(const char* text) { assign(text ? std::string_view{text} : std::string_view{}); }  // NOLINT

    constexpr void assign(std::string_view text) {
        size_ = text.size() < N ? text.size() : N;
        for (std::size_t i = 0; i < size_; ++i) data_[i] = text[i];
    }
    constexpr std::string_view view() const { return {data_.data(), size_}; }
    constexpr bool empty() const { return size_ == 0; }

private:
    std::array<char, N> data_{};
    std::size_t size_ = 0;
};

enum class Mode : std::uint8_t { Scan, Receive, Spectrum };

// How the receive frequency was chosen. Lock = automatic descent lock, Manual = tuned by the
// user ("LOCK" and "MAN" on the receiver screen).
enum class Tuning : std::uint8_t { None, Lock, Manual };

enum class WifiState : std::uint8_t { Off, Connecting, Connected, AccessPoint };
enum class MqttState : std::uint8_t { Off, Connecting, Connected };

struct StatusView {
    Mode mode = Mode::Scan;
    Tuning tuning = Tuning::None;

    std::optional<std::uint32_t> frequency_hz;
    FixedText<8> sonde_type;   // "RS41", "DFM", ...
    FixedText<16> serial;

    std::optional<double> latitude_deg;
    std::optional<double> longitude_deg;
    std::optional<float> altitude_m;
    std::optional<float> vertical_ms;    // positive = climbing
    std::optional<float> horizontal_ms;
    std::optional<float> rssi_dbm;
    std::optional<std::uint32_t> last_heard_s;  // seconds since the last good frame

    // The receiver has no channel to listen to (fresh installation): the scanner and receive
    // screens show how to add one instead of an empty frequency.
    bool no_channels = false;

    // Scanner position, 1-based channel of count.
    std::optional<std::uint16_t> scan_index;
    std::optional<std::uint16_t> scan_count;

    WifiState wifi = WifiState::Off;
    MqttState mqtt = MqttState::Off;
    FixedText<32> ssid;
    FixedText<15> ip;          // dotted IPv4
    std::optional<float> battery_v;
    std::optional<int> battery_percent;
    std::optional<int> battery_ma;        // out of the battery negative
    std::optional<int> battery_min_left;
    bool battery_charging = false;
    FixedText<16> version;
};

// RSSI over frequency for the spectrum screen. The span must stay valid during render().
struct SpectrumView {
    std::span<const std::int8_t> rssi_dbm;      // one value per bin, low frequency first
    std::optional<std::uint32_t> start_hz;      // frequency of the first bin
    std::optional<std::uint32_t> step_hz;       // bin spacing
    std::int8_t floor_dbm = -125;               // bottom of the plot (old config "noisefloor")
    std::int8_t top_dbm = -45;                  // top of the plot
};

}  // namespace cuf::ui
