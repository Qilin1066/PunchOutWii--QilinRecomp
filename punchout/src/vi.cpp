// The video interface's replacements: the retrace, as a timed interrupt from
// the host clock, and the frame buffer the game hands over each frame, which
// the renderer will present (roadmap step 4).
//
// The rate is 60 Hz in every region: an American or Japanese disc's console is
// NTSC, and a European disc's reports EuRGB60 (sc.cpp), which this game
// supports, so it runs at the NTSC rate. VIGetTvFormat says which (the disc's
// region: builds.hpp).
#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <mutex>
#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>

#include <vector>

#include "boot.hpp"
#include "build.hpp"
#include "recorder.hpp"
#include "texture.hpp"
#include "audio.hpp"
#include "speaker.hpp"
#include "gpu.hpp"
#include "video.hpp"
#include "os.hpp"
#include "threads.hpp"
#include "prompt.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/rt/report.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint64_t kRetraceTicks = kTimerHz / 60;  // 60 Hz until the main thread matches it to the display
// The retrace period in time-base ticks: set by the main thread, read by the game's.
std::atomic<uint64_t> g_period{kRetraceTicks};
constexpr uint32_t kVI_NTSC = 0;
constexpr uint32_t kVI_EURGB60 = 5;  // VI_EURGB60: a PAL console's 60 Hz
constexpr uint32_t kRetraceQueue = 0x00000100u;  // threads in VIWaitForRetrace (a key of our own)

uint32_t g_pre_cb = 0, g_post_cb = 0;
uint32_t g_retraces = 0;       // VIGetRetraceCount
uint64_t g_next_retrace = 0;   // time base of the next retrace
bool g_retrace_pending = false;
// What the game has set, what VIFlush has passed on for the next retrace, and what is on the
// screen: as the SDK's shadow registers, which VIFlush copies and the retrace interrupt applies.
struct Picture {
    uint32_t fb = 0;                 // the frame buffer (VISetNextFrameBuffer)
    bool black = true;               // VISetBlack
    uint32_t width = 0, height = 0;  // the frame buffer's size (VIConfigure)
};
Picture g_set, g_flushed, g_shown;
bool g_flush_pending = false;
uint32_t g_frames = 0;  // frame buffers handed over

// From the button to the picture sooner (prompt.hpp).
ShowAtOnce g_at_once;
std::mutex g_at_once_lock;                    // (the recording thread's pictures too)
std::atomic<uint64_t> g_ahead_size{0};        // while pictures are shown as soon as they are drawn: width and height, else 0
FramePace g_pace;
std::atomic<bool> g_pace_on{false};           // (for the main thread)
uint64_t g_retrace_ticks = 0;                 // time base at which the last retrace was taken
std::atomic<bool> g_show_at_once{true};       // the player's setting: low latency
std::atomic<bool> g_late_reads{false};        // the player's setting, with the game's own rate (the main thread)
std::atomic<uint64_t> g_drawn_frame{0}, g_drawn_ns{0};  // the frame drawn last, and when (the main thread)
uint64_t g_waited_ns = 0;                     // for the report
uint32_t g_waited = 0;
uint64_t host_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
// PUNCHOUT_FRAME_TRACE=<retrace>: ten retraces from it on, what a frame does when (the log).
bool tracing() {
    static const uint32_t from = rt::env_integer<unsigned>("PUNCHOUT_FRAME_TRACE").value_or(0);
    return from && g_retraces >= from && g_retraces < from + 10;
}
void trace(const char* what, uint32_t value) {
    if (tracing()) rt::log("trace: retrace %u %+7.2f ms, %llu frames made, %llu drawn: %s %08X", g_retraces, double(int64_t(time_base() - g_retrace_ticks)) * 1000 / double(kTimerHz),
                            static_cast<unsigned long long>(gx::recorder_stats().frames.load()), static_cast<unsigned long long>(g_drawn_frame.load()), what, value);
}
bool at_once() {
    static const bool on = (prompt_ways() & 1) && !replay();
    return on && g_show_at_once.load(std::memory_order_relaxed);
}
bool at_once_locked(auto&& ask) {
    std::lock_guard l(g_at_once_lock);
    return ask(g_at_once);
}
// A picture is complete (the recording thread): on to the screen, where the loop is paced.
void picture_drawn(uint32_t fb) {
    const uint64_t size = g_ahead_size.load(std::memory_order_relaxed);
    if (size && at_once_locked([&](ShowAtOnce& s) { return s.drawn(fb); })) show_frame(fb, uint32_t(size >> 32), uint32_t(size));
}
std::atomic<uint32_t> g_frames_seen{0};  // the same, for other threads

