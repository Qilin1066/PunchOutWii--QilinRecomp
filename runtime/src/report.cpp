// The crash handler (report.hpp): signals on POSIX, the unhandled-exception
// filter on Windows, and std::terminate. What it does isn't async-signal-safe
// (formatting, stdio), but the program is ending either way. A fault on the
// thread already reporting ends the program at once (the signal is blocked
// there while its handler runs, or begin_report sees it); one on another
// thread waits for the first report to end the program.
#include "qilin/rt/report.hpp"
#include "qilin/rt/writes_under_way.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <csignal>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace qilin::rt {

namespace {
// One report at a time. A second thread crashing while the first reports (a fault on the GPU
// thread as the guest's thread faults on the same bad data) mixed its lines into the first's, or,
// with the handler reset after one signal, ended the program halfway through the first. It waits
// now, for as long as a report takes at most, and the first ends the program. A crash inside the
// report on its own thread ends it at once: the report would only fail again.
std::atomic<bool> g_reporting{false};
thread_local bool tl_reporting = false;
#if defined(_WIN32)
std::atomic<bool> g_box_up{false};  // the crash's box is on the screen (stop_box)
#endif
void begin_report() {
    if (tl_reporting) {
        std::fputs("(crashed again while reporting a crash)\n", stderr);
        std::_Exit(70);
    }
    tl_reporting = true;
    if (g_reporting.exchange(true, std::memory_order_acq_rel)) {
        for (int i = 0; i < 100; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
#if defined(_WIN32)
        while (g_box_up) Sleep(1000);  // (the first one's box is on the screen: its OK ends the program)
#endif
        std::_Exit(70);  // (the first report never finished)
    }
}

// Memory the system refuses is asked for again for up to two seconds before `new` throws: a loaded
// PC often has some again within a moment (Windows refuses while it makes its page file larger, or
// until a compiler beside the game ends), and nearly nothing in the game can go on without.
// Once the two seconds have passed in vain, the next ten don't wait: whoever catches bad_alloc
// (a texture pack's picture, the settings menu) goes on without, and shouldn't stop the game each time.
// Nothing is logged here: the log needs memory of its own, and a lock its caller may hold.
constexpr int kMemoryTries = 40;
constexpr auto kMemoryPause = std::chrono::milliseconds(50);
std::atomic<int64_t> g_memory_refused{INT64_MIN};  // when the last wait ended in vain (steady clock, ms)
std::atomic<unsigned> g_memory_waits{0};
int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void wait_for_memory() {
    thread_local int tries = 0;
    thread_local int64_t last = 0;
    const int64_t now = steady_ms(), refused = g_memory_refused.load(std::memory_order_relaxed);
    if (refused != INT64_MIN && now - refused < 10'000) throw std::bad_alloc();
    if (now - last > 1000) tries = 0;  // (another request: this one's calls are 50 ms apart)
    if (++tries > kMemoryTries) {
        tries = 0;
        g_memory_refused.store(now, std::memory_order_relaxed);
        throw std::bad_alloc();
    }
    g_memory_waits.fetch_add(1, std::memory_order_relaxed);
    std::this_thread::sleep_for(kMemoryPause);
    last = steady_ms();
}
// What a crash for want of memory adds: how much the system has left, where that is known.
void describe_memory(char* text, size_t room) {
#if defined(_WIN32)
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    if (GlobalMemoryStatusEx(&m)) {
        std::snprintf(text, room, "; the PC refused memory with %llu MB left of %llu, the page file's among them (asked again %u times)",
                      static_cast<unsigned long long>(m.ullAvailPageFile >> 20), static_cast<unsigned long long>(m.ullTotalPageFile >> 20),
                      g_memory_waits.load(std::memory_order_relaxed));
        return;
    }
#endif
    std::snprintf(text, room, "; the system refused memory (asked again %u times)", g_memory_waits.load(std::memory_order_relaxed));
}

// Where a fault's address points, after the address: the guest's own address when it lies in the
// guest's 4 GB (a guest pointer gone wrong; below MEM1, a null or wild one), or nothing.
void guest_place(const void* address, char* out, size_t n) {
    uint32_t guest = 0;
    out[0] = 0;
    if (!address || !guest_address_of(address, guest)) return;
    const bool ram = (guest >= 0x80000000u && guest < 0x81800000u) || (guest >= 0x90000000u && guest < 0x94000000u);
    std::snprintf(out, n, ", the guest's address %08X%s", guest,
                  ram                         ? ""
                  : guest < 0x80000000u       ? ": nothing is there (a null or stray guest pointer)"
                  : guest >= 0xCC000000u && guest < 0xCD010000u ? ": a hardware register, reached without the hooks"
                                              : ": nothing is there");
}

// The guest function a crash in lifted code was in: ", in the lifted code of guest function
// 8012ABC0 (judged by the nearest lifted entry below)", else nothing. The guest's registers in the
// report are as that function last wrote them back, so the function itself is the better clue.
void lifted_place(const void* code, char* out, size_t n) {
    out[0] = 0;
    if (const uint32_t f = lifted_function_near(code))
        std::snprintf(out, n, ", in the lifted code of guest function %08X (judged by the nearest lifted entry below)", f);
}

#if defined(_WIN32)
// The player told at once: started from Explorer, a shortcut or the Play .bat files, a crashed game
// just vanished, its console with it. Not when somebody reads what the program says (the launcher, a
// test: stderr is a file or a pipe; a terminal with another program on it), nor before set_crash_box.
// (Simpsons Road Rage's.)
std::atomic<const char*> g_box_title{nullptr};
bool stderr_seen() {
    const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return false;
    DWORD mode = 0;
    if (!GetConsoleMode(out, &mode)) return true;  // a file, a pipe, or thrown away on purpose
    DWORD processes[2] = {};
    return GetConsoleProcessList(processes, 2) > 1;
}
DWORD WINAPI stop_box(void* why) {
    g_box_up = true;
    wchar_t wide[1200] = L"", title[128] = L"";
    MultiByteToWideChar(CP_UTF8, 0, static_cast<const char*>(why), -1, wide, 1200);
    MultiByteToWideChar(CP_UTF8, 0, g_box_title.load(), -1, title, 128);
    // Not owned by the game's window, whose thread may be the one stopping or be waiting for it;
    // above it, as it may fill the screen.
    MessageBoxW(nullptr, wide, title, MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
    return 0;
}
#endif
// Every crash's end: the report, the box where it is wanted, exit code 70.
[[noreturn]] void end_crashed(const char* what) {
    report_crash(what);
    settle_writes();  // (a save or the settings another thread is writing: two seconds at most)
#if defined(_WIN32)
    if (g_box_title.load() && !stderr_seen()) {
        static char text[1200];
        const char* log = log_path();
        std::snprintf(text, sizeof text, "The game has crashed: %s.%s%s\n\n%s", what, log ? "\n\nThe log has more: " : "", log ? log : "", build() ? build() : "");
        // On a thread of its own: a box on the window's thread would run the window's messages, and
        // with them what has just failed. (A thread can't start while the one that failed holds the
        // system's loader lock: then there's no box, and the game ends without it.)
        if (const HANDLE box = CreateThread(nullptr, 0, stop_box, text, 0, nullptr)) {
            if (WaitForSingleObject(box, 5000) == WAIT_TIMEOUT && g_box_up) WaitForSingleObject(box, INFINITE);
            CloseHandle(box);
        }
    }
#endif
    std::_Exit(70);
}

[[noreturn]] void on_terminate() {
    begin_report();
    const char* what = "an error nothing caught (std::terminate)";
    std::string text;
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::bad_alloc& x) {
            char memory[200];
            describe_memory(memory, sizeof memory);
            static char refused[320];  // (no string: that would ask for memory)
            std::snprintf(refused, sizeof refused, "an exception nothing caught: %s%s", x.what(), memory);
            what = refused;
        } catch (const std::exception& x) {
            text = std::string("an exception nothing caught: ") + x.what();
            what = text.c_str();
        } catch (...) {
            what = "an exception nothing caught";
        }
    }
    end_crashed(what);
}

#if defined(_WIN32)
// A code address as module+offset ("game.exe+0x1A2B3C"): the modules load at a different base each
// run (ASLR), so the bare address said nothing a map file or debugger could look up.
void host_place(const void* address, char* out, size_t n) {
    HMODULE module = nullptr;
    char path[MAX_PATH];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(address), &module) &&
        module && GetModuleFileNameA(module, path, sizeof path) > 0) {
        const char* name = path;
        for (const char* p = path; *p; ++p)
            if (*p == '\\' || *p == '/') name = p + 1;
        std::snprintf(out, n, "%s+0x%llX (%p)", name,
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module)), address);
    } else {
        std::snprintf(out, n, "%p", address);
    }
}

