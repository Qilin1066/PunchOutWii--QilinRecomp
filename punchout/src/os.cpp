// The OS library's replacements (revolution/os, base, db): start-up, arenas,
// interrupts, caches, time. Arguments arrive in r3..., results go in r3 (and
// r4 for 64-bit values), as the EABI passes them.
#include "os.hpp"
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "audio.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>
#include <cstring>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <string>
#include <vector>

#include "boot.hpp"
#include "gpu.hpp"
#include "guest_clock.hpp"
#include "build.hpp"
#include "priority.hpp"
#include "threads.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// ---- start-up
void DBInit(Cpu&) {}  // no debugger

void OSInit(Cpu&) {  // once: the game's constructors call it again
    static bool done = false;
    if (done) return;
    done = true;
    // OSArena's globals (small data). MEM1's arena starts after the main stack, 32-byte aligned,
    // when no debugger is attached (as OSInit picks it); MEM2's comes from IOS, in low memory.
    const uint32_t lo1 = build::at("__OSArenaLo"), hi1 = build::at("__OSArenaHi");
    const uint32_t lo2 = build::at("s_mem2ArenaLo"), hi2 = build::at("s_mem2ArenaHi");
    rt::poke32(lo1, (build::at("_stack_addr") + 31) & ~31u);
    rt::poke32(hi1, rt::peek32(0x80003110u));  // MEM1 arena end, from IOS
    rt::poke32(lo2, rt::peek32(0x80003124u));
    rt::poke32(hi2, rt::peek32(0x80003128u));
    rt::log("OSInit: MEM1 arena %08X-%08X, MEM2 arena %08X-%08X", rt::peek32(lo1), rt::peek32(hi1), rt::peek32(lo2), rt::peek32(hi2));
    set_interrupts_enabled(true);  // as OSInit ends (with OSEnableInterrupts)
}

void returns_zero(Cpu& c) { c.r[3] = 0; }
void returns_one(Cpu& c) { c.r[3] = 1; }  // what MetroTRK returns with no debugger attached: failure
void OSGetConsoleType(Cpu& c) { c.r[3] = rt::peek32(0x8000002Cu); }  // retail Wii

// The debug serial port (EXI's UART), where the C library's console output
// (OSReport, printf) goes. A retail console has none and the output is lost;
// here it's the game's own log, kept as lines with a prefix.
std::string g_console;
uint8_t* guest_range(uint32_t a, uint32_t n);
void InitializeUART(Cpu& c) { c.r[3] = 0; }  // (baud) -> 0: ready
void WriteUARTN(Cpu& c) {                    // (buffer, count) -> 0
    // (A buffer outside guest memory, or a count running past its end, is left out and said once:
    // it was copied from wherever it pointed.)
    if (const uint8_t* p = guest_range(c.r[3], c.r[4])) g_console.append(reinterpret_cast<const char*>(p), c.r[4]);
    else if (static bool said = false; !said) said = true, rt::log("game: console output of %u bytes at %08X isn't in guest memory", c.r[4], c.r[3]);
    for (size_t nl; (nl = g_console.find('\n')) != std::string::npos; g_console.erase(0, nl + 1))
        rt::log("game: %s", g_console.substr(0, nl).c_str());
    // Output that never ends its line is logged in pieces, rather than kept for the whole run.
    if (g_console.size() > 4096) {
        rt::log("game: %s", g_console.c_str());
        g_console.clear();
    }
    c.r[3] = 0;
}

// Guest memory a native function may look at: n bytes at a, in a cached or uncached view of
// MEM1 or MEM2 or in the locked cache; null anywhere else (a bad pointer the game passed).
uint8_t* guest_range(uint32_t a, uint32_t n) {
    if (a >= 0xC0000000u && a < 0xE0000000u) a -= 0x40000000u;  // (the uncached mirrors: the same memory)
    const uint64_t end = uint64_t{a} + n;
    if ((a >= 0x80000000u && end <= 0x81800000u) || (a >= 0x90000000u && end <= 0x94000000u) ||
        (a >= 0xE0000000u && end <= 0xE0004000u))
        return rt::guest_ptr(a);
    return nullptr;
}
// A guest C string, at most `max` bytes of it, read only where guest memory is: a pointer
// outside it (or a string running off its end) reads as what there is and a mark, where it was
// read without a bound, past the end of guest memory.
std::string guest_text(uint32_t a, size_t max = 1024) {
    std::string s;
    for (size_t i = 0; i < max; ++i) {
        const uint8_t* p = guest_range(a + uint32_t(i), 1);
        if (!p) return s + (i ? "(cut short)" : "(bad pointer)");
        if (!*p) return s;
        s += char(*p);
    }
    return s + "...";
}

