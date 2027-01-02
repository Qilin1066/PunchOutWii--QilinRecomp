// Frames from the guest to the window (video.cpp). VI hands one over at each
// retrace; the main thread shows the newest.
#pragma once

#include <cstdint>
#include <vector>

namespace punchout {

// From the guest's side (vi.cpp): the frame buffer shown from this retrace on.
// `xfb` is a guest address, `width` and `height` the frame buffer's size; 0
// shows black.
void show_frame(uint32_t xfb, uint32_t width, uint32_t height);
// The remote read as late in the frame as the work allows (prompt.hpp): whether it may be, and each frame drawn (the
// main thread's).
void set_late_reads(bool on);
void set_show_at_once(bool on);  // pictures as the game hands them over (prompt.hpp)
void frame_drawn(uint64_t serial);
uint64_t last_retrace_ns();  // while the game's loop is paced (the steady clock), else 0

// From the main thread: if VI has shown a frame newer than `*sequence` (wait
// up to `timeout_ms`), the frame buffer's guest address and size.
bool take_xfb(uint64_t* sequence, unsigned timeout_ms, uint32_t& xfb, uint32_t& width, uint32_t& height);
// From any thread: the number of frames VI has shown, as take_xfb's `*sequence` counts them (a
// waiter compares it with its own without the lock).
uint64_t xfb_sequence();

// From the main thread: wait up to `timeout_ms` for a frame newer than
// `*sequence`; if one came, convert it to RGBA8 and return true.
bool take_frame(uint64_t* sequence, unsigned timeout_ms, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

// From any thread: the frame buffers the game has handed VI
// (VISetNextFrameBuffer), one per frame it draws. Scripted input (main.cpp) is
// timed by it, so it lands at the same point of the game however fast the
// host draws: the game waits for the GPU, so on a slow one its frames, not
// the clock, measure its progress.
uint32_t frame_count();

// From the main thread: the retrace rate, num/den Hz (60/1 until set). Set to
// the display's own refresh when that is within half a percent of 60 Hz (or
// of a multiple of it), the game's frames then land one per refresh (or every
// second one...) instead of drifting against it, which repeats or drops a
// frame every few seconds. 0 for either: back to 60 Hz.
void set_retrace_rate(uint32_t num, uint32_t den);
// From the main thread: run the retraces this much faster (or slower, below 1;
// held within 1%), on top of the rate: vblank steering nudges the phase with it.
void set_retrace_speed(double speed);

}  // namespace punchout