// How on time the retraces are (the host's timers and the guest's load decide):
// for the five-second report, and the frame-time overlay.
struct Lateness {
    uint64_t retraces = 0, late_1ms = 0, late_4ms = 0, resyncs = 0;
    uint64_t worst_us = 0, total_us = 0;
};
Lateness g_late;

// Every five seconds: what the GPU's front end has seen.
void report() {
    static Stats last;
    static uint32_t last_frames = 0;
    const Stats& s = gpu_stats();
    rt::log("%u retraces: %u frame buffers shown, %llu draws, %llu vertices, %llu display lists (%llu copied as called), %llu XFB and %llu texture copies, %llu KB of commands (last 5 s)",
            g_retraces, g_frames - last_frames, static_cast<unsigned long long>(s.draws - last.draws),
            static_cast<unsigned long long>(s.vertices - last.vertices), static_cast<unsigned long long>(s.display_lists - last.display_lists),
            static_cast<unsigned long long>(s.display_lists_copied - last.display_lists_copied),
            static_cast<unsigned long long>(s.xfb_copies - last.xfb_copies), static_cast<unsigned long long>(s.texture_copies - last.texture_copies),
            static_cast<unsigned long long>((s.fifo_bytes - last.fifo_bytes) / 1024));
    last = s;
    last_frames = g_frames;
    static AudioStats a_last;
    const AudioStats& a = audio_stats();
    rt::log("  sound: %llu DMA buffers, %llu command lists, %llu voice-frames, %llu mails in and %llu out",
            static_cast<unsigned long long>(a.dma_periods - a_last.dma_periods), static_cast<unsigned long long>(a.command_lists - a_last.command_lists),
            static_cast<unsigned long long>(a.voices - a_last.voices), static_cast<unsigned long long>(a.mails_in - a_last.mails_in),
            static_cast<unsigned long long>(a.mails_out - a_last.mails_out));
    a_last = a;
    // The disc's reads and the saves' disk work: whether a slow disk kept the game waiting (a THP
    // movie streaming, a scene's loading, a save), said only when there was any.
    {
        const DiskStats d = take_disc_stats(), sv = take_save_stats();
        const auto ms = [](uint64_t ns) { return double(ns) / 1e6; };
        if (d.count)
            rt::log("  the disc: %llu read%s, %llu KB; from the ask to the bytes in, %.1f ms on average, worst %.1f ms (behind earlier "
                    "reads %.1f, the drive's own %.1f with %.2f opening files, then to be delivered %.1f, on average); %llu a game thread "
                    "waited for; %llu files opened (%llu the file closed last), %llu reads ahead of a lower priority",
                    static_cast<unsigned long long>(d.count), d.count == 1 ? "" : "s", static_cast<unsigned long long>(d.bytes / 1024),
                    ms(d.total_ns) / double(d.count), ms(d.worst_ns), ms(d.queue_ns) / double(d.count), ms(d.drive_ns) / double(d.count),
                    ms(d.open_ns) / double(d.count), ms(d.deliver_ns) / double(d.count), static_cast<unsigned long long>(d.waited),
                    static_cast<unsigned long long>(d.opens), static_cast<unsigned long long>(d.reopens), static_cast<unsigned long long>(d.ahead));
        if (sv.count)
            rt::log("  saves: %llu disk job%s (closes, first writes, files let go), %.1f ms in all, worst %.1f ms",
                    static_cast<unsigned long long>(sv.count), sv.count == 1 ? "" : "s", ms(sv.total_ns), ms(sv.worst_ns));
    }
    for (int r = 0; r < 2; ++r) {
        uint64_t blocks, loud;
        g_speakers[r].take_counts(blocks, loud);
        if (loud) rt::log("  the Wii Remote %d's speaker: %llu blocks of sound, %llu of them not silent", r + 1, static_cast<unsigned long long>(blocks),
                          static_cast<unsigned long long>(loud));
    }
    if (g_late.retraces) {
        rt::log("  retraces on time: average %.2f ms late, worst %.2f ms; %llu over 1 ms late, %llu over 4 ms; %llu a frame behind (restarted)",
                double(g_late.total_us) / 1000.0 / double(g_late.retraces), double(g_late.worst_us) / 1000.0,
                static_cast<unsigned long long>(g_late.late_1ms), static_cast<unsigned long long>(g_late.late_4ms),
                static_cast<unsigned long long>(g_late.resyncs));
        g_late = {};
    }
    if (g_waited)
        rt::log("  the frame's rest waited out before the remote is read: %u frames, %.2f ms on average", g_waited, double(g_waited_ns) / 1e6 / g_waited);
    g_waited_ns = 0, g_waited = 0;
    // The game's own work a retrace: all the time its threads weren't idle. Near a
    // retrace's 16.7 ms, the game can't keep up and retraces come late.
    {
        static auto t_last = std::chrono::steady_clock::now();
        static uint64_t idle_last = 0, fifo_last = 0, polls_last = 0, sets_last = 0, spin_last = 0;
        static uint32_t retraces_last = 0;
        const auto t = std::chrono::steady_clock::now();
        const uint64_t idle = idle_time_ns(), fifo = fifo_wait_ns(), polls = poll_point_count(), sets = poll_clock_count(), spin = idle_spin_ns();
        const double n = double(std::max<uint32_t>(1, g_retraces - retraces_last));
        const double wall = std::chrono::duration<double, std::milli>(t - t_last).count();
        const double busy = std::max(0.0, wall - double(idle - idle_last) / 1e6);
        rt::log("  the game's threads: %.2f ms of work a retrace (%.0f%% of one), of which waiting for the GPU thread %.2f ms; "
                "%.1f safe points taken inside loops a retrace, the poll clock raising the flag %.1f times; idle, %.2f ms yielding "
                "before deadlines a retrace",
                busy / n, busy / wall * 100.0, double(fifo - fifo_last) / 1e6 / n, double(polls - polls_last) / n, double(sets - sets_last) / n,
                double(spin - spin_last) / 1e6 / n);
        t_last = t, idle_last = idle, fifo_last = fifo, polls_last = polls, sets_last = sets, spin_last = spin, retraces_last = g_retraces;
    }
    // Drawing: per frame, the guest thread's recording and the main thread's drawing.
    struct Drawing {
        uint64_t frames, record, wait, lookups, hash, decoded, bytes, decode, rendered, render, gpu, made, gpu_ns, gpu_timed;
        uint64_t hashed, faults;  // texture bytes hashed; writes to watched texture pages caught (each a texture to hash again)
        uint64_t ahead;           // images made by the recording thread
    };
    const gx::RecorderStats& g = gx::recorder_stats();
    const auto rd = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
    const Drawing now{rd(g.frames),   rd(g.record_ns), rd(g.wait_ns), rd(g.texture_lookups), rd(g.hash_ns),
                      rd(g.textures_decoded), rd(g.texture_bytes), rd(g.decode_ns), rd(g.rendered), rd(g.render_ns), rd(g.gpu_wait_ns), rd(g.images_made),
                      rd(g.gpu_ns), rd(g.gpu_timed), rd(g.hashed_bytes), gx::texture_watch_faults(), rd(g.images_ahead)};
    static Drawing d_last{};
    if (now.frames != d_last.frames) {
        const double frames = double(now.frames - d_last.frames), rendered = double(std::max<uint64_t>(1, now.rendered - d_last.rendered));
        const auto ms = [&](uint64_t later, uint64_t earlier, double n) { return double(later - earlier) / 1e6 / n; };
        rt::log("  drawing, per frame: recording %.2f ms (checking %.0f textures %.2f ms, %llu KB hashed, %.1f writes to watched "
                "texture pages caught; decoding %.1f %.2f ms), "
                "waiting for the main thread %.2f ms; the main thread drawing %.2f ms, of which waiting for the GPU %.2f ms; "
                "%llu KB of textures decoded; %llu textures on the GPU, %llu spare, %llu images made (%llu by the recording thread)",
                ms(now.record, d_last.record, frames), double(now.lookups - d_last.lookups) / frames, ms(now.hash, d_last.hash, frames),
                static_cast<unsigned long long>((now.hashed - d_last.hashed) / 1024 / (now.frames - d_last.frames)),
                double(now.faults - d_last.faults) / frames, double(now.decoded - d_last.decoded) / frames, ms(now.decode, d_last.decode, frames), ms(now.wait, d_last.wait, frames),
                ms(now.render, d_last.render, rendered), ms(now.gpu, d_last.gpu, rendered), static_cast<unsigned long long>((now.bytes - d_last.bytes) / 1024),
                static_cast<unsigned long long>(rd(g.gpu_textures)), static_cast<unsigned long long>(rd(g.gpu_spares)),
                static_cast<unsigned long long>(now.made - d_last.made), static_cast<unsigned long long>(now.ahead - d_last.ahead));
        if (now.gpu_timed != d_last.gpu_timed)
            rt::log("  the GPU's own time per frame: %.2f ms",
                    ms(now.gpu_ns, d_last.gpu_ns, double(now.gpu_timed - d_last.gpu_timed)));
        static gx::PackStats p_last{};
        if (const gx::PackStats p = gx::texture_pack_stats(); p.hashed != p_last.hashed || p.dumped != p_last.dumped) {
            const auto n = [](uint64_t later, uint64_t earlier) { return static_cast<unsigned long long>(later - earlier); };
            rt::log("  texture packs: %llu replacements; %.1f textures hashed a frame, %.3f ms a frame; %llu drawn replaced, %llu dumped "
                    "(%llu there already, %llu skipped as changing, %llu dropped)",
                    static_cast<unsigned long long>(p.files), double(p.hashed - p_last.hashed) / frames, ms(p.hash_ns, p_last.hash_ns, frames),
                    n(p.replaced, p_last.replaced), n(p.dumped, p_last.dumped), n(p.kept, p_last.kept), n(p.skipped, p_last.skipped),
                    n(p.dropped, p_last.dropped));
            p_last = p;
        }
    }
    d_last = now;
}

