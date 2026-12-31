// The guest machine: memory, dispatcher, replacement registry, fatal errors.
// Runtime code: no std::format (macOS 10.15, see CMakeLists.txt).
#include "qilin/rt/system.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/writes_under_way.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "qilin/rt/memory.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qilin::rt {
namespace {

std::atomic<std::FILE*> g_log_file{nullptr};
thread_local Cpu* tl_cpu = nullptr;
thread_local const char* tl_role = nullptr;  // set_thread_role
std::string g_log_path;
std::atomic<const char*> g_build{nullptr};  // set_build: g_build_text, once written
char g_build_text[256];
// The log file stops taking ordinary lines at 64 MiB (said there once), so that a message repeated
// without end can't fill the disk; a fatal error or a crash is still written (tl_last_words).
constexpr uint64_t kLogMost = uint64_t{64} << 20;
std::atomic<uint64_t> g_log_bytes{0};
thread_local bool tl_last_words = false;

// The log's two outlets, each written by a thread of its own (Sink). A line was written and flushed
// to stderr and to the log file by the thread that said it: the main thread's five-second report
// (a dozen lines), the GPU thread's and the game's own lines all waited for the console, which is
// slow to take text (the Play .bat files' window), and stopped dead while a selection was being
// made in it (Windows' QuickEdit holds every write until it ends): the drawing, and so the game,
// stood still until the player pressed a key there. Now a line is queued and the caller goes on.
// A console that stops taking text drops lines past 1 MiB queued (the log file has them, and the
// console is told how many); a log file falling 8 MiB behind holds the callers back, so the file
// stays whole. A fatal error's and a crash's last words wait for what was queued (a second for
// each outlet at most), then are written straight out; flush_log waits likewise before an exit.
class Sink {
public:
    Sink(bool is_file, size_t most) : file_(is_file), most_(most) {}