// An MSVC C++ exception nothing caught (code E06D7363): this filter takes the place of the runtime
// library's, which would have called std::terminate, so it was reported as a bare code. Its record
// holds a magic number, the object thrown, its ThrowInfo and (64-bit) the module the ThrowInfo's
// offsets count from: the type's decorated name, and the message when it derives from
// std::exception without a virtual base.
bool cxx_exception(const EXCEPTION_RECORD& r, char* out, size_t n) {
    if (r.ExceptionCode != 0xE06D7363u || r.NumberParameters < 4) return false;
    const ULONG_PTR magic = r.ExceptionInformation[0];
    if (magic != 0x19930520u && magic != 0x19930521u && magic != 0x19930522u) return false;
    const auto* object = reinterpret_cast<const char*>(r.ExceptionInformation[1]);
    const auto* info = reinterpret_cast<const int*>(r.ExceptionInformation[2]);
    const auto* image = reinterpret_cast<const char*>(r.ExceptionInformation[3]);
    if (!info || !image) return false;
    const auto* types = reinterpret_cast<const int*>(image + info[3]);  // ThrowInfo: attributes, unwind, forward, types
    const char* name = nullptr;
    const char* message = nullptr;
    for (int i = 0; i < types[0] && i < 64; ++i) {
        // CatchableType: properties, type, this-displacement (member, virtual base, its offset), size, copy.
        const auto* type = reinterpret_cast<const int*>(image + types[1 + i]);
        const char* decorated = image + type[1] + 2 * sizeof(void*);  // TypeDescriptor: vtable, spare, name
        if (!name) name = decorated;
        if (object && type[3] == -1 && std::strcmp(decorated, ".?AVexception@std@@") == 0)
            message = reinterpret_cast<const std::exception*>(object + type[2])->what();
    }
    if (!name) return false;
    char memory[200] = "";
    if (std::strstr(name, "bad_alloc")) describe_memory(memory, sizeof memory);
    std::snprintf(out, n, "an exception nothing caught (%s)%s%s%s", name, message ? ": " : "", message ? message : "", memory);
    return true;
}

