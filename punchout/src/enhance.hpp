// Enhancements past what the console shows (enhance.cpp): a picture wider
// than the console's own shape (16:9, or 4:3 with its widescreen off). As
// Mario Kart's and Billy Hatcher's enhance.hpp; here the game itself isn't
// patched: the recorder widens its cameras and squeezes its HUD at the end of
// each frame (hud.hpp), and the display shows the frame at its shape.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include "settings.hpp"

namespace punchout::enhance {

// A picture `aspect` wide (width over height) where the console's own is
// `console` (16:9 or 4:3): frames with a 3D scene across the screen (a fight,
// the menus' 3D) show more at the sides (Hor+: the vertical field of view
// stays), their flat parts placed as `hud` says; other frames keep the
// console's shape. From the main thread, at start and whenever the settings or
// the window change; from the next frame recorded.
void set_aspect(float aspect, float console, Hud hud);
// How many times wider than the console's shape frames with a scene are shown
// (1 to 3).
float widening();
// The HUD moved in from the screen's edges as the settings ask (hud_placement custom: hud_inset_x
// and hud_inset_y; original: where the game puts it). Main thread, whenever the settings change.
void set_hud_insets(const Settings& s);

}  // namespace punchout::enhance