    void put(const char* text, size_t length) {
        std::unique_lock l(lock_);
        if (!started_ && !refused_) {
            try {
                std::thread([this] { loop(); }).detach();
                started_ = true;
            } catch (const std::exception&) {
                refused_ = true;  // no thread to be had: each line written by the thread that says it
            }
        }
        if (refused_) {
            if (std::FILE* f = stream()) std::fputs(text, f), std::fflush(f);
            return;
        }
        if (pending_.size() + length > most_) {
            if (!file_) {
                ++dropped_;
                return;
            }
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);  // (a disk that stopped: on, unqueued)
            room_.wait_until(l, until, [&] { return pending_.size() + length <= most_; });
        }
        pending_.append(text, length);
        ++queued_;
        l.unlock();
        work_.notify_one();
    }
    // Wait until what was queued before this call is written, up to `most`. Never blocks on the
    // lock for long (a crash's handler may run while a thread holds it): tried, then given up.
    void drain(std::chrono::milliseconds most) {
        const auto until = std::chrono::steady_clock::now() + most;
        uint64_t target = 0;
        for (;;) {
            if (std::unique_lock l(lock_, std::try_to_lock); l.owns_lock()) {
                target = queued_;
                break;
            }
            if (std::chrono::steady_clock::now() >= until) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        while (written_.load(std::memory_order_acquire) < target && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

private:
    std::FILE* stream() const { return file_ ? g_log_file.load(std::memory_order_acquire) : stderr; }
    void loop() {
        std::string out;
        for (;;) {
            uint64_t upto = 0;
            size_t dropped = 0;
            {
                std::unique_lock l(lock_);
                work_.wait(l, [&] { return !pending_.empty() || dropped_ != 0; });
                out.swap(pending_);
                pending_.clear();
                upto = queued_;
                dropped = std::exchange(dropped_, size_t{0});
            }
            room_.notify_all();
            if (std::FILE* f = stream()) {
                std::fputs(out.c_str(), f);
                if (dropped) std::fprintf(f, "(%zu lines not shown here while this window wasn't taking text: they are in the log file)\n", dropped);
                std::fflush(f);
            }
            out.clear();
            written_.store(upto, std::memory_order_release);
        }
    }
    const bool file_;
    const size_t most_;
    std::mutex lock_;
    std::condition_variable work_, room_;
    std::string pending_;
    uint64_t queued_ = 0;  // lines queued in all (under lock_)
    size_t dropped_ = 0;   // lines the console was too far behind for (under lock_)
    bool started_ = false, refused_ = false;
    std::atomic<uint64_t> written_{0};  // queued_ as of the last write
};
// Never destroyed: their threads are detached and may be writing at exit.
Sink& g_console = *new Sink(false, size_t{1} << 20);
Sink& g_file_sink = *new Sink(true, size_t{8} << 20);
// Ordinary lines queued from the threads that say them, or written at once
// (QILIN_LOG_DIRECT=1, and a fatal error's or crash's last words).
const bool g_log_direct = [] {
    const char* e = std::getenv("QILIN_LOG_DIRECT");
    return e && *e && *e != '0';
}();

// One line (or more) to stderr and the log file.
void vemit(const char* format, va_list args) {
    char small[1024];
    va_list again;
    va_copy(again, args);
    const int n = std::vsnprintf(small, sizeof small, format, args);
    std::string big;
    const char* text = small;
    if (n >= static_cast<int>(sizeof small)) {
        big.resize(static_cast<size_t>(n) + 1);
        std::vsnprintf(big.data(), big.size(), format, again);
        text = big.c_str();
    }
    va_end(again);
    if (n < 0) text = format;
    const size_t length = std::strlen(text);
    const bool now = tl_last_words || g_log_direct;
    if (tl_last_words) {  // (what was queued first, so the report comes after it)
        g_console.drain(std::chrono::milliseconds(1000));
        g_file_sink.drain(std::chrono::milliseconds(1000));
    }
    if (!now) {  // (a program that returns from main or calls exit writes what is queued first)
        static const bool at_exit = [] { return std::atexit([] { flush_log(); }) == 0; }();
        (void)at_exit;
    }
    if (now) std::fputs(text, stderr);
    else g_console.put(text, length);
    if (std::FILE* f = g_log_file.load(std::memory_order_acquire)) {
        const uint64_t before = g_log_bytes.fetch_add(length, std::memory_order_relaxed);
        const char* line = before + length <= kLogMost || tl_last_words ? text
                           : before <= kLogMost ? "(the log has reached 64 MiB: what follows is only on stderr, but for a fatal error or a crash)\n"
                                                : nullptr;
        if (line && now) std::fputs(line, f);
        else if (line) g_file_sink.put(line, std::strlen(line));
    }
}
void emit(const char* format, ...) QILIN_PRINTF(1, 2);
void emit(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vemit(format, args);
    va_end(args);
}
void flush_all() {
    if (!tl_last_words && !g_log_direct) return;  // (queued lines: their threads flush them)
    std::fflush(stderr);
    if (std::FILE* f = g_log_file.load(std::memory_order_acquire)) std::fflush(f);
}

constexpr uint32_t kMem1 = 0x80000000u, kMem1Size = 24u << 20;
constexpr uint32_t kMem2 = 0x90000000u, kMem2Size = 64u << 20;
constexpr uint32_t kLockedCache = 0xE0000000u, kLockedCacheSize = 16u << 10;
static_assert(kMem1Size == 0x01800000u && kMem2Size == 0x04000000u && kLockedCache == 0xE0000000u && kLockedCacheSize == 0x4000u,
              "cpu.hpp's plain_memory has the RAM sizes too, and its fast path takes the locked cache as plain memory");

struct Registered {
    uint32_t address;
    const char* name;
    Replacement fn;
};

struct State {
    GuestMemory memory;
    Program program;
    std::vector<Registered> registered;  // sorted by address
    bool trace = false;  // PUNCHOUT_TRACE=1: log every call into a replacement
    MmioRead mmio_read = nullptr;
    MmioWrite mmio_write = nullptr;
};
State* g = nullptr;
const FunctionEntry* g_function_table = nullptr;  // g->program.functions' data (call's cached hits: one load fewer)

void vreport(Cpu* c, const char* format, va_list args);

// The uncached mirrors of MEM1 and MEM2 are the same memory, and the locked
// cache is 16 KB of memory of its own; hardware registers go to the MMIO
// handlers; anything else stops the runtime.
uint8_t* slow_ptr(Cpu& c, uint32_t a, unsigned size) {
    const uint64_t end = uint64_t{a} + size;
    if ((a >= 0xC0000000u && end <= 0xC0000000u + kMem1Size) ||
        (a >= 0xD0000000u && end <= 0xD0000000u + kMem2Size))
        return c.mem + (a - 0x40000000u);
    if (a >= kLockedCache && end <= kLockedCache + kLockedCacheSize) return c.mem + a;
    return nullptr;
}
bool is_hardware(uint32_t a) { return a >= 0xCC000000u && a < 0xCD010000u; }
// The picture being drawn, which the CPU reads and writes a pixel at a time (GXPeekARGB, GXPokeARGB
// at 0xC8000000; GXPeekZ, GXPokeZ at 0xC8400000).
bool is_efb(uint32_t a) { return a - 0xC8000000u < 0x00800000u; }
uint32_t on_read(Cpu& c, uint32_t a, unsigned size) {
    if (const uint8_t* p = slow_ptr(c, a, size))
        return size == 1 ? p[0] : size == 2 ? uint32_t{p[0]} << 8 | p[1] : uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3];
    if ((is_hardware(a) || is_efb(a)) && g->mmio_read) return g->mmio_read(c, a, size);
    fatal(&c, "load of %u bytes from %08X: nothing is there", size, a);
}
void on_write(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    if (uint8_t* p = slow_ptr(c, a, size)) {
        for (unsigned i = 0; i < size; ++i) p[i] = static_cast<uint8_t>(v >> (8 * (size - 1 - i)));
        return;
    }
    if ((is_hardware(a) || is_efb(a)) && g->mmio_write) return g->mmio_write(c, a, v, size);
    fatal(&c, "store of %u bytes (%08X) to %08X: nothing is there", size, v, a);
}
void on_call(Cpu& c, uint32_t target) { call(c, target); }
void on_trap(Cpu& c, uint32_t pc, const char* why) { fatal(&c, "guest trap at %08X: %s", pc, why); }
// Calls into replaced functions (the SDK's, thousands a frame) go through a direct-mapped cache
// of the registrations in front of the binary search, as indirect calls do (call): an entry is
// the address and the registration's index plus one, in one word; the index is into
// g_replacement_fns, the registrations' functions alone (a few kilobytes, kept warm).
// provide() empties it.
std::atomic<uint64_t> g_replaced_cache[1024];
std::vector<Replacement> g_replacement_fns;  // g->registered's functions, in its order
void on_replaced(Cpu& c, uint32_t f) {
    std::atomic<uint64_t>& slot = g_replaced_cache[(f >> 2) & 1023];
    const uint64_t cached = slot.load(std::memory_order_relaxed);
    if (uint32_t(cached >> 32) == f && uint32_t(cached) != 0) [[likely]] return g_replacement_fns[uint32_t(cached) - 1](c);
    const auto it = std::lower_bound(g->registered.begin(), g->registered.end(), f,
                                     [](const Registered& r, uint32_t a) { return r.address < a; });
    if (it != g->registered.end() && it->address == f) [[likely]] {
        if (g->trace) [[unlikely]]
            emit("trace: %s (r3=%08X r4=%08X) from %08X\n", it->name, c.r[3], c.r[4], c.lr);
        else  // (traced calls stay off the cache: each is logged)
            slot.store(uint64_t{f} << 32 | uint32_t(it - g->registered.begin() + 1), std::memory_order_relaxed);
        it->fn(c);
        return;
    }
    const auto& rep = g->program.replaced;
    const auto e = std::lower_bound(rep.begin(), rep.end(), f, [](const ReplacedEntry& r, uint32_t a) { return r.address < a; });
    if (e != rep.end() && e->address == f && e->dropped)
        fatal(&c, "dropped code was called: %08X (%s), called from %08X", f, e->library, c.lr);
    fatal(&c, "no replacement yet for %08X (%s), called from %08X", f,
          e != rep.end() && e->address == f ? e->library : "?", c.lr);
}

IdleHook g_idle = nullptr;
void on_idle(Cpu& c) {
    if (g_idle) g_idle(c);
}

IdleHook g_poll = nullptr;
void on_poll(Cpu& c) {
    if (g_poll) g_poll(c);
    else g_poll_due.store(false, std::memory_order_relaxed);
}

// The time base lifted code reads (mftb, the decrementer): the game's own clock when the runtime
// gives one (set_time_base: the clock OSGetTime reads, so the two agree), else 60.75 MHz from
// the host's steady clock.
std::atomic<uint64_t (*)()> g_time_base{nullptr};
const auto g_time_base_start = std::chrono::steady_clock::now();
uint64_t on_time_base() {
    if (const auto source = g_time_base.load(std::memory_order_acquire)) return source();
    const auto ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_time_base_start).count());
    return ns / 4000u * 243u + ns % 4000u * 243u / 4000u;  // (without ns * 243 overflowing)
}

