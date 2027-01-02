// The Android touch controls' bridge (punchout/src/android_touch.cpp) and their
// mapping to the player's controls (touch.hpp), with no Android, window or disc.
#include <cstdio>

#include "android_touch.hpp"

namespace touch = punchout::android_touch;
using namespace punchout;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
constexpr uint32_t bit(Control c) { return 1u << c; }
}  // namespace

int main() {
    // Off until the launcher's choice and the app's resume arrive, and blocked until the main thread first ticks.
    touch::set_input(kTouchA, 0, 0);
    check(touch::held() == 0, "nothing reaches the game before the overlay is configured and resumed");
    touch::configure(true, false);
    touch::set_resumed(true);
    touch::update_ui(false, false);
    touch::set_input(kTouchA | kTouchOne | kTouchTwo | kTouchPlus | kTouchMinus | kTouchHome, 0, 0);
    check(touch::held() == (bit(kCtlA) | bit(kCtlOne) | bit(kCtlTwo) | bit(kCtlPlus) | bit(kCtlMinus) | bit(kCtlHome)),
          "the remote's buttons are its controls");
    touch::set_input(0, 100, 0);
    check(touch::held() == bit(kCtlRight), "the stick is the cross pad, as the player sees it (the remote sideways)");
    touch::set_input(kTouchOne, 0, 100);
    check(touch::held() == (bit(kCtlUp) | bit(kCtlOne)), "up and 1 together");
    touch::set_input(0, 0, -100);
    check(touch::held() == bit(kCtlDown), "down: duck");
    touch::set_input(0, -60, 80);
    check(touch::held() == bit(kCtlUp), "up a little off is up alone");
    touch::set_input(0, -75, 66);
    check(touch::held() == bit(kCtlUp), "and stays so round the corner");
    touch::set_input(0, -90, 30);
    check(touch::held() == bit(kCtlLeft), "until the stick is at the other");
    touch::set_input(kTouchHighOne, 0, 0);
    check(touch::held() == (bit(kCtlUp) | bit(kCtlOne)), "a high punch with one finger");
    touch::set_input(0, 0, 0);
    touch::stick_one_way(false);
    touch::set_input(0, -71, 71);
    check(touch::held() == (bit(kCtlLeft) | bit(kCtlUp)), "the cross pad's diagonals");
    touch::set_input(0, 92, -30);
    check(touch::held() == bit(kCtlRight), "near an axis, one direction only");
    touch::set_input(0, 20, 30);
    check(touch::held() == 0, "a stick near its middle presses no direction");
    touch::set_input(0, -500, 0);
    check(touch::held() == bit(kCtlLeft), "the stick is clamped");

    // Touched and let go between two looks of the main loop, and let go and touched again.
    touch::set_input(0, 0, 0);
    (void)touch::held();
    touch::set_input(kTouchOne, 0, 0);
    touch::set_input(0, 0, 0);
    check(touch::held() == bit(kCtlOne) && touch::held() == 0, "a tap shorter than the main loop's pass is a punch");
    touch::set_input(0, 0, -100);
    touch::set_input(0, 0, 0);
    check(touch::held() == bit(kCtlDown), "and a flick of the stick a duck");
    uint32_t again = 0;
    touch::set_input(kTouchTwo, 0, 0);
    (void)touch::held(again);
    touch::set_input(0, 0, 0);
    touch::set_input(kTouchTwo, 0, 0);
    const uint32_t first = again;
    check(touch::held(again) == bit(kCtlTwo) && first == 0 && again == bit(kCtlTwo), "let go and touched again: two punches");

    // Tap: a touch on the picture moves the pointer, and clicks (A, the mouse's binding) only if the overlay says so.
    check(!touch::tap_clicks(), "a tap only points by default (A is the star punch)");
    touch::configure(true, true);
    check(touch::tap_clicks() && touch::held() == 0, "Tap: A clicks, and changing it lets go of everything");
    touch::configure(false, false);
    check(touch::tap_clicks(), "with the touch controls off, a touch is the mouse it always was");

    // Settings: the menu has the input while it's open, and until the main thread has seen the request.
    touch::configure(true, false);
    touch::set_input(kTouchA, 0, 0);
    touch::request_menu();
    touch::update_ui(false, false);
    check(touch::held() == 0, "a pending Settings request holds the game's input back");
    check(touch::take_menu_request() && !touch::take_menu_request(), "the Settings button toggles the menu once");
    touch::update_ui(true, true);
    check(touch::ui_state() == 1 && touch::held() == 0, "the open menu takes every touch, and lets the held ones go");
    touch::update_ui(false, false);
    touch::set_input(kTouchTwo, 0, 0);
    check(touch::held() == bit(kCtlTwo) && touch::ui_state() == 0, "closed again, the overlay plays");
    touch::set_resumed(false);
    check(touch::held() == 0, "in the background nothing is held");
    touch::set_resumed(true);
    check(touch::held() == 0, "back in front, nothing held before is held still");
    touch::configure(false, false);
    touch::set_input(kTouchA, 100, 0);
    check(touch::held() == 0, "with the touch controls off, the overlay holds nothing (a controller plays)");
    touch::request_menu();
    check(touch::take_menu_request(), "Settings works with the touch controls off too");
    return failures ? 1 : 0;
}