LONG WINAPI on_exception(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
#if defined(__MINGW32__)
    // MinGW's C++ exception ("CCG "), raised so that it may be gone on from: then its library finds
    // that nothing catches it and calls std::terminate, and on_terminate can say what it is.
    constexpr DWORD kGnuException = 0x20474343;
    if (r.ExceptionCode == kGnuException && !(r.ExceptionFlags & EXCEPTION_NONCONTINUABLE)) return EXCEPTION_CONTINUE_EXECUTION;
#endif
    begin_report();
    const char* kind;
    switch (r.ExceptionCode) {
        case EXCEPTION_ACCESS_VIOLATION: kind = "an access violation"; break;
        case EXCEPTION_STACK_OVERFLOW: kind = "a stack overflow"; break;
        case EXCEPTION_ILLEGAL_INSTRUCTION: kind = "an illegal instruction (a CPU without an instruction set this build uses?)"; break;
        case EXCEPTION_PRIV_INSTRUCTION: kind = "a privileged instruction"; break;
        case EXCEPTION_INT_DIVIDE_BY_ZERO: kind = "an integer division by zero"; break;
        case EXCEPTION_INT_OVERFLOW: kind = "an integer overflow"; break;
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: kind = "a floating-point division by zero"; break;
        case EXCEPTION_FLT_INVALID_OPERATION: kind = "an invalid floating-point operation"; break;
        case EXCEPTION_FLT_OVERFLOW: kind = "a floating-point overflow"; break;
        case EXCEPTION_FLT_UNDERFLOW: kind = "a floating-point underflow"; break;
        case EXCEPTION_FLT_DENORMAL_OPERAND: case EXCEPTION_FLT_INEXACT_RESULT: case EXCEPTION_FLT_STACK_CHECK:
            kind = "a floating-point exception";
            break;
        case EXCEPTION_DATATYPE_MISALIGNMENT: kind = "a misaligned access"; break;
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: kind = "an array bounds check"; break;
        case EXCEPTION_GUARD_PAGE: kind = "a guard page touched"; break;
        case EXCEPTION_IN_PAGE_ERROR: kind = "a page that couldn't be read in (the program's file on a drive that went away?)"; break;
        case EXCEPTION_NONCONTINUABLE_EXCEPTION: case EXCEPTION_INVALID_DISPOSITION: kind = "an exception handler gone wrong"; break;
        default: kind = "an exception"; break;
    }
    char where[384], what[640], lifted[128];
    host_place(r.ExceptionAddress, where, sizeof where);
    lifted_place(r.ExceptionAddress, lifted, sizeof lifted);
    std::strncat(where, lifted, sizeof where - std::strlen(where) - 1);
    if (cxx_exception(r, what, sizeof what)) {
        // (the address is the runtime library's RaiseException, where every throw ends)
    } else if ((r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && r.NumberParameters >= 2) {
        const void* address = reinterpret_cast<const void*>(r.ExceptionInformation[1]);
        const ULONG_PTR access = r.ExceptionInformation[0];
        char guest[128];
        guest_place(address, guest, sizeof guest);
        std::snprintf(what, sizeof what, "%s (%s address %p%s) at %s", kind, access == 1 ? "writing" : access == 8 ? "executing" : "reading", address,
                      guest, where);
    } else {
        std::snprintf(what, sizeof what, "%s (code %08lX) at %s", kind, static_cast<unsigned long>(r.ExceptionCode), where);
    }
    end_crashed(what);
}

void __cdecl on_abort_signal(int) {
    begin_report();
    end_crashed("an abort (std::abort: a check in the program or a library failed)");
}
void __cdecl on_invalid_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    begin_report();
    end_crashed("an invalid argument to the C library (a closed or null file, a null format, a size past a buffer)");
}
void __cdecl on_purecall() {
    begin_report();
    end_crashed("a pure virtual function called (an object used while it was being made or destroyed)");
}
#else
// What si_code adds to the signal: for a fault on memory, whether nothing was mapped there or the
// mapping refused the access, which tell a stray pointer from a write to read-only data.
const char* signal_detail(int sig, int code) {
    switch (sig) {
        case SIGSEGV:
            return code == SEGV_MAPERR ? "nothing mapped there" : code == SEGV_ACCERR ? "the mapping refuses that access" : nullptr;
        case SIGBUS:
            return code == BUS_ADRALN   ? "a misaligned address"
                   : code == BUS_ADRERR ? "no such physical address"
                   : code == BUS_OBJERR ? "the object behind the mapping failed (a mapped file cut short?)"
                                        : nullptr;
        case SIGILL:
            return code == ILL_ILLOPC || code == ILL_ILLOPN ? "an instruction this CPU hasn't got (a build for a newer CPU?)"
                   : code == ILL_PRVOPC                    ? "a privileged instruction"
                                                           : nullptr;
        case SIGFPE:
            return code == FPE_INTDIV   ? "an integer division by zero"
                   : code == FPE_INTOVF ? "an integer overflow"
                   : code == FPE_FLTDIV ? "a floating-point division by zero"
                   : code == FPE_FLTINV ? "an invalid floating-point operation"
                                        : nullptr;
        default: return nullptr;
    }
}
// The instruction that faulted, from the signal's context where this platform's layout is known
// (Linux and Android on x86-64, ARM64 and 32-bit ARM, macOS on x86-64 and ARM64), else nullptr.
// (macOS on ARM64, every Mac sold since 2020, gave none: its reports named no address and no
// lifted function.)
const void* fault_pc(const void* context) {
    if (!context) return nullptr;
    const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__linux__) && defined(__x86_64__)
    return reinterpret_cast<const void*>(uc->uc_mcontext.gregs[REG_RIP]);