// The C library's printf as the game's code calls it, with the PowerPC EABI's variable arguments:
// integers and pointers in r<first>..r10 then the caller's parameter area (r1 + 8 on), doubles in
// f1..f8 then the same area, 8-byte aligned; 64-bit integers in an odd-even register pair. For
// OSPanic's message, which was shown as its unexpanded format.
std::string guest_format(Cpu& c, uint32_t format, unsigned first) {
    const std::string f = guest_text(format);
    unsigned gpr = first, fpr = 1;
    uint32_t stack = c.r[1] + 8;
    const auto word = [&]() -> uint32_t {
        if (gpr <= 10) return c.r[gpr++];
        const uint8_t* p = guest_range(stack, 4);
        stack += 4;
        return p ? rt::peek32(stack - 4) : 0;
    };
    const auto dword = [&]() -> uint64_t {
        if (gpr <= 9) {
            gpr += (gpr & 1) ? 0 : 1;  // (an odd register first: r3:r4, r5:r6...)
            if (gpr <= 9) {
                const uint64_t v = uint64_t{c.r[gpr]} << 32 | c.r[gpr + 1];
                gpr += 2;
                return v;
            }
        }
        gpr = 11;
        stack = (stack + 7) & ~7u;
        const uint8_t* p = guest_range(stack, 8);
        stack += 8;
        return p ? uint64_t{rt::peek32(stack - 8)} << 32 | rt::peek32(stack - 4) : 0;
    };
    const auto real = [&]() -> double {
        if (fpr <= 8) return c.ps0[fpr++];
        stack = (stack + 7) & ~7u;
        const uint8_t* p = guest_range(stack, 8);
        stack += 8;
        if (!p) return 0;
        const uint64_t bits = uint64_t{rt::peek32(stack - 8)} << 32 | rt::peek32(stack - 4);
        double d;
        std::memcpy(&d, &bits, sizeof d);
        return d;
    };
    std::string out;
    for (size_t i = 0; i < f.size(); ++i) {
        if (f[i] != '%') {
            out += f[i];
            continue;
        }
        // %[flags][width][.precision][length]conversion, rebuilt for the host's snprintf.
        std::string spec = "%";
        size_t j = i + 1;
        while (j < f.size() && std::strchr("-+ #0", f[j])) spec += f[j++];
        if (j < f.size() && f[j] == '*') spec += std::to_string(int32_t(word())), ++j;
        while (j < f.size() && f[j] >= '0' && f[j] <= '9') spec += f[j++];
        if (j < f.size() && f[j] == '.') {
            spec += f[j++];
            if (j < f.size() && f[j] == '*') spec += std::to_string(std::max(0, int32_t(word()))), ++j;
            while (j < f.size() && f[j] >= '0' && f[j] <= '9') spec += f[j++];
        }
        int longs = 0;
        bool half = false;
        while (j < f.size() && std::strchr("hlLqjzt", f[j])) {
            if (f[j] == 'l' || f[j] == 'q' || f[j] == 'L') ++longs;
            if (f[j] == 'q') ++longs;
            if (f[j] == 'h') half = true;
            ++j;
        }
        if (j >= f.size()) {
            out += f.substr(i);
            break;
        }
        const char conv = f[j];
        char buf[512];
        buf[0] = 0;
        switch (conv) {
        case '%': std::snprintf(buf, sizeof buf, "%%"); break;
        case 'd': case 'i': {
            const int64_t v = longs >= 2 ? int64_t(dword()) : half ? int16_t(word()) : int32_t(word());
            std::snprintf(buf, sizeof buf, (spec + "lld").c_str(), static_cast<long long>(v));
            break;
        }
        case 'u': case 'x': case 'X': case 'o': {
            const uint64_t v = longs >= 2 ? dword() : half ? uint16_t(word()) : uint32_t(word());
            std::snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), static_cast<unsigned long long>(v));
            break;
        }
        case 'c': std::snprintf(buf, sizeof buf, (spec + "c").c_str(), int(char(word()))); break;
        case 'p': std::snprintf(buf, sizeof buf, "%08X", word()); break;
        case 's': std::snprintf(buf, sizeof buf, (spec + "s").c_str(), guest_text(word(), 256).c_str()); break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            std::snprintf(buf, sizeof buf, (spec + conv).c_str(), real());
            break;
        case 'n': (void)word(); break;  // (writes nothing back)
        default: std::snprintf(buf, sizeof buf, "%s%c", spec.c_str(), conv); break;
        }
        out += buf;
        i = j;
    }
    return out;
}

void OSRegisterVersion(Cpu& c) { rt::log("%s", guest_text(c.r[3]).c_str()); }

void OSPanic(Cpu& c) {  // OSPanic(file, line, format, ...): the message filled in from its arguments
    rt::fatal(&c, "OSPanic in %s:%u: %s", guest_text(c.r[3], 256).c_str(), c.r[4], guest_format(c, c.r[5], 6).c_str());
}

// ---- the reset and power buttons: the window's close button will be POWER.
uint32_t g_reset_cb = 0, g_power_cb = 0;
void OSSetResetCallback(Cpu& c) {
    const uint32_t was = g_reset_cb;
    g_reset_cb = c.r[3];
    c.r[3] = was;
}
void OSSetPowerCallback(Cpu& c) {
    const uint32_t was = g_power_cb;
    g_power_cb = c.r[3];
    c.r[3] = was;
}

// ---- memory sizes, as IOS left them in low memory
void OSGetPhysicalMem2Size(Cpu& c) { c.r[3] = rt::peek32(0x80003118u); }
void OSGetConsoleSimulatedMem1Size(Cpu& c) { c.r[3] = rt::peek32(0x80003104u); }
void OSGetConsoleSimulatedMem2Size(Cpu& c) { c.r[3] = rt::peek32(0x8000311Cu); }

// ---- error handlers (crash screens for CPU exceptions): kept, never called;
// a fault in the guest stops the runtime with its own report.
uint32_t g_error_handlers[17] = {};
void OSSetErrorHandler(Cpu& c) {  // (error, handler) -> the previous handler
    const uint32_t e = c.r[3];
    if (e >= 17) rt::fatal(&c, "OSSetErrorHandler for error %u", e);
    const uint32_t was = g_error_handlers[e];
    g_error_handlers[e] = c.r[4];
    c.r[3] = was;
}

// ---- CPU registers (base)
void PPCSync(Cpu&) {}
void PPCHalt(Cpu&) {  // where exit() ends
    rt::log("the game exited");
    before_exit();
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // other guest threads are parked on host threads: no static destructors
}
// HID2 is the processor's one register (cpu.hpp), which lifted mfspr/mtspr reach too: these
// kept a second copy of their own, starting at a different value (LCE and WPE off), so a bit the
// SDK set here wasn't what lifted code read, and the other way round.
void PPCMfhid2(Cpu& c) { c.r[3] = c.hid2; }
void PPCMthid2(Cpu& c) { c.hid2 = (c.hid2 & Cpu::kHid2QueueLength) | (c.r[3] & Cpu::kHid2Writable); }

// ---- interrupts: one flag, as MSR[EE] is (os.hpp).
bool g_enabled = false;
std::deque<std::function<void(Cpu&)>> g_pending;
struct Timer {
    std::function<void()> poll;
    std::function<uint64_t()> deadline;
    bool exact;
};
std::vector<Timer> g_timers;
bool g_in_interrupt = false;
void OSDisableInterrupts(Cpu& c) {
    c.r[3] = g_enabled;
    g_enabled = false;
}
void OSEnableInterrupts(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = true;
    deliver_restored(c);
    c.r[3] = was;
}
void OSRestoreInterrupts(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = c.r[3] != 0;
    deliver_restored(c);
    c.r[3] = was;
}