// Post the retrace once the host clock reaches it. One at a time: after a
// stall of more than a frame the schedule starts again from now instead of
// posting the missed ones back to back, which would run several game frames
// at once and then stall (one hitch becoming a stagger). The game then runs
// a little behind the wall clock; its frames stay evenly spaced.
// PUNCHOUT_STALL_LOG=1: where the game is when its retraces stop coming (a hitch at a load, the
// sound skipping ahead after it). A thread of its own looks every 10 ms; when no retrace has been
// taken for 100 ms (the game not paused) it logs the running guest thread, its LR and the return
// addresses on its back chain, every 50 ms while the stall lasts (4 times at most), and the stall's
// length when it ends. The addresses name the guest functions (a lift's map) the time went to.
std::atomic<uint64_t> g_retrace_taken_ns{0};  // the host's steady clock at the last retrace taken
std::atomic<uint64_t> g_retrace_due_ns{0};    // and when it was due
uint64_t steady_ns() { return host_ns(); }
void start_stall_log() {
    const char* e = std::getenv("PUNCHOUT_STALL_LOG");
    if (!e || *e == '0' || replay()) return;
    std::thread([] {
        rt::set_thread_role("the stall log");
        uint64_t reported = 0;  // the retrace the stall being logged began after
        unsigned samples = 0;
        uint64_t next_sample = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const uint64_t taken = g_retrace_taken_ns.load(std::memory_order_relaxed), now = steady_ns();
            if (taken == 0) continue;
            if (reported && taken != reported) {
                rt::log("stall: retraces again after %.0f ms", double(taken - reported) / 1e6);
                reported = 0;
            }
            if (game_parked() || now - taken < 100'000'000u) continue;
            if (reported != taken) reported = taken, samples = 0, next_sample = now;
            if (samples < 4 && now >= next_sample) {
                ++samples, next_sample = now + 50'000'000u;
                rt::log("stall: no retrace for %.0f ms: %s", double(now - taken) / 1e6, describe_running_thread().c_str());
            }
        }
    }).detach();
}

