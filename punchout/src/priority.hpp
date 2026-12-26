// Host thread priorities: the threads that pace frames (the game's, the GPU
// command thread, the main loop that presents) ahead of the ones that only
// need to finish eventually (shader compiles, cache saves), so background work
// never takes the core a frame is waiting on.
//
// Best effort. Off Windows `high` and `clock` are the shared host layer's
// (qilin/host/thread_priority.hpp): macOS's class for what the user waits for,
// Android's own drawing's priority with a performance hint session, and on
// Linux what the user's limits allow, or else the desktop (RealtimeKit).
// QILIN_PRIORITY=normal, or PUNCHOUT_PRIORITY=normal, leaves that to the system;
// the background threads step back all the same.
#pragma once

#include <cstdint>

namespace punchout {

enum class Priority { background, high, clock };  // clock: sleeps but for a moment at each deadline

// Sets the calling thread's priority. True if the system took it. On Windows
// `high` also joins the multimedia scheduler's "Games" class (MMCSS), so the
// thread isn't held back behind background work. On Android `background` also
// keeps the thread to the slower cores, where there are such (phone_cores.hpp).
bool set_this_thread_priority(Priority p);

// Once, at start, on Windows: the process at above-normal priority
// (PUNCHOUT_PRIORITY=normal or QILIN_PRIORITY=normal leaves it normal), so other programs' busy threads
// don't hold the game's back; and no throttling when the window is hidden or
// covered (Windows 11: slower cores, its timer request ignored; the game's
// clock runs regardless). Elsewhere only that switch is read.
void tune_process();

// The display's last vblank and refresh period, on the steady clock (ns), from
// the compositor (Windows: DwmGetCompositionTimingInfo). False where there are none.
bool display_vblank(uint64_t& vblank_ns, uint64_t& period_ns);

}  // namespace punchout
