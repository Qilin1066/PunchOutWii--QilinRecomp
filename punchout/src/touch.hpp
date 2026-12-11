// The Android touch controls (tools/player-kit/android, TouchLayout.java) as
// the player's controls: each of the overlay's buttons is one of settings.hpp's
// Controls, held as its key would be, and its stick is the cross pad (the
// player's up, down, left and right: the remote held sideways). Checked
// without Android or game data (punchout/tests/touch_test.cpp);
// android_touch.cpp keeps what the overlay holds, and main.cpp adds it to
// player one's.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "settings.hpp"

namespace punchout {

// The overlay's controls, as TouchLayout.java numbers them (the same bits there).
enum : uint32_t {
    kTouchA = 1u << 0, kTouchOne = 1u << 1, kTouchTwo = 1u << 2,
    kTouchPlus = 1u << 3, kTouchMinus = 1u << 4, kTouchHome = 1u << 5,
};

// What the overlay holds: its buttons, and its stick from -100 to 100 (y up).
struct TouchState {
    uint32_t buttons = 0;
    int stick_x = 0, stick_y = 0;
};

// The same as the player's controls: bit(Control) for each held.
inline uint32_t touch_held(const TouchState& t) {
    static constexpr struct {
        uint32_t touch;
        Control control;
    } kMap[] = {
        {kTouchA, kCtlA}, {kTouchOne, kCtlOne}, {kTouchTwo, kCtlTwo},
        {kTouchPlus, kCtlPlus}, {kTouchMinus, kCtlMinus}, {kTouchHome, kCtlHome},
    };
    uint32_t controls = 0;
    for (const auto& m : kMap)
        if (t.buttons & m.touch) controls |= 1u << m.control;
    const int x = t.stick_x < -100 ? -100 : t.stick_x > 100 ? 100 : t.stick_x;
    const int y = t.stick_y < -100 ? -100 : t.stick_y > 100 ? 100 : t.stick_y;
    // The cross pad, eight ways, once the stick is 40% out; an axis counts
    // within 67.5 degrees of it (sin 22.5 degrees: 0.38).
    const float length = std::sqrt(float(x * x + y * y));
    if (length >= 40.0f) {
        if (float(std::abs(x)) >= 0.38f * length) controls |= 1u << (x < 0 ? kCtlLeft : kCtlRight);
        if (float(std::abs(y)) >= 0.38f * length) controls |= 1u << (y < 0 ? kCtlDown : kCtlUp);
    }
    return controls;
}

}  // namespace punchout