#elif defined(__linux__) && defined(__aarch64__)
    return reinterpret_cast<const void*>(uc->uc_mcontext.pc);
#elif defined(__linux__) && defined(__arm__)
    return reinterpret_cast<const void*>(uc->uc_mcontext.arm_pc);
#elif defined(__APPLE__) && defined(__x86_64__)
    return reinterpret_cast<const void*>(uc->uc_mcontext->__ss.__rip);
#elif defined(__APPLE__) && defined(__aarch64__)
#if defined(__darwin_arm_thread_state64_get_pc)
    return reinterpret_cast<const void*>(__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss));
#else
    return reinterpret_cast<const void*>(uc->uc_mcontext->__ss.__pc);
#endif
#else
    (void)uc;
    return nullptr;
#endif
}
void on_signal(int sig, siginfo_t* info, void* context) {
    begin_report();
    const char* kind = sig == SIGSEGV ? "a segmentation fault"
                       : sig == SIGBUS ? "a bus error"
                       : sig == SIGILL ? "an illegal instruction"
                       : sig == SIGFPE ? "an arithmetic fault"
                       : sig == SIGTRAP ? "a trap instruction (a check compiled into the program failed)"
                                       : "an abort";
    const char* detail = info && sig != SIGABRT && sig != SIGTRAP ? signal_detail(sig, info->si_code) : nullptr;
    char guest[128] = "";
    if (info && (sig == SIGSEGV || sig == SIGBUS)) guest_place(info->si_addr, guest, sizeof guest);
    const void* pc = sig == SIGABRT ? nullptr : fault_pc(context);
    char lifted[128];
    lifted_place(pc, lifted, sizeof lifted);
    char what[512];
    std::snprintf(what, sizeof what, "%s (%s%saddress %p%s) at %p%s", kind, detail ? detail : "", detail ? ", " : "", info ? info->si_addr : nullptr,
                  guest, pc, lifted);
    end_crashed(what);
}
#endif
}  // namespace

