// SPDX-License-Identifier: GPL-3.0-or-later
// Button gestures: debounce and timing classification, free of hardware so it runs in host
// tests. Thresholds are those of rdz_ttgo_sonde's RX_FSK/src/Keyboard.cpp (buttonISR):
// a press within 500 ms (and more than 100 ms) after the previous release is a double press,
// a hold longer than 1500 ms is "medium", 4000 ms or more is "long".
//
// Difference from the old code: there a double press first reported a short press and then
// the double press. Here one gesture gives one event, so a short press is reported when the
// 500 ms double-press window has passed.
#pragma once

#include <cstdint>
#include <optional>

namespace cuf::ui {

enum class Gesture : std::uint8_t { Short, Double, Medium, Long };

struct ButtonEvent {
    std::uint8_t button = 0;  // 0 = first button, 1 = second button
    Gesture gesture = Gesture::Short;
    constexpr bool operator==(const ButtonEvent&) const = default;
};

struct GestureTiming {
    std::uint32_t debounce_ms = 30;        // level must be stable this long (new; old code had none)
    std::uint32_t double_min_gap_ms = 100; // Keyboard.cpp: "now - keydownTime > 100"
    std::uint32_t double_window_ms = 500;  // Keyboard.cpp: "now - keydownTime < 500"
    std::uint32_t medium_ms = 1500;        // Keyboard.cpp: "elapsed > 1500"
    std::uint32_t long_ms = 4000;          // Keyboard.cpp: "elapsed < 4000" is still medium
};

// One instance per button. Call update() regularly (about every 10 ms) with the raw level.
// Times are milliseconds from any monotonic clock; wrap-around of the 32-bit value is fine.
class GestureClassifier {
public:
    constexpr GestureClassifier() = default;
    constexpr explicit GestureClassifier(GestureTiming timing) : timing_(timing) {}

    constexpr std::optional<Gesture> update(bool pressed, std::uint32_t now_ms) {
        if (!started_) {
            // A button that is already down at start (boot strap pin, T-Beam GPIO39 glitch)
            // is ignored until it has been released once.
            started_ = true;
            raw_ = stable_ = pressed;
            raw_since_ = now_ms;
            armed_ = !pressed;
            return std::nullopt;
        }
        if (pressed != raw_) {
            raw_ = pressed;
            raw_since_ = now_ms;
        }
        if (raw_ != stable_ && now_ms - raw_since_ >= timing_.debounce_ms) {
            stable_ = raw_;
            return stable_ ? on_press(raw_since_) : on_release(raw_since_);
        }
        // A short press is final once no second press came in time. Wait while an edge is
        // still being debounced, it may be that second press.
        if (short_pending_ && !stable_ && raw_ == stable_ &&
            now_ms - release_ms_ >= timing_.double_window_ms) {
            short_pending_ = false;
            return Gesture::Short;
        }
        return std::nullopt;
    }

    constexpr bool is_down() const { return stable_ && armed_; }

private:
    constexpr std::optional<Gesture> on_press(std::uint32_t at_ms) {
        if (!armed_) return std::nullopt;
        press_ms_ = at_ms;
        second_press_ = false;
        if (short_pending_) {
            short_pending_ = false;
            const std::uint32_t gap = at_ms - release_ms_;
            if (gap > timing_.double_min_gap_ms && gap < timing_.double_window_ms) {
                second_press_ = true;
            } else {
                return Gesture::Short;  // the earlier press stands alone; this one starts anew
            }
        }
        return std::nullopt;
    }

    constexpr std::optional<Gesture> on_release(std::uint32_t at_ms) {
        if (!armed_) {
            armed_ = true;
            return std::nullopt;
        }
        const std::uint32_t held = at_ms - press_ms_;
        if (held > timing_.medium_ms) return held < timing_.long_ms ? Gesture::Medium : Gesture::Long;
        if (second_press_) return Gesture::Double;
        short_pending_ = true;
        release_ms_ = at_ms;
        return std::nullopt;
    }

    GestureTiming timing_{};
    bool started_ = false;
    bool armed_ = false;
    bool raw_ = false;
    bool stable_ = false;
    bool short_pending_ = false;
    bool second_press_ = false;
    std::uint32_t raw_since_ = 0;
    std::uint32_t press_ms_ = 0;
    std::uint32_t release_ms_ = 0;
};

}  // namespace cuf::ui