const CpuHooks kHooks{on_read, on_write, on_call, on_trap, on_replaced, on_idle, on_poll, on_time_base};

bool in_ram(uint32_t a, uint32_t n) {
    return (a >= kMem1 && a - kMem1 + n <= kMem1Size) || (a >= kMem2 && a - kMem2 + n <= kMem2Size);
}

// The guest's call stack from its back chain: each frame's first word points
// to the caller's frame, whose second word holds the saved LR.
void backtrace(const Cpu& c) {
    emit("  r1=%08X lr=%08X (in %08X) r3=%08X r4=%08X r5=%08X\n", c.r[1], c.lr,
                 function_containing(c.lr), c.r[3], c.r[4], c.r[5]);
    uint32_t sp = c.r[1];
    for (int depth = 0; depth < 48 && in_ram(sp, 8); ++depth) {
        const uint32_t back = peek32(sp);
        if (back == 0xFFFFFFFFu || back == 0 || !in_ram(back, 8) || back <= sp) break;
        const uint32_t lr = peek32(back + 4);
        emit("  #%-2d %08X (in %08X)\n", depth, lr, function_containing(lr));
        sp = back;
    }
}

void vreport(Cpu* c, const char* format, va_list args) {
    std::string line = "punchout: ";
    line += format;
    line += '\n';
    vemit(line.c_str(), args);
    if (c) backtrace(*c);
    flush_all();
}

}  // namespace

