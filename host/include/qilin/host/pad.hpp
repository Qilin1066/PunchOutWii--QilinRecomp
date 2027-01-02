// The player's pad, as the host layer reports it (display.hpp).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace qilin::host {

// The pad's buttons, by an Xbox pad's names (any SDL gamepad maps onto them).
// The four face buttons follow the letters printed on them where the pad has
// A, B, X and Y (face_buttons): on a Switch Pro controller or Joy-Con kPadA is
// the button labelled A (on the right), not the bottom one. Other pads
// (PlayStation's shapes, unknown ones) keep the Xbox positions.
// The left stick counts as the D-pad past half way. The keyboard is read
// key by key (key_down), for the game's settings to bind.
enum PadButton : uint32_t {
    kPadUp = 1u << 0, kPadDown = 1u << 1, kPadLeft = 1u << 2, kPadRight = 1u << 3,
    kPadA = 1u << 4, kPadB = 1u << 5, kPadX = 1u << 6, kPadY = 1u << 7,
    kPadStart = 1u << 8, kPadBack = 1u << 9, kPadGuide = 1u << 10,
    kPadClick = 1u << 11,  // the mouse's left button
    kPadLB = 1u << 12, kPadRB = 1u << 13,  // the shoulder buttons
    kPadLT = 1u << 14, kPadRT = 1u << 15,  // the triggers, past half way
    kPadL3 = 1u << 16, kPadR3 = 1u << 17,  // the sticks, pressed in
    // The mouse's other buttons: right, middle and the two at its side.
    kPadMouseRight = 1u << 18, kPadMouseMiddle = 1u << 19, kPadMouseBack = 1u << 20, kPadMouseForward = 1u << 21,
    kPadMouseAny = kPadClick | kPadMouseRight | kPadMouseMiddle | kPadMouseBack | kPadMouseForward,
    // What some controllers have besides: the extra button in the middle (an Xbox Series pad's Share,
    // a Switch controller's Capture, a PlayStation pad's microphone), the paddles at the back (an
    // Elite pad's, a DualSense Edge's, a Steam Deck's back buttons: P1 and P3 on the right, P2 and P4
    // on the left) and a PlayStation pad's touchpad, pressed.
    kPadMisc = 1u << 26, kPadP1 = 1u << 27, kPadP2 = 1u << 28, kPadP3 = 1u << 29, kPadP4 = 1u << 30, kPadTouchpad = 1u << 31,
};

// What SDL says is printed on a face button (SDL_GetGamepadButtonLabel).
enum class FaceLabel : uint8_t { unknown, a, b, x, y, other };

// The pad bits of the face buttons, in the order south, east, west, north,
// from their labels: each button gives the bit of its letter when all four
// are the letters A, B, X and Y, each once (Xbox ABXY, Switch BAYX, a
// GameCube-style AXBY). Anything else keeps the positions: south A, east B,
// west X, north Y.
constexpr std::array<uint32_t, 4> face_buttons(const std::array<FaceLabel, 4>& labels) {
    constexpr std::array<uint32_t, 4> positional{kPadA, kPadB, kPadX, kPadY};
    std::array<uint32_t, 4> out{};
    uint32_t seen = 0;
    for (std::size_t i = 0; i < labels.size(); ++i) {
        uint32_t bit = 0;
        switch (labels[i]) {
        case FaceLabel::a: bit = kPadA; break;
        case FaceLabel::b: bit = kPadB; break;
        case FaceLabel::x: bit = kPadX; break;
        case FaceLabel::y: bit = kPadY; break;
        default: return positional;
        }
        if (seen & bit) return positional;
        seen |= bit;
        out[i] = bit;
    }
    return out;
}

}  // namespace qilin::host
