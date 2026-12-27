// What a phone or tablet says of itself: its heat (Android, iPad) and its battery saver (Android), so that the game
// eases off by itself: the pictures drawn between its frames are left out while the phone is hot or saves its battery.
// And its own motor, for the rumble while playing by touch. Elsewhere nothing.
#pragma once

#include <cstdint>

namespace punchout::phone {

// Android's thermal status, 0 none to 6 shutdown (0 where there is none to ask); an iPad's in the same scale.
int thermal_status();
// Hot from "severe" on (the clocks are being taken down), until it is "light" again: not to and fro at the edge.
constexpr bool hot_after(bool hot, int status) { return hot ? status >= 2 : status >= 3; }

#if defined(QILIN_ANDROID) || defined(QILIN_IOS)
// Main thread, once a second: looks at the heat. True when it became hot or cool again.
bool look();
bool hot();
bool saving();
void set_saving(bool on);  // the battery saver (any thread)
#else
inline bool look() { return false; }
inline bool hot() { return false; }
inline bool saving() { return false; }
#endif
// The game's own frames only, for now.
inline bool ease_off() { return hot() || saving(); }

#if defined(QILIN_ANDROID)
// The phone's own motor (main thread, each pass; `strength` 0-100).
void rumble(bool on, unsigned strength);
#else
inline void rumble(bool, unsigned) {}
#endif

}  // namespace punchout::phone
