// A picture wider than the console's (enhance.hpp): the settings' side.
//
// Punch-Out supports 16:9 itself: with the console set to widescreen
// (SCGetAspectRatio, sc.cpp) its video set-up (801BA9A4) keeps a flag that
// its 2D reads through 801BAF94 and 801BAFA4 (854 virtual columns rather than
// 640) and its cameras through their own aspect; the frame stays 640 wide in
// the EFB and the TV stretches it. Wider than that, the recorder does the rest
// at the GPU's level (hud.cpp): the cameras' projections are widened in each
// frame that holds a scene, the flat parts squeezed back, and the frame is
// shown that much wider. The cameras' perspective is built by one function
// (80133F40: field of view, aspect, near, far; five callers, one of them,
// 80159898, with an aspect of its own sizes). The guest is left alone: its cameras
// keep the console's aspect, and what it culls by them wasn't traced, so
// something just outside the console's picture may be missing at the sides.
#include "enhance.hpp"

#include <algorithm>
#include <atomic>

#include "hud.hpp"

namespace punchout::enhance {

namespace {
std::atomic<float> g_widening{1.0f};
float wanted() { return g_widening.load(std::memory_order_relaxed); }
}  // namespace

void set_aspect(float aspect, float console, Hud hud) {
    g_widening.store(console > 0 ? std::clamp(aspect / console, 1.0f, 3.0f) : 1.0f, std::memory_order_relaxed);
    hud::set_place(hud == Hud::edges ? hud::Place::edges : hud == Hud::middle ? hud::Place::middle : hud::Place::stretched);
    hud::set_widening_source(wanted);
}

float widening() { return wanted(); }

void set_hud_insets(const Settings& s) {
    const bool custom = s.hud_placement == HudPlacement::custom;
    hud::set_insets(custom ? float(s.hud_inset_x) / 100.0f : 0.0f, custom ? float(s.hud_inset_y) / 100.0f : 0.0f);
}

}  // namespace punchout::enhance