void init(const Program& program) {
    if (g) fatal(nullptr, "init called twice");
    g = new State;
    g->program = program;
    g_function_table = g->program.functions.data();
    const char* t = std::getenv("PUNCHOUT_TRACE");
    g->trace = t && *t && *t != '0';
    if (!g->memory.reserve()) fatal(nullptr, "cannot reserve 4 GB of address space for the guest");
    if (!g->memory.commit(kMem1, kMem1Size) || !g->memory.commit(kMem2, kMem2Size) ||
        !g->memory.commit(kLockedCache, kLockedCacheSize))
        fatal(nullptr, "cannot commit the guest's MEM1, MEM2 and locked cache");
    for (size_t i = 1; i < program.functions.size(); ++i)
        if (program.functions[i - 1].address >= program.functions[i].address) fatal(nullptr, "function table isn't sorted");
}

void provide(std::span<const Provided> replacements) {
    const auto& rep = g->program.replaced;
    for (const Provided& p : replacements) {
        const auto e = std::lower_bound(rep.begin(), rep.end(), p.address,
                                        [](const ReplacedEntry& r, uint32_t a) { return r.address < a; });
        if (e == rep.end() || e->address != p.address)
            fatal(nullptr, "replacement %s at %08X: the plan lifts that function, or it isn't one", p.name, p.address);
        if (e->dropped) fatal(nullptr, "replacement %s at %08X: the plan drops that function", p.name, p.address);
        g->registered.push_back({p.address, p.name, p.fn});
    }
    std::sort(g->registered.begin(), g->registered.end(), [](const Registered& a, const Registered& b) { return a.address < b.address; });
    g_replacement_fns.clear();
    for (const Registered& r : g->registered) g_replacement_fns.push_back(r.fn);
    for (auto& slot : g_replaced_cache) slot.store(0, std::memory_order_relaxed);  // (indices into the list sorted again)
    for (size_t i = 1; i < g->registered.size(); ++i)
        if (g->registered[i - 1].address == g->registered[i].address)
            fatal(nullptr, "%08X is replaced twice (%s, %s)", g->registered[i].address, g->registered[i - 1].name, g->registered[i].name);
}

