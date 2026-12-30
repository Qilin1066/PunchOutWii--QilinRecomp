// What the window's thread knows of the player's input, for the guest (wpad.cpp).
#pragma once

#include <atomic>
#include <cstdint>

namespace punchout {

// After the menu or another window the game gets nothing until all is let go (the press that closed the menu isn't
// play). But a worn button may never rest, and a key may be held for another program: after this long what is still
// held counts as it is, where the game would otherwise have stayed without any input for good.
class LetGo {
public:
    static constexpr uint64_t kMostMs = 1500;
    // Something is to be let go first (again): said at each pass while it is so.
    void ask() { waiting_ = true, since_ms_ = 0; }
    bool waiting() const { return waiting_; }
    // A look at the controls; whether the game is to have nothing of this one.
    bool look(bool any_held, uint64_t now_ms) {
        if (!waiting_) return false;
        if (since_ms_ == 0) since_ms_ = now_ms ? now_ms : 1;
        if (!any_held || now_ms - since_ms_ >= kMostMs) waiting_ = false;
        return true;
    }

private:
    bool waiting_ = false;
    uint64_t since_ms_ = 0;
};

// A key or button that does its thing once a press: `down` at every look, true at the look that finds it newly down.
class Press {
public:
    bool look(bool down) {
        const bool before = down_;
        down_ = down;
        return down && !before;
    }

private:
    bool down_ = false;
};

// A remote's motor as the game sets it. One put on and off again between two looks of the main thread (a short
// knock) is still given on once: only the last value was looked at, and the knock was never felt.
class Motor {
public:
    void store(bool on, std::memory_order = std::memory_order_relaxed) {
        if (on) knock_.store(true, std::memory_order_relaxed);
        on_.store(on, std::memory_order_release);
    }
    bool load(std::memory_order = std::memory_order_relaxed) const { return on_.load(std::memory_order_relaxed); }
    // The main thread's look: on now, or was since the last one.
    bool take() {
        const bool on = on_.load(std::memory_order_acquire);
        return knock_.exchange(false, std::memory_order_relaxed) || on;
    }

private:
    std::atomic<bool> on_{false}, knock_{false};
};

// The Wii Remote's buttons held (a bit per punchout::Control, settings.hpp),
// written by the main thread after each poll from the player's bindings; and
// whether the guest wants the pad to rumble.
inline std::atomic<uint32_t> g_controls{0};
inline Motor g_rumble;
// A second player, when the settings give one a controller (settings.hpp,
// second_player) and that controller is there: a second Wii Remote, with
// buttons, rumble and a pointer of its own (its controller's right stick).
inline std::atomic<bool> g_player2{false};
inline std::atomic<uint32_t> g_controls2{0};
inline Motor g_rumble2;
inline std::atomic<int32_t> g_pointer2_x{0}, g_pointer2_y{0};
// Each player's controller's battery in percent, for WPADGetInfo (wpad.cpp): -1 on a cable, or
// where the controller doesn't say. Written by the main thread every few seconds.
inline std::atomic<int> g_battery[2]{-1, -1};

// Where the player points (the Wii Remote's pointer, from the mouse or the
// right stick): -1 to 1 across the picture, y up, in thousandths; and
// whether it's on the picture at all.
inline std::atomic<int32_t> g_pointer_x{0}, g_pointer_y{0};
inline std::atomic<bool> g_pointer_on{true};

// A Nunchuk in the first remote ([controls] nunchuk, settings.hpp): the game's "Wii Remote and
// Nunchuk" controls. Set by the main thread from the settings; wpad.cpp attaches or takes it out
// (the game's extension callback) when it changes.
inline std::atomic<bool> g_nunchuk{false};
// A Wii Balance Board on the fourth channel ([controls] balance_board): it connects and leaves as the
// setting changes.
inline std::atomic<bool> g_balance_board{false};

}  // namespace punchout