// ---- interrupt handlers, by the OS's numbering; a mask bit per interrupt,
// bit 31 for interrupt 0 (as __OSMaskInterrupts takes it). Masked at boot.
uint32_t g_handlers[32] = {};
uint32_t g_mask = 0xFFFFFFFFu;
void __OSSetInterruptHandler(Cpu& c) {  // (interrupt, handler) -> the previous handler
    const uint32_t n = c.r[3];
    if (n >= 32) rt::fatal(&c, "__OSSetInterruptHandler(%u)", n);
    const uint32_t was = g_handlers[n];
    g_handlers[n] = c.r[4];
    c.r[3] = was;
}
void __OSGetInterruptHandler(Cpu& c) { c.r[3] = c.r[3] < 32 ? g_handlers[c.r[3]] : 0; }
// The OS keeps the devices' own enables in step with its mask: for the DSP
// group (5 AI DMA, 6 ARAM, 7 DSP) those are bits of the DSP control register.
void __OSMaskInterrupts(Cpu& c) {  // (mask) -> the mask before
    const uint32_t was = g_mask;
    g_mask |= c.r[3];
    dsp_interrupt_enables(g_mask);
    c.r[3] = was;
}
uint32_t g_held = 0;  // raised while masked: the hardware's line stays up, so they arrive when unmasked
void __OSUnmaskInterrupts(Cpu& c) {
    const uint32_t was = g_mask;
    g_mask &= ~c.r[3];
    dsp_interrupt_enables(g_mask);
    for (uint32_t due = g_held & ~g_mask, n = 0; due; ++n)
        if (due & (0x80000000u >> n)) {
            due &= ~(0x80000000u >> n), g_held &= ~(0x80000000u >> n);
            raise_interrupt(n);
        }
    c.r[3] = was;
}
// Contexts: the guest's thread switching is native, so only bookkeeping is left.
void OSSetCurrentContext(Cpu& c) { rt::poke32(0x800000D4u, c.r[3]); rt::poke32(0x800000C0u, c.r[3] & 0x3FFFFFFFu); }
void OSClearContext(Cpu&) {}
void OSRegisterShutdownFunction(Cpu&) {}

// The write-gather pipe's address register: bursts are sent as they fill, so
// its "data not yet sent" bit (0) always reads clear. Writing it resets the
// pipe, as on the hardware (Dolphin: GPFifo::ResetGatherPipe).
uint32_t g_wpar = 0;
void (*g_wpar_reset)() = nullptr;
void PPCMfwpar(Cpu& c) { c.r[3] = g_wpar & ~1u; }
void PPCMtwpar(Cpu& c) {
    g_wpar = c.r[3];
    if (g_wpar_reset) g_wpar_reset();
}

// ---- caches: the host's are coherent, so only dcbz's zeroing is left to do.
void nothing(Cpu&) {}
// (Memory has no cache here. What the game gives up in it the GPU may be about to write.)
void DCInvalidateRange(Cpu& c) { memory_given_to_gpu(c.lr); }
void DCZeroRange(Cpu& c) {
    const uint32_t start = c.r[3] & ~31u;
    const uint64_t end = (uint64_t{c.r[3]} + c.r[4] + 31) & ~uint64_t{31};
    if (!c.r[4]) return;
    // (dcbz on memory that isn't there faults on the console: here it stops naming the range, where
    // it zeroed host memory past the guest's.)
    uint8_t* p = end - start <= 0xFFFFFFFFu ? guest_range(start, uint32_t(end - start)) : nullptr;
    if (!p) rt::fatal(&c, "DCZeroRange(%08X, %u): outside guest memory", c.r[3], c.r[4]);
    std::memset(p, 0, size_t(end - start));
}

// ---- the locked cache: 16 KB at 0xE0000000 (the runtime backs it). Its DMA
// is a copy, done at once, so there's never a queue to wait for. Both ends are checked: the
// locked cache's within its 16 KB, the memory's within MEM1 or MEM2 (the DMA takes physical
// addresses: the top bits of either are dropped, as before). A copy outside them stops the game
// naming it, where it read or wrote host memory that isn't the guest's.
uint32_t blocks(uint32_t n) { return n == 0 ? 128 : n; }  // 0 means 128 blocks of 32 bytes
void lc_copy(Cpu& c, const char* what, uint32_t to, uint32_t from, uint32_t bytes) {
    uint8_t* d = guest_range(to, bytes);
    const uint8_t* s = guest_range(from, bytes);
    if (!d || !s) rt::fatal(&c, "%s: %u bytes from %08X to %08X, outside the locked cache or MEM1 and MEM2", what, bytes, from, to);
    std::memmove(d, s, bytes);
}
bool locked(uint32_t a) { return a >= 0xE0000000u && a < 0xE0004000u; }
void LCLoadBlocks(Cpu& c) {  // (destLC, srcMem, blocks)
    const uint32_t lc = c.r[3], mem = (c.r[4] & 0x1FFFFFFFu) | 0x80000000u;
    if (!locked(lc)) rt::fatal(&c, "LCLoadBlocks to %08X: not the locked cache", lc);
    lc_copy(c, "LCLoadBlocks", lc, mem, 32 * blocks(c.r[5]));
}
void LCStoreBlocks(Cpu& c) {  // (destMem, srcLC, blocks)
    const uint32_t mem = (c.r[3] & 0x1FFFFFFFu) | 0x80000000u, lc = c.r[4];
    if (!locked(lc)) rt::fatal(&c, "LCStoreBlocks from %08X: not the locked cache", lc);
    lc_copy(c, "LCStoreBlocks", mem, lc, 32 * blocks(c.r[5]));
}
void LCStore(Cpu& c) {  // (dest, srcLC, bytes) -> DMA transactions issued
    const uint32_t n = (c.r[5] + 31) / 32;
    const uint32_t mem = (c.r[3] & 0x1FFFFFFFu) | 0x80000000u, lc = c.r[4];
    if (!locked(lc)) rt::fatal(&c, "LCStoreData from %08X: not the locked cache", lc);
    lc_copy(c, "LCStoreData", mem, lc, 32 * n);
    c.r[3] = (n + 127) / 128;
}

// ---- time: the time base counts at a quarter of the bus clock, from 1 January 2000 (time_base).
void OSGetTime(Cpu& c) {
    const uint64_t t = time_base();
    c.r[3] = static_cast<uint32_t>(t >> 32);
    c.r[4] = static_cast<uint32_t>(t);
}
void OSGetTick(Cpu& c) {
    clock_looked_at(c);
    c.r[3] = static_cast<uint32_t>(time_base());
}