void set_idle(IdleHook hook) { g_idle = hook; }
void set_time_base(uint64_t (*source)()) { g_time_base.store(source, std::memory_order_release); }
void set_poll(IdleHook hook) { g_poll = hook; }
void set_mmio(MmioRead read, MmioWrite write) {
    g->mmio_read = read;
    g->mmio_write = write;
}

Cpu new_cpu() {
    Cpu c;
    c.mem = g->memory.base();
    c.hooks = &kHooks;
    // As a booted Wii runs its game (the apploader and OSInit's settings): supervisor mode with
    // the FPU, translation and machine checks on (MSR 0xB032; interrupts are the runtime's),
    // FPSCR[NI] as PPCSetFpNonIEEEMode leaves it. HID0, HID2 and the rest are the processor's,
    // not a thread's (cpu.hpp): a new thread sees them as the game last set them.
    c.msr = 0x0000B032u;
    c.fpscr = fp::kFpscrNI;
    return c;
}

uint8_t* guest_base() { return g->memory.base(); }

// Indirect calls (virtual functions, callbacks) go through a direct-mapped
// cache of recent targets in front of the binary search over every function:
// one compare for a target called before. An entry is one 64-bit word (the
// address, and the function's index in the table), read and written whole, so
// it's never seen half-updated whichever thread calls.
namespace {
std::atomic<uint64_t> g_call_cache[4096];  // address << 32 | (index + 1); 0: empty
}  // namespace

void call(Cpu& c, uint32_t address) {
    const auto& f = g->program.functions;
    std::atomic<uint64_t>& slot = g_call_cache[(address >> 2) & 4095];
    const uint64_t e = slot.load(std::memory_order_relaxed);
    if (uint32_t(e >> 32) == address && uint32_t(e) != 0) [[likely]] return g_function_table[uint32_t(e) - 1].fn(c);
    const auto it = std::lower_bound(f.begin(), f.end(), address, [](const FunctionEntry& x, uint32_t a) { return x.address < a; });
    if (it == f.end() || it->address != address) [[unlikely]]
        fatal(&c, "call to %08X, which isn't the start of a function (from %08X)", address, c.lr);
    slot.store(uint64_t{address} << 32 | uint32_t(it - f.begin() + 1), std::memory_order_relaxed);
    it->fn(c);
}

uint32_t function_containing(uint32_t address) {
    if (!g) return 0;
    const auto& f = g->program.functions;
    const auto it = std::upper_bound(f.begin(), f.end(), address, [](uint32_t a, const FunctionEntry& e) { return a < e.address; });
    return it == f.begin() ? 0 : std::prev(it)->address;
}

bool guest_address_of(const void* host, uint32_t& guest) {
    if (!g || !g->memory.base()) return false;
    const auto base = reinterpret_cast<uintptr_t>(g->memory.base()), at = reinterpret_cast<uintptr_t>(host);
    if (at < base || at - base > uintptr_t{0xFFFFFFFFu}) return false;
    guest = static_cast<uint32_t>(at - base);
    return true;
}

