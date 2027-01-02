// The thread model (threads.cpp).
#pragma once

#include <cstdint>
#include <span>
#include <string>

#include "qilin/rt/system.hpp"

namespace punchout {

// The main thread: the OS's default thread, running on `main_cpu`.
void init_threads(qilin::rt::Cpu& main_cpu);
std::span<const qilin::rt::Provided> thread_replacements();

// Sleep the running thread on a queue (a guest OSThreadQueue's address, or a
// key of the runtime's own below 0x80000000), and wake every thread on one.
void wait_on(qilin::rt::Cpu& c, uint32_t queue);
void wake_all(qilin::rt::Cpu& c, uint32_t queue);
// Before the game's reading of the first remote (vi.cpp, prompt.hpp): it may wait here.
void before_pad_read(qilin::rt::Cpu& c, const void* thread);
// Whether a thread's sleep is the rest of a frame that was waited out there already.
void clock_looked_at(qilin::rt::Cpu& c);  // OSGetTick
bool frame_sleep_over(const void* thread, uint64_t ticks);
const void* running_thread();  // (only to tell one from another)
// Whether the thread model is up (init_threads has run): wait_on needs it.
bool guest_threads_running();

// Run fn(arg) on a new host thread with a stack big enough for lifted code
// (16 MB), detached.
void run_on_host_thread(void (*fn)(void*), void* arg);

// A guest thread's function returned or it called OSExitThread: hand the guest
// CPU on. Returns once another thread runs; its host thread then ends.
void finish_thread(qilin::rt::Cpu& c, uint32_t value);

// For the watchdog's log (main.cpp), from another host thread while the game seems stuck: the
// running guest thread, its LR and stack pointer as last written back, and the return addresses
// on its stack's back chain. Read without a lock: a rough picture, not a consistent one.
std::string describe_running_thread();

}  // namespace punchout