// OSTicksToCalendarTime(ticks (r3:r4), OSCalendarTime* (r5)): the time base
// (from 1 January 2000) as a date. OSCalendarTime is ten words: sec, min,
// hour, mday (1-31), mon (0-11), year, wday (0 = Sunday), yday (0-365), msec,
// usec.
void OSTicksToCalendarTime(Cpu& c) {
    const int64_t ticks = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
    const uint32_t td = c.r[5];
    constexpr int64_t kPerSecond = int64_t(kTimerHz), kPerDay = kPerSecond * 86400;
    int64_t days = ticks / kPerDay, rest = ticks % kPerDay;
    if (rest < 0) rest += kPerDay, --days;
    const int64_t secs = rest / kPerSecond, sub = rest % kPerSecond;
    const int64_t z = days + days_from_civil(2000, 1, 1);
    int64_t year;
    unsigned mon, mday;
    civil_from_days(z, year, mon, mday);
    const auto put = [&](unsigned field, int64_t v) { rt::poke32(td + 4 * field, static_cast<uint32_t>(v)); };
    put(0, secs % 60);
    put(1, secs / 60 % 60);
    put(2, secs / 3600);
    put(3, mday);
    put(4, mon - 1);
    put(5, year);
    put(6, ((z % 7) + 11) % 7);  // 1970-01-01 was a Thursday
    put(7, z - days_from_civil(year, 1, 1));
    put(8, sub * 1000 / kPerSecond);
    put(9, sub * 1000000 / kPerSecond % 1000);
}

// ---- leaving the game. The game's exit code (800E249C, after the HOME Button
// Menu or the power and reset buttons) blanks the screen and calls one of these,
// then spins: on the console they never return. Here the Wii Menu, data
// management and power off close the program; reset starts it again.
[[noreturn]] void leave(const char* why) {
    rt::log("the game chose %s: closing", why);
    before_exit();
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
}
void OSReturnToMenu(Cpu&) { leave("the Wii Menu"); }
void OSReturnToDataManager(Cpu&) { leave("Data Management"); }
void OSShutdownSystem(Cpu&) { leave("to power off"); }
void OSRestart(Cpu&) {  // (reset code): the game starts again
    rt::log("the game chose to reset: starting again");
    std::fflush(nullptr);
    restart_program();
}

const build::Native kNatives[] = {
    {"DBInit", DBInit},
    {"OSInit", OSInit},
    {"OSRegisterVersion", OSRegisterVersion},
    {"OSGetConsoleType", OSGetConsoleType},
    {"InitializeUART", InitializeUART},
    {"WriteUARTN", WriteUARTN},
    {"__TRK_write_console", returns_zero, "__TRK_write_console (no debugger)"},
    {"__open_file", returns_one, "MetroTRK's host-file open behind fopen (no debugger: fails)"},
    // MSL's FILE procedures on the debugger's host: an I/O error (1) with no debugger, as
    // each returns on a retail console. exit's __close_all calls __close_console.
    {"__position_file", returns_one, "MetroTRK host file: position (no debugger: I/O error)"},
    {"__close_file", returns_one, "MetroTRK host file: close (no debugger: I/O error)"},
    {"__write_file", returns_one, "MetroTRK host file: write (no debugger: I/O error)"},
    {"__read_file", returns_one, "MetroTRK host file: read (no debugger: I/O error)"},
    {"__close_console", returns_one, "__close_console (no debugger: I/O error)"},
    {"__read_console", returns_one, "__read_console (no debugger: I/O error)"},
    {"OSPanic", OSPanic},
    {"OSSetErrorHandler", OSSetErrorHandler},
    {"PPCSync", PPCSync},
    {"PPCHalt", PPCHalt},
    {"PPCMfhid2", PPCMfhid2},
    {"PPCMthid2", PPCMthid2},
    {"OSDisableInterrupts", OSDisableInterrupts},
    {"OSEnableInterrupts", OSEnableInterrupts},
    {"OSRestoreInterrupts", OSRestoreInterrupts},
    {"DCEnable", nothing},
    {"DCInvalidateRange", DCInvalidateRange},
    {"DCFlushRange", nothing},
    {"DCStoreRange", nothing},
    {"DCFlushRangeNoSync", nothing},
    {"DCStoreRangeNoSync", nothing},
    {"DCZeroRange", DCZeroRange},
    {"ICInvalidateRange", nothing},
    {"ICFlashInvalidate", nothing},
    {"ICEnable", nothing},
    {"OSGetPhysicalMem2Size", OSGetPhysicalMem2Size},
    {"OSGetConsoleSimulatedMem1Size", OSGetConsoleSimulatedMem1Size},
    {"OSGetConsoleSimulatedMem2Size", OSGetConsoleSimulatedMem2Size},
    {"OSSetResetCallback", OSSetResetCallback},
    {"OSSetPowerCallback", OSSetPowerCallback},
    {"LCEnable", nothing},
    {"LCDisable", nothing},
    {"LCLoadBlocks", LCLoadBlocks},
    {"LCStoreBlocks", LCStoreBlocks},
    {"LCStoreData", LCStore},
    {"LCQueueWait", nothing},
    {"__OSSetInterruptHandler", __OSSetInterruptHandler},
    {"__OSGetInterruptHandler", __OSGetInterruptHandler},
    {"__OSMaskInterrupts", __OSMaskInterrupts},
    {"__OSUnmaskInterrupts", __OSUnmaskInterrupts},
    {"OSSetCurrentContext", OSSetCurrentContext},
    {"OSClearContext", OSClearContext},
    {"OSRegisterShutdownFunction", OSRegisterShutdownFunction},
    {"PPCMfwpar", PPCMfwpar},
    {"PPCMtwpar", PPCMtwpar},
    {"OSGetTime", OSGetTime},
    {"OSTicksToCalendarTime", OSTicksToCalendarTime},
    {"OSReturnToMenu", OSReturnToMenu},
    {"OSReturnToDataManager", OSReturnToDataManager},
    {"OSShutdownSystem", OSShutdownSystem},
    {"OSRestart", OSRestart},
    {"OSGetTick", OSGetTick},
};

}  // namespace

std::span<const rt::Provided> os_replacements() {
    rt::set_time_base(time_base);  // (mftb in lifted code: the clock OSGetTime reads)
    static std::vector<rt::Provided> resolved;
    return build::resolve(kNatives, resolved);
}