uint32_t lifted_function_near(const void* host_code) {
    if (!g || !host_code) return 0;
    const auto pc = reinterpret_cast<uintptr_t>(host_code);
    uintptr_t best = 0;
    uint32_t address = 0;
    // (A scan, not a search: the table is sorted by guest address, and the compiler placed the
    // host functions in an order of its own. Once, at a crash.)
    for (const FunctionEntry& e : g->program.functions) {
        const auto fn = reinterpret_cast<uintptr_t>(e.fn);
        if (fn <= pc && fn > best) best = fn, address = e.address;
    }
    // Further than a megabyte from any entry: not lifted code at all (the runtime, a library).
    return best && pc - best < (uintptr_t{1} << 20) ? address : 0;
}

void flush_log() {
    g_console.drain(std::chrono::milliseconds(2000));
    g_file_sink.drain(std::chrono::milliseconds(2000));
    std::fflush(stderr);
    if (std::FILE* f = g_log_file.load(std::memory_order_acquire)) std::fflush(f);
}

void set_log_file(std::FILE* file) {
    g_file_sink.drain(std::chrono::milliseconds(5000));  // (the old file's lines in it, before it is let go)
    g_log_bytes.store(0, std::memory_order_relaxed);
    g_log_file.store(file, std::memory_order_release);
}
void set_thread_cpu(Cpu* c) { tl_cpu = c; }
Cpu* thread_cpu() { return tl_cpu; }
void set_log_path(const char* path) { g_log_path = path ? path : ""; }
const char* log_path() { return g_log_path.empty() ? nullptr : g_log_path.c_str(); }
void set_build(const char* text) {
    std::snprintf(g_build_text, sizeof g_build_text, "%s (%s)", text, platform());
    g_build.store(g_build_text, std::memory_order_release);
}
const char* build() { return g_build.load(std::memory_order_acquire); }

void set_thread_role(const char* role) {
    tl_role = role;
#if defined(_WIN32)
    // Also the thread's description, which debuggers and PUNCHOUT_PROFILE's report show
    // (SetThreadDescription: Windows 10 1607 and newer).
    using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const auto set_description =
        reinterpret_cast<SetDescription>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
    wchar_t wide[128];
    if (set_description && MultiByteToWideChar(CP_UTF8, 0, role, -1, wide, 128) > 0) set_description(GetCurrentThread(), wide);
#endif
}

void report_crash(const char* what) {
    tl_last_words = true;
    emit("punchout: crashed: %s\n", what);
    if (tl_cpu && g) {
        emit("  the guest's thread here:\n");
        backtrace(*tl_cpu);
    } else {
        emit("  (not on a guest thread: on %s)\n", tl_role ? tl_role : "a host thread of its own");
    }
    if (const char* build = g_build.load(std::memory_order_acquire)) emit("  build: %s\n", build);
    if (!g_log_path.empty()) emit("  this is in the log: %s\n", g_log_path.c_str());
    flush_all();
}

namespace {
// Set by one thread, read by whichever thread fails: atomic, and read once.
std::atomic<void (*)(const char*)> g_show_fatal{nullptr};
}

void on_fatal(void (*show)(const char* message)) { g_show_fatal.store(show, std::memory_order_release); }

void fatal(Cpu* c, const char* format, ...) {
    tl_last_words = true;
    va_list args;
    va_start(args, format);
    char text[1024] = "";
    void (*const show)(const char*) = g_show_fatal.load(std::memory_order_acquire);
    if (show) {
        va_list again;
        va_copy(again, args);
        std::vsnprintf(text, sizeof text, format, again);
        va_end(again);
    }
    vreport(c, format, args);
    va_end(args);
    if (!c && tl_role) emit("  (on %s)\n", tl_role);
    if (const char* build = g_build.load(std::memory_order_acquire)) emit("  build: %s\n", build);
    if (!g_log_path.empty()) emit("  this is in the log: %s\n", g_log_path.c_str());
    std::fflush(nullptr);
    // The game's save, the settings or a capture another thread is still writing end first; not for
    // ever, as the disk may be what failed.
    (void)settle_writes();
    if (show) show(text);
    std::_Exit(70);  // EX_SOFTWARE; other guest threads may be parked: no static destructors
}

void log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vreport(nullptr, format, args);
    va_end(args);
}

}  // namespace qilin::rt