// PUNCHOUT_PACE_LOG=1: each 60 retraces, the pictures the game handed over in them, the most in any 60 so far, and how
// far they ever got ahead of the retraces.
void count_second() {
    static const bool on = rt::env_integer<unsigned>("PUNCHOUT_PACE_LOG").value_or(0) != 0;
    if (!on) return;
    static std::array<uint32_t, 60> was{};
    static unsigned most = 0;
    static int64_t lead = 0, worst = 0;
    static uint32_t last = 0;
    const uint32_t n = g_frames - was[g_retraces % 60];
    was[g_retraces % 60] = g_frames;
    if (g_retraces > 60) most = std::max(most, n);
    lead = std::max<int64_t>(0, lead + int64_t(g_frames - last) - 1), last = g_frames, worst = std::max(worst, lead);
    if (g_retraces % 60 == 0)
        rt::log("pace: retrace %u: %u pictures in 60 retraces (most in any 60: %u; most ahead: %lld)%s", g_retraces, n, std::exchange(most, 0u),
                static_cast<long long>(std::exchange(worst, int64_t{0})), g_pace.on() ? ", paced" : "");
}

void poll_retrace() {
    if (g_next_retrace == 0) return;  // before VIInit
    const uint64_t now = time_base();
    const uint64_t period = g_period.load(std::memory_order_relaxed);
    if (now >= g_next_retrace) {
        const uint64_t late = now - g_next_retrace, taken = steady_ns();
        g_retrace_taken_ns.store(taken, std::memory_order_relaxed);
        g_retrace_due_ns.store(taken - (late < period ? late * 1000 / (kTimerHz / 1'000'000) : 0), std::memory_order_relaxed);
        const uint64_t late_us = late * 1000000 / kTimerHz;
        ++g_late.retraces, g_late.total_us += late_us;
        g_late.worst_us = std::max(g_late.worst_us, late_us);
        if (late_us >= 1000) ++g_late.late_1ms;
        if (late_us >= 4000) ++g_late.late_4ms;
        qilin::host::report_game_work(static_cast<int64_t>(period * 1000000 / (kTimerHz / 1000)));  // (Android: what the frame took)
        if (late >= period) {  // a whole frame behind: start again from now
            ++g_late.resyncs;
            g_next_retrace = now + period;
        } else {
            g_next_retrace += period;
        }
        // Keep counting deadlines while a masked retrace waits for delivery: one waits at most,
        // as the VI's interrupt is one bit, however many retraces pass meanwhile.
        if (g_retrace_pending) return;
        g_retrace_pending = true;
        post_interrupt([](Cpu& c) {
            // Taken: acknowledged first, as the SDK's __VIRetraceHandler clears the VI's interrupt
            // before its callbacks (and a periodic alarm is rearmed before its handler, threads.cpp).
            // A retrace due while the callbacks run is then delivered after them, as on the console,
            // and the retrace never depends on this handler reaching its end.
            g_retrace_pending = false;
            park_if_requested();  // the settings menu's pause: here, between frames
            ++g_retraces;
            g_retrace_ticks = time_base();
            trace("retrace", 0);
            gx::g_retraces_seen.store(g_retraces, std::memory_order_relaxed);
            count_second();
            if (g_on_retrace) g_on_retrace(g_retraces);
            if (g_retraces % 300 == 0) report();
            if (g_pre_cb) guest_callback(c, g_pre_cb, g_retraces, 0);
            if (g_flush_pending) g_shown = g_flushed, g_flush_pending = false;  // VIFlush'd settings take effect at the retrace
            if (const uint32_t fb = g_shown.black ? 0 : g_shown.fb; !at_once() || at_once_locked([&](ShowAtOnce& s) { return s.retrace(fb); })) show_frame(fb, g_shown.width, g_shown.height);
            if (g_post_cb) guest_callback(c, g_post_cb, g_retraces, 0);
            wake_all(c, kRetraceQueue);
        });
    }
}