void post_interrupt(std::function<void(Cpu&)> work) { g_pending.push_back(std::move(work)); }

bool call_interrupt_handler(Cpu& c, uint32_t n) {
    if (g_mask & (0x80000000u >> n)) return false;
    const uint32_t h = g_handlers[n];
    // None installed: the OS's dispatcher returns from it, the interrupt dropped (it stopped the
    // game). Said once for each.
    if (!h) {
        static uint32_t said = 0;
        if (!(said & (1u << n))) said |= 1u << n, rt::log("os: interrupt %u came with no handler installed: dropped, as the OS does", n);
        return true;
    }
    guest_callback(c, h, n, rt::peek32(0x800000D4u));
    return true;
}
void raise_interrupt(uint32_t n) {
    post_interrupt([n](Cpu& c) {
        if (!call_interrupt_handler(c, n)) g_held |= 0x80000000u >> n;  // masked: held until it's unmasked
    });
}
bool interrupts_enabled() { return g_enabled; }
uint32_t interrupt_mask() { return g_mask; }

bool replay() {
    static const bool on = [] {
        const char* e = std::getenv("PUNCHOUT_REPLAY");
        return e && *e && *e != '0';
    }();
    return on;
}

namespace {
const auto g_boot = std::chrono::steady_clock::now();
// On the Wii the time base counts from 1 January 2000, 00:00 local time (the
// OS sets it from the console's clock at boot), so OSGetTime is the date.
// Here: the PC's local time at start-up, then a steady clock.
const uint64_t g_epoch = [] {
    if (replay()) return static_cast<uint64_t>(days_from_civil(2026, 1, 1) - days_from_civil(2000, 1, 1)) * 86400 * kTimerHz;
    const std::time_t now = std::time(nullptr);
    // (Null for a time it can't convert: a clock that failed (time_t -1, which MSVC's localtime
    // refuses) or one set far outside its range. The console's clock starts at 2000 then.)
    const std::tm* const converted = now == std::time_t(-1) ? nullptr : std::localtime(&now);  // before any other thread
    if (!converted) return uint64_t{0};
    const std::tm local = *converted;
    const int64_t days = days_from_civil(local.tm_year + 1900, unsigned(local.tm_mon + 1), unsigned(local.tm_mday)) -
                         days_from_civil(2000, 1, 1);
    const int64_t seconds = days * 86400 + local.tm_hour * 3600 + local.tm_min * 60 + std::min(local.tm_sec, 59);
    return static_cast<uint64_t>(std::max<int64_t>(seconds, 0)) * kTimerHz;
}();
}  // namespace

// Days since 1970-01-01 of a date in the proleptic Gregorian calendar, and back
// (Howard Hinnant's algorithms: exact for every date, no tables).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}
void civil_from_days(int64_t z, int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<int64_t>(yoe) + era * 400 + (m <= 2);
}

namespace {
// The time base's clock: the host's, less the menu's pauses and the stretches
// the host didn't run us (guest_clock.hpp).
GuestClock g_clock;
[[maybe_unused]] const bool g_clock_logged = (g_clock.on_gap = [](int64_t gap_ns) {
    rt::log("the host's clock moved %.1f s with nothing of the game running (the PC asleep, or the program stopped): "
            "the game's clock goes on from where it was", double(gap_ns) / 1e9);
}, true);
int64_t real_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_boot).count(); }
HostPace& g_pace = *new HostPace;  // the practice speed (set_game_speed)
int64_t host_ns() { return g_pace.at(real_ns()); }
std::atomic<bool> g_pause_asked{false};
// Never destroyed: a guest thread parked on them at exit (the window closed
// from the menu) would block glibc's pthread_cond_destroy (see gpu.cpp).
std::mutex& g_pause_lock = *new std::mutex;
std::condition_variable& g_pause_cv = *new std::condition_variable;
bool g_parked = false;  // under g_pause_lock
bool g_menu_pause = false, g_background_pause = false, g_focus_pause = false, g_player_pause = false;  // who asks; under g_pause_lock
}  // namespace

namespace {
// PUNCHOUT_REPLAY's clock (os.hpp): ticks since boot, moved on by the guest's
// threads alone (one runs at a time), and the safe points it brings due.
std::atomic<uint64_t> g_replay_ticks{0};
void replay_due(uint64_t now);
}  // namespace

uint64_t replay_clock() { return g_replay_ticks.load(std::memory_order_relaxed); }

void set_game_speed(int percent) { g_pace.set(percent, real_ns()); }
int game_speed() { return g_pace.percent(); }

uint64_t time_base() {
    if (replay()) {
        const uint64_t t = g_replay_ticks.fetch_add(kReplayReadTicks, std::memory_order_relaxed) + kReplayReadTicks;
        const uint64_t now = g_epoch + t;
        replay_due(now);
        return now;
    }
    // 60.75 MHz, without the product overflowing 64 bits (ns * 243 did after 878 days)
    const auto ns = static_cast<uint64_t>(g_clock.read(host_ns));
    return g_epoch + ns / 4000u * 243u + ns % 4000u * 243u / 4000u;
}

namespace {
void wake_clock();
void ask_pause(bool& reason, bool on) {
    bool asked;
    {
        std::lock_guard l(g_pause_lock);
        reason = on;
        asked = g_menu_pause || g_background_pause || g_focus_pause || g_player_pause;
        g_pause_asked.store(asked, std::memory_order_relaxed);
    }
    g_pause_cv.notify_all();
    if (!asked) wake_clock();  // (the poll clock idles while the game is parked: back at once)
}
}  // namespace

void request_pause(bool on) { ask_pause(g_menu_pause, on); }
void request_background_pause(bool on) { ask_pause(g_background_pause, on); }
void request_focus_pause(bool on) { ask_pause(g_focus_pause, on); }
void request_player_pause(bool on) { ask_pause(g_player_pause, on); }

bool game_parked() {
    std::lock_guard l(g_pause_lock);
    return g_parked;
}

void park_if_requested() {
    if (!g_pause_asked.load(std::memory_order_relaxed)) return;
    std::unique_lock l(g_pause_lock);
    const bool froze = g_clock.freeze(host_ns());  // the time base stands still meanwhile
    g_parked = true;
    g_pause_cv.wait(l, [] { return !g_pause_asked.load(std::memory_order_relaxed); });
    g_parked = false;
    if (froze) g_clock.thaw(host_ns());
}

