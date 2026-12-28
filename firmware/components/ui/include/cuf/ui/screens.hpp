// SPDX-License-Identifier: GPL-3.0-or-later
// The four fixed status screens and the rule that picks one. Pure layout code: it draws a
// StatusView into any Canvas and adapts to its size (tested for 128x64 mono and 320x240
// colour). No layout files, no ESP-IDF includes.
#pragma once

#include <cstdint>

#include "cuf/ui/buttons.hpp"
#include "cuf/ui/canvas.hpp"
#include "cuf/ui/status_view.hpp"

namespace cuf::ui {

enum class Screen : std::uint8_t { Scanner, Receive, Spectrum, Info };

// Clears the canvas and draws one screen. `spectrum` is used by Screen::Spectrum only.
void render(Canvas& canvas, Screen screen, const StatusView& view, const SpectrumView& spectrum = {});

// What a gesture asks for (old key actions in RX_FSK/src/Display.cpp:78-103).
// First button: short = receive the heard sonde when scanning, otherwise next sonde;
// double = scanner; medium = spectrum; long = Wi-Fi/info. Second button: short = alternate
// screen. The app carries out the mode changes; the UI only switches its own screen.
enum class UiCommand : std::uint8_t { None, Receive, NextSonde, Scan, Spectrum, WifiInfo, AlternateScreen };

constexpr UiCommand command_for(ButtonEvent event, Mode mode) {
    if (event.button == 0) {
        switch (event.gesture) {
            case Gesture::Short: return mode == Mode::Scan ? UiCommand::Receive : UiCommand::NextSonde;
            case Gesture::Double: return UiCommand::Scan;
            case Gesture::Medium: return UiCommand::Spectrum;
            case Gesture::Long: return UiCommand::WifiInfo;
        }
    } else if (event.button == 1 && event.gesture == Gesture::Short) {
        return UiCommand::AlternateScreen;
    }
    return UiCommand::None;
}

// Which screen is on the display: the one of the current mode, or the info screen while it
// is selected. Changing the display never changes the receiver mode by itself.
class ScreenSelector {
public:
    constexpr void on_command(UiCommand command) {
        switch (command) {
            case UiCommand::WifiInfo: info_ = true; break;
            case UiCommand::AlternateScreen: info_ = !info_; break;
            case UiCommand::None: break;
            default: info_ = false; break;
        }
    }
    constexpr Screen select(Mode mode) const {
        if (info_) return Screen::Info;
        switch (mode) {
            case Mode::Scan: return Screen::Scanner;
            case Mode::Receive: return Screen::Receive;
            case Mode::Spectrum: return Screen::Spectrum;
        }
        return Screen::Scanner;
    }

private:
    bool info_ = false;
};

}  // namespace cuf::ui
