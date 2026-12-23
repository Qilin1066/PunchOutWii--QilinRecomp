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

void set_hud_insets(const Settings& s, float safe_across, float safe_down) {
    const bool custom = s.hud_placement == HudPlacement::custom;
    const float x = custom ? float(s.hud_inset_x) / 100.0f : 0.0f, y = custom ? float(s.hud_inset_y) / 100.0f : 0.0f;
    hud::set_insets(std::max(x, safe_across), std::max(y, safe_down));
}

bool safe_area_insets(int window_w, int window_h, int safe_x, int safe_y, int safe_w, int safe_h, float shape, bool stretch,
                      float& across, float& down) {
    across = down = 0;
    if (window_w <= 0 || window_h <= 0 || safe_w <= 0 || safe_h <= 0 || !(shape > 0)) return false;
    if (safe_x <= 0 && safe_y <= 0 && safe_x + safe_w >= window_w && safe_y + safe_h >= window_h) return false;
    // The picture's place in the window as Fit shows it (Stretch fills the window; whole multiples
    // sit further in, so this is the most they can need).
    float pw = float(window_w), ph = float(window_w) / shape;
    if (stretch) ph = float(window_h);
    else if (ph > float(window_h)) ph = float(window_h), pw = float(window_h) * shape;
    const float px = (float(window_w) - pw) / 2, py = (float(window_h) - ph) / 2;
    const float cut_x = std::max(float(safe_x) - px, (px + pw) - float(safe_x + safe_w));
    const float cut_y = std::max(float(safe_y) - py, (py + ph) - float(safe_y + safe_h));
    if (cut_x > 0) across = std::min(cut_x / pw, 0.25f);
    if (cut_y > 0) down = std::min(cut_y / ph, 0.25f);
    return across > 0 || down > 0;
}

}  // namespace punchout::enhance