void add_timer_source(std::function<void()> poll, std::function<uint64_t()> deadline, bool exact) {
    g_timers.push_back({std::move(poll), std::move(deadline), exact});
}
void on_wpar_write(void (*reset)()) { g_wpar_reset = reset; }

namespace {
// The yielding before an exact deadline, timed for the report (idle_spin_ns).
std::atomic<uint64_t> g_spin_ns{0};
struct Spin {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Spin() {
        g_spin_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                            std::memory_order_relaxed);
    }
};
}  // namespace
uint64_t idle_spin_ns() { return g_spin_ns.load(std::memory_order_relaxed); }

#if defined(_WIN32)
// Windows: an event for wakes and, per thread, a high-resolution waitable
// timer (Windows 10 1803 and later) for the deadline: it ends within about
// half a millisecond of the time asked, where a condition variable's wait
// ends on the 1 ms timer tick, up to 2 ms late. So the yielding before a
// retrace is 0.5 ms of a core instead of 1.5.
namespace {
std::atomic<bool> g_idle_woken{false};
HANDLE idle_event() {
    static const HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // auto-reset
    return e;
}
struct IdleTimer {
    HANDLE h = nullptr;
    bool fine = false;
    IdleTimer() {
        h = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        fine = h != nullptr;
        if (!h) h = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);  // older Windows: the 1 ms tick's
    }
    // (One per host thread that idles: let go with the thread, not kept until the program ends.)
    ~IdleTimer() {
        if (h) CloseHandle(h);
    }
    IdleTimer(const IdleTimer&) = delete;
    IdleTimer& operator=(const IdleTimer&) = delete;
};
}  // namespace
static void idle_sleep_for(uint64_t ns, bool on_time) {
    using clock = std::chrono::steady_clock;
    const auto end = clock::now() + std::chrono::nanoseconds(ns);
    if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
    thread_local IdleTimer timer;
    const auto slack = timer.fine ? std::chrono::microseconds(500) : std::chrono::microseconds(1500);
    const auto os_end = on_time ? end - slack : end;
    const HANDLE event = idle_event();
    for (auto now = clock::now(); now < os_end && timer.h && event; now = clock::now()) {
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(os_end - now).count() / 100);
        if (!SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) break;
        const HANDLE both[2] = {event, timer.h};
        const DWORD r = WaitForMultipleObjects(2, both, FALSE, INFINITE);
        if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
        if (r != WAIT_OBJECT_0) break;  // the timer (or a failure): on to the last stretch
        // The event without the flag: a wake already taken. Wait on.
    }
    if (!on_time) return;
    const Spin spin;
    while (clock::now() < end) {  // the last stretch, as below
        if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
        std::this_thread::yield();
    }
}
void wake_idle() {
    rt::g_poll_due.store(true, std::memory_order_relaxed);  // (a guest thread busy in a loop sees it at its next back edge)
    g_idle_woken.store(true, std::memory_order_release);
    if (const HANDLE e = idle_event()) SetEvent(e);
}
#else
namespace {
// Never destroyed: a guest thread idling at exit waits on them (see gpu.cpp).
std::mutex& g_idle_lock = *new std::mutex;
std::condition_variable& g_idle_cv = *new std::condition_variable;
std::atomic<bool> g_idle_woken{false};  // written under g_idle_lock; read without it while yielding
// How early an OS sleep may end up late: within ~100 us.
constexpr auto kSleepSlack = std::chrono::microseconds(250);
}  // namespace
static void idle_sleep_for(uint64_t ns, bool on_time) {
    using clock = std::chrono::steady_clock;
    const auto end = clock::now() + std::chrono::nanoseconds(ns);
    {
        std::unique_lock l(g_idle_lock);
        const auto os_end = on_time ? end - kSleepSlack : end;
        if (clock::now() < os_end)
            g_idle_cv.wait_until(l, os_end, [] { return g_idle_woken.load(std::memory_order_relaxed); });
        if (g_idle_woken.exchange(false, std::memory_order_relaxed) || !on_time) return;
    }
    // The last stretch: yield until the deadline or a wake. A retrace posted
    // a millisecond late is a frame paced a millisecond late; this costs at
    // most kSleepSlack of a core per deadline.
    const Spin spin;
    while (clock::now() < end) {
        if (g_idle_woken.load(std::memory_order_relaxed)) {
            std::lock_guard l(g_idle_lock);
            g_idle_woken.store(false, std::memory_order_relaxed);
            return;
        }
        std::this_thread::yield();
    }
}
void wake_idle() {
    rt::g_poll_due.store(true, std::memory_order_relaxed);  // (a guest thread busy in a loop sees it at its next back edge)
    {
        std::lock_guard l(g_idle_lock);
        g_idle_woken.store(true, std::memory_order_relaxed);
    }
    g_idle_cv.notify_all();
}
#endif

namespace {
std::atomic<uint64_t> g_idle_ns{0};
}
void idle_sleep(uint64_t ns, bool on_time) {
    if (replay()) {  // no waiting: the clock jumps to the deadline (rounded up to a tick, so it's reached)
        g_replay_ticks.fetch_add((ns * 243 + 3999) / 4000, std::memory_order_relaxed);
        rt::g_poll_due.store(true, std::memory_order_relaxed);
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    idle_sleep_for(ns, on_time);
    g_idle_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                        std::memory_order_relaxed);
}
uint64_t idle_time_ns() { return g_idle_ns.load(std::memory_order_relaxed); }

