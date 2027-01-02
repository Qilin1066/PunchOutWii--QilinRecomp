// The Android app's touch controls and Settings button (tools/player-kit/android):
// what the overlay holds, written by Android's UI thread through JNI
// (android_touch.cpp), read by the main thread as it reads the keyboard's
// keys (main.cpp; touch.hpp turns it into the player's controls). Settings
// opens and closes the settings menu on the main thread. Compiled into
// Android's runtime, and into punchout_touch_test on every system.
#pragma once

#include "touch.hpp"

namespace punchout::android_touch {

// Main thread, as it reads the controls for player one: what the overlay
// holds (bit(Control) each), nothing while it's off, the app is in the
// background or the menu has it.
// Those let go and touched again since the last call are added to `again`.
uint32_t held(uint32_t& again);
inline uint32_t held() {
    uint32_t again = 0;
    return held(again);
}
void stick_one_way(bool on);  // Settings::stick_one_way
// Whether a touch on the picture clicks (the remote's A, the mouse's
// binding) as well as moving the pointer: the overlay's Tap toggle ("Tap:
// A" or "Tap: aim").
bool tap_clicks();
// Main thread, after the menu's tick: whether its menu is open (or
// opening), and whether the game's input is held back.
void update_ui(bool settings, bool blocked);
bool take_menu_request();  // the Settings button was pressed (once)
// From the overlay (Android's UI thread).
void set_input(int buttons, int x, int y);
void configure(bool touch, bool tap_a);
void set_resumed(bool resumed);
void request_menu();
// For the overlay: 1 the settings menu is open.
int ui_state();

}  // namespace punchout::android_touch
