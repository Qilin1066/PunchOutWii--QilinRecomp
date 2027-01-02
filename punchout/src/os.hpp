// What the replacements share: the interrupt model and calls into guest code.
//
// The guest's interrupt handlers (a DVD read finishing, an alarm, the
// retrace) run its callbacks on whichever thread was interrupted, with
// interrupts off. Here, completions are queued and delivered at safe points:
// whenever the guest enables interrupts, and inside every replacement that
// waits or polls. Only replaced calls can see a delivery, and each one is
// entered with the guest's registers written back, which makes a delivery the
// same as an interrupt arriving at that instruction.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>

#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/system.hpp"

namespace punchout {

// Run just before the program ends without destructors (the game leaving,
// a reset, the window closing): main.cpp saves the pipeline cache there.
inline void (*g_before_exit)() = nullptr;
// Before the program ends or starts again: waits up to 3 s for a save the game is writing (or whose
// close the save thread still has) to finish, then keeps any other from starting (nand.cpp). False if
// it gave up waiting. before_exit calls it: every way out waits.
bool finish_saves();
inline void before_exit() {
    finish_saves();  // (the game leaving or restarting ended the save thread in the middle of a close)
    if (g_before_exit) g_before_exit();
    qilin::rt::wait_for_files();  // the settings, an F9 capture (file_worker.hpp)
}

// The refresh of the display the window is on, in Hz (0 when unknown or
// without vsync), and whether the retraces are locked to it: for the F3 overlay.
inline std::atomic<double> g_display_hz{0};

// Queue an interrupt's work; it runs with interrupts off, at the next safe point.
void post_interrupt(std::function<void(qilin::rt::Cpu&)> work);
// A source of timed interrupts (the retrace, alarms): `poll` is called at
// every safe point to post whatever has come due by the host clock;
// `deadline` says when the next one is due (UINT64_MAX: none), so a wait with
// every thread blocked knows how long to sleep. `exact`: with every thread
// blocked, its deadline is met to within tens of microseconds (idle_sleep's
// on_time: the retrace that paces frames, the game's alarms); the others (a
// DMA's end, a sample of the controllers) may then come as late as the OS's
// timer slack, which spares a core the yielding before each. (A lifted loop
// polling the hardware, poll_loop, meets every deadline on time: it may be
// timing it.)
void add_timer_source(std::function<void()> poll, std::function<uint64_t()> deadline, bool exact = false);
uint64_t next_timer_deadline();
uint64_t next_timer_deadline(bool& exact);  // and whether the soonest is an exact one's
// (It also publishes that deadline to the poll clock: start_poll_clock.)
// Sleep up to `ns` while every guest thread waits, or until another host
// thread calls wake_idle because it has something for a timer source to
// post (the GPU thread, reaching a draw-done command). `on_time`: the end is a
// timer's deadline (a retrace), so it is met to within tens of microseconds:
// the OS sleeps until shortly before it, and the rest is spent yielding.
// Otherwise the end is only an upper bound and the OS's timer slack is fine.
void idle_sleep(uint64_t ns, bool on_time = true);
void wake_idle();
// The time spent in idle_sleep so far (the guest with nothing to run), for the report: the rest is work.
uint64_t idle_time_ns();
// Of that, the time spent yielding just before exact deadlines (a core kept busy), for the report.
uint64_t idle_spin_ns();

// Called when the guest writes WPAR (PPCMtwpar), which resets the write-gather
// pipe; the GPU (gpu.cpp) installs it.
void on_wpar_write(void (*reset)());
// The guest's time base: 60.75 MHz (a quarter of the bus clock) since boot,
// less the time the game spent paused.
uint64_t time_base();

// PUNCHOUT_REPLAY=1: the same run every time, to compare two builds by
// (PUNCHOUT_PICTURE_HASHES; docs/testing.md). The time base is the guest's
// alone: it starts at a fixed date (1 January 2026), moves on a little at each
// reading (kReplayReadTicks: a loop timing itself by it ends) and jumps to the
// next timer's deadline whenever every guest thread waits, so the game runs as
// fast as the host can take it and never waits for the wall clock. The GPU's
// commands are decoded on the guest's thread (no GPU thread), the shaders are
// the ubershader alone (none compiled meanwhile), and the scripted input is
// sampled at each retrace (g_on_retrace, main.cpp) on the guest's thread.
bool replay();
uint64_t replay_clock();  // its ticks so far, read without moving it (the watchdog's log)
inline constexpr uint64_t kReplayReadTicks = 30;  // half a microsecond a reading
// Called on the guest's thread at each retrace, its count just raised, before the game's callbacks.
inline std::function<void(uint32_t retrace)> g_on_retrace;

// Pausing the game for the settings menu. The main thread asks; the guest's
// running thread parks at the next retrace (vi.cpp), and since only one
// guest thread runs at a time the whole game stands still. The time base
// stops while it's parked, so its clock, alarms and audio go on from where
// they were.
void request_pause(bool on);
// The same for the app in the background (iPadOS: main.cpp), a reason of its
// own: the game stays parked until neither asks.
void request_background_pause(bool on);
// And for the window without the focus ([display] pause_unfocused), a reason of its own too.
void request_focus_pause(bool on);
// And for the player's own pause (the Pause key: menu.hpp).
void request_player_pause(bool on);
bool game_parked();
void park_if_requested();  // the guest's thread, at each retrace  // ticks since 1 January 2000, 00:00 local time, as on the console
// Days since 1970-01-01 of a Gregorian date, and back.
int64_t days_from_civil(int64_t y, unsigned m, unsigned d);
void civil_from_days(int64_t days, int64_t& y, unsigned& m, unsigned& d);

// Start the program again with its original command line (the game's reset).
// main sets it up; it doesn't return.
void set_command_line(int argc, char** argv);
// Run as the program starts itself again (restart.cpp), after before_exit: main.cpp lets go of
// the data folder's lock with it.
inline void (*g_before_restart)() = nullptr;
[[noreturn]] void restart_program();
inline constexpr uint64_t kTimerHz = 60750000;
// A safe point: run what's queued if interrupts are on, then switch threads
// if that woke one of higher priority (threads.cpp).
void deliver_interrupts(qilin::rt::Cpu& c);
// The same, for the game's own OSRestoreInterrupts and OSEnableInterrupts, which come in their
// thousands (each small call on a voice of the sound library has one): one look at the clock where
// nothing can have come due, rather than asking every timer source.
void deliver_restored(qilin::rt::Cpu& c);
// What deliver_restored does where it asks no timer source (nothing until it is set).
void set_between_polls(void (*work)());
// The same with interrupts taken as on, without switching: for the wait loop
// that runs while every thread is blocked. True if anything ran.
bool deliver_interrupts_idle(qilin::rt::Cpu& c);
bool has_pending_interrupts();
// The back edge of a lifted poll loop (rt::set_idle): deliver what's due, or
// sleep until the next timed event (a millisecond at most).
void poll_loop(qilin::rt::Cpu& c);
// The back edge of any other lifted loop, when rt::g_poll_due is set
// (rt::set_poll): a safe point like the others, so a loop that calls nothing
// (a file being decompressed, a long copy) can't hold the sound's interrupt
// back. start_poll_clock's thread sets the flag when the next timer deadline
// the guest's thread published (next_timer_deadline publishes it) has come,
// every millisecond while it stays due undelivered, and 4 ms after the last
// publication in case a timer was set since; PUNCHOUT_POLL=ms sets it every
// millisecond instead, PUNCHOUT_POLL=0 never (as before the safe points, to
// measure against).
void poll_point(qilin::rt::Cpu& c);
// A timer due at `t` was just set (an alarm): the poll clock hears of it now
// if it's sooner than what it waits for.
void note_deadline(uint64_t t);
// A register the guest just read changes by itself at `t` (the AI's running
// sample counter): the next poll_loop doesn't sleep past it, and doesn't sleep
// at all when it is under 100 us away, so a loop waiting for it sees the change
// as it comes. The SDK's AIInit times one 48 kHz step (20.8 us) to within a few
// microseconds and tries again until it is: a millisecond's sleep failed every
// try, and the game started only when a wake came early by chance (seconds, or
// tens of seconds on a busy computer, after "audio: DMA rate 48000 Hz").
void note_register_change(uint64_t t);
uint64_t poll_point_count();  // how many times it has run (the report's)
uint64_t poll_clock_count();  // how many times the clock has set the flag
uint64_t poll_clock_turns();  // how many times its thread has woken (the threads test's)
void start_poll_clock();
bool interrupts_enabled();
uint32_t interrupt_mask();  // the OS's: bit 31-n set masks interrupt n
void set_interrupts_enabled(bool on);  // a thread switch restores the new thread's
// The practice speed: the whole game, its sound too, at so many percent of its own (os.cpp).
void set_game_speed(int percent);
int game_speed();
bool in_interrupt();                   // inside an interrupt's work

// Raise OS interrupt `n` (__OS_INTERRUPT_*: 17 CP, 18 PE token, 19 PE
// finish ...): its registered handler runs as an interrupt, if unmasked.
void raise_interrupt(uint32_t n);
// Inside an interrupt's work: run OS interrupt `n`'s handler now. False if
// the OS has it masked (nothing ran). For level-triggered sources (the DSP).
bool call_interrupt_handler(qilin::rt::Cpu& c, uint32_t n);

// threads.cpp: after an interrupt's work, switch if it readied a thread of
// higher priority than the one running.
void preempt(qilin::rt::Cpu& c);

// Call guest function `fn` with r3, r4 as if from an interrupt: on a fresh
// frame below the current stack, with every register restored afterwards.
void guest_callback(qilin::rt::Cpu& c, uint32_t fn, uint32_t a0, uint32_t a1);

// The extracted disc (boot.cpp sets it).
const std::filesystem::path& game_folder();
void set_game_folder(std::filesystem::path folder);

}  // namespace punchout