// ---- the poll clock (start_poll_clock): its thread sets rt::g_poll_due for
// lifted loops when the next deadline comes. The guest's thread publishes the
// deadline wherever it works it out; the clock waits for it, woken early if a
// sooner one is published.
namespace {
std::atomic<uint64_t> g_poll_points{0}, g_clock_sets{0}, g_clock_turns{0};
std::atomic<uint64_t> g_due_at{UINT64_MAX};  // the next deadline, as the guest's thread last published it
std::atomic<uint64_t> g_published_at{0};     // when (time base)
std::atomic<uint64_t> g_clock_until{0};      // what the clock waits for
std::atomic<bool> g_clock_running{false};
#if defined(_WIN32)
HANDLE clock_event() {
    static const HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // auto-reset
    return e;
}
void wake_clock() {
    if (const HANDLE e = clock_event()) SetEvent(e);
}
#else
// Never destroyed: the clock thread is detached and may be waiting on them at
// exit, where glibc's pthread_cond_destroy would block (see gpu.cpp).
std::mutex& g_clock_lock = *new std::mutex;
std::condition_variable& g_clock_cv = *new std::condition_variable;
bool g_clock_woken = false;  // under g_clock_lock
void wake_clock() {
    {
        std::lock_guard l(g_clock_lock);
        g_clock_woken = true;
    }
    g_clock_cv.notify_one();
}
#endif
// PUNCHOUT_REPLAY: what the poll clock's thread does, from the clock's own
// readings: a safe point when the published deadline has come, and every 4 ms
// of guest time in case a timer was set without a word (as clock_main's kStale).
std::atomic<uint64_t> g_replay_stale{0};
void replay_due(uint64_t now) {
    if (now < g_due_at.load(std::memory_order_relaxed) && now < g_replay_stale.load(std::memory_order_relaxed)) return;
    g_replay_stale.store(now + kTimerHz / 250, std::memory_order_relaxed);
    rt::g_poll_due.store(true, std::memory_order_relaxed);
}
void publish_deadline(uint64_t t) {
    // Woken only for a deadline sooner than its wait. The clock stores its wait and then reads
    // the deadline again, this exchanges the deadline and then reads the wait (all four
    // sequentially consistent): one of the two sees the other's, so no sooner deadline is
    // missed. A wake made before the clock's wait starts stays set.
    const uint64_t was = g_due_at.exchange(t);
    // In replay, reading the clock itself checks the published deadline.
    g_published_at.store(time_base(), std::memory_order_relaxed);
    if (t < was && t < g_clock_until.load() && g_clock_running.load(std::memory_order_relaxed)) wake_clock();
}
}  // namespace

namespace {
std::atomic<uint64_t> g_register_change{UINT64_MAX};  // note_register_change's, until a poll_loop takes it
}
void note_register_change(uint64_t t) {
    if (t < g_register_change.load(std::memory_order_relaxed)) g_register_change.store(t, std::memory_order_relaxed);
}

void note_deadline(uint64_t t) {
    if (t < g_due_at.load(std::memory_order_relaxed)) publish_deadline(t);
}

uint64_t next_timer_deadline(bool& exact) {
    uint64_t t = UINT64_MAX, t_exact = UINT64_MAX;
    for (const auto& timer : g_timers) {
        const uint64_t d = timer.deadline();
        t = std::min(t, d);
        if (timer.exact) t_exact = std::min(t_exact, d);
    }
    // An inexact one just before an exact one is met on time too: a wake as late as the OS's
    // slack (up to a couple of milliseconds) would make the exact one late with it.
    exact = t_exact != UINT64_MAX && t_exact - t <= kTimerHz / 500;
    publish_deadline(t);
    return t;
}
uint64_t next_timer_deadline() {
    bool exact;
    return next_timer_deadline(exact);
}
bool has_pending_interrupts() { return !g_pending.empty(); }
void set_interrupts_enabled(bool on) { g_enabled = on; }
bool in_interrupt() { return g_in_interrupt; }

namespace {
void poll_timers() {
    for (const auto& timer : g_timers) timer.poll();
}

bool run_pending(Cpu& c) {
    poll_timers();
    bool ran = false;
    while (!g_pending.empty()) {
        auto work = std::move(g_pending.front());
        g_pending.pop_front();
        g_enabled = false;  // handlers run with interrupts off
        g_in_interrupt = true;
        work(c);
        g_in_interrupt = false;
        g_enabled = true;
        ran = true;
    }
    if (ran) next_timer_deadline();  // handlers set timers (the next audio DMA): published for the poll clock
    return ran;
}
}  // namespace

void deliver_interrupts(Cpu& c) {
    if (!g_enabled || g_in_interrupt) return;
    if (run_pending(c)) preempt(c);
}

// The timer sources publish when the next of them is due, and whatever comes from another thread
// sets g_poll_due (wake_idle). Before the one and without the other there is nothing to ask them,
// but for something set without a word: hence once in a quarter of a millisecond all the same.
// (Asking them reads the host's clock several times, which was a fifth of a sound thread's work.)
// A replay asks every time: there each reading of the clock moves it on.
namespace {
void (*g_between_polls)() = nullptr;
uint64_t g_sources_asked = 0;  // when deliver_restored last asked them (the guest's threads run one at a time)
}  // namespace
void set_between_polls(void (*work)()) { g_between_polls = work; }
void deliver_restored(Cpu& c) {
    if (!g_enabled || g_in_interrupt) return;
    if (replay() || rt::g_poll_due.load(std::memory_order_relaxed) || has_pending_interrupts()) return deliver_interrupts(c);
    const uint64_t now = time_base();
    if (now < g_due_at.load(std::memory_order_relaxed) && now - g_sources_asked < kTimerHz / 4000) {
        if (g_between_polls) g_between_polls();
        return;
    }
    g_sources_asked = now;
    if (run_pending(c)) preempt(c);
    else next_timer_deadline();  // (published anew: the next calls go by it)
}

void poll_loop(Cpu& c) {
    if (g_enabled && !g_in_interrupt) {
        if (run_pending(c)) {
            preempt(c);
            return;
        }
    } else {
        poll_timers();  // the hardware's state moves on; delivery waits
    }
    // Nothing came: wait for the next timed event, a millisecond at most, rather than spin.
    // Only a timer's own deadline needs meeting on time; the millisecond is a bound. Every
    // timer's, exact or not: a loop polling the hardware may be timing it (the SDK's AI
    // initialisation measures the sample counter's steps, and retries for seconds while
    // they come late).
    // PUNCHOUT_REPLAY: a microsecond at most, the clock stepping on rather than jumping: the AI's
    // initialisation times one step of the sample counter (31 us at 32 kHz) to within 3 us, and
    // a millisecond's jump made every measurement fail (it retried for good).
    const uint64_t now = time_base(), timer = next_timer_deadline(),
                   change = g_register_change.exchange(UINT64_MAX, std::memory_order_relaxed);
    // A register the loop reads changes within 100 us (note_register_change): round again at once,
    // as the console's loop would, rather than sleep (at least half a millisecond) past the change.
    // (FIT_REPLAY: the clock only moves by sleeping, so the sleep goes to the change instead.)
    if (!replay() && change <= now + kTimerHz / 10000) return;
    const uint64_t next = std::min({timer, change, now + (replay() ? kTimerHz / 1000000 : kTimerHz / 1000)});
    if (next > now) idle_sleep((next - now) * 4000 / 243, next == timer || next == change);
}

