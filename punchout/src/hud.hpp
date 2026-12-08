// A frame on a picture wider than the game drew it for (hud.cpp): whether it is
// shown wide at all (it holds a 3D scene across the screen), and if so its
// cameras widened and its flat parts squeezed back to their own proportions
// about a point that depends on where they are. Only gx.hpp is needed, so the
// recorder's tests link it without the rest of the game (enhance.cpp gives it
// the widening). After Billy Hatcher's and Mario Kart's hud.cpp.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>

#include "gx.hpp"

namespace punchout::hud {

// Where flat parts go: kept at the nearer side of their view (a part in the
// middle third goes with the middle), all in the middle of the console's
// picture, or left stretched. The settings' Hud, in its order.
enum class Place : uint8_t { edges, middle, stretched };
void set_place(Place p);

// The HUD moved in from the screen's edges (the settings' hud_placement custom, after Simpsons Road
// Rage's): fractions of the view, across and down (0 to 0.25 each; 0, 0: where the game puts it).
// A part at a side of its view is moved towards the middle by `x` of the view's width, and one also
// at the top or the bottom by `y` of its height; the middle stays. On every frame that holds a
// scene, at the console's own shape too.
void set_insets(float x, float y);

// How many times wider than the console's own picture (16:9, or 4:3 with the
// console's widescreen off) the frame now ending is to be shown if it holds a
// scene (1: nothing to do). Asked once per frame, on the thread that records.
void set_widening_source(float (*source)());

// Whether a flat draw follows something in the 3D scene (a mark over a
// boxer): such a part is squeezed about its own centre wherever it is. The
// recorder's matrix tags could answer this; without a source, nothing does.
void set_follows_world(bool (*source)(const gx::Frame&, const gx::Draw&));

// A finished frame, before it goes to the renderer: shown wide or not, and
// its draws placed for that. Returns the widening it is shown at (also left
// in frame.widening).
float place(gx::Frame& frame);

// The rule itself, in EFB pixels: where a part spanning [x0, x1] in a view
// spanning [left, right] is squeezed about; false if it's left as it is (it
// fills the view's width, or the HUD is stretched).
bool anchor_of(Place p, float left, float right, float x0, float x1, bool follows_world, float& anchor);

// The inset's rule, in EFB pixels (y down): how far a part spanning [x0, x1] x [y0, y1] in a view
// [left, right] x [top, bottom] moves for insets `ix`, `iy` (fractions of the view); false if it
// stays (it fills the view's width, sits in the middle third across, or reaches the middle).
bool inset_of(float left, float right, float top, float bottom, float x0, float x1, float y0, float y1, float ix, float iy,
              float& dx, float& dy);

}  // namespace punchout::hud