void install_crash_handler() {
    std::set_terminate(on_terminate);
#if defined(_WIN32)
    SetUnhandledExceptionFilter(on_exception);
#else
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    // Not reset after the first: another thread crashing meanwhile must reach begin_report and wait,
    // not end the program halfway through the first report. (The same signal again on the
    // reporting thread is blocked there, which ends the program.)
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;  // (on prepare_crash_stack's stack where the thread has one)
    sigemptyset(&sa.sa_mask);
    // SIGTRAP too: on ARM64 a trap the compiler or a library puts in (__builtin_trap, a hardened
    // library's bounds check) is a brk instruction, which raises it (x86-64's ud2 is SIGILL), and it
    // ended the program with no report.
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP}) sigaction(sig, &sa, nullptr);
#if !(defined(__APPLE__) && TARGET_OS_IPHONE)  // (the app's own start sees to it: ios.cpp)
    // The terminal or launcher the game writes to closed: a line that can't be written isn't a
    // reason to end, perhaps in the middle of a save. (Rhythm Heaven Fever's.)
    std::signal(SIGPIPE, SIG_IGN);
#endif
#endif
#if defined(_WIN32)
    // What Microsoft's C library does past the exception filter, each of which ended the program
    // with no report: std::abort (a library's failed check) shows its own box or none and exits with
    // code 3; an invalid argument to it (a closed file, a null format) and a pure virtual call end
    // the program at once (a fast fail, which no exception filter sees).
    (void)_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    (void)std::signal(SIGABRT, on_abort_signal);
    (void)_set_invalid_parameter_handler(on_invalid_parameter);
    (void)_set_purecall_handler(on_purecall);
#endif
    prepare_crash_stack();
    std::set_new_handler(wait_for_memory);
}

void set_crash_box(const char* title) {
#if defined(_WIN32)
    g_box_title.store(title);
#else
    (void)title;
#endif
}

void prepare_crash_stack() {
    // Microsoft's runtime keeps the terminate handler per thread (the standard's is the
    // program's): each thread that asks gets it (found by Rhythm Heaven Fever's exception test).
    std::set_terminate(on_terminate);
#if defined(_WIN32)
    // What is left for the handler once the stack has overflowed: without it, a
    // report of the overflow would overflow again and end the program silently.
    ULONG reserve = 64u << 10;
    SetThreadStackGuarantee(&reserve);
#else
    struct AltStack {
        stack_t s{};
        AltStack() {
            s.ss_size = 64u << 10;
            s.ss_sp = std::malloc(s.ss_size);
            if (s.ss_sp && sigaltstack(&s, nullptr) != 0) std::free(s.ss_sp), s.ss_sp = nullptr;
        }
        ~AltStack() {  // the thread ends: the stack goes with it
            if (!s.ss_sp) return;
            stack_t off{};
            off.ss_flags = SS_DISABLE;
            sigaltstack(&off, nullptr);
            std::free(s.ss_sp);
        }
    };
    thread_local AltStack stack;
    (void)stack;
#endif
}

// (Compiled into each platform's kit, and once for each architecture of the macOS one: the
// player's own build of the game says what it runs on.)
const char* platform() {
#if defined(_WIN32)
#define QILIN_PLATFORM_OS "Windows"
#elif defined(__ANDROID__)
#define QILIN_PLATFORM_OS "Android"
#elif defined(__APPLE__) && TARGET_OS_IPHONE
#define QILIN_PLATFORM_OS "iOS"
#elif defined(__APPLE__)
#define QILIN_PLATFORM_OS "macOS"
#else
#define QILIN_PLATFORM_OS "Linux"
#endif
#if defined(__x86_64__) || defined(_M_X64)
#define QILIN_PLATFORM_ARCH "x86-64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define QILIN_PLATFORM_ARCH "ARM64"
#else
#define QILIN_PLATFORM_ARCH "(another CPU)"
#endif
    return QILIN_PLATFORM_OS " " QILIN_PLATFORM_ARCH;
#undef QILIN_PLATFORM_OS
#undef QILIN_PLATFORM_ARCH
}

}  // namespace qilin::rt