void VIInit(Cpu&) {
    if (g_next_retrace) return;
    g_next_retrace = time_base() + g_period.load(std::memory_order_relaxed);
    add_timer_source(poll_retrace, [] { return g_next_retrace; }, true);  // it paces the frames
    gx::g_on_picture.store(picture_drawn, std::memory_order_release);
    start_stall_log();
}

void VISetPreRetraceCallback(Cpu& c) {
    const uint32_t was = g_pre_cb;
    g_pre_cb = c.r[3];
    c.r[3] = was;
}
void VISetPostRetraceCallback(Cpu& c) {
    const uint32_t was = g_post_cb;
    g_post_cb = c.r[3];
    c.r[3] = was;
}

// Until the retrace count changes: the thread sleeps, others run, and the
// retrace interrupt wakes it.
const void* g_flushed_by = nullptr;  // the thread whose VIFlush no wait has followed yet
void next_retrace(Cpu& c) {
    const uint32_t start = g_retraces;
    while (g_retraces == start) wait_on(c, kRetraceQueue);
}
void VIWaitForRetrace(Cpu& c) {
    const void* me = running_thread();
    trace("VIWaitForRetrace, from", c.lr);
    if (std::exchange(g_flushed_by, nullptr) == me && g_late_reads.load(std::memory_order_relaxed) && g_pace.paces_other(me)) return;
    next_retrace(c);
}

}  // namespace