uint64_t poll_point_count() { return g_poll_points.load(std::memory_order_relaxed); }
uint64_t poll_clock_count() { return g_clock_sets.load(std::memory_order_relaxed); }
uint64_t poll_clock_turns() { return g_clock_turns.load(std::memory_order_relaxed); }

void poll_point(Cpu& c) {
    rt::g_poll_due.store(false, std::memory_order_relaxed);
    g_poll_points.fetch_add(1, std::memory_order_relaxed);
    if (g_enabled && !g_in_interrupt) deliver_interrupts(c);
    else poll_timers();
    next_timer_deadline();  // published: the clock's next wait
}

namespace {
// Wait until the time base reaches `until`, or wake_clock.
void clock_wait(uint64_t until) {
    const uint64_t now = time_base();
    if (until <= now) return;
    const int64_t ns = static_cast<int64_t>(std::min<uint64_t>(until - now, kTimerHz) * 4000 / 243);
#if defined(_WIN32)
    // A high-resolution waitable timer (as idle_sleep_for's): within half a
    // millisecond of the deadline, where a sleep ends on the 1 ms tick.
    thread_local IdleTimer timer;
    const HANDLE event = clock_event();
    LARGE_INTEGER due;
    due.QuadPart = -std::max<int64_t>(1, ns / 100);
    if (timer.h && event && SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) {
        const HANDLE both[2] = {event, timer.h};
        if (WaitForMultipleObjects(2, both, FALSE, INFINITE) != WAIT_FAILED) return;
    }
    // A normal event wait still notices a new deadline if the timer is unavailable.
    const auto milliseconds = static_cast<DWORD>((ns + 999999) / 1000000);
    if (event && WaitForSingleObject(event, milliseconds) != WAIT_FAILED) return;
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
#else
    std::unique_lock l(g_clock_lock);
    g_clock_cv.wait_for(l, std::chrono::nanoseconds(ns), [] { return g_clock_woken; });
    g_clock_woken = false;
#endif
}

void clock_main() {
    set_this_thread_priority(Priority::clock);  // late, it makes a deadline late
    rt::set_thread_role("the poll clock");
    constexpr uint64_t kRetry = kTimerHz / 1000, kStale = kTimerHz / 250;  // 1 ms, 4 ms
    const auto set = [] {
        rt::g_poll_due.store(true, std::memory_order_relaxed);
        g_clock_sets.fetch_add(1, std::memory_order_relaxed);
    };
    for (uint64_t flagged_stale = UINT64_MAX;;) {
        g_clock_turns.fetch_add(1, std::memory_order_relaxed);
        // The game parked (the menu open, the app in the background): its time stands still, so
        // a deadline already due stayed due and this woke every 4 ms, 250 times a second, for
        // nothing the whole pause. It waits for the pause to end instead (ask_pause wakes it).
        if (g_pause_asked.load(std::memory_order_relaxed) && game_parked()) {
#if defined(_WIN32)
            if (const HANDLE event = clock_event()) WaitForSingleObject(event, 250);
#else
            std::unique_lock l(g_clock_lock);
            g_clock_cv.wait_for(l, std::chrono::milliseconds(250), [] { return g_clock_woken; });
            g_clock_woken = false;
#endif
            continue;
        }
        const uint64_t now = time_base(), due = g_due_at.load(std::memory_order_relaxed);
        const uint64_t published = g_published_at.load(std::memory_order_relaxed);
        uint64_t until;
        if (now >= due) {
            // Due: the flag, and again a millisecond after the guest takes it
            // while it stays undelivered (the guest has interrupts off). Not
            // taken: the guest's thread is asleep or parked, and wakes itself.
            if (rt::g_poll_due.load(std::memory_order_relaxed)) {
                until = now + kStale;
            } else {
                set();
                until = now + kRetry;
            }
        } else if (now >= published + kStale && flagged_stale != published) {
            // Nothing published for 4 ms: a timer may have been set since
            // without a word (an audio DMA started by the game's own code).
            set();
            flagged_stale = published;
            until = due;
        } else {
            until = flagged_stale == published ? due : std::min(due, published + kStale);
        }
        g_clock_until.store(until);
        // A deadline published meanwhile that ends the wait sooner (publish_deadline). Against
        // `until`, not `due`: when already due the wait runs past it.
        if (const uint64_t d = g_due_at.load(); d != due && d < until) continue;
        clock_wait(until);
    }
}
}  // namespace

void start_poll_clock() {
    // PUNCHOUT_POLL=0: no safe points in loops, as before them; PUNCHOUT_POLL=ms:
    // the flag every millisecond, deadline or not (development: to measure against).
    const char* mode = std::getenv("PUNCHOUT_POLL");
    if ((mode && *mode == '0') || replay()) return;  // (PUNCHOUT_REPLAY: the clock's readings set the flag, replay_due)
    if (mode && std::strcmp(mode, "ms") == 0) {
        std::thread([] {
            rt::set_thread_role("the poll clock");
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                rt::g_poll_due.store(true, std::memory_order_relaxed);
                g_clock_sets.fetch_add(1, std::memory_order_relaxed);
            }
        }).detach();
        return;
    }
    g_clock_running.store(true, std::memory_order_relaxed);
    rt::needed_thread("the poll clock's thread", clock_main).detach();
}

bool deliver_interrupts_idle(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = true;
    const bool ran = run_pending(c);
    g_enabled = was;
    return ran;
}

void guest_callback(Cpu& c, uint32_t fn, uint32_t a0, uint32_t a1) {
    const Cpu saved = c;
    // A frame of its own below the interrupted code's, chained to it for backtraces.
    c.r[1] = (saved.r[1] - 0x100u) & ~15u;
    rt::poke32(c.r[1], saved.r[1]);
    c.r[3] = a0;
    c.r[4] = a1;
    c.lr = 0;
    rt::call(c, fn);
    c = saved;
}

namespace {
std::filesystem::path g_folder;
}
const std::filesystem::path& game_folder() { return g_folder; }
void set_game_folder(std::filesystem::path folder) { g_folder = std::move(folder); }

}  // namespace punchout
