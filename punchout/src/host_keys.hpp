// The player's own keys and buttons that the game never sees (settings.hpp: the sound, a screenshot, a pause ...).
// Without SDL, for the tests.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "input.hpp"
#include "qilin/host/pad.hpp"
#include "settings.hpp"

namespace punchout {

class HostKeys {
public:
    // Once a pass: the pads' and the mouse's buttons held, and whether a key is. True once a press of `control`. Looked at
    // with the menu open too (`play` false), where it does nothing, so that its key is seen let go.
    bool pressed(const Settings& s, Control control, uint32_t buttons, const std::function<bool(const std::string&)>& key_down, bool play) {
        bool on = false;
        for (const Binding& b : s.controls[control])
            on |= b.kind == Binding::kKey ? key_down(b.key) : (buttons & (b.kind == Binding::kMouse && !b.pad ? qilin::host::kPadClick : b.pad)) != 0;
        return presses_[control - kControlCount].look(on) && play;
    }

private:
    std::array<Press, kBindingCount - kControlCount> presses_;
};

// One pass of the main loop: what is pressed of them, done. `menu`: the settings menu (a stand-in in the tests).
template <class Pressed, class Menu>
void do_host_keys(const Pressed& pressed, Menu& menu) {
    if (pressed(kCtlMute)) menu.toggle_mute();
    if (pressed(kCtlLouder)) menu.step_volume(5);
    if (pressed(kCtlQuieter)) menu.step_volume(-5);
    if (pressed(kCtlPicture)) menu.screenshot();
    if (pressed(kCtlTimes)) menu.toggle_frame_times();
    if (pressed(kCtlRest)) menu.toggle_rest();
    if (pressed(kCtlMenu)) menu.request_toggle();
    if (pressed(kCtlPractice)) menu.toggle_practice();
}

}  // namespace punchout