unsigned prompt_ways() {
    static const unsigned ways = rt::env_integer<unsigned>("PUNCHOUT_PROMPT").value_or(15);
    return ways;
}
void set_show_at_once(bool on) { g_show_at_once.store(on, std::memory_order_relaxed); }
void set_late_reads(bool on) { g_late_reads.store(on && (prompt_ways() & 2) && !replay(), std::memory_order_relaxed); }
void frame_drawn(uint64_t serial) {
    g_drawn_ns.store(host_ns(), std::memory_order_relaxed);
    g_drawn_frame.store(serial, std::memory_order_release);
}
static uint64_t game_us(uint64_t ticks) { return ticks * 4 / (kTimerHz / 250'000); }
static void pace_known() {
    const bool on = g_pace.on();
    g_pace_on.store(on, std::memory_order_relaxed);
    g_ahead_size.store(on && at_once() && !g_set.black ? uint64_t(g_set.width) << 32 | g_set.height : 0, std::memory_order_relaxed);
}
static void frame_rest(Cpu& c) {
    const uint64_t from = host_ns();
    next_retrace(c);
    g_waited_ns += host_ns() - from, ++g_waited;
}
// The game is about to read the first remote: the picture drawn just before is shown, and the rest of the frame waited
// out here (FramePace).
void before_pad_read(Cpu& c, const void* thread) {
    trace(in_interrupt() ? "the remote read in an interrupt, from" : "the remote read, from", c.lr);
    if (in_interrupt()) return;
    if (!g_late_reads.load(std::memory_order_relaxed)) g_pace.let_go();
    const bool early = g_pace.read(thread, g_retraces);
    pace_known();
    if (!early) return;
    frame_rest(c);
    g_pace.waited(g_retraces);
    trace("the remote read, after the wait", 0);
}
bool frame_sleep_over(const void* thread, uint64_t ticks) {
    if (in_interrupt() || !g_late_reads.load(std::memory_order_relaxed)) return false;
    const bool over = g_pace.sleep(thread, game_us(ticks), game_us(time_base()));
    if (!g_pace.on()) pace_known();
    return over;
}
// The game looks at its clock (os.cpp): where its loop's step ends.
void clock_looked_at(Cpu& c) {
    if (in_interrupt()) return;
    if (!g_late_reads.load(std::memory_order_relaxed)) {
        if (g_pace.idle()) return;
        g_pace.let_go(), pace_known();
    }
    if (!g_pace.mark(running_thread(), c.lr, g_retraces, game_us(time_base()))) return;
    frame_rest(c);
    g_pace.marked(g_retraces, game_us(time_base()));
}
uint64_t last_retrace_ns() { return g_pace_on.load(std::memory_order_relaxed) ? g_retrace_due_ns.load(std::memory_order_relaxed) : 0; }

namespace {

// The render mode's frame buffer size: fbWidth at +4, xfbHeight at +8.
// Read through its cached address: an uncached or physical pointer to it is the same memory on the
// console, but isn't mapped here. One outside MEM1 and MEM2 is said once and leaves the mode as it was.
void VIConfigure(Cpu& c) {
    const uint32_t mode = (c.r[3] & 0x3FFFFFFFu) | 0x80000000u;
    const uint64_t end = uint64_t{mode} + 12;
    if (!((mode >= 0x80000000u && end <= 0x81800000u) || (mode >= 0x90000000u && end <= 0x94000000u))) {
        static bool said = false;
        if (!said) said = true, rt::log("VIConfigure: render mode at %08X, outside memory: left as it was", c.r[3]);
        return;
    }
    g_set.width = rt::peek16(mode + 4);
    g_set.height = rt::peek16(mode + 8);
}
// The SDK's VIFlush copies the shadow registers for the next retrace and sets its flush flag;
// the retrace interrupt applies them, after the pre-retrace callback, and clears it. Until a
// flush, VISetNextFrameBuffer, VISetBlack and VIConfigure change nothing on the screen.
void VIFlush(Cpu&) {
    trace("VIFlush, frame buffer", g_set.fb);
    g_flushed = g_set;
    g_flushed_by = running_thread();
    g_flush_pending = true;
    if (at_once() && at_once_locked([](ShowAtOnce& s) { return s.flushed(g_set.black ? 0 : g_set.fb, g_pace.on()); })) show_frame(g_set.fb, g_set.width, g_set.height);
}
void VISetNextFrameBuffer(Cpu& c) {
    g_set.fb = c.r[3];
    ++g_frames;
    g_frames_seen.store(g_frames, std::memory_order_relaxed);
}
void VISetBlack(Cpu& c) { g_set.black = c.r[3] != 0; }
void VIGetRetraceCount(Cpu& c) { c.r[3] = g_retraces; }
void VIGetTvFormat(Cpu& c) { c.r[3] = build::running().region->eurgb60 ? kVI_EURGB60 : kVI_NTSC; }
void VIGetDTVStatus(Cpu& c) { c.r[3] = 0; }  // no component cable: interlaced or EuRGB60 only

// Screen-burn dimming: the Wii dims the picture after minutes without input.
// Not here (a PC monitor isn't a plasma TV), so these only answer.
void VIResetDimmingCount(Cpu& c) { c.r[3] = 1; }
void VIEnableDimming(Cpu&) {}

const build::Native kNatives[] = {
    {"VIResetDimmingCount", VIResetDimmingCount},
    {"VIEnableDimming", VIEnableDimming},
    {"VIInit", VIInit},
    {"VISetPreRetraceCallback", VISetPreRetraceCallback},
    {"VISetPostRetraceCallback", VISetPostRetraceCallback},
    {"VIWaitForRetrace", VIWaitForRetrace},
    {"VIConfigure", VIConfigure},
    {"VIFlush", VIFlush},
    {"VISetNextFrameBuffer", VISetNextFrameBuffer},
    {"VISetBlack", VISetBlack},
    {"VIGetRetraceCount", VIGetRetraceCount},
    {"VIGetTvFormat", VIGetTvFormat},
    {"VIGetDTVStatus", VIGetDTVStatus},
};

}  // namespace

std::span<const rt::Provided> vi_replacements() {
    static std::vector<rt::Provided> resolved;
    return build::resolve(kNatives, resolved);
}

uint32_t frame_count() { return g_frames_seen.load(std::memory_order_relaxed); }

namespace {
std::atomic<double> g_base_period{double(kRetraceTicks)};  // the rate's period, before set_retrace_speed
std::atomic<double> g_speed{1.0};
void apply_period() {
    g_period.store(uint64_t(g_base_period.load(std::memory_order_relaxed) / g_speed.load(std::memory_order_relaxed) + 0.5),
                   std::memory_order_relaxed);
}
}  // namespace

void set_retrace_rate(uint32_t num, uint32_t den) {
    if (num == 0 || den == 0) num = 60, den = 1;
    g_base_period.store(double(kTimerHz) * double(den) / double(num), std::memory_order_relaxed);
    apply_period();
}
void set_retrace_speed(double speed) {
    // (Not a number, from a steering loop gone wrong, made the period undefined: the clock's own speed instead.)
    g_speed.store(std::isfinite(speed) ? std::clamp(speed, 0.99, 1.01) : 1.0, std::memory_order_relaxed);
    apply_period();
}

}  // namespace punchout
