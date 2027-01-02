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

// A player's buttons from the window's thread to the game (a bit a control). The game looks at the remote 200 times a
// second and takes its buttons once a picture, the window's thread whenever it comes round: what is held alone lost a
// tap that came and went between two of the game's looks, and made one press of two quick ones. So every press reaches
// the game for at least kLeastUs, and a button let go and pressed again is seen let go in between. A press that lasts
// longer, as nearly all do, comes and goes when it does: nothing is held back.
class Held {
public:
    static constexpr uint64_t kLeastUs = 20'000;  // (a picture of the game's, 16.7 ms, and a bit)
    // The window's thread: what is held now, and which of it was let go and pressed again since the last time.
    void store(uint32_t now, std::memory_order = std::memory_order_relaxed, uint32_t again = 0) {
        uint64_t was = word_.load(std::memory_order_relaxed), to;
        do {
            const uint32_t before = uint32_t(was) & kBits;
            to = (was & ~uint64_t{kBits}) | (now & kBits) | uint64_t((now & ~before) | (again & now)) << kPressed |
                 uint64_t((before & ~now) | (again & now)) << kLetGo;
        } while (!word_.compare_exchange_weak(was, to, std::memory_order_release, std::memory_order_relaxed));
    }
    // Nothing is held, and no press still waits (the menu opens, the window loses the focus).
    void drop() { word_.store(kDropped, std::memory_order_release); }
    uint32_t load(std::memory_order = std::memory_order_relaxed) const { return uint32_t(word_.load(std::memory_order_relaxed)) & kBits; }
    // The game's thread: what the remote reports at `us`, on the game's clock.
    uint32_t sample(uint64_t us) {
        const uint64_t word = word_.fetch_and(kBits, std::memory_order_acquire);
        const uint32_t level = uint32_t(word) & kBits, pressed = uint32_t(word >> kPressed) & kBits, let_go = uint32_t(word >> kLetGo) & kBits;
        if (word & kDropped) out_ = ending_ = waiting_ = 0;
        for (uint32_t left = level | pressed | let_go | out_ | waiting_; left; left &= left - 1) {
            const uint32_t bit = left & (0u - left);
            uint64_t& since = since_[index(bit)];
            if (out_ & bit) {
                if (let_go & bit) {
                    ending_ |= bit;
                    if ((level | pressed) & bit) waiting_ |= bit;
                }
            } else if ((level | pressed) & bit) {
                waiting_ |= bit;
            }
            const bool due = since == 0 || us < since || us - since >= kLeastUs;
            if (!due) continue;
            if (out_ & ending_ & bit) {
                out_ &= ~bit, ending_ &= ~bit, since = us;
            } else if (waiting_ & ~out_ & bit) {
                out_ |= bit, waiting_ &= ~bit, since = us;
                if (!(level & bit)) ending_ |= bit;
            }
        }
        return out_;
    }

private:
    static constexpr uint32_t kBits = 0xFFFFF;  // (20 controls at the most)
    static constexpr unsigned kPressed = 20, kLetGo = 40;
    static constexpr uint64_t kDropped = uint64_t{1} << 63;
    static unsigned index(uint32_t bit) {
        unsigned i = 0;
        while (bit >>= 1) ++i;
        return i;
    }
    std::atomic<uint64_t> word_{0};
    uint32_t out_ = 0, ending_ = 0, waiting_ = 0;  // the game's thread: reported, to be let go, still to be pressed
    uint64_t since_[20] = {};
};

// The Wii Remote's buttons held (a bit per punchout::Control, settings.hpp),
// written by the main thread after each poll from the player's bindings; and
// whether the guest wants the pad to rumble.
inline Held g_controls;
inline Motor g_rumble;
// A second player, when the settings give one a controller (settings.hpp,
// second_player) and that controller is there: a second Wii Remote, with
// buttons, rumble and a pointer of its own (its controller's right stick).
inline std::atomic<bool> g_player2{false};
inline Held g_controls2;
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
