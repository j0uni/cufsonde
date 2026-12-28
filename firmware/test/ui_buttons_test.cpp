// SPDX-License-Identifier: GPL-3.0-or-later
// Host test: button debounce and gesture timing (thresholds of RX_FSK/src/Keyboard.cpp).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

#include "cuf/ui/buttons.hpp"
#include "cuf/ui/screens.hpp"

using cuf::ui::Gesture;
using cuf::ui::GestureClassifier;

namespace {

// Drives a classifier with a 10 ms sampling clock, like the UI task does.
struct Rig {
    GestureClassifier button;
    std::uint32_t now;
    std::vector<Gesture> seen;
    std::vector<std::uint32_t> seen_at;

    explicit Rig(std::uint32_t start = 1000) : now(start) { hold(false, 100); }

    void hold(bool pressed, std::uint32_t ms) {
        for (std::uint32_t t = 0; t < ms; t += 10) {
            if (const auto g = button.update(pressed, now)) {
                seen.push_back(*g);
                seen_at.push_back(now);
            }
            now += 10;
        }
    }
    void press(std::uint32_t ms) { hold(true, ms); }
    void release(std::uint32_t ms) { hold(false, ms); }
};

void expect(const Rig& rig, std::vector<Gesture> want) { assert(rig.seen == want); }

}  // namespace

int main() {
    int checks = 0;

    {  // Short press: reported once, only after the 500 ms double-press window.
        Rig r;
        r.press(200);
        r.release(400);
        expect(r, {});
        r.release(200);
        expect(r, {Gesture::Short});
        r.release(2000);
        expect(r, {Gesture::Short});
        ++checks;
    }
    {  // Two presses 200 ms apart: one Double, no Short.
        Rig r;
        r.press(150);
        r.release(200);
        r.press(150);
        r.release(1500);
        expect(r, {Gesture::Double});
        ++checks;
    }
    {  // Second press after the window: two Shorts.
        Rig r;
        r.press(150);
        r.release(700);
        r.press(150);
        r.release(700);
        expect(r, {Gesture::Short, Gesture::Short});
        ++checks;
    }
    {  // Hold of 1500 ms is still short, just above is medium (Keyboard.cpp "elapsed > 1500").
        Rig a;
        a.press(1500);
        a.release(700);
        expect(a, {Gesture::Short});
        Rig b;
        b.press(1520);
        b.release(100);
        expect(b, {Gesture::Medium});  // reported at release, no waiting
        ++checks;
    }
    {  // Medium up to just under 4000 ms, long from 4000 ms.
        Rig a;
        a.press(3990);
        a.release(100);
        expect(a, {Gesture::Medium});
        Rig b;
        b.press(4000);
        b.release(100);
        expect(b, {Gesture::Long});
        Rig c;
        c.press(9000);
        c.release(100);
        expect(c, {Gesture::Long});
        ++checks;
    }
    {  // Contact bounce shorter than the debounce time is not a press.
        Rig r;
        for (int i = 0; i < 20; ++i) {
            r.press(10);
            r.release(10);
        }
        r.release(1000);
        expect(r, {});
        // Bounce at the start and end of a real press does not split it.
        r.press(10);
        r.release(10);
        r.press(300);
        r.release(10);
        r.press(10);
        r.release(800);
        expect(r, {Gesture::Short});
        ++checks;
    }
    {  // Button already down at start (boot strap pin, GPIO39 glitch): ignored until released.
        GestureClassifier button;
        std::uint32_t now = 0;
        std::optional<Gesture> any;
        for (int i = 0; i < 600; ++i, now += 10) {
            if (auto g = button.update(true, now)) any = g;
        }
        for (int i = 0; i < 100; ++i, now += 10) {
            if (auto g = button.update(false, now)) any = g;
        }
        assert(!any);
        assert(!button.is_down());
        ++checks;
    }
    {  // A long hold as the second press of a double is still a long press.
        Rig r;
        r.press(100);
        r.release(200);
        r.press(4200);
        r.release(100);
        expect(r, {Gesture::Long});
        ++checks;
    }
    {  // The millisecond counter may wrap.
        Rig r(0xFFFFFF00U);
        r.press(200);
        r.release(700);
        r.press(2000);
        r.release(100);
        expect(r, {Gesture::Short, Gesture::Medium});
        ++checks;
    }
    {  // Timing is configurable.
        GestureClassifier button(cuf::ui::GestureTiming{.debounce_ms = 0, .double_min_gap_ms = 0,
                                                        .double_window_ms = 100, .medium_ms = 300, .long_ms = 600});
        assert(!button.update(false, 0));
        assert(!button.update(true, 10));
        assert(button.update(false, 400) == Gesture::Medium);
        ++checks;
    }
    {  // Gesture to command mapping and screen choice.
        using namespace cuf::ui;
        assert(command_for({0, Gesture::Short}, Mode::Scan) == UiCommand::Receive);
        assert(command_for({0, Gesture::Short}, Mode::Receive) == UiCommand::NextSonde);
        assert(command_for({0, Gesture::Double}, Mode::Receive) == UiCommand::Scan);
        assert(command_for({0, Gesture::Medium}, Mode::Receive) == UiCommand::Spectrum);
        assert(command_for({0, Gesture::Long}, Mode::Scan) == UiCommand::WifiInfo);
        assert(command_for({1, Gesture::Short}, Mode::Receive) == UiCommand::AlternateScreen);
        assert(command_for({1, Gesture::Long}, Mode::Receive) == UiCommand::None);

        ScreenSelector sel;
        assert(sel.select(Mode::Scan) == Screen::Scanner);
        assert(sel.select(Mode::Receive) == Screen::Receive);
        assert(sel.select(Mode::Spectrum) == Screen::Spectrum);
        sel.on_command(UiCommand::AlternateScreen);
        assert(sel.select(Mode::Receive) == Screen::Info);
        sel.on_command(UiCommand::AlternateScreen);
        assert(sel.select(Mode::Receive) == Screen::Receive);
        sel.on_command(UiCommand::WifiInfo);
        assert(sel.select(Mode::Scan) == Screen::Info);
        sel.on_command(UiCommand::None);
        assert(sel.select(Mode::Scan) == Screen::Info);
        sel.on_command(UiCommand::Scan);
        assert(sel.select(Mode::Scan) == Screen::Scanner);
        ++checks;
    }

    std::printf("ui buttons: %d checks passed\n", checks);
    return 0;
}
