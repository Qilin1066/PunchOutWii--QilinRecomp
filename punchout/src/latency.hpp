// Development: a probe of the game's response time, from a press to the
// first picture presented that can show it (PUNCHOUT_LATENCY).
//
// PUNCHOUT_LATENCY=<game seconds>[:<control>] presses the cross pad's Down,
// then Up (so a menu's cursor goes back and forth), or the control named
// (Up, Down, Left, Right, One, Two, A, Plus, Minus), on player one's remote
// once a second from then on, each at a random moment of the host's clock
// since the input was last looked at, as a thumb's would be, for a fifth of
// a second. Each press is followed through the pipeline and logged:
//   sampled   the main thread's next look at the input (map_input)
//   read      the guest's WPADRead that sees it
//   frame     the first frame drawn after that read handed to the main thread
//             (the recorder's: the read's frame + PUNCHOUT_LATENCY_AHEAD, 1 by
//             default, as the game reads its remote before it draws)
//   drawn     the main thread has drawn it
//   presented the first picture presented that holds it (submitted: the
//             display's own wait to the screen comes after, a vblank at most
//             with vsync)
// Every 20 presses, the averages, medians, 95th percentiles and ranges.
// PUNCHOUT_INPUT_REREAD=0 turns off the input's second look just after each
// present (main.cpp), to measure what it saves. Without PUNCHOUT_LATENCY,
// nothing is done.
#pragma once

#include <cstdint>

namespace punchout::latency {

bool enabled();
// Main thread, as it sets player one's controls (a bit per punchout::Control):
// the probe's press, from its moment on.
void sample(uint32_t& controls, double game_seconds);
// Guest, WPADRead on channel 0: the controls as the game reads them.
void pad_read(uint32_t controls);
// Recorder: a frame handed over (its serial, from 1, in order).
void frame_handed(uint64_t serial);
// Main thread: a frame drawn; a picture presented, `newest` the serial of the
// newest frame in it (blended or whole).
void frame_drawn(uint64_t serial);
void presented(uint64_t newest);
// Whether the input is read again just after each present (PUNCHOUT_INPUT_REREAD).
bool reread();

}  // namespace punchout::latency
