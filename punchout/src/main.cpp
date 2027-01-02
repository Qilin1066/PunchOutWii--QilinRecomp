// punchout: the recompiled game.
//
//   punchout [--headless | --offscreen] <folder with the extracted disc: sys/main.dol, sys/boot.bin, files/>
//
// The guest runs on threads of its own (threads.cpp); this thread owns the
// window and the GPU: it handles the window's events, draws the frames the
// guest records (renderer.cpp) and shows the frame buffer VI names.
// --headless runs without a window, GPU or sound; --offscreen draws without a
// window (with PUNCHOUT_DUMP=<folder>, every 60th frame shown is saved there as
// PPM; PUNCHOUT_DUMP_EVERY=n changes the 60).
// punchout.ini in the game's data folder holds the settings (settings.hpp),
// which the settings menu (F1 or Esc, menu.hpp) changes; PUNCHOUT_SCALE
// overrides the internal resolution.
// PUNCHOUT_INPUT presses buttons on a schedule, for runs without a player:
// "A@12,Start@20.5" holds each for a fifth of a second at that many seconds
// of game time (the game's frames over 60, so a slow GPU doesn't shift them);
// PUNCHOUT_POINTER="x,y" holds the pointer there (-1 to 1, y up);
// "x,y;x,y@40;x,y@52" moves it there at those many seconds.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <deque>
#include <optional>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "background.hpp"
#include "boot.hpp"
#include "disc_folder.hpp"
#include "audio.hpp"
#include "enhance.hpp"
#include "between_clock.hpp"
#include "between_load.hpp"
#include "interp.hpp"
#include "limits.hpp"
#include "phone.hpp"
#include "picture_skip.hpp"
#include "prompt.hpp"
#include "pad_news.hpp"
#include "host_keys.hpp"
#include "latency.hpp"
#include "hw.hpp"
#include "gx.hpp"
#include "gpu.hpp"
#include "input.hpp"
#include "menu.hpp"
#include "mii_db.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "profile.hpp"
#include "settings.hpp"
#include "save_history.hpp"
#include "speaker.hpp"
#include "build.hpp"
#include "qilin/command_line.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/player_language.hpp"
#include "qilin/disc_assets.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/fine_condition.hpp"
#include "qilin/rt/thread.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/report.hpp"
#include "renderer.hpp"
#include "texture.hpp"
#include "recorder.hpp"
#include "qilin/host/analog.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/pacing.hpp"
#include "qilin/host/screen_rest.hpp"
#include "qilin/host/refresh_rate.hpp"
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_power.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include "threads.hpp"
#include "video.hpp"
#include "watch.hpp"

#if defined(QILIN_IOS)
// iPadOS and iOS: SDL's own main starts UIKit and calls this file's main
// (renamed SDL_main) on the main thread, as Toy Commander's.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <exception>
#include "qilin/host/ios.hpp"
#include "qilin/rt/memory.hpp"
#endif
#if defined(QILIN_ANDROID)
#include <malloc.h>  // (mallopt)
// Android: SDL's Java activity (tools/player-kit/android, GameActivity) loads
// the game's library and calls this file's main (renamed SDL_main) on a
// thread of its own, with the extracted disc's folder as its argument.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <pthread.h>
#include <exception>
#include "android_touch.hpp"
#endif
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#endif

#ifndef PUNCHOUT_VERSION  // (CMake's project version)
#define PUNCHOUT_VERSION "?"
#endif

// The lifted code's tables (qilin lift's table.cpp and replaced.cpp) and its
// record of the build it was lifted from (build_record.cpp), declared here
// rather than through its functions.hpp, so this file builds without the
// lifted code (the Windows download's prebuilt part, tools/player-kit).
#include "qilin/host/screen_dark.hpp"
#include "qilin/host/session_end.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/host/sleep_watch.hpp"  // (last: Windows' header)

namespace qilin::gen {
extern const ::qilin::rt::FunctionEntry kFunctions[];
extern const unsigned kFunctionCount;
extern const ::qilin::rt::ReplacedEntry kReplaced[];
extern const unsigned kReplacedCount;
extern const ::qilin::lifted::Build kLiftedBuild;
}  // namespace qilin::gen
// Handed over before main runs: boot.cpp chooses the build by it (build.hpp).
[[maybe_unused]] static const bool g_lifted_build_known = (qilin::lifted::g_build = &qilin::gen::kLiftedBuild, true);

namespace {
// Where the OK of the game's one-button notices is, as the pointer's y (-1 to 1, up): measured on the
// save and no-Mii notices, and where the picture checks' scripts point to press it (picture_scenes.json).
constexpr float kNoticeOkY = -0.55f;
struct Press {
    double at;
    uint32_t button;
    int stick = -1;  // the left stick pushed this way instead (degrees: 0 right, 90 up)
};
std::vector<Press> scripted_input(const char* text) {
    namespace h = qilin::host;
    static constexpr struct {
        const char* name;
        uint32_t bit;
    } kNames[] = {{"Up", h::kPadUp}, {"Down", h::kPadDown}, {"Left", h::kPadLeft}, {"Right", h::kPadRight}, {"A", h::kPadA},
                  {"B", h::kPadB},   {"X", h::kPadX},       {"Y", h::kPadY},       {"Start", h::kPadStart}, {"Back", h::kPadBack},
                  {"Guide", h::kPadGuide}, {"Click", h::kPadClick}, {"LB", h::kPadLB}, {"RB", h::kPadRB},
                  {"LT", h::kPadLT},  {"RT", h::kPadRT}, {"L3", h::kPadL3}, {"R3", h::kPadR3}};
    std::vector<Press> out;
    std::string all = text ? text : "";
    size_t at = 0;
    while (at < all.size()) {
        const size_t end = std::min(all.find(',', at), all.size());
        const std::string item = all.substr(at, end - at);
        const size_t sep = item.find('@');
        // (A mistake is said: a scripted check that silently lost a press failed far from the cause.)
        bool taken = false;
        if (sep != std::string::npos) {
            const auto seconds = qilin::rt::parse_finite_real(std::string_view(item).substr(sep + 1));
            if (seconds && *seconds >= 0.0) {
                if (const auto way = qilin::rt::parse_finite_real(std::string_view(item).substr(1, sep - 1)); item[0] == 'S' && way && *way >= 0.0 && *way < 360.0)
                    out.push_back({*seconds, 0, int(*way)}), taken = true;
                for (const auto& n : kNames)
                    if (std::string_view(item).substr(0, sep) == n.name) out.push_back({*seconds, n.bit}), taken = true;
            }
        }
        if (!taken && !item.empty())
            qilin::rt::log("scripted input: '%s' isn't <button>@<seconds> (buttons: Up Down Left Right A B X Y Start Back Guide "
                           "Click LB RB LT RT L3 R3, or S<degrees> for the left stick): left out", item.c_str());
        at = end + 1;
    }
    return out;
}
}  // namespace

namespace {
bool g_display_locked = false;  // the retraces run at the display's refresh (or a whole fraction of it)

// Vblank steering (Beat the Beat's, Windows): with the retraces locked to the
// display, nudge their speed (within 0.2%) so each frame is presented a few
// ms before a vblank, every frame alike: shown as soon after it's drawn as the
// display allows, without the slow drift between the two clocks bringing
// spells where a frame waits most of a refresh. A PI loop on the time from
// the present to the next vblank (the slack), against a target of 1 ms plus
// four standard deviations of its spread, at least 3 ms.
struct VblankSteer {
    double mean = 0, var = 0, integral = 0, delta = 0;
    uint64_t last = 0, frames = 0, late = 0, slack_count = 0;
    double slack_sum = 0, target = 0;
} g_vbl;
// The start, for the log's "first frame drawn" (how long a player looks at nothing).
std::chrono::steady_clock::time_point g_started = std::chrono::steady_clock::now();
void first_frame_drawn() {
    static bool said = false;
    if (said) return;
    said = true;
    qilin::rt::log("the first frame drawn %.0f ms after the start",
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_started).count());
}
void steer_to_vblank() {
    uint64_t vblank = 0, period = 0;
    if (!g_display_locked || punchout::game_speed() != 100 || !punchout::display_vblank(vblank, period)) return;
    const auto now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    const double dt = g_vbl.last ? double(now - g_vbl.last) : 0;
    g_vbl.last = now;
    if (dt <= 0 || dt > 4.0 * 1e9 / 59.0) {  // a long gap (loading, the menu): start the averages again
        g_vbl.frames = 0;
        return;
    }
    const double p = double(period);
    double since = std::fmod(double(int64_t(now - vblank)), p);
    if (since < 0) since += p;
    const double slack = p - since;  // to the next vblank
    // (At most half a refresh: on a 240 Hz or faster display that is under the 3 ms floor, and
    // std::clamp with its bounds the wrong way round is undefined.)
    g_vbl.target = std::min(std::max(1e6 + 4.0 * std::sqrt(g_vbl.var), 3.0e6), p / 2);
    double e = slack - g_vbl.target;
    if (e > p / 2) e -= p;
    if (e < -p / 2) e += p;
    if (g_vbl.frames >= 16 && std::abs(g_vbl.mean) < 0.5e6 && slack > p - 0.5e6) ++g_vbl.late;  // just missed one
    ++g_vbl.frames;
    constexpr double a = 1.0 / 16;  // about a quarter of a second
    if (g_vbl.frames == 1) g_vbl.mean = e, g_vbl.var = 0;
    const double d = e - g_vbl.mean;
    g_vbl.mean += a * d;
    g_vbl.var = (1 - a) * (g_vbl.var + a * d * d);
    if (g_vbl.frames < 16) return;
    g_vbl.slack_sum += slack, ++g_vbl.slack_count;
    // Presenting early (slack above the target) slows the game a little. Kp 1/s, Ki 0.25/s^2.
    const double es = g_vbl.mean / 1e9, dts = dt / 1e9;
    g_vbl.integral = std::clamp(g_vbl.integral + 0.25 * es * dts, -0.001, 0.001);
    g_vbl.delta = std::clamp(-(1.0 * es + g_vbl.integral), -0.002, 0.002);
    if (g_vbl.frames % 4 == 0) punchout::set_retrace_speed(1.0 + g_vbl.delta);
}

// The retrace rate for the display the window is on (video.hpp's
// set_retrace_rate): its refresh, or a whole fraction of it (up to an eighth),
// when that is within half a percent of 59.94 or 60 Hz, as host/pacing.hpp
// chooses it (the same test fullscreen picks an even mode by); otherwise, and
// without vsync, a free 60 Hz (a VRR display follows that on its own). Logged
// when it changes.
void match_retrace_to_display(qilin::host::Display& display) {
    namespace rt = qilin::rt;
    static uint64_t chosen = 0;  // num << 32 | den
    // Unlocked, the console's own 59.94 Hz (EuRGB60 is NTSC's timing), as host/pacing.hpp says: a
    // free 60 Hz ran the game a tenth of a percent fast on VRR displays and without vsync.
    uint32_t num = qilin::host::kNtscNum, den = qilin::host::kNtscDen;
    double display_hz = 0;
    bool matched = false;
    if (display.picture().vsync && !display.picture().variable_refresh) {  // variable refresh follows the game's own 60 Hz
        auto* window = static_cast<SDL_Window*>(display.sdl_window());
        const SDL_DisplayMode* m = window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window)) : nullptr;
        if (m) {
            const auto refresh = qilin::host::display_refresh(m->refresh_rate_numerator, m->refresh_rate_denominator, m->refresh_rate);
            uint32_t n = refresh.num, d = refresh.den;
            display_hz = d ? double(n) / double(d) : 0;
            // (Fullscreen may pick a 300, 360 or 480 Hz mode as even: locking only to
            // multiples up to 4 left such a mode free-running, with uneven frames.)
            if (const qilin::host::RetraceRate r = qilin::host::retrace_rate(n, d, true, false); r.locked) {
                num = r.num, den = r.den;
                matched = true;
            }
        }
    }
    g_display_locked = matched;
    punchout::g_display_hz.store(display_hz > 0 ? display_hz : 0, std::memory_order_relaxed);
    const uint64_t key = uint64_t(num) << 32 | den;
    if (key == chosen) return;
    chosen = key;
    // The steering's nudge belongs to the lock it was made for: kept, a retrace clock let go of the
    // display (vsync or VRR switched, the window moved to a 144 Hz display) ran up to 0.2% off for
    // the rest of the run, and a new lock started from the old one's integral.
    g_vbl = VblankSteer{};
    punchout::set_retrace_speed(1.0);
    punchout::set_retrace_rate(num, den);
    if (!matched)
        rt::log("retraces at 59.94 Hz, the console's%s", display_hz > 0 ? " (the display's refresh isn't near a multiple of 60 Hz)" : "");
    else
        rt::log("retraces at %.3f Hz, matching the display's %.3f Hz refresh", double(num) / double(den), display_hz);
}
#if defined(QILIN_ANDROID)
// Once a second: tells GameActivity the rate the screen is asked to follow (host/pacing.hpp's wished_refresh), when it changed.
static void wish_refresh(bool between_frames, double own_hz, double game_hz) {
    static int told = 0;
    if (const int rate = qilin::host::wished_refresh(between_frames, own_hz, game_hz); rate != told && SDL_SendAndroidMessage(0x8001, rate)) {
        told = rate;
        qilin::rt::log("display: asked Android for %d pictures a second (0: as the screen does)", rate);
    }
}
#endif

// PUNCHOUT_DUMP's files, written by a thread of their own. Each picture is 2.7 MB, written whole
// and flushed to the disk (write_ppm), which took 100-250 ms on a busy disk; on the main thread
// that held the drawing, the GPU thread waiting for it and the game for the GPU thread, so a fight
// run with dumps had a 120-250 ms stall (and the sound skipping ahead) after many of its dumps,
// and every measurement taken with dumps on was off. The main thread now only reads the picture
// back; at most kMaxQueued wait (PUNCHOUT_DUMP_EVERY=1 keeps every frame: the main thread waits
// for room then), and the program waits for them all before it ends.
class DumpWriter {
public:
    void start(std::filesystem::path folder, std::ofstream* index) {
        folder_ = std::move(folder), index_ = index;
        started_ = true;
        qilin::rt::needed_thread("the picture writer", [this] { loop(); }).detach();  // (never joined: the program ends with _Exit)
    }
    void put(std::string name, std::vector<uint8_t> pixels, uint64_t sequence, double game_time, double phase) {
        std::unique_lock l(lock_);
        room_.wait(l, [&] { return queue_.size() < kMaxQueued; });
        queue_.push_back({std::move(name), std::move(pixels), sequence, game_time, phase});
        wake_.notify_one();
    }
    // Every picture asked for is on the disk (before the program ends).
    void finish() {
        if (!started_) return;
        std::unique_lock l(lock_);
        room_.wait(l, [&] { return queue_.empty() && !busy_; });
    }

private:
    static constexpr size_t kMaxQueued = 8;
    struct Picture {
        std::string name;
        std::vector<uint8_t> pixels;
        uint64_t sequence;
        double game_time, phase;
    };
    void loop() {
        namespace rt = qilin::rt;
        rt::set_thread_role("the frame dump's writer");
        for (;;) {
            Picture p;
            {
                std::unique_lock l(lock_);
                wake_.wait(l, [&] { return !queue_.empty(); });
                p = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            room_.notify_all();
            const auto path = folder_ / p.name;
            if (!rt::write_ppm(path, p.pixels, 1280, 720, 1280, 720))
                rt::fatal(nullptr, "cannot write capture frame %s", qilin::utf8_path(path).c_str());
            *index_ << p.name << ',' << p.sequence << '\n';
            index_->flush();
            if (!*index_) rt::fatal(nullptr, "cannot write capture frame index %s (a full disk?)", qilin::utf8_path(folder_ / "frames.csv").c_str());
            rt::log("dumped %s at %.1f s of game time (phase %.3f)", p.name.c_str(), p.game_time, p.phase);
            {
                std::lock_guard l(lock_);
                busy_ = false;
            }
            room_.notify_all();
        }
    }
    std::filesystem::path folder_;
    std::ofstream* index_ = nullptr;
    std::mutex lock_;
    std::condition_variable wake_, room_;
    std::deque<Picture> queue_;
    bool busy_ = false, started_ = false;
};
// The one the main loop writes with, for the exits to finish.
DumpWriter* g_dump_writer = nullptr;
void finish_dumps() {
    if (g_dump_writer) g_dump_writer->finish();
}
}  // namespace

namespace {
// The host asking the program to end other than at the window's close button: Ctrl+C, Ctrl+Break, the
// console window closed, the session ending (Windows), or SIGINT, SIGTERM or SIGHUP where SDL doesn't
// turn them into its quit event (elsewhere). They ended the process on the spot: no pipeline cache
// saved, a save being written cut short, a pad left rumbling.
// Counted here, and taken by the main loop as the window's close is. (Wii Sports QilinRecomp's.)
std::atomic<int> g_host_quit{0};
#if defined(_WIN32)
BOOL WINAPI on_console_event(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        g_host_quit.fetch_add(1);
        return TRUE;  // (handled: the main loop ends the program)
    }
    g_host_quit.fetch_add(1);
    // Windows ends the process as soon as this returns: wait for the main loop to end it (it doesn't
    // return from that), within the 5 s the system gives.
    Sleep(4800);
    return TRUE;
}
#elif !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
void on_quit_signal(int) {
    if (g_host_quit.fetch_add(1) >= 2) _exit(130);  // a third: the main loop isn't answering
}
void catch_quit_signal(int number) {
    struct sigaction action {};
    // (One ignored when the program was started, as nohup does with SIGHUP, stays ignored.)
    if (sigaction(number, nullptr, &action) == 0 && !(action.sa_flags & SA_SIGINFO) && action.sa_handler == SIG_IGN) return;
    action = {};
    action.sa_handler = on_quit_signal;
    sigemptyset(&action.sa_mask);
    sigaction(number, &action, nullptr);
}
#endif
}  // namespace

// Passes of the main loop, for the watchdog.
static std::atomic<uint64_t> g_main_passes{0};
// ... and what it is doing, for its line when it stops.
static std::atomic<const char*> g_main_doing{"starting"};
static void main_doing(const char* what) { g_main_doing.store(what, std::memory_order_relaxed); }

// A thread that only watches: says in the log when the game draws no new
// frame for 10 s while not paused (stuck, or a long load), and when the main
// loop (input, drawing, presenting) stops for 5 s, and when each goes again.
// It changes nothing: the log is for working out what happened.
static void start_watchdog() {
    (void)qilin::rt::start_helper([] {
        namespace rt = qilin::rt;
        punchout::set_this_thread_priority(punchout::Priority::background);
        rt::set_thread_role("the watchdog");
        uint32_t frames = punchout::frame_count();
        uint64_t passes = g_main_passes.load(std::memory_order_relaxed);
        unsigned game_still = 0, main_still = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const uint32_t f = punchout::frame_count();
            if (f != frames || punchout::game_parked()) {
                if (game_still >= 10) rt::log("watchdog: the game draws again, after %u s without a new frame", game_still);
                frames = f, game_still = 0;
            } else if (++game_still == 10) {
                rt::log("watchdog: the game has drawn no new frame for 10 s (stuck, or a long load); %s; the main loop: %s",
                        punchout::dvd_last_open().c_str(), g_main_doing.load(std::memory_order_relaxed));
                if (punchout::replay())
                    for (int i = 0; i < 3; ++i) {  // (PUNCHOUT_REPLAY: whether its clock moves, and where the game is)
                        rt::log("watchdog: guest clock %.6f s, %s", double(punchout::replay_clock()) / double(punchout::kTimerHz),
                                punchout::describe_running_thread().c_str());
                        std::this_thread::sleep_for(std::chrono::milliseconds(700));
                    }
            }
            const uint64_t p = g_main_passes.load(std::memory_order_relaxed);
            if (p != passes) {
                if (main_still >= 5) rt::log("watchdog: the main loop runs again, after %u s stopped", main_still);
                passes = p, main_still = 0;
            } else if (++main_still == 5) {
                rt::log("watchdog: the main loop (input, drawing, presenting) has been stopped for 5 s, while: %s",
                        g_main_doing.load(std::memory_order_relaxed));
            }
        }
    });
}

// PUNCHOUT_PICTURE_HASHES=<file> (--offscreen; the family's MKDD_PICTURE_HASHES): each frame's own
// picture, read back as drawn, and the sound of each retrace, hashed (FNV-1a, by 64-bit words) into the file by
// retrace number, to compare two runs byte for byte; with PUNCHOUT_REPLAY (os.hpp) a run gives the
// same file every time (tools/check/replay_check.py). "1": into the log instead. The lines come from two
// threads (pictures from this one, sound from the guest's), so a file is compared sorted.
class HashLog {
public:
    explicit HashLog(const char* where) : to_log_(std::strcmp(where, "1") == 0) {
        if (!to_log_) out_.open(where, std::ios::trunc);
        if (!to_log_ && !out_) qilin::rt::fatal(nullptr, "PUNCHOUT_PICTURE_HASHES: cannot write %s", where);
    }
    void picture(uint32_t retrace, uint64_t serial, std::span<const uint8_t> rgba) {
        line("%08u picture %06llu %016llX", retrace, static_cast<unsigned long long>(serial), static_cast<unsigned long long>(fnv(kStart, rgba)));
    }
    // The guest's thread: the sound since the last retrace, hashed as it comes, written at the next.
    void sound(std::span<const int16_t> lr) {
        sound_ = fnv(sound_, {reinterpret_cast<const uint8_t*>(lr.data()), lr.size_bytes()});
        sound_frames_ += lr.size() / 2;
    }
    void retrace(uint32_t retrace) {
        if (sound_frames_) line("%08u sound %llu %016llX", retrace - 1, static_cast<unsigned long long>(sound_frames_), static_cast<unsigned long long>(sound_));
        sound_ = kStart, sound_frames_ = 0;
    }

private:
    static constexpr uint64_t kStart = 0xCBF29CE484222325ull;
    static uint64_t fnv(uint64_t h, std::span<const uint8_t> bytes) {  // (eight bytes a step: a picture is 3.7 MB)
        size_t i = 0;
        for (uint64_t w; i + 8 <= bytes.size(); i += 8) std::memcpy(&w, bytes.data() + i, 8), h = (h ^ w) * 0x100000001B3ull;
        for (; i < bytes.size(); ++i) h = (h ^ bytes[i]) * 0x100000001B3ull;
        return h;
    }
    template <class... A>
    void line(const char* format, A... a) {
        char text[96];
        std::snprintf(text, sizeof text, format, a...);
        if (to_log_) return qilin::rt::log("hash %s", text);
        const std::lock_guard l(lock_);
        out_ << text << '\n';
        out_.flush();
    }
    bool to_log_;
    std::ofstream out_;
    std::mutex lock_;
    uint64_t sound_ = kStart, sound_frames_ = 0;  // (the guest's thread alone)
};

// The F3 readout's details (each second) and the timing log (each 5 s).
// Pictures between frames that the GPU can't keep up with (between_load.hpp), with a window; as the main loop
// last saw them. On the main thread.
static uint64_t g_pictures_shown = 0;
static punchout::interp::BetweenLoad g_between_load;
static punchout::SlowCard g_slow_card;  // ... and, without those, with the game's own (picture_skip.hpp)
static double g_between_ms = 0;  // the GPU's time for them in the last second, for each of the game's frames
static struct {
    const punchout::Renderer* renderer = nullptr;  // (null: nothing to watch)
    double picture_hz = 0;                     // their full rate
} g_between_asked;
// Each second, with the game's frames drawn in it and the GPU's time for one.
static void watch_between_load(unsigned frames, double gpu_ms) {
    static uint64_t shown_before = 0, ns_before = 0, timed_before = 0;
    const punchout::Renderer* r = g_between_asked.renderer;
    const uint64_t shown = std::exchange(shown_before, g_pictures_shown), ns = std::exchange(ns_before, r ? r->between_gpu_ns() : 0),
                   timed = std::exchange(timed_before, r ? r->between_timed() : 0);
    punchout::interp::BetweenLoad::Second s;
    s.between = r && ns_before >= ns && timed_before >= timed;
    s.frames = frames, s.tick_hz = 1e9 / punchout::interp::tick_ns(), s.picture_hz = g_between_asked.picture_hz, s.pictures = unsigned(g_pictures_shown - shown);
    g_between_ms = s.between && frames ? double(ns_before - ns) / 1e6 / frames : 0.0;
    if (s.between) {
        s.gpu_ms = gpu_ms + g_between_ms;
        s.picture_ms = timed_before > timed ? double(ns_before - ns) / 1e6 / double(timed_before - timed) : 0.0;
    }
    if (!g_between_load.second(s)) return;
    if (g_between_load.off()) qilin::rt::log("GPU load: %u frames in the last second, %.1f ms of GPU each: no pictures between frames for now (the settings stay)", frames, s.gpu_ms);
    else qilin::rt::log("GPU load: %u frames and %u pictures in the last second, %.1f ms of GPU a frame, %.1f of them a picture between: 1 in %u of these for now (the settings stay)",
                        frames, s.pictures, s.gpu_ms, s.picture_ms, g_between_load.share());
}

static void report_timing(qilin::host::Display* display, punchout::Menu* menu, qilin::host::AudioOut* audio) {
    namespace rt = qilin::rt;
    using clock = std::chrono::steady_clock;
    static auto next = clock::now() + std::chrono::seconds(1);
    static unsigned seconds = 0;
    const auto t = clock::now();
    if (t < next) return;
    next = t + std::chrono::seconds(1);
    // Per frame over the last second: the game's recording, the main thread's
    // drawing, the GPU's own time, and waiting to present.
    struct Totals {
        uint64_t frames, record, rendered, render, gpu_ns, gpu_timed, left_out;
    };
    const punchout::gx::RecorderStats& g = punchout::gx::recorder_stats();
    const auto rd = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
    const Totals now{rd(g.frames), rd(g.record_ns), rd(g.rendered), rd(g.render_ns), rd(g.gpu_ns), rd(g.gpu_timed), rd(g.left_out)};
    static Totals last = now;
    const auto per = [](uint64_t a, uint64_t b, uint64_t n) { return n ? double(a - b) / 1e6 / double(n) : 0.0; };
    const double record = per(now.record, last.record, now.frames - last.frames);
    const double draw = per(now.render, last.render, now.rendered - last.rendered);
    const double gpu_ms = per(now.gpu_ns, last.gpu_ns, now.gpu_timed - last.gpu_timed);
    const unsigned frames_drawn = unsigned(now.rendered - last.rendered), left_out = unsigned(now.left_out - last.left_out);
    last = now;
    static unsigned left_out_sum = 0;
    left_out_sum += left_out;
    if (const bool was = g_slow_card.slow(); g_slow_card.second(frames_drawn + left_out, left_out, gpu_ms, 1e9 / punchout::interp::tick_ns()) && !was)
        qilin::rt::log("the graphics card can't keep up with the game (%u frames in the last second, %.1f ms each): pictures are left out where it is behind (keep_speed)", frames_drawn, gpu_ms);
    watch_between_load(frames_drawn, gpu_ms);
    if (punchout::phone::look())
        qilin::rt::log(punchout::phone::hot() ? "the phone is hot (thermal status %d): only the game's own frames for now" : "the phone has cooled (thermal status %d)", punchout::phone::thermal_status());
    double present_wait = 0.0;
    if (display) {
        const auto ps = display->take_present_stats();
        present_wait = ps.presents ? ps.wait_ms / ps.presents : 0.0;
    }
    // Sound: kept over the 5 s for the log.
    static qilin::host::AudioOut::Stats sound{};
    static uint64_t sound_pushes = 0;
    static double sound_sum = 0;
    double sound_now = 0;
    if (audio) {
        const auto a = audio->take_stats();
        sound_now = a.average_ms;
        sound_sum += a.average_ms * a.pushes, sound_pushes += a.pushes;
        sound.max_ms = std::max(sound.max_ms, a.max_ms);
        static punchout::GapWatch gap_watch;
        static uint64_t gaps = 0;
        if (gap_watch.look(gaps += a.empty, SDL_GetTicks()) && menu) menu->notify("The sound keeps breaking off. Game page: a higher sound latency helps.", 12'000);
        sound.empty += a.empty, sound.dropped += a.dropped, sound.dropped_ms += a.dropped_ms, sound.ratio = a.ratio;
        // No sound device, or one that failed: the game goes on without, and the output is tried again each second.
        static bool sound_missing = false;  // (said once, not every second)
        if (a.outage_ms > 0 && !sound_missing) {
            rt::log("sound: no working output device: the game goes on without sound, and tries again each second");
            sound_missing = true;
        }
        if (a.recoveries) {
            rt::log("sound: the output device is back");
            sound_missing = false;
        }
    }
    if (menu && menu->frame_times_shown()) {
        char a[96], b[96];
        std::snprintf(a, sizeof a, "game %.1f ms  draw %.1f ms  GPU %.1f ms", record, draw, gpu_ms);
        std::snprintf(b, sizeof b, "present wait %.1f ms  sound %.0f ms queued", present_wait, sound_now);
        std::vector<std::string> lines{a, b};
        const double between_ms = frames_drawn && g_between_asked.renderer ? g_between_ms : 0.0;
        if (const auto l = punchout::what_limits(frames_drawn, 1e9 / punchout::interp::tick_ns(), gpu_ms + between_ms, record, draw); l != punchout::Limit::none)
            lines.emplace_back(punchout::limit_text(l));
        menu->set_frame_details(std::move(lines));
    }
    if (++seconds % 5) return;
    if (left_out_sum) rt::log("  %u pictures left out (keep_speed)", std::exchange(left_out_sum, 0u));
    const auto ft = display ? display->frame_times().summary() : qilin::host::FrameTimes::Summary{};
    if (ft.frames)
        rt::log("  frame times (last %.0f s): %.1f fps (%.2f ms), 1%% low %.1f fps, 0.1%% low %.1f fps, worst %.1f ms; waiting to present %.2f ms a frame",
                ft.average_ms * double(ft.frames) / 1000.0, ft.fps, ft.average_ms, ft.low1_fps, ft.low01_fps, ft.worst_ms, present_wait);
    if (g_vbl.slack_count) {
        rt::log("  vblank steering: presented %.2f ms before the vblank on average (target %.2f), %llu just missed; game clock %+.3f%%",
                g_vbl.slack_sum / double(g_vbl.slack_count) / 1e6, g_vbl.target / 1e6, static_cast<unsigned long long>(g_vbl.late),
                g_vbl.delta * 100.0);
        g_vbl.slack_sum = 0, g_vbl.slack_count = 0, g_vbl.late = 0;
    }
    // (Said whenever the device ran dry, pushes or not: a game stalled for the whole 5 s too.)
    if (audio && (sound_pushes || sound.empty || sound.dropped)) {
        const double queued = sound_pushes ? sound_sum / double(sound_pushes) : 0.0, period = audio->device_period_ms();
        rt::log("  sound: %.1f ms queued on average (aiming for %.0f), %.1f at most, then the device's %.1f ms: about %.0f ms behind the game; "
                "played at %.4fx; ran dry %u times, dropped %.0f ms in %u times%s",
                queued, audio->target_ms(), sound.max_ms, period, queued + period, sound.ratio, sound.empty, sound.dropped_ms, sound.dropped,
                sound.empty ? " (ran dry: a gap heard each time; a larger sound_latency avoids them)" : "");
        sound = {}, sound_sum = 0, sound_pushes = 0;
    }
}

// --check-speaker: the remote speaker's decoder (speaker.hpp) against the encoder in the game's
// own code (the SDK's WENC, lifted: (state, 0 first or 1 going on, samples, count, bytes out)).
// The encoder keeps the signal as the remote will decode it, and its step, in its state: after
// every block of every test signal both must be exactly the decoder's, and they are looked for
// there (wherever the SDK keeps them). No game runs: only that one function.
static int check_speaker_decoder() {
    namespace rt = qilin::rt;
    constexpr uint32_t kState = 0x80F00000u, kPcm = 0x80F00100u, kOut = 0x80F00200u;  // (scratch MEM1)
    const uint32_t kEncode = punchout::build::find("WENCGetEncodeData");
    if (!kEncode) rt::fatal(nullptr, "--check-speaker: this build's WENCGetEncodeData wasn't found when it was lifted");
    const uint32_t stack_top = punchout::build::at("_stack_addr"), sda2 = punchout::build::at("_SDA2_BASE_"),
                   sda = punchout::build::at("_SDA_BASE_");
    rt::Cpu c = rt::new_cpu();
    rt::set_thread_cpu(&c);
    unsigned blocks = 0, exact = 0;
    double worst = 0;
    int where_signal = -1, where_step = -1;
    for (int signal = 0; signal < 5; ++signal) {
        punchout::SpeakerDecoder d;
        std::memset(rt::guest_ptr(kState), 0, 0x100);
        uint32_t noise = 12345;
        for (int block = 0; block < 400; ++block) {
            int16_t pcm[40];
            for (int i = 0; i < 40; ++i) {
                const double t = (block * 40 + i) / 6000.0;
                noise = noise * 1664525u + 1013904223u;
                const double v = signal == 0   ? 20000 * std::sin(6.283185307179586 * 440 * t)
                                 : signal == 1 ? 32767 * std::sin(6.283185307179586 * (100 + 2000 * t) * t)
                                 : signal == 2 ? (int32_t(noise >> 16) - 32768) * 0.9
                                 : signal == 3 ? ((block / 3) % 2 ? 32767.0 : -32768.0)
                                               : 0.0;
                pcm[i] = static_cast<int16_t>(std::clamp(v, -32768.0, 32767.0));
                rt::poke16(kPcm + 2 * uint32_t(i), static_cast<uint16_t>(pcm[i]));
            }
            c.r[1] = stack_top - 0x100, c.r[2] = sda2, c.r[13] = sda;
            c.r[3] = kState, c.r[4] = block == 0 ? 0 : 1, c.r[5] = kPcm, c.r[6] = 40, c.r[7] = kOut;
            rt::call(c, kEncode);
            int16_t out[40];
            d.decode(rt::guest_ptr(kOut), 20, out);
            for (int i = 0; i < 40; ++i) worst = std::max(worst, std::fabs(double(out[i]) - pcm[i]));
            // The decoder's signal and step, somewhere in the encoder's state (32-bit words).
            ++blocks;
            bool has_signal = false, has_step = false;
            for (int at = 0; at < 0x40; at += 4) {
                const auto word = static_cast<int32_t>(rt::peek32(kState + uint32_t(at)));
                if (word == d.signal && (where_signal < 0 || where_signal == at) && !has_signal) {
                    if (d.signal != 0) where_signal = at;
                    has_signal = true;
                }
                if (word == d.step && (where_step < 0 || where_step == at)) where_step = at, has_step = true;
            }
            if (has_signal && has_step) ++exact;
            else if (blocks - exact <= 3)
                std::printf("  signal %d, block %d: the decoder has signal %d and step %d; the encoder's state: %08X %08X %08X %08X %08X %08X %08X %08X\n",
                            signal, block, d.signal, d.step, rt::peek32(kState), rt::peek32(kState + 4), rt::peek32(kState + 8),
                            rt::peek32(kState + 12), rt::peek32(kState + 16), rt::peek32(kState + 20), rt::peek32(kState + 24), rt::peek32(kState + 28));
        }
    }
    std::printf("the speaker's decoder against the game's encoder: %u blocks of 40 samples, %u with the encoder's signal and step exactly the "
                "decoder's (kept at +%d and +%d of its state); the codec's own largest error, on a full-scale square wave: %.0f\n",
                blocks, exact, where_signal, where_step, worst);
    std::fflush(nullptr);
    return blocks == exact ? 0 : 1;
}

#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
static int run(int argc, char** argv) {  // (main is at the end: iOS's disc from Documents, on a big stack; Android's thread)
#else
int main(int argc, char** argv) {
#endif
    namespace rt = qilin::rt;
    // The build (rt::build: the game, its version and the platform), before a usage error's message,
    // first in the log and named in a fatal error's or a crash's report (which may be sent on its own,
    // or be all that is left of a log past its 64 MiB).
    rt::set_build("Punch-Out!! QilinRecomp " PUNCHOUT_VERSION);
    // Windows: the arguments in UTF-8 from the UTF-16 command line, not the
    // ANSI code page (a disc folder named in Japanese, or one with accents on a Japanese system).
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count();
    argv = command_line.values();
    punchout::set_command_line(argc, argv);  // for the game's reset
    punchout::start_profiler();              // PUNCHOUT_PROFILE, for development
#if defined(_WIN32)
    // Windows' timers tick every 15.6 ms unless a program asks for finer: then a
    // sleep to a retrace could end a whole frame late. Ended with the process.
    timeBeginPeriod(1);
#endif
    punchout::tune_process();  // Windows: above-normal priority; no throttling when the window is hidden or covered
    qilin::host::raise_through_desktop();  // (Linux: where the player has no right to one)
    // The main loop presents frames: ahead of shader compiles and cache saves.
    punchout::set_this_thread_priority(punchout::Priority::high);
    bool headless = false, offscreen = false;
    // PUNCHOUT_SCALE: 1 to 8, or 0 for the settings' own (auto included); anything else is said and
    // left out, where it was dropped without a word.
    const auto scale_override = [] () -> std::optional<int> {
        const char* text = std::getenv("PUNCHOUT_SCALE");
        if (!text || !*text) return std::nullopt;
        const auto n = rt::env_integer<int>("PUNCHOUT_SCALE");
        if (!n || *n < 0 || *n > 8) {
            rt::log("PUNCHOUT_SCALE=%s isn't an internal resolution (1 to 8, or 0 for the settings'): left out", text);
            return std::nullopt;
        }
        if (*n == 0) return std::nullopt;
        return n;
    }();
    const char* folder = nullptr;
    // --bench-record <file.dff> [times]: time the recorder on a captured frame (gpu.hpp).
    const char* bench_dff = nullptr;
    unsigned bench_times = 200;
    if (argc >= 3 && std::strcmp(argv[1], "--bench-record") == 0) {
        bench_dff = argv[2];
        if (argc >= 4) {
            const auto times = rt::parse_integer<int>(argv[3]);
            if (!times) {
                std::fprintf(stderr, "%s\n--bench-record: invalid count: %s\n", rt::build(), argv[3]);
                return 2;
            }
            bench_times = static_cast<unsigned>(std::max(1, *times));
        }
        folder = argv[2];
        argc = 1;  // nothing else to read
    }
    // --render-dff <file.dff> <out.ppm> [loops]: draw a captured frame with our renderer (below).
    const char* render_dff = nullptr;
    const char* render_out = nullptr;
    unsigned render_loops = 1;
    if (argc >= 4 && std::strcmp(argv[1], "--render-dff") == 0) {
        render_dff = argv[2], render_out = argv[3];
        if (argc >= 5) {
            const auto loops = rt::parse_integer<int>(argv[4]);
            if (!loops) {
                std::fprintf(stderr, "%s\n--render-dff: invalid count: %s\n", rt::build(), argv[4]);
                return 2;
            }
            render_loops = static_cast<unsigned>(std::max(1, *loops));
        }
        folder = argv[2];
        argc = 1;
    }
    // --check-speaker <disc>: the Wii Remote speaker's decoder against the game's own encoder (below).
    bool check_speaker = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--check-speaker") == 0) check_speaker = headless = true;
        else if (std::strcmp(argv[i], "--headless") == 0) headless = true;
        else if (std::strcmp(argv[i], "--offscreen") == 0) offscreen = true;
        else if (!folder) folder = argv[i];
        else folder = nullptr, i = argc;  // too many: usage
    }
    if (!folder) {
        std::fprintf(stderr, "%s\n", rt::build());
        std::fprintf(stderr, "usage: punchout [--headless | --offscreen] <folder with the extracted disc: sys/main.dol, sys/boot.bin, files/>\n"
                             "       punchout --bench-record <file.dff> [times] | --render-dff <file.dff> <out.ppm> [loops]\n"
                             "       punchout --check-speaker <folder>\n");
        return 2;
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // (an app runs once, in a container of its own)
    // One copy of the game to a data folder (paths.hpp), taken before the log is turned over: two
    // would overwrite each other's saves, settings and log. A copy started again by the game's
    // reset (restart.cpp) waits for the old one to let go. (Side-by-side runs: PUNCHOUT_SAVE_DIR.)
    if (!bench_dff && !render_dff && !check_speaker && !qilin::host::lock_user_folder(3000)) {
        const std::string text = "Punch-Out!! is already running with the data folder " + qilin::utf8_path(qilin::host::user_folder()) +
                                 ". Close it first: two copies would overwrite each other's saves and settings.";
        std::fprintf(stderr, "%s\npunchout: %s\n", rt::build(), text.c_str());
        if (!headless && !offscreen) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Punch-Out!!", text.c_str(), nullptr);
        return 3;
    }
    punchout::g_before_restart = [] { qilin::host::unlock_user_folder(); };
#endif
    [[maybe_unused]] void (*shown_fatal)(const char*) = nullptr;  // how a fatal error is shown, where that is set here (below)
    // The log, beside the settings: punchout.log for this run, punchout.old.log
    // the run before. On Windows the console closes with the game, so after
    // a crash the file is what's left to read (or send).
    rt::install_crash_handler();
    rt::set_thread_role("the main thread (the window, drawing, presenting)");
    // The host layer's fatal errors (Vulkan, SDL, the sound device) go through rt::fatal: into the log too.
    qilin::host::set_fatal_handler([](const char* message) { rt::fatal(nullptr, "%s", message); });
    qilin::host::set_log_handler([](const char* line) { rt::log("%s", line); });
#if defined(QILIN_IOS)
    // stderr is the log already (ios::start: in the data folder as on the
    // desktops, punchout.log, and the start before's punchout.old.log).
    static const std::string ios_log_path = qilin::utf8_path(qilin::host::ios::log_file());
    if (!ios_log_path.empty()) rt::set_log_path(ios_log_path.c_str());
#else
    if (!bench_dff && !render_dff) {  // (a benchmark or a replay leaves the game's log alone)
        const std::filesystem::path dir = qilin::host::user_folder(), log = dir / "punchout.log";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        // The run before's log is kept even when that run is still ending: a reset (restart.cpp)
        // starts this copy before the old one has closed its log, and a rename then fails while it
        // is open (SHARING_VIOLATION), so the "w" below emptied the old run's log, the reset's
        // reason with it. rename_file waits up to a second for it to be let go.
        qilin::rt::rename_file(log, dir / "punchout.old.log", ec);
        static const std::string log_path = qilin::utf8_path(log);
        if (std::FILE* f = rt::open_file(log, "w")) {
            rt::set_log_file(f);  // open until the process ends
            rt::set_log_path(log_path.c_str());
        } else {
            std::fprintf(stderr, "punchout: the log %s can't be written: only here\n", log_path.c_str());
        }
    }
#endif
#if defined(_WIN32)
    // A fatal error (a disc folder that isn't one, a file that can't be read) in a box too, when
    // the game has a window and nobody reads its output: started from Explorer, a shortcut or the
    // Play .bat files, its console closes with it and takes the message along. Not when stderr
    // goes to a file or a pipe: the launcher shows run-errors.log itself, and the tests read it.
    // (From Wii Fit QilinRecomp.)
    if (!headless && !offscreen && !bench_dff && !render_dff && !check_speaker) {
        const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
        if (err == nullptr || err == INVALID_HANDLE_VALUE || GetFileType(err) == FILE_TYPE_CHAR) {
            static const std::string where = "\n\nThe log has more: " + qilin::utf8_path(qilin::host::user_folder() / "punchout.log");
            rt::set_crash_box("Punch-Out!!");
            shown_fatal = [](const char* message) {
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Punch-Out!!", (message + where).c_str(), nullptr);
            };
            rt::on_fatal(shown_fatal);
        }
    }
#endif
    rt::log("%s", rt::build());  // (the build, first in the log)
    rt::init({std::span(qilin::gen::kFunctions, qilin::gen::kFunctionCount),
              std::span(qilin::gen::kReplaced, qilin::gen::kReplacedCount)});
    punchout::init_hardware();
    if (bench_dff) {  // then out at once: the GPU thread is waiting, and exit's destructors would wait for it
        const int code = punchout::bench_recording(bench_dff, bench_times);
        qilin::rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(code);
    }
    if (render_dff) {
        // A frame captured with PUNCHOUT_DFF, replayed through the recorder and drawn by the
        // renderer with no game running: our picture of the very commands Dolphin's FIFO player
        // draws from the same file (tools/check/picture_check.py compares the two), starting as
        // the player starts and looping as it loops (replay_dff).
        qilin::host::Display::Options o;
        o.title = "Punch-Out!!";
        o.headless = true;
        o.picture.scaling = qilin::host::Scaling::integer;  // a pixel for a pixel
        o.picture.smooth = false;
        qilin::host::Display display(o);
        unsigned scale = 1;
        if (scale_override) scale = static_cast<unsigned>(std::clamp(*scale_override, 1, 8));
        punchout::Renderer renderer(display.gpu(), scale, 1);
        renderer.set_true_color(std::getenv("PUNCHOUT_TRUE_COLOR") != nullptr);  // (the console's 18 bits unless asked)
        // Shown at its own size, a pixel for a pixel (4:3 for a 640x480 picture, in the middle of
        // the 1280x720 read back), and written so: Dolphin dumps the same pixels at its raw
        // resolution, and the two compare without either being resampled.
        // PUNCHOUT_ASPECT=w:h[,edges|middle|stretched]: the frame as a picture that much wider than
        // the console's 16:9 shows it (enhance.hpp), stretched to that shape (for judging a wider
        // picture from a captured frame, without the game).
        float wide_shape = 0;
        if (const char* a = std::getenv("PUNCHOUT_ASPECT")) {
            const auto aspect = rt::parse_diagnostic_aspect(a);
            if (!aspect) rt::fatal(nullptr, "PUNCHOUT_ASPECT: expected w:h[,edges|middle|stretched], got %s", a);
            const punchout::Hud place = aspect->hud == "middle" ? punchout::Hud::middle
                                       : aspect->hud == "stretched" ? punchout::Hud::stretched : punchout::Hud::edges;
            wide_shape = float(aspect->width) / float(aspect->height);
            punchout::enhance::set_aspect(wide_shape, 16.0f / 9.0f, place);
        }
        uint32_t shown_w = 0, shown_h = 0;
        punchout::replay_dff(render_dff, render_loops, [&](punchout::gx::Frame& f) {
            f.captured = true;  // (PUNCHOUT_PROBE follows a pixel through a replayed frame too)
            renderer.render(f);
            for (const auto& c : f.copies)
                if (const qilin::host::Image* x = c.to_xfb ? renderer.xfb(c.dest) : nullptr) {
                    shown_w = x->width / scale, shown_h = x->height / scale;
                    if (wide_shape > 0) shown_w = uint32_t(std::lround(float(shown_h) * 16.0f / 9.0f * f.widening));
                    display.present_image(x->image, x->view, x->width, x->height, float(shown_w) / float(shown_h), shown_h);
                }
        });
        if (!shown_w) rt::fatal(nullptr, "--render-dff: %s has no copy to the screen", render_dff);
        if (shown_w > 1280 || shown_h > 720) rt::fatal(nullptr, "--render-dff: a %ux%u picture doesn't fit the 1280x720 read back", shown_w, shown_h);
        const std::vector<uint8_t> px = display.read_back();
        if (!rt::write_ppm(qilin::native_path(render_out), px, 1280, 720, shown_w, shown_h))
            rt::fatal(nullptr, "--render-dff: %s can't be written", render_out);
        qilin::rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(0);
    }
    // A restore that can't be carried out (the save locked by a sync or antivirus program, a
    // read-only folder) is said on screen and the game starts with the save as it is: before, the
    // game stopped, and a request kept for a retry stopped it at every start, with the menu that
    // can cancel it out of reach.
    std::string restore_error, restore_notice;
    std::vector<std::filesystem::path> restored_files;
    const bool restore_ok = punchout::apply_save_restore(qilin::host::user_folder(), restore_error, &restored_files);
    // The Miis restored (even if a later request then failed): shared from now (nand_init's
    // mii::prepare), not put back under the shared ones.
    for (const auto& restored : restored_files) {
        std::error_code same_error;
        if (std::filesystem::equivalent(restored, punchout::mii::database_file(qilin::host::user_folder() / "nand"), same_error)) {
            punchout::mii::restored_from_history();
            break;
        }
    }
    if (!restore_ok) {
        rt::log("save recovery: %s; the game starts with the save as it is", restore_error.c_str());
        restore_notice = "The save you chose couldn't be restored: " + restore_error +
                         ". The game starts with the current save; choose the copy again in Game, Previous saves "
                         "(or cancel it there), and close any program that may hold the save folder open.";
    }
    // The disc's folder as given, its DATA partition's inside it, or the disc around its sys folder;
    // else what is wrong with it and what to do, before any file of it is opened (disc_folder.hpp).
    const punchout::DiscFolder disc = punchout::find_disc_folder(qilin::native_path(folder));
    if (!disc.problem.empty()) rt::fatal(nullptr, "%s", disc.problem.c_str());
    if (!disc.note.empty()) rt::log("%s", disc.note.c_str());
    punchout::load_game(disc.folder);  // (which build main.dol is: its natives at its places, from here on)
    // The save folder's tidy-up and the Miis' copy into it (nand.cpp's NANDInit waits for it): on a
    // thread of its own while the window, the GPU and the disc are made ready, after the restore and
    // once main.dol's build (the save's home) is known.
    if (!bench_dff && !render_dff && !check_speaker) punchout::prepare_saves();
    rt::provide(punchout::os_replacements());
    rt::provide(punchout::dvd_replacements());
    rt::provide(punchout::vi_replacements());
    rt::provide(punchout::thread_replacements());
    rt::provide(punchout::sc_replacements());
    rt::provide(punchout::wpad_replacements());
    rt::provide(punchout::nand_replacements());
    rt::provide(punchout::mtxtag::replacements());  // the tagged matrix loader: pictures between frames (interp.hpp)
    if (check_speaker) {
        const int speaker_code = check_speaker_decoder();
        qilin::rt::flush_log();
        std::_Exit(speaker_code);
    }

    const std::filesystem::path data = qilin::host::user_folder();
    std::vector<std::string> settings_problems;
    punchout::Settings settings = punchout::load_settings(data, &settings_problems);
    {
        // The computer, and what the settings change from the defaults: a report can be judged without asking.
        const SDL_PowerState power = SDL_GetPowerInfo(nullptr, nullptr);
        rt::log("computer: %s, %d threads, %d MB of memory%s", rt::platform(), SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM(),
                power == SDL_POWERSTATE_ON_BATTERY ? ", on battery" : "");
        std::string changed;
        for (const std::string& line : punchout::changed_settings(settings)) changed += (changed.empty() ? "" : ", ") + line;
        rt::log("settings changed from the defaults: %s", changed.empty() ? "none" : changed.c_str());
    }
    // No settings yet: the game in the computer's own language, if this disc has it.
    if (settings.first_start && !headless && !offscreen) {
        const int own = qilin::host::players_language({"ja", "en", "de", "fr", "es", "it", "nl"}, [](unsigned code) { return punchout::build::running().offers_language(code); });
        if (own >= 0 && unsigned(own) != settings.language) {
            settings.language = unsigned(own);
            punchout::save_settings(data, settings);
            rt::log("settings: the first start, in this computer's language (%d)", own);
        }
    }
    punchout::set_console(settings.language, settings.widescreen, settings.sound);
    // The console's own shape, as it tells the game (sc.cpp); a frame with a scene is shown wider
    // where the settings ask (enhance.hpp): each frame buffer keeps the shape of the frame copied to it.
    const float console_shape = punchout::console_aspect(settings);
    punchout::enhance::set_aspect(punchout::aspect_ratio(settings, console_shape), console_shape, settings.hud);
    punchout::enhance::set_hud_insets(settings);
    std::unordered_map<uint32_t, float> xfb_widening;
    std::unordered_map<uint32_t, uint64_t> xfb_serial;  // the frame last copied to each frame buffer (PUNCHOUT_LATENCY)
    const auto aspect_for = [&](uint32_t xfb) {
        const auto it = xfb_widening.find(xfb & 0x1FFFFFFFu);
        return console_shape * (it == xfb_widening.end() ? 1.0f : it->second);
    };
    std::unique_ptr<qilin::host::Display> display;
    std::unique_ptr<punchout::Renderer> renderer;
    std::unique_ptr<punchout::Menu> menu;
    // Texture packs (texture.hpp): textures/load and textures/dump in the data folder, as the settings
    // say; told again only when they change or `again` (the menu's Reload): telling reads the load folder again.
    auto apply_texture_packs = [&, told = -1](bool again = false) mutable {
        const int now = (settings.texture_load ? 1 : 0) | (settings.texture_dump ? 2 : 0) | (settings.texture_dump_mips ? 4 : 0) |
                        (settings.texture_preload ? 8 : 0);
        if (!renderer || (now == told && !again)) return;
        told = now;
        punchout::gx::set_texture_pack_options(settings.texture_dump_mips, settings.texture_preload);
        punchout::gx::set_texture_packs(settings.texture_load ? data / "textures" / "load" : std::filesystem::path{},
                                        settings.texture_dump ? data / "textures" / "dump" : std::filesystem::path{});
    };
    unsigned renderer_scale = 1;
    // A start that never shows the game's first picture leaves punchout.starting in the data folder (it
    // goes at the first picture). The start after one leaves other programs' Vulkan overlays out of the
    // game, as QILIN_VULKAN_LAYERS=off always does (=on: never): an implicit layer that misbehaves (an
    // overlay, a recorder, a shader cache) can keep a window black with nothing said. (Ridge Racer 7's.)
    const std::filesystem::path starting_file = data / "punchout.starting";
    bool starting = false;
    if (!headless) {
        const char* asked = std::getenv("QILIN_VULKAN_LAYERS");
        const std::string_view layers = asked ? asked : "";
        std::error_code ec;
        if (layers == "off") {
            qilin::host::Gpu::leave_out_overlays();
            rt::log("other programs' Vulkan overlays are left out of the game (QILIN_VULKAN_LAYERS=off)");
        } else if (layers != "on" && !offscreen && std::filesystem::exists(starting_file, ec)) {
            qilin::host::Gpu::leave_out_overlays();
            rt::log("the last start didn't get as far as the game's first picture: other programs' Vulkan overlays are left out of this one "
                    "(QILIN_VULKAN_LAYERS=on keeps them)");
        }
        if (!offscreen)
            if (std::FILE* f = rt::open_file(starting_file, "w")) {
                std::fputs("Punch-Out!! started and hasn't shown its first picture yet (or it never did: then the next start leaves other "
                           "programs' Vulkan overlays out of the game). The game deletes this file at its first picture.\n", f);
                std::fclose(f);
                starting = true;
            }
    }
    // What was compiled since the last save, kept for next time (g_before_exit, from any thread).
    static std::atomic<punchout::Renderer*> pipelines_of{nullptr};
    // The window, the device and what draws with it: at the start, and again after the device was lost
    // (draw_again, below), when `again`.
    const auto start_drawing = [&](bool again) {
        qilin::host::Gpu::prefer(settings.gpu);
        qilin::host::Display::Options o;
        o.title = "Punch-Out!!";
        o.headless = offscreen;
        if (!offscreen) o.controller_history = data / "controller-paths";
        o.fullscreen = settings.fullscreen;
        o.monitor = settings.monitor;
        if (settings.window_width && settings.window_height) o.width = settings.window_width, o.height = settings.window_height;
        o.x = settings.window_x == punchout::kWindowCentered ? o.kCentered : settings.window_x;
        o.y = settings.window_y == punchout::kWindowCentered ? o.kCentered : settings.window_y;
        o.maximized = settings.window_maximized;
        o.picture = punchout::picture_of(settings);
        display = std::make_unique<qilin::host::Display>(o);
        if (!display->mode_note().empty()) rt::log("%s", display->mode_note().c_str());
        rt::log("graphics driver: %s", display->gpu().driver.c_str());
        if (!again) for (const std::string& layer : display->gpu().layers) rt::log("Vulkan layer: %s", layer.c_str());
        for (const std::string& name : display->refused_pads())
            rt::log("%s is connected, but this account may not read it, so it isn't used; the steam-devices package has the udev rules "
                    "that allow it", name.c_str());
        if (auto* w = static_cast<SDL_Window*>(display->sdl_window()))
            if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)))
                rt::log("display: %dx%d at %.2f Hz%s", m->w, m->h, double(m->refresh_rate), settings.variable_refresh ? " (variable refresh)" : "");
        unsigned scale = settings.scale;
        if (scale == 0) {  // auto: the smallest whole multiple whose 480 picture lines fill the screen's height
            int h = 0;
            if (auto* w = static_cast<SDL_Window*>(display->sdl_window())) {
                if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)))
                    h = int(float(m->h) * (m->pixel_density > 0 ? m->pixel_density : 1.0f));
            }
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
            // An iPad's or a phone's GPU and battery: 3x at most (an iPad Pro's 2048 lines would ask for 5x); the menu goes higher.
            scale = h > 0 ? unsigned(std::clamp((h + 479) / 480, 1, 3)) : 2u;
#else
            scale = h > 0 ? unsigned(std::clamp((h + 479) / 480, 1, 8)) : 3u;
#endif
            rt::log("internal resolution auto: %ux for a screen %d pixels high", scale, h);
        }
        if (scale_override) {
            scale = static_cast<unsigned>(std::clamp(*scale_override, 1, 8));
            rt::log("internal resolution %ux from PUNCHOUT_SCALE (the settings' choice is used without it)", scale);
        }
        renderer = std::make_unique<punchout::Renderer>(display->gpu(), scale, settings.anisotropy, settings.msaa);
        scale = renderer->scale();  // (less where the graphics card hasn't the memory: its notice says so)
        renderer->set_fsr3(settings.fsr3, settings.fsr3_frame_generation, float(settings.sharpness) / 100.0f);
        pipelines_of = renderer.get();
        display->set_pipeline_cache(renderer->pipeline_cache());  // (the window's own pipelines kept with the game's)
        // The game leaving (its menu, a reset) ends the program without SDL running again: a pad
        // rumbling then was never told to stop, and some (XInput, HIDAPI) kept buzzing. Stopped
        // first, through SDL's own lock (this runs on a game thread).
        punchout::g_before_exit = [] {
            int n = 0;
            if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
                for (int i = 0; i < n; ++i)
                    if (SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i])) SDL_RumbleGamepad(pad, 0, 0, 0);
                SDL_free(ids);
            }
            if (punchout::Renderer* r = pipelines_of) r->save_now();
            finish_dumps();  // (the pictures asked for, on the disk)
        };
        punchout::gx::set_rendering(true);
        rt::log("drawing with %s, the EFB at %ux%s%s", display->device_name().c_str(), scale,
                display->gpu().dynamic_blend ? "; blend state set per draw (no pipeline to build for a new one)" : "",
                display->gpu().present_wait ? "; waits for each frame to reach the screen" : "");
        renderer_scale = scale;
        if (!offscreen) {
            menu = std::make_unique<punchout::Menu>(*display, settings, data);
            menu->set_running_scale(scale);
            if (!again && !restore_notice.empty()) settings_problems.push_back(restore_notice);
            if (!again && !settings_problems.empty()) {  // (said on screen: the log is where few players look)
                std::string text;
                for (const std::string& line : settings_problems) text += (text.empty() ? "" : "\n") + line;
                menu->notify(text);
            }
        }
        if (!again) apply_texture_packs();
    };
    if (!headless) start_drawing(false);
    std::unique_ptr<qilin::host::AudioOut> audio;
    // (PUNCHOUT_AUDIO=1: sound without a window too, to test its queue; SDL_AUDIO_DRIVER=dummy plays to nowhere.)
    if ((!headless && !offscreen) || std::getenv("PUNCHOUT_AUDIO")) {
        // (With no window nothing reads SDL's events, so SDL mustn't turn Ctrl+C or a kill into one.)
        if (headless) SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        audio = std::make_unique<qilin::host::AudioOut>(settings.sound_device, settings.sound_latency_ms);
        rt::log("sound: %.0f ms queued ahead of a %.1f ms device period%s", audio->target_ms(), audio->device_period_ms(),
                audio->latency_raised() ? " (the latency asked for is less than this device can be kept fed with: raised)" : "");
        punchout::set_audio_sink([](const int16_t* lr, size_t frames, unsigned rate, void* out) {
            static_cast<qilin::host::AudioOut*>(out)->push(lr, frames, rate * unsigned(punchout::game_speed()) / 100);  // (slower: lower)
        }, audio.get());
    }
    // PUNCHOUT_PICTURE_HASHES (offscreen): each frame's picture and each retrace's sound, hashed (HashLog).
    static std::unique_ptr<HashLog> hashes;
    if (const char* where = offscreen ? std::getenv("PUNCHOUT_PICTURE_HASHES") : nullptr) hashes = std::make_unique<HashLog>(where);
    if (!audio && hashes)
        punchout::set_audio_sink([](const int16_t* lr, size_t frames, unsigned, void*) { hashes->sound({lr, frames * 2}); }, nullptr);

    // The controls, with each key's name looked up once (again when the menu changes them).
    struct Input {
        punchout::Binding::Kind kind;
        uint32_t pad;
        int key;
    };
    std::vector<Input> bindings[punchout::kBindingCount];
    // (The program's own keys are HostKeys'; the rest plays.)
    const auto plays = [](unsigned c) { return c < punchout::kControlCount || c >= punchout::kCtlHighLeft; };
    const auto look_up_controls = [&] {
        for (unsigned c = 0; c < punchout::kBindingCount; ++c) {
            bindings[c].clear();
            if (!plays(c)) continue;
            for (const punchout::Binding& b : settings.controls[c]) {
                int key = -1;
                if (b.kind == punchout::Binding::kKey && display && (key = display->key_code(b.key.c_str())) < 0) {
                    // (A key this keyboard layout or SDL version doesn't name: left out, not a reason to stop.)
                    rt::log("punchout.ini: %s = key:%s, but there's no key called '%s' here: left out",
                            punchout::control_name(static_cast<punchout::Control>(c)), b.key.c_str(), b.key.c_str());
                    continue;
                }
                bindings[c].push_back({b.kind, b.pad, key});
            }
        }
    };
    look_up_controls();

    const auto dump_root = offscreen ? rt::environment_path("PUNCHOUT_DUMP") : std::filesystem::path{};
    std::filesystem::path dump;
    std::ofstream dump_index;
    if (!dump_root.empty()) {
        std::error_code error;
        dump = rt::open_frame_dump(dump_root, error);
        if (error) rt::fatal(nullptr, "cannot prepare capture folder %s: %s", qilin::utf8_path(dump_root).c_str(),
                             error.message().c_str());
        const auto index = dump / "frames.csv";
        dump_index.open(index, std::ios::app);
        if (!dump_index) rt::fatal(nullptr, "cannot open capture frame index %s", qilin::utf8_path(index).c_str());
        rt::log("writing frame dumps to %s", qilin::utf8_path(dump).c_str());
        g_dump_writer = new DumpWriter;  // (never destroyed: its thread may be writing at exit)
        g_dump_writer->start(dump, &dump_index);
    }
    const uint64_t every = std::max<uint64_t>(1, rt::env_integer<uint64_t>("PUNCHOUT_DUMP_EVERY").value_or(60));
    const double dump_from = double(rt::env_integer<unsigned>("PUNCHOUT_DUMP_FROM").value_or(0));  // (game seconds)
    const std::vector<Press> presses = scripted_input(std::getenv("PUNCHOUT_INPUT"));
    // PUNCHOUT_INPUT2: a second player's controller and its presses (the second Wii Remote is there from the start).
    const bool scripted_player2 = std::getenv("PUNCHOUT_INPUT2") != nullptr;
    const std::vector<Press> presses2 = scripted_input(std::getenv("PUNCHOUT_INPUT2"));
    const auto t0 = std::chrono::steady_clock::now();
    // Player one's pointer starts on the OK of the game's notices ("Save Data will be created", "There are
    // no Mii characters available"), the first thing a new player sees, until the mouse or the right stick
    // moves it: they take only A with the pointer on OK, so from the middle a player on the keyboard or a
    // controller (A: Space, C, the pad's X or Y) couldn't get past them. The second player's from the middle.
    float cursor_x = 0, cursor_y = kNoticeOkY, cursor2_x = 0, cursor2_y = 0;
    struct Point {
        double at;
        float x, y;
    };
    // PUNCHOUT_POINTER's schedule, in time order, and PUNCHOUT_POINTER2's for the second player.
    const auto pointer_script = [](const char* variable, float& start_x, float& start_y) {
        std::vector<Point> points;
        const char* p = std::getenv(variable);
        if (!p) return points;
        for (const char* at = p; *at;) {
            Point pt{0, 0, 0};
            int used = 0;
            if (std::sscanf(at, "%f,%f%n", &pt.x, &pt.y, &used) != 2)
                rt::fatal(nullptr, "%s: expected x,y at \"%s\"", variable, at);
            at += used;
            if (*at == '@') {
                if (std::sscanf(at + 1, "%lf%n", &pt.at, &used) != 1) rt::fatal(nullptr, "%s: expected seconds after @", variable);
                at += 1 + used;
            }
            if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || !std::isfinite(pt.at) || pt.at < 0.0)
                rt::fatal(nullptr, "%s: coordinates and times must be finite, with nonnegative times", variable);
            if (!points.empty() && pt.at < points.back().at) rt::fatal(nullptr, "%s: times must increase", variable);
            points.push_back(pt);
            if (*at == ';') ++at;
            else if (*at) rt::fatal(nullptr, "%s: unexpected \"%s\"", variable, at);
        }
        if (!points.empty()) start_x = points[0].x, start_y = points[0].y;
        return points;
    };
    const std::vector<Point> points = pointer_script("PUNCHOUT_POINTER", cursor_x, cursor_y);
    const std::vector<Point> points2 = pointer_script("PUNCHOUT_POINTER2", cursor2_x, cursor2_y);
    // PUNCHOUT_REPLAY (os.hpp): only the scripted presses and pointer, sampled at each retrace on the
    // guest's thread (the same point of the game every run), at the game time then, as without it.
    const auto scripted_controls = [&] {
        const double now = punchout::frame_count() / 60.0;  // game time: see the top
        uint32_t held = 0, held2 = 0, controls = 0, controls2 = 0;
        for (const Press& p : presses)
            if (now >= p.at && now < p.at + 0.2) held |= p.button;
        for (const Press& p : presses2)
            if (now >= p.at && now < p.at + 0.2) held2 |= p.button;
        // The stick as display.cpp takes it: pushed over and let go in a thirtieth of a second each.
        static uint32_t stick = 0;
        float x = 0, y = 0;
        for (const Press& p : presses)
            if (const double in = now - p.at; p.stick >= 0 && in >= 0.0 && in < 0.15) {
                const double over = std::min({1.0, in * 30.0, (0.15 - in) * 30.0}) * 32767.0, way = p.stick * 3.14159265 / 180.0;
                x = float(over * std::cos(way)), y = float(-over * std::sin(way));
            }
        constexpr qilin::host::StickBits kStick{qilin::host::kPadLeft, qilin::host::kPadRight, qilin::host::kPadUp, qilin::host::kPadDown};
        stick = (settings.stick_one_way ? qilin::host::stick_direction : qilin::host::stick_directions)(int(x), int(y), settings.stick_threshold, stick, kStick);
        held |= stick;
        for (unsigned c = 0; c < punchout::kBindingCount; ++c)
            for (const Input& in : bindings[c]) {
                if (in.kind == punchout::Binding::kPad && (held & in.pad)) controls |= 1u << c;
                if (in.kind == punchout::Binding::kMouse && (held & (in.pad ? in.pad : qilin::host::kPadClick))) controls |= 1u << c;
                if (in.kind == punchout::Binding::kPad && (held2 & in.pad)) controls2 |= 1u << c;
            }
        punchout::g_controls.store(punchout::moves_of(controls), std::memory_order_relaxed);
        punchout::g_controls2.store(punchout::moves_of(controls2), std::memory_order_relaxed);
        punchout::g_player2.store(scripted_player2, std::memory_order_relaxed);
        for (const Point& p : points)
            if (now >= p.at && now < p.at + 0.2) cursor_x = p.x, cursor_y = p.y;
        for (const Point& p : points2)
            if (now >= p.at && now < p.at + 0.2) cursor2_x = p.x, cursor2_y = p.y;
        punchout::g_pointer_x.store(int32_t(cursor_x * 1000), std::memory_order_relaxed);
        punchout::g_pointer_y.store(int32_t(cursor_y * 1000), std::memory_order_relaxed);
        punchout::g_pointer2_x.store(int32_t(cursor2_x * 1000), std::memory_order_relaxed);
        punchout::g_pointer2_y.store(int32_t(cursor2_y * 1000), std::memory_order_relaxed);
        punchout::g_pointer_on.store(std::fabs(cursor_x) <= 1.1f && std::fabs(cursor_y) <= 1.1f, std::memory_order_relaxed);
    };
    // PUNCHOUT_REPLAY_RETRACES=n: the run ends at retrace n: the game stops there, every frame it
    // drew before is shown (and hashed), and the program exits (the same end every time).
    static std::atomic<bool> replay_ended{false};
    static const uint32_t replay_end = [] {
        return rt::env_integer<uint32_t>("PUNCHOUT_REPLAY_RETRACES").value_or(0);
    }();
    if (punchout::replay() || hashes)
        punchout::g_on_retrace = [scripted_controls](uint32_t retrace) {
            if (punchout::replay()) scripted_controls();
            if (hashes) hashes->retrace(retrace);
            if (replay_end && retrace >= replay_end) {
                qilin::rt::log("PUNCHOUT_REPLAY_RETRACES: retrace %u, the end", retrace);
                replay_ended.store(true, std::memory_order_release);
                for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));  // (the main thread exits)
            }
        };
    if (punchout::replay()) rt::log("PUNCHOUT_REPLAY: guest time, as fast as it runs; the scripted input sampled at each retrace");
    // The host's other ways of asking the program to end (g_host_quit): from now, the main loop takes them.
#if defined(_WIN32)
    SetConsoleCtrlHandler(on_console_event, TRUE);
    // Signing out and shutting down, which a program with a window is told by a message to it alone: a
    // save being written then was cut short.
    if (display && display->sdl_window() && !qilin::host::watch_session_end([] { g_host_quit.fetch_add(1); }))
        rt::log("signing out of Windows won't be noticed: no thread to be had");
#elif !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    // With a window SDL makes SIGINT and SIGTERM its quit event, the window's close; without one, here.
    if (headless || offscreen) catch_quit_signal(SIGINT), catch_quit_signal(SIGTERM);
    catch_quit_signal(SIGHUP);  // (the terminal it was started from closing)
#endif
    punchout::run_on_host_thread([](void*) { punchout::start_game(); }, nullptr);
    auto last = t0;
    punchout::LetGo let_go;
    auto mouse_moved_at = std::chrono::steady_clock::now();  // (hide_cursor idle: the cursor goes two seconds after)
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    qilin::host::SleepWatch sleep_watch;
    if (display && display->sdl_window()) qilin::host::watch_screen_dark();
#endif
    bool sound_rests = false;  // the sound device stopped for a menu left alone
    [[maybe_unused]] bool focus_paused = false;  // pause_unfocused: the game parked while the window hasn't the focus
    int joined_pads = 0;        // the controllers that have played (Display::joined_pads), as of the last pass
    uint64_t sequence = 0, shown = 0;
    // The wait for a frame to draw ends at VI's next retrace too, which is then shown at once: a
    // retrace while the main thread waited showed its picture only when a frame came or the
    // wait's 4 ms ran out, so pictures reached the screen 0-5 ms after their retrace (2.4 ms on
    // average) and one frame time in twenty-five took 19-22 ms (a fight's 1% low 46 fps).
    static const uint64_t* vi_seen = nullptr;
    vi_seen = &sequence;
    const auto vi_ahead = +[] { return punchout::xfb_sequence() != *vi_seen; };
    // Pictures between frames (interp.hpp): when the newest frame came, what VI shows, and the
    // clock for presents that nothing else paces. PUNCHOUT_PRESENT_HZ stands in for a display's
    // refresh where there is none (--offscreen), for tests; PUNCHOUT_DUMP_BURST: see the dump.
    const double present_hz_override = [] {
        const auto hz = rt::env_finite_real("PUNCHOUT_PRESENT_HZ");
        return hz ? std::clamp(*hz, 1.0, 1000.0) : 0.0;
    }();
    const uint32_t dump_burst = [] {
        return static_cast<uint32_t>(std::clamp(rt::env_integer<int>("PUNCHOUT_DUMP_BURST").value_or(1), 1, 16));
    }();
    const auto clock_ns = [] {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    uint64_t looked_ns = 0, next_present_ns = 0;  // when the queue was last looked at for a frame; the next present by the clock
    punchout::interp::BetweenClock beat;  // the moment of the game each picture between shows
    punchout::interp::SeenAt seen_at;
    uint32_t vi_xfb = 0, vi_h = 0;
    bool was_between = false, was_unlimited = false;
    double shown_phase = 1.0;
    std::unique_ptr<punchout::gx::Frame> waiting_frame;  // taken while waiting to present, drawn next pass
    std::vector<uint8_t> rgba;
    // F9's pictures (menu.hpp): the picture last shown, as the display was given it: the XFB's
    // image read back, or the frame drawn on the processor (rgba, until the next).
    const qilin::host::Image* shown_image = nullptr;
    uint32_t shown_w = 0, shown_h = 0;
    const auto give_pictures = [&] {
        if (!menu) return;
        menu->set_frame_source([&](std::vector<uint8_t>& out, uint32_t& width, uint32_t& height) {
            if (shown_image) {
                out = qilin::host::read_image(display->gpu(), *shown_image);
                width = shown_image->width, height = shown_image->height;
            } else {
                out = rgba, width = shown_w, height = shown_h;
            }
            return !out.empty() && out.size() == size_t{width} * height * 4;
        });
    };
    give_pictures();
    if (display) start_watchdog();
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
    punchout::Background background;  // the app in the background: its sound paused, and the game parked once its save is done
    bool closing_away = false;    // closed there (Android: swiped away): it ends once that is so
#endif
    bool end_now = false;  // (iOS, Android: it is)
    // The program ended with the game in the middle of a save (several calls; the menu, the Pause key or pause_unfocused
    // may have parked it between them): what holds the game goes, and it runs on until the save is done, `most` at the
    // longest. Ended there, the save was left half made. False: nothing to wait for.
    std::optional<std::chrono::steady_clock::time_point> save_deadline;
    const auto finish_save_first = [&](std::chrono::milliseconds most) {
        if (save_deadline || (display && display->in_background()) || !punchout::save_under_way(std::chrono::milliseconds(500))) return false;
        rt::log("closing while the game is saving: it finishes first");
        if (menu && (menu->is_active() || menu->restarting() || menu->player_paused())) menu->close_now();
        save_deadline = std::chrono::steady_clock::now() + most;
        return true;
    };
    std::deque<std::unique_ptr<punchout::gx::Frame>> away_frames;  // the frames of a save finished in the background, to be drawn first
    const auto take_away = [&] {
        auto f = std::move(away_frames.front());
        away_frames.pop_front();
        return f;
    };
    // Put away, the app may be ended without another word (iPadOS, Android): the menu's changes and the log's last lines
    // are written before the system hears that it is ready for it, and iPadOS is asked for the time a save under way needs.
    const auto put_away_step = [&] {
#if defined(QILIN_IOS)
        qilin::host::ios::background_time(true);
#endif
        if (menu) menu->save_if_open();
        (void)rt::wait_for_files(std::chrono::seconds(1));
        rt::flush_log();
    };
    if (display) display->set_background_step(put_away_step);
    // The player's input, from the display's last poll (or its resample just after a present) to the
    // guest's controls, pointers and rumble.
    const auto map_input = [&](unsigned player_mode) {
        // Whose controller is whose (settings.hpp, second_player): with one player every
        // controller is theirs; with two, controllers go by the order each first had a
        // button pressed, and the keyboard and mouse are always player one's.
        const unsigned two = player_mode;
        // (One player with a chosen controller that is unplugged: every controller plays, as with
        // none chosen, rather than none at all until that one comes back.)
        const bool chosen_here = !settings.controller1.empty() && display && display->pad_connected(0);
        const int place1 = two == 0 || two == 3 ? (chosen_here ? 0 : -1) : two == 1 ? 0 : -2, place2 = two == 1 ? 1 : two == 2 ? 0 : -2;  // -1 all, -2 none
        const uint32_t all = display ? display->buttons() : 0;
        uint32_t held = (place1 == -1 ? all : place1 >= 0 && display ? display->pad_buttons(place1) : 0) | (all & qilin::host::kPadMouseAny);
        uint32_t held2 = place2 >= 0 && display ? display->pad_buttons(place2) : 0;
        // (Let go and pressed again between two looks: a press of its own, input.hpp's Held.)
        const uint32_t again_all = display ? display->again() : 0;
        const uint32_t again = (place1 == -1 ? again_all : place1 >= 0 && display ? display->pad_again(place1) : 0) | (again_all & qilin::host::kPadMouseAny);
        const uint32_t again2 = place2 >= 0 && display ? display->pad_again(place2) : 0;
#if defined(QILIN_ANDROID)
        // A touch on the picture is the mouse (SDL's): the pointer, and its click (A's binding)
        // unless the overlay's Tap says point only.
        if (!punchout::android_touch::tap_clicks()) held &= ~qilin::host::kPadClick;
#endif
        const double now = punchout::frame_count() / 60.0;  // game time: see the top
        for (const Press& p : presses)
            if (now >= p.at && now < p.at + 0.2) held |= p.button;
        for (const Press& p : presses2)
            if (now >= p.at && now < p.at + 0.2) held2 |= p.button;
        uint32_t controls = 0, controls2 = 0, pressed_again = 0, pressed_again2 = 0;
        int key_count = 0;  // (the keyboard looked at once, not once a key: each asks SDL for the focus)
        const bool* keys = display ? display->keys_down(key_count) : nullptr;
        for (unsigned c = 0; c < punchout::kBindingCount; ++c)
            for (const Input& in : bindings[c]) {
                const bool on = in.kind == punchout::Binding::kPad     ? (held & in.pad) != 0
                                : in.kind == punchout::Binding::kMouse ? (held & (in.pad ? in.pad : qilin::host::kPadClick)) != 0
                                                                       : keys && in.key >= 0 && in.key < key_count && keys[in.key];
                if (on) controls |= 1u << c;
                if (on && (in.kind == punchout::Binding::kPad     ? (again & in.pad) != 0
                           : in.kind == punchout::Binding::kMouse ? (again & (in.pad ? in.pad : qilin::host::kPadClick)) != 0
                                                                  : display->key_again(in.key)))
                    pressed_again |= 1u << c;
                if (in.kind == punchout::Binding::kPad && (held2 & in.pad)) controls2 |= 1u << c;  // the same pad buttons
                if (in.kind == punchout::Binding::kPad && (held2 & again2 & in.pad)) pressed_again2 |= 1u << c;
            }
        controls = punchout::moves_of(controls), controls2 = punchout::moves_of(controls2);
        pressed_again = punchout::moves_of(pressed_again), pressed_again2 = punchout::moves_of(pressed_again2);
        if (two == 3 && display) {  // (the second player at the number pad)
            punchout::Control c{};
            static const auto codes = [&] {
                std::vector<std::pair<int, punchout::Control>> v;
                for (unsigned n = 0; const char* key = punchout::number_pad_key(n, c); ++n) v.emplace_back(display->key_code(key), c);
                return v;
            }();
            for (const auto& [code, control] : codes) {
                if (!display->key_down(code)) continue;
                controls2 |= 1u << control;
                if (display->key_again(code)) pressed_again2 |= 1u << control;
            }
        }
#if defined(QILIN_ANDROID)
        controls |= punchout::android_touch::held(pressed_again);  // the touch controls (android_touch.hpp): player one's, as the keyboard's keys
#endif
        float sx = 0, sy = 0, sx2 = 0, sy2 = 0;
        if (display) {
            if (place1 == -1) display->right_stick(sx, sy);
            else display->pad_right_stick(place1, sx, sy);
            display->pad_right_stick(place2, sx2, sy2);
        }
        if (two == 3)  // (the number pad has no stick: its cross points for player two)
            qilin::host::cross_stick(controls2, {1u << punchout::kCtlLeft, 1u << punchout::kCtlRight, 1u << punchout::kCtlUp, 1u << punchout::kCtlDown}, sx2, sy2);
        // (--offscreen has a display but no window, so nothing to lose focus: its scripted presses count.)
        const bool input_focused = !display || !display->sdl_window() || display->focused();
        if (!input_focused) let_go.ask();
        const bool block_controls = let_go.look(!input_focused || (controls | controls2) != 0, SDL_GetTicks());
        // Released when no button is held: a right stick resting past 10% (a worn stick, with the
        // pointer dead zone at 0%) kept every input of both players blocked after the menu closed
        // or the window came back, with nothing to say why. (The pointer isn't a press.)
        if (block_controls) {
            sx = sy = sx2 = sy2 = 0;
            punchout::g_controls.drop(), punchout::g_controls2.drop();
        } else {
            punchout::latency::sample(controls, now);  // PUNCHOUT_LATENCY: the probe's press (latency.hpp)
            punchout::g_controls.store(controls, std::memory_order_relaxed, pressed_again);
            punchout::g_controls2.store(controls2, std::memory_order_relaxed, pressed_again2);
        }
        punchout::g_player2.store(scripted_player2 || two == 3 || (place2 >= 0 && display && display->pad_connected(place2)), std::memory_order_relaxed);
        // The pointer: the mouse where it moves, the right stick at a screen's width a second.
        const auto tick = std::chrono::steady_clock::now();
        const float dt = std::clamp(std::chrono::duration<float>(tick - last).count(), 0.0f, 0.05f);
        last = tick;
        float mx, my;
        // (Read while blocked too, and applied: the pointer isn't a press, and the move was
        // forgotten at the next poll, so the pointer stayed put until the mouse moved again.)
        if (display && display->mouse_moved(mx, my)) cursor_x = mx, cursor_y = my, mouse_moved_at = tick;
        for (const Point& p : points)
            if (now >= p.at && now < p.at + 0.2) cursor_x = p.x, cursor_y = p.y;
        // (With two players each controller's stick moves its own player's pointer; the mouse is player one's.)
        const float pointer_speed = 2.0f * float(settings.pointer_speed) / 100.0f;  // (2: a screen's width a second)
        cursor_x = std::clamp(cursor_x + sx * dt * pointer_speed, -1.2f, 1.2f);
        cursor_y = std::clamp(cursor_y + sy * dt * pointer_speed, -1.2f, 1.2f);
        punchout::g_pointer_x.store(int32_t(cursor_x * 1000), std::memory_order_relaxed);
        punchout::g_pointer_y.store(int32_t(cursor_y * 1000), std::memory_order_relaxed);
        for (const Point& p : points2)
            if (now >= p.at && now < p.at + 0.2) cursor2_x = p.x, cursor2_y = p.y;
        cursor2_x = std::clamp(cursor2_x + sx2 * dt * pointer_speed, -1.0f, 1.0f);  // (kept on the screen: it has no mouse to bring it back)
        cursor2_y = std::clamp(cursor2_y + sy2 * dt * pointer_speed, -1.0f, 1.0f);
        punchout::g_pointer2_x.store(int32_t(cursor2_x * 1000), std::memory_order_relaxed);
        punchout::g_pointer2_y.store(int32_t(cursor2_y * 1000), std::memory_order_relaxed);
        punchout::g_pointer_on.store((!display || !display->sdl_window() || display->focused()) && std::fabs(cursor_x) <= 1.1f && std::fabs(cursor_y) <= 1.1f, std::memory_order_relaxed);
        if (display) {
            const bool want1 = punchout::g_rumble.take(), want2 = punchout::g_rumble2.take();
            const bool r1 = !block_controls && settings.rumble && want1;
            const bool r2 = !block_controls && settings.rumble && want2;
            if (place1 == -1) {
                display->rumble(r1);
            } else {
                display->rumble_pad(place1, r1);  // (a place nobody has: nothing)
                display->rumble_pad(place2, r2);
            }
#if defined(QILIN_ANDROID)
            int pads = 0;
            SDL_free(SDL_GetGamepads(&pads));
            punchout::phone::rumble(r1 && settings.phone_rumble && pads == 0, settings.rumble_strength);
#endif
        }
    };
    // A frame recorded before the device was lost, with the textures of then: it goes back undrawn.
    const auto of_lost_device = [](std::unique_ptr<punchout::gx::Frame>& f) {
        if (f->textures_age == punchout::gx::textures_age()) return false;
        punchout::gx::recycle_frame(std::move(f));
        return true;
    };
    // While the window is moved or resized (Display::set_live_resize: Windows holds poll meanwhile),
    // the frames the game sends are drawn in order and what VI shows is presented, as a pass would:
    // the game, its pictures and its sound went on standing still for as long as the window was held.
    // Run from inside SDL's event pump, which no exception may cross: a lost device waits for the poll's end.
    const char* lost_while_held = nullptr;  // the device lost during it
    const std::function<void()> live_step = [&] {
        if (!display || !renderer || lost_while_held) return;
        g_main_passes.fetch_add(1, std::memory_order_relaxed);
        try {
            for (int live_k = 0; live_k < 2; ++live_k) {
                std::unique_ptr<punchout::gx::Frame> live = waiting_frame ? std::move(waiting_frame) : punchout::gx::next_frame(0);
                if (!live) break;
                if (of_lost_device(live)) continue;
                for (const auto& live_copy : live->copies)
                    if (live_copy.to_xfb)
                        xfb_widening[live_copy.dest & 0x1FFFFFFFu] = live->widening, xfb_serial[live_copy.dest & 0x1FFFFFFFu] = live->serial;
                const uint64_t live_serial = live->serial;
                if (was_between) {
                    const uint64_t ended_ns = live->ended_ns;
                    renderer->render_held(std::move(live));
                    beat.frame(ended_ns, punchout::interp::tick_ns());
                } else {
                    renderer->render(*live);
                    renderer->finished(std::move(live));
                }
                punchout::latency::frame_drawn(live_serial);
                punchout::frame_drawn(live_serial);
            }
            uint32_t live_xfb = 0, live_w = 0, live_h = 0;
            if (punchout::take_xfb(&sequence, 0, live_xfb, live_w, live_h)) vi_xfb = live_xfb, vi_h = live_h;
            if (const qilin::host::Image* live_image = vi_xfb ? renderer->xfb(vi_xfb) : nullptr) {
                renderer->set_shown(live_image);
                if (display->present_image(live_image->image, live_image->view, live_image->width, live_image->height, aspect_for(vi_xfb),
                                           vi_h ? vi_h : live_image->height / renderer_scale))
                    shown_image = live_image;
            }
        } catch (const qilin::host::DeviceLost& lost) {
            lost_while_held = lost.call;
        }
    };
    if (display && renderer) display->set_live_resize(live_step);
    // PUNCHOUT_MAIN_HOLD="<ms>@<seconds of game time>,...": the main thread stands still that long
    // there (once each), to measure how far a hold of the window's thread reaches into the game
    // (with PUNCHOUT_STALL_LOG: how long the retraces stop).
    std::vector<std::pair<double, unsigned>> main_holds;
    if (const char* holds = std::getenv("PUNCHOUT_MAIN_HOLD"))
        for (const char* at = holds; *at;) {
            char* end = nullptr;
            const unsigned long hold_ms = std::strtoul(at, &end, 10);
            if (end == at || *end != '@') break;
            const double hold_at = std::strtod(end + 1, &end);
            if (hold_ms > 0 && hold_ms <= 5000 && std::isfinite(hold_at)) main_holds.emplace_back(hold_at, unsigned(hold_ms));
            at = *end == ',' ? end + 1 : end;
            if (*end != ',') break;
        }
    // The window as it's left (its size, place and whether maximized), for the next start (and one made
    // again after a lost device): looked at once a second, written with the settings (the menu's, or at the end below).
    const auto follow_window = [&] {
        int x = settings.window_x, y = settings.window_y;
        uint32_t w = settings.window_width, h = settings.window_height;
        bool maximized = settings.window_maximized;
        if (!display || !display->window_geometry(x, y, w, h, maximized)) return false;
        if (x == settings.window_x && y == settings.window_y && w == settings.window_width && h == settings.window_height &&
            maximized == settings.window_maximized)
            return false;
        settings.window_x = x, settings.window_y = y, settings.window_maximized = maximized;
        settings.window_width = std::clamp(w, 320u, 9999u), settings.window_height = std::clamp(h, 320u, 9999u);
        return true;
    };
    // The device lost while the game runs (the driver stopped or reset the GPU: a driver's fault or
    // update, a graphics card overheating, the PC woken from sleep). Any call that draws throws
    // host::DeviceLost on this thread, which ends the loop's pass; here a save under way is let finish,
    // the game is parked at its next retrace, everything that drew is made again on a new device, and
    // the game goes on. Its textures are decoded again and the kept vertices sent again, both from
    // memory, and so are the pictures the game copied from the EFB once, to show for long (a Mii's face):
    // the renderer keeps those in the computer's memory (gx::keep_copy). What was only on the graphics card is
    // gone: such a picture made in the last second or so, or a very large one, is missing until the game copies
    // it again. While no card is there, the window waits for one. Lost again and again (kLosses in two
    // minutes): the player is told, and the program ends. (Billy Hatcher QilinRecomp's.)
    constexpr size_t kLosses = 3;
    std::vector<std::chrono::steady_clock::time_point> losses;
    uint32_t drawing_again_at = 0;  // the retrace it went on at
    const auto drop_frames = [] {
        while (auto f = punchout::gx::next_frame(0)) punchout::gx::recycle_frame(std::move(f));
    };
    const auto draw_again = [&](const char* call) {
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(losses, [now](auto t) { return now - t > std::chrono::minutes(2); });
        losses.push_back(now);
        rt::log("%s: VK_ERROR_DEVICE_LOST: the graphics driver stopped or reset the GPU (%zu in the last two minutes)", call, losses.size());
        main_doing("starting to draw again after the graphics device was lost");
        qilin::host::throw_lost(false);  // (no second one is caught while what is left of the first is cleared)
        punchout::gx::set_rendering(false);   // the game's frames are dropped, so nothing of it waits here
        punchout::gx::recycle_frame(std::move(waiting_frame));
        while (!away_frames.empty()) punchout::gx::recycle_frame(take_away());
        punchout::g_controls.drop();
        punchout::g_controls2.drop();
        display->rumble(false);
        // (A player who had paused finds the menu open over the game, not the game gone on without them.)
        const bool was_paused = menu && (menu->is_active() || menu->player_paused());
        const bool restarting = menu && menu->restarting();  // (the game's save is waited for below)
        if (menu && (menu->is_active() || restarting)) menu->close_now();
        punchout::request_player_pause(false);  // (the Pause key's pause goes with its menu)
        const auto pass_until = [&](std::chrono::seconds most, const auto& done) {
            const auto end = std::chrono::steady_clock::now() + most;
            while (!done() && std::chrono::steady_clock::now() < end) {
                drop_frames();
                g_main_passes.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        };
        pass_until(std::chrono::seconds(5), [] { return !punchout::save_under_way(std::chrono::milliseconds(500)); });
        punchout::request_background_pause(true);
        if (audio) audio->set_paused(true);
        pass_until(std::chrono::seconds(2), [] { return punchout::game_parked(); });
        if (!punchout::wait_for_saves(std::chrono::seconds(1))) rt::log("the game's save is still being written");
        drop_frames();
        [[maybe_unused]] const bool windowed = display && display->sdl_window();
        pipelines_of = nullptr, g_between_asked = {};
        shown_image = nullptr;
        menu.reset();
        if (display) display->set_pipeline_cache(VK_NULL_HANDLE);
        renderer.reset();
        if (restarting) punchout::restart_program();
        // The driver may be away for a while (being updated): the window waits for it, and can be closed.
        if (display && losses.size() < kLosses) {
            main_doing("waiting for a graphics card after the device was lost");
            unsigned told = 0;
            const auto waited = display->wait_for_card([&](unsigned none_yet) {
                drop_frames();
                g_main_passes.fetch_add(1, std::memory_order_relaxed);
                if (none_yet && !std::exchange(told, none_yet)) rt::log("no graphics card can be drawn with just now: the game waits until one can");
                return g_host_quit.load() == 0;
            });
            if (waited == qilin::host::Display::CardWait::Closed) {
                rt::log("closed, or asked to end, while waiting for the graphics driver");
                follow_window();
                (void)rt::wait_for_files(std::chrono::seconds(1));  // (an earlier save still queued isn't written over this one)
                if (!punchout::save_settings(data, settings)) rt::log("the settings can't be saved");
                punchout::finish_saves();
                finish_dumps();
                punchout::before_exit();
                qilin::rt::flush_log();
                std::fflush(nullptr);
                std::_Exit(0);
            }
            if (waited == qilin::host::Display::CardWait::None) rt::log("no graphics card in 90 seconds");
        }
        follow_window();  // (the window is made again as large, where it was)
        if (display) display->leave_pads();  // (the players keep their controllers and places)
        display.reset();
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // (these show every fatal error already)
        // No device, or one lost as it is made: the end, by rt::fatal; the player sees why.
        if (windowed)
            rt::on_fatal([](const char* message) {
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Punch-Out!!",
                                         (std::string("The graphics driver stopped, and the game can't go on drawing. Your saves are safe: start the "
                                                      "game again. If it keeps happening, update the graphics driver, or lower the internal "
                                                      "resolution in the settings.\n\n") + message).c_str(), nullptr);
            });
#endif
        if (losses.size() >= kLosses) {
            punchout::before_exit();
            rt::fatal(nullptr, "the graphics device was lost %zu times in two minutes: the game ends here (saves are kept)", losses.size());
        }
        start_drawing(true);
        punchout::gx::textures_lost();  // (after it, so that no frame bringing the textures anew is dropped before frames are taken again)
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        rt::on_fatal(shown_fatal);
#endif
        give_pictures();
        display->set_live_resize(live_step);
        display->set_background_step(put_away_step);
        lost_while_held = nullptr;
        look_up_controls();
        let_go.ask();  // (what is held as it comes back isn't a press)
        xfb_widening.clear(), xfb_serial.clear();
        vi_xfb = 0;
        was_between = was_unlimited = false;
        beat.forget(), seen_at.forget(), next_present_ns = 0;
        drawing_again_at = punchout::frame_count();
        if (audio && !focus_paused) audio->set_paused(false);
        punchout::request_background_pause(false);
        if (menu && was_paused) menu->request_toggle();
        if (menu) menu->notify("The graphics driver stopped and was started again. The game goes on where it was.", 10000);
        rt::log("drawing again after the lost device, %.1f s later", std::chrono::duration<double>(std::chrono::steady_clock::now() - now).count());
        qilin::host::throw_lost(true);
    };
    // PUNCHOUT_TEST_DEVICE_LOST=<seconds of game time>[,<seconds>...] (tests): there, the driver's answer to a frame is
    // taken for a lost device.
    std::deque<double> lose_at;
    if (const char* at = std::getenv("PUNCHOUT_TEST_DEVICE_LOST"))
        for (char* end = nullptr; *at; at = *end == ',' ? end + 1 : end) {
            const double seconds = std::strtod(at, &end);
            if (end == at) break;
            lose_at.push_back(seconds);
        }
    punchout::HostKeys host_keys;  // the player's own keys and buttons that aren't the game's
    punchout::LostPads lost_pads;
    punchout::Hitches hitches;
    punchout::EvenShow even_show;
    punchout::PadNews pad_news;
    if (display) qilin::host::throw_lost(true);
    for (;;) try {
        g_main_passes.fetch_add(1, std::memory_order_relaxed);
        hitches.pass(uint64_t(clock_ns()));
        if (!lose_at.empty() && renderer && punchout::frame_count() / 60.0 >= lose_at.front()) lose_at.pop_front(), renderer->lose_device();
        if (!main_holds.empty() && punchout::frame_count() / 60.0 >= main_holds.front().first) {
            rt::log("PUNCHOUT_MAIN_HOLD: the main thread holds for %u ms", main_holds.front().second);
            std::this_thread::sleep_for(std::chrono::milliseconds(main_holds.front().second));
            main_holds.erase(main_holds.begin());
        }
        const unsigned player_mode = scripted_player2 ? 1 : settings.second_player;
        if (display) {
            if (player_mode == 2) display->set_player_controllers(settings.controller2, "");
            else display->set_player_controllers(settings.controller1, player_mode == 1 ? settings.controller2 : "");
            display->set_input_thresholds(settings.stick_threshold, settings.trigger_threshold, settings.pointer_deadzone);
            display->set_rumble_strength(settings.rumble_strength);
            // (One player: every controller is theirs. Player one at the keyboard: the first controller is player two's.)
            display->set_players(settings.second_player == 2 ? 1 : 0, settings.second_player == 1 ? 1 : 0);
            display->set_stick_as_cross(settings.stick_as_cross, settings.stick_one_way);
        }
        punchout::g_nunchuk.store(settings.nunchuk, std::memory_order_relaxed);
        punchout::g_balance_board.store(settings.balance_board, std::memory_order_relaxed);
        if (display && menu)
            punchout::do_host_keys(
                [&](punchout::Control c) {
                    return host_keys.pressed(settings, c, display->buttons(), [&](const std::string& key) { return display->key_down(display->key_code(key.c_str())); },
                                             !menu->is_active());
                },
                *menu);
        // Another sound device plays at once, another latency as the menu closes (the slider passes through every value).
        if (audio && !(menu && menu->is_open() && settings.sound_latency_ms != audio->latency_ms()) &&
            (settings.sound_device != audio->device() || settings.sound_latency_ms != audio->latency_ms()))
            audio->choose(settings.sound_device, settings.sound_latency_ms);
        if (audio) audio->set_shape({settings.mono, settings.night_mode, int(settings.balance) - 100});
        if (audio) audio->set_volume(settings.volume, settings.muted || (settings.mute_unfocused && display && display->sdl_window() && !display->focused()));
        const auto keep_window = [&] {
            // (By the file worker, after any save the menu asked for first, which it would otherwise overwrite.)
            if (follow_window())
                qilin::rt::file_worker().post([settings_folder = data, settings_copy = settings] {
                    if (!punchout::save_settings(settings_folder, settings_copy))
                        qilin::rt::log("settings: the window's size and place not kept for the next start");
                });
        };
        {
            static auto next_look = std::chrono::steady_clock::time_point{};
            if (const auto t = std::chrono::steady_clock::now(); display && t >= next_look) {
                next_look = t + std::chrono::seconds(1);
                follow_window();
            }
        }
        main_doing("reading the window's events and the controllers");
        bool closing = display && !display->poll();
        if (lost_while_held) throw qilin::host::DeviceLost{lost_while_held};
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        // The system is short of memory (Android asks at each way into the background too), and ends the apps that
        // hold the most: what is only kept for later goes back to it.
        if (display && display->take_low_memory()) {
            if (renderer) renderer->give_back_memory();
#if defined(QILIN_ANDROID)
            (void)mallopt(M_PURGE, 0);  // (what the game's own allocations left free)
#endif
        }
#endif
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        // Swiped away while it is in the background (Android gives it some five seconds then): a save under way is let
        // finish, and the program ends (end_now, below).
        if (closing && display->in_background()) closing_away = true, closing = false;
        if (end_now) closing = true;
#endif
        if (const bool asked = g_host_quit.load() > 0;
            (asked || closing) && !end_now && finish_save_first(asked ? std::chrono::milliseconds(2500) : std::chrono::milliseconds(5000))) {
            // (the game runs on; the passes below draw it)
        } else if (save_deadline ? end_now || std::chrono::steady_clock::now() >= *save_deadline || !punchout::save_under_way(std::chrono::milliseconds(500))
                                 : asked || closing) {
            if (menu) menu->save_if_open();  // (the menu's changes were lost when the window closed over it)
            keep_window();
            // The window goes at once: what is still written (a save, the compiled pipelines) is finished behind it.
            if (display && display->sdl_window()) SDL_HideWindow(static_cast<SDL_Window*>(display->sdl_window()));
            rt::log(asked ? "asked to end (Ctrl+C, the console or the session closing)" : "window closed");
            if (audio) audio->set_paused(true);  // (fades out rather than stopping in the middle of a waveform)
            punchout::finish_saves();  // (a save the game is writing finishes first: nand.cpp)
            finish_dumps();
            if (menu) menu->finish_pending_capture();
            punchout::before_exit();
            qilin::rt::flush_log();
            std::fflush(nullptr);
            std::_Exit(0);  // guest threads are parked on host threads: no static destructors
        }
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        // The app in the background (the display saw it at its poll): its sound pauses, the controls let go and
        // nothing is drawn (the system allows no GPU work there). A save under way is let finish first, three
        // seconds at the most (background.hpp); then the game parks at its next retrace with its time stopped
        // (os.hpp). In front again, it goes on where it was (the display makes its images again at the next
        // present). The settings menu, if open, keeps its own pause.
        if (display) {
            const punchout::Background::Act act = background.look(
                {display->in_background(), punchout::save_under_way(std::chrono::milliseconds(500)), punchout::game_parked(), SDL_GetTicks()});
            if (act.enter) {  // (the menu's changes are saved already: set_background_step)
                punchout::g_controls.drop();
                punchout::g_controls2.drop();
                display->rumble(false);
                if (audio) audio->set_paused(true);
            }
            if (act.go_on) rt::log("the app is in the background while the game is saving: it finishes first");
            if (act.park) punchout::request_background_pause(true);
            if (act.finish) {
                if (!punchout::wait_for_saves(std::chrono::seconds(1))) rt::log("in the background: the game's save is still being written");
                if (renderer) renderer->save_now();  // (the pipelines made since the cache was last written)
                rt::flush_log();
            }
#if defined(QILIN_IOS)
            // (Also with the app gone and back within one poll, which nothing here saw.)
            if (act.over || !display->in_background()) qilin::host::ios::background_time(false);
#endif
            if (act.back) {
                punchout::request_background_pause(false);
                if (audio && !focus_paused) audio->set_paused(false);
            }
            if (closing_away && !background.going_on()) end_now = true;  // (at the next pass, above)
            if (display->in_background()) {
                // The save's frames are taken, as the game waits once two are queued, and drawn on the
                // way back: textures and copies later frames use come with them.
                if (!away_frames.empty() || background.going_on())
                    while (auto f = punchout::gx::next_frame(0)) away_frames.push_back(std::move(f));
                SDL_Delay(background.going_on() ? 5 : 50);  // the system suspends the app meanwhile: this only runs on the way in and out
                continue;
            }
        }
#endif
        // A wireless controller's battery running low: said once (in the hint's place), a minute or so
        // before the controller goes, where the controller tells its charge.
        if (display && menu && display->sdl_window()) {
            static auto next_battery = std::chrono::steady_clock::time_point{};
            static std::vector<SDL_JoystickID> warned;
            if (const auto now = std::chrono::steady_clock::now(); now >= next_battery) {
                next_battery = now + std::chrono::seconds(30);
                // Each player's battery for the game's own remote (WPADGetInfo: the HOME Button Menu's
                // bars), from the controller at their place (one player with none chosen: the lowest).
                const unsigned two = settings.second_player;
                const bool chosen_here = !settings.controller1.empty() && display->pad_connected(0);
                const int place1 = two == 0 || two == 3 ? (chosen_here ? 0 : -1) : two == 1 ? 0 : -2, place2 = two == 1 ? 1 : two == 2 ? 0 : -2;
                punchout::g_battery[0].store(place1 >= -1 ? display->pad_battery(place1) : -1, std::memory_order_relaxed);
                punchout::g_battery[1].store(place2 >= 0 ? display->pad_battery(place2) : -1, std::memory_order_relaxed);
                int count = 0;
                if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
                    for (int i = 0; i < count; ++i) {
                        int percent = -1;
                        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
                        const bool low = pad && SDL_GetGamepadPowerInfo(pad, &percent) == SDL_POWERSTATE_ON_BATTERY && percent >= 0 && percent <= 10;
                        const bool said = std::find(warned.begin(), warned.end(), ids[i]) != warned.end();
                        if (low && !said) {
                            warned.push_back(ids[i]);
                            const char* name = SDL_GetGamepadName(pad);
                            menu->notify(std::string(name ? name : "A controller") + ": its battery is low (" + std::to_string(percent) + "%).", 10000);
                            rt::log("controllers: \"%s\" battery at %d%%", name ? name : "a controller", percent);
                        } else if (!low && said && percent > 20) {
                            std::erase(warned, ids[i]);  // (charged again: said again next time)
                        }
                    }
                    SDL_free(ids);
                }
            }
        }
        // A controller that was playing unplugged (its battery, a cable): the settings menu opens over
        // the paused game, as a console stops for a Wii Remote that goes, rather than the fight going
        // on without the player ([controls] pause_on_disconnect).
        if (display && menu) {
            const int joined = display->joined_pads();
            if (joined < joined_pads) menu->stop_count();  // (the seconds before the game goes on: not without the player)
            joined_pads = joined;
            switch (lost_pads.step(joined, settings.pause_on_disconnect && !punchout::replay(), menu->is_active(), menu->is_open(), menu->untouched())) {
            case punchout::LostPads::Act::open:
                rt::log("a controller that was playing was disconnected: the settings menu opens (pause_on_disconnect)");
                menu->request_toggle();
                menu->notify("A controller was disconnected: the game is paused. It goes on by itself once the controller is back and a button pressed.");
                break;
            case punchout::LostPads::Act::close:
                rt::log("the controller is back: the game goes on");
                menu->request_toggle();
                menu->notify("The controller is back.", 3000);
                break;
            case punchout::LostPads::Act::none: break;
            }
            if (!menu->is_active() && !punchout::replay()) {
                for (int place = 0; place < 2; ++place) {
                    const uint32_t id = display->pad_id(place);
                    const int player = settings.second_player == 0 || !id ? 0 : settings.second_player == 1 ? place + 1 : place == 0 ? (settings.second_player == 3 ? 1 : 2) : 0;
                    if (const std::string said = pad_news.look(unsigned(place), id, id ? display->player_controller_name(place) : "", -1, false, player); !said.empty())
                        menu->notify(said, 6000);
                }
                if (const char* const said = pad_news.another(joined, settings.second_player == 0)) menu->notify(said, 10000);
            }
        }
        // The computer slept (a laptop's lid): the player isn't thrown back into the fight ([controls] pause_asleep).
        // Or its screens went dark (a laptop in modern standby, whose clocks may not show it). A phone's or
        // tablet's app is paused by the system itself.
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        const bool slept = sleep_watch.woke(qilin::host::slept_ms()), dark = qilin::host::take_screen_dark();
        if (display && menu && (slept || dark) && settings.pause_asleep && !menu->is_active() && !punchout::replay()) {
            rt::log(slept ? "the computer slept: the settings menu opens (pause_asleep)" : "the screens went dark: the settings menu opens (pause_asleep)");
            menu->request_toggle();
            menu->notify("The computer slept: the game is paused. Close this menu (Esc) to go on.");
        }
#endif
        // Full screen as last left (F11, Alt+Enter), kept for the next start.
        if (display && display->take_fullscreen_changed() && display->fullscreen() != settings.fullscreen) {
            settings.fullscreen = display->fullscreen();
            // (By the file worker: its sync held up this thread, which presents.)
            qilin::rt::file_worker().post([settings_folder = data, settings_copy = settings] {
                if (!punchout::save_settings(settings_folder, settings_copy))
                    qilin::rt::log("settings: full screen not kept for the next start: %s %s",
                                   qilin::utf8_path(punchout::settings_file(settings_folder)).c_str(),
                                   settings_copy.save_allowed ? "can't be written (a read-only or full folder?)"
                                                              : "is left as it was this run (it couldn't be read or backed up at the start)");
            });
        }
        if (menu) {
#if defined(QILIN_ANDROID)
            if (punchout::android_touch::take_menu_request()) menu->request_toggle();  // (the app's Settings button)
#endif
            main_doing("drawing the menu or the overlay");
            menu->tick();
            // A save that couldn't be written (nand.cpp): on screen, with what to do about it.
            if (const std::string warning = punchout::take_save_warning(); !warning.empty()) menu->notify(warning, 30000);
            menu->disc_away(punchout::disc_folder_away());
            if (renderer)
                if (const std::string notice = renderer->take_notice(); !notice.empty()) menu->notify(notice, 20000);
#if defined(QILIN_ANDROID)
            // The open menu has every touch: the overlay hides, and holds nothing for the game.
            punchout::android_touch::update_ui(menu->is_active(), menu->is_active());
            punchout::android_touch::stick_one_way(settings.stick_one_way);
#endif
            if (menu->quit_requested() && !save_deadline && !finish_save_first(std::chrono::milliseconds(5000))) {
                keep_window();
                // The window goes at once: what is still written (a save, the compiled pipelines) is finished behind it.
                if (display && display->sdl_window()) SDL_HideWindow(static_cast<SDL_Window*>(display->sdl_window()));
                rt::log("quit from the settings menu");
                if (audio) audio->set_paused(true);  // (faded out)
                punchout::finish_saves();
                finish_dumps();
                if (menu) menu->finish_pending_capture();
                punchout::before_exit();
                qilin::rt::flush_log();
                std::fflush(nullptr);
                std::_Exit(0);
            }
            if (menu->take_controls_changed()) look_up_controls();
            if (menu->take_reload_textures()) apply_texture_packs(true);  // (read now; drawn from once the menu closes)
            qilin::host::rest_screen(menu->is_open() || focus_paused);  // (the game and its sound wait: the screen may go off)
            // (The device asked for silence for as long as the menu stood open, and kept the sound chip awake.
            // The first touch starts it again, before the menu can be closed.)
            if (const bool alone = menu->left_alone() || focus_paused; menu->is_open() ? alone != sound_rests : sound_rests) {
                sound_rests = menu->is_open() && alone;
                if (audio) audio->set_paused(sound_rests || focus_paused);
            }
            if (menu->is_open()) {  // the game is parked: the last picture, with the menu over it
                display->set_cursor_hidden(false);
                mouse_moved_at = std::chrono::steady_clock::now();
                // (What is held as the seconds before the game goes on are over is play: the guard is up.)
                if (menu && menu->counting()) let_go = {};
                else let_go.ask();
                punchout::g_controls.drop();
                punchout::g_controls2.drop();
                display->rumble(false);
                if (menu->resting()) {  // nothing to show anew: until the next input, or its next look
                    display->rest(100);
                    last = std::chrono::steady_clock::now();
                    continue;
                }
                display->present_again();
                if (!settings.vsync) SDL_Delay(8);  // without vsync the menu needn't spin
                last = std::chrono::steady_clock::now();
                continue;
            }
        }
#if !defined(QILIN_IOS)  // (iPadOS: out of the front is the background, above)
        // [display] pause_unfocused: another window (Android: another app) has the focus, the game parks (its time stopped,
        // its sound paused) as for the menu, the last picture kept on screen; back when it has the
        // focus again (the controls held then are let go first).
        if (display && display->sdl_window()) {
            // (Not while a save is let finish before the end or a restart: it never would.)
            // (Not before the first picture: it would stand on a black screen, with nothing to say why.)
            const bool away = settings.pause_unfocused && !display->focused() && !punchout::replay() && !save_deadline && !(menu && menu->restarting()) &&
                              (focus_paused || g_pictures_shown);
            if (away != focus_paused) {
                focus_paused = away;
                punchout::request_focus_pause(away);
                if (audio) audio->set_paused(away);
#if defined(QILIN_ANDROID)
                if (menu) menu->pause_note(away ? "Paused: another app is in front. Touch the picture to go on." : "");
#else
                if (menu) menu->pause_note(away ? "Paused: another window is in front." : "");
#endif
                rt::log(away ? "the window lost the focus: the game is paused (pause_unfocused)" : "the window has the focus: the game goes on");
            }
            if (focus_paused || (menu && menu->player_paused())) {  // (and the Pause key's pause, menu.hpp)
                // (What is held as the seconds before the game goes on are over is play: the guard is up.)
                if (menu && menu->counting()) let_go = {};
                else let_go.ask();
                punchout::g_controls.drop();
                punchout::g_controls2.drop();
                display->rumble(false);
                if (!menu || !menu->is_open()) {
                    display->present_again();
                    display->rest(500);  // (a still picture: twice a second, and at once when something comes)
                    continue;
                }
            }
        }
#endif
        // The system's cursor while the game plays (hide_cursor): the game draws its own pointer, and the
        // cursor over it sat in the middle of a fight. Shown again while the menu is open.
        if (display && display->sdl_window()) {
            const bool idle = std::chrono::steady_clock::now() - mouse_moved_at > std::chrono::seconds(2);
            display->set_cursor_hidden(settings.hide_cursor == punchout::HideCursor::always ||
                                       (settings.hide_cursor == punchout::HideCursor::idle && idle && display->focused()));
        }
        if (renderer) renderer->set_anisotropy(settings.anisotropy);  // the menu's, once it's closed (unchanged: nothing to do)
        if (renderer) renderer->set_lod_bias(float(settings.lod_bias) / 4.0f);
        if (renderer) renderer->set_true_color(settings.true_color);
        if (renderer) renderer->set_msaa(settings.msaa);  // (applied at the next frame's start, when changed)
        if (renderer) renderer->set_fsr3(settings.fsr3, settings.fsr3_frame_generation, float(settings.sharpness) / 100.0f);
        apply_texture_packs();
        if (display) {  // the picture's shape and the HUD's place, as they are now (auto: the window's own)
            int ww = 0, wh = 0;
            if (auto* w = static_cast<SDL_Window*>(display->sdl_window())) SDL_GetWindowSizeInPixels(w, &ww, &wh);
            punchout::enhance::set_aspect(punchout::aspect_ratio(settings, wh > 0 ? float(ww) / float(wh) : console_shape, console_shape), console_shape, settings.hud);
            // The window's safe area (a phone's notch or rounded corners): the HUD kept inside it.
            float safe_x = 0, safe_y = 0;
            if (auto* sw = static_cast<SDL_Window*>(display->sdl_window())) {
                int lw = 0, lh = 0;
                SDL_Rect safe{};
                if (SDL_GetWindowSize(sw, &lw, &lh) && SDL_GetWindowSafeArea(sw, &safe))
                    punchout::enhance::safe_area_insets(lw, lh, safe.x, safe.y, safe.w, safe.h,
                                                        punchout::aspect_ratio(settings, wh > 0 ? float(ww) / float(wh) : console_shape, console_shape),
                                                        settings.scaling == qilin::host::Scaling::stretch, safe_x, safe_y);
            }
            punchout::enhance::set_hud_insets(settings, safe_x, safe_y);
        }
        if (!punchout::replay()) {  // the practice speed, and the controls held shown over the picture
            punchout::set_game_speed(menu && menu->practising() ? int(settings.practice_speed) : 100);
            punchout::interp::set_game_percent(punchout::game_speed());
            if (menu) menu->set_held(punchout::g_controls.load(), punchout::g_player2.load() ? punchout::g_controls2.load() : 0, punchout::g_player2.load());
        }
        punchout::g_speakers_on = settings.speaker;  // (read by the guest's sound thread: a bool, set from here alone)
        if (!punchout::replay()) map_input(player_mode);  // (without a display, --headless: the scripted presses and pointer alone)
        if (!renderer) {  // headless: nothing shows the frames, so they're only waited for, not converted
            if (replay_ended.load(std::memory_order_acquire)) {  // PUNCHOUT_REPLAY_RETRACES: nothing left to show, so out (it went on for ever)
                punchout::before_exit();
                rt::flush_log();
                std::fflush(nullptr);
                std::_Exit(0);
            }
            if (audio) report_timing(nullptr, nullptr, audio.get());  // (PUNCHOUT_AUDIO: the sound queue's numbers)
            uint32_t xfb, w, h;
            punchout::take_xfb(&sequence, 10, xfb, w, h);
            continue;
        }
        // PUNCHOUT_SPECIALIZE_FROM=<seconds of game time>: the ubershader until
        // then (for comparing the two on the same scene).
        static const double specialize_from = [] {
            return rt::env_finite_real("PUNCHOUT_SPECIALIZE_FROM").value_or(-1.0);
        }();
        if (specialize_from >= 0) renderer->set_specialization(punchout::frame_count() / 60.0 >= specialize_from);
        // The frame rate (interp.hpp): the game's own, or pictures between its frames at the
        // display's rate (or as fast as they draw, without vsync). The display's refresh as last
        // looked at (below), or PUNCHOUT_PRESENT_HZ's stand-in.
        // A number of the player's own (custom) is the rate presents are made at instead; with vsync no
        // more than the display's, which its phases then step by.
        const double display_hz = present_hz_override > 0 ? present_hz_override : punchout::g_display_hz.load(std::memory_order_relaxed);
        const bool vsync_now = display && display->sdl_window() && display->picture().vsync;
        double own_hz = double(settings.frame_rate_hz);
        if (settings.frame_rate != punchout::FrameRate::custom || (vsync_now && display_hz > 0 && own_hz > display_hz + 0.5)) own_hz = display_hz;
        {  // (what the GPU can't do of them is given up for a while: between_load.hpp)
            static std::pair<punchout::FrameRate, unsigned> chosen{settings.frame_rate, settings.frame_rate_hz};
            if (const std::pair now{settings.frame_rate, unsigned(settings.frame_rate_hz)}; now != chosen) chosen = now, g_between_load.reset();
        }
        const bool any_rate = settings.frame_rate == punchout::FrameRate::unlimited;
        const double full_hz = any_rate ? 120.0 : own_hz;
        const bool asked = !punchout::phone::ease_off() && punchout::interp::supported() && settings.frame_rate != punchout::FrameRate::original && display && display->sdl_window() &&
                           !punchout::replay() && full_hz > 60.5;
        g_between_asked = {asked ? renderer.get() : nullptr, full_hz};
        const unsigned share = any_rate ? 1 : g_between_load.share();
        const bool custom_rate = settings.frame_rate == punchout::FrameRate::custom || share > 1;  // (paced by the clock below)
        own_hz /= share;
        const double present_hz = own_hz;
        if (punchout::interp::supported())
            punchout::interp::set_frame_rate(g_between_load.off() || punchout::phone::ease_off() ? punchout::FrameRate::original
                                             : share > 1 ? punchout::FrameRate::custom : settings.frame_rate, present_hz);
        // (At the display's rate on a display no faster than the game there is nothing to put
        // between: the frames as they come, with no tick of latency added.)
        const bool between = !punchout::replay() && punchout::interp::between_frames() && (punchout::interp::unlimited() || present_hz > 60.5);
        punchout::set_show_at_once(settings.low_latency);
        punchout::set_late_reads(settings.late_read && !between && !(menu && menu->is_active()));
        if (between != was_between) {
            renderer->discard_held();
            beat.forget(), seen_at.forget(), next_present_ns = 0;
            rt::log(between ? "frame rate: pictures between the game's frames (%s)" : "frame rate: the game's own%s",
                    !between ? "" : punchout::interp::unlimited() ? "unlimited, no vsync" : punchout::interp::custom() ? "a number of the player's own" : "the display's refresh rate");
            was_between = between;
        }
        if (display->sdl_window() && punchout::interp::unlimited() && display->picture().vsync) {  // unlimited presents without waiting for the retrace
            qilin::host::Picture p = display->picture();
            p.vsync = false;
            display->set_picture(p);
            was_unlimited = true;
        } else if (!punchout::interp::unlimited() && was_unlimited) {  // and back to the settings' own
            display->set_picture(punchout::picture_of(settings));
            was_unlimited = false;
        }
#if defined(QILIN_ANDROID)
        constexpr unsigned look_ms = 4;
#else
        static const unsigned look_ms = punchout::prompt_ways() & 4 ? 1 : 4;  // (each pass looks at the input)
#endif
        bool frame_came = false, picture_drawn = false;
        main_doing("waiting for the game's frame, or drawing it");
        // PUNCHOUT_LEAVE_OUT=1: pictures left out wherever a newer one waits, 0: none (tests).
        static const int leave_asked = [] { const char* e = std::getenv("PUNCHOUT_LEAVE_OUT"); return e && *e ? int(*e != '0') : -1; }();
        static punchout::PictureSkip picture_skip;
        static std::unordered_map<uint32_t, bool> fb_left_out;  // the frame buffers whose last frame wasn't drawn: theirs is an older picture
        const bool leaving = !between && !punchout::replay() && (leave_asked >= 0 ? leave_asked == 1 : settings.keep_speed && g_slow_card.slow());
        punchout::gx::set_frames_ahead(leaving ? punchout::PictureSkip::kFramesAhead : 2);
        // Draw what the guest recorded, then show what VI shows.
        looked_ns = clock_ns();
        for (int i = 0; i < 2; ++i)  // what's queued (two at most), then on to showing
            if (auto f = waiting_frame ? std::move(waiting_frame) : !away_frames.empty() ? take_away() : punchout::gx::next_frame(between ? 0 : i == 0 ? look_ms : 0, vi_ahead)) {
                if (of_lost_device(f)) continue;
                for (const auto& c : f->copies)
                    if (c.to_xfb) xfb_widening[c.dest & 0x1FFFFFFFu] = f->widening, xfb_serial[c.dest & 0x1FFFFFFFu] = f->serial;
                const uint64_t drawn_serial = f->serial;
                if (between) {  // drawn as ever, and kept: the pictures until the next one are blended towards it
                    if (f->captured) rt::log("PUNCHOUT_DFF: no picture of the captured frame while pictures between frames are on (frame_rate)");
                    const uint64_t ended_ns = f->ended_ns;
                    renderer->render_held(std::move(f));
                    punchout::latency::frame_drawn(drawn_serial);
                    punchout::frame_drawn(drawn_serial);
                    first_frame_drawn();
                    beat.frame(ended_ns, punchout::interp::tick_ns()), frame_came = picture_drawn = true;
                    continue;
                }
                const auto note_left_out = [&](bool left) {
                    for (const auto& c : f->copies)
                        if (c.to_xfb) fb_left_out[c.dest & 0x1FFFFFFFu] = left;
                };
                if (picture_skip.leave_out(leaving, punchout::gx::frames_waiting()) && renderer->leave_out(*f)) {
                    picture_skip.left_out();
                    note_left_out(true);
                    punchout::gx::recycle_frame(std::move(f));
                    --i;
                    continue;
                }
                picture_skip.drawn(), picture_drawn = true;
                note_left_out(false);
                renderer->render(*f);
                punchout::latency::frame_drawn(drawn_serial);
                punchout::frame_drawn(drawn_serial);
                first_frame_drawn();
                if (hashes && display) {  // PUNCHOUT_PICTURE_HASHES: each frame's own picture (its last copy to an XFB)
                    const punchout::gx::Copy* last_copy = nullptr;
                    for (const auto& c : f->copies)
                        if (c.to_xfb) last_copy = &c;
                    if (const qilin::host::Image* x = last_copy ? renderer->xfb(last_copy->dest) : nullptr) {
                        renderer->set_shown(x);
                        display->present_image(x->image, x->view, x->width, x->height, aspect_for(last_copy->dest), x->height / renderer_scale);
                        hashes->picture(f->retrace, f->serial, display->read_back());
                    }
                }
                if (f->captured && display) {  // PUNCHOUT_DFF: our picture of the captured frame, beside it
                    for (const auto& c : f->copies)
                        if (const qilin::host::Image* x = c.to_xfb ? renderer->xfb(c.dest) : nullptr) {
                            renderer->set_shown(x);
                            display->present_image(x->image, x->view, x->width, x->height, aspect_for(c.dest), x->height / renderer_scale);
                            const std::vector<uint8_t> px = display->read_back();
                            std::string name = qilin::utf8_path(rt::environment_path("PUNCHOUT_DFF"));
                            name = name.substr(0, name.rfind('@')) + ".ppm";
                            if (rt::write_ppm(qilin::native_path(name), px, 1280, 720, 1280, 720))
                                rt::log("PUNCHOUT_DFF: our picture of the frame: %s", name.c_str());
                            else
                                rt::log("PUNCHOUT_DFF: can't write %s", name.c_str());
                        }
                }
                renderer->finished(std::move(f));  // (kept for FSR 3's motion, else back to the recorder)
            }
            else break;
        if (picture_drawn && !punchout::replay()) {  // one long frame, and what the time went on (watch.hpp)
            const punchout::gx::RecorderStats& g = punchout::gx::recorder_stats();
            const auto rd = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
            if (const auto h = hitches.picture(uint64_t(clock_ns()), {rd(g.gpu_wait_ns), rd(g.render_ns), rd(g.decode_ns), rd(g.record_ns)}); h.cause != punchout::Hitches::none) {
                char more[48] = "";
                if (h.unsaid) std::snprintf(more, sizeof more, " (and %u before it)", h.unsaid);
                rt::log("a picture came after %u ms%s; %u ms of it: %s", h.ms, more, h.its_ms, punchout::Hitches::words(h.cause));
            }
        }
        if (replay_ended.load(std::memory_order_acquire)) {  // the frames drawn before the end, then out
            if ((waiting_frame = punchout::gx::next_frame(500))) continue;
            rt::log("PUNCHOUT_REPLAY_RETRACES: every frame shown");
            finish_dumps();
            if (menu) menu->finish_pending_capture();
            punchout::before_exit();
            qilin::rt::flush_log();
            std::fflush(nullptr);
            std::_Exit(0);
        }
        // Every second: the retrace rate follows the display (it may have moved, or changed mode).
        if (display) {
            static auto next_match = std::chrono::steady_clock::time_point{};
            if (const auto t = std::chrono::steady_clock::now(); t >= next_match) {
                next_match = t + std::chrono::seconds(1);
#if defined(QILIN_ANDROID)
                wish_refresh(settings.frame_rate != punchout::FrameRate::original,
                             settings.frame_rate == punchout::FrameRate::custom ? double(settings.frame_rate_hz) : 0.0, 60);
#endif
                match_retrace_to_display(*display);
            }
        }
        // Every second: where a frame's time goes, for the F3 readout; every
        // 5 s, the log has it with how evenly frames reached the screen.
        if (display) report_timing(display.get(), menu.get(), audio.get());
        main_doing("showing a picture (the display, or its driver)");
        uint32_t xfb, w, h;
        const bool vi_new = punchout::take_xfb(&sequence, 0, xfb, w, h);
        // (A frame that came since the look above, handed over at once: drawn first, its picture is the one to show.)
        if (vi_new && !between && !waiting_frame && (waiting_frame = punchout::gx::next_frame(0))) {
            --sequence;
            continue;
        }
        if (vi_new) vi_xfb = xfb, vi_h = h;
        if (vi_new && !between && fb_left_out[xfb & 0x1FFFFFFFu]) continue;  // (left out: the picture there is stays)
        // Pictures between frames (Mario Kart's pacing): one a pass, each at the phase of the
        // moment it will be seen, from the frame before (just above 0) to the newest (1, a tick
        // after it came). Not while VI shows nothing or before a frame is held: then, and at the
        // game's own rate, the path below, which shows each frame as VI shows it and nothing else.
        const punchout::gx::Frame* newest = between ? renderer->held() : nullptr;
        bool presented = false;
        if (newest && vi_xfb) {
            const bool vsynced = display->sdl_window() && display->picture().vsync;
            uint64_t now = clock_ns(), seen = now;
            const punchout::interp::SeenAt seen_before = seen_at;  // (a pass that shows nothing takes no vblank)
            if (punchout::interp::unlimited()) {
                // as fast as they draw
            } else if (vsynced && !(custom_rate && (display_hz <= 0 || own_hz < display_hz - 0.5))) {
                // The present itself waits for the display; the picture is seen at the next vblank.
                uint64_t vblank = 0, period = 0;
                // The first vblank from now: DWM's may be one still ahead (priority.cpp), which is that one
                // itself, not a refresh after it (that put every picture's phase a whole refresh late).
                if (punchout::display_vblank(vblank, period) && period)
                    seen = seen_at(now >= vblank ? vblank + ((now - vblank) / period + 1) * period : vblank - (vblank - now) / period * period, period);
            } else {
                // No vsync, or no window: a clock at the display's rate (60 if that isn't known).
                const uint64_t period = static_cast<uint64_t>(1e9 / (present_hz > 0 ? present_hz : 60.0));
                if (next_present_ns == 0 || now > next_present_ns + 4 * period) next_present_ns = now;  // the start, or after a stall
                // Until the present: a frame that comes meanwhile is drawn at once (the pass
                // again, the present still at its time). That wait may end half a millisecond late.
                if (now + 1'500'000 < next_present_ns && (waiting_frame = punchout::gx::next_frame(unsigned((next_present_ns - now - 500'000) / 1'000'000)))) continue;
                looked_ns = now = clock_ns();
                if (now < next_present_ns) qilin::rt::sleep_until(std::chrono::steady_clock::time_point(std::chrono::nanoseconds(next_present_ns)));
                seen = next_present_ns;
                next_present_ns += period;
            }
            // (At the frame before itself, or before that: just past it.)
            const double phase = std::max(1.0 / 64.0, beat.phase(std::min(looked_ns, seen), seen, punchout::interp::tick_ns(), punchout::interp::steps()));
            const qilin::host::Image* x = phase < 1.0 ? renderer->render_between(float(phase)) : nullptr;
            float picture_aspect = console_shape * newest->widening;
            if (!x) {  // the newest frame itself (its phase has come, or it can't be blended): its own picture
                uint32_t at = vi_xfb;
                for (const auto& c : newest->copies)
                    if (c.to_xfb) at = c.dest;
                x = renderer->xfb(at);
                if (!x) x = renderer->xfb(vi_xfb), picture_aspect = aspect_for(vi_xfb);
                shown_phase = 1.0;
            } else {
                shown_phase = phase;
            }
            if (!x) seen_at = seen_before;
            if (!x) {  // (no picture of it yet: frames aren't waited for above, so not a spin)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            renderer->set_shown(x);  // (kept for the menu: renderer.hpp)
            presented = display->present_image(x->image, x->view, x->width, x->height, picture_aspect, vi_h ? vi_h : x->height / renderer_scale);
            if (presented) punchout::latency::presented(newest->serial);  // (blended or whole, the newest frame is in it)
            if (presented && std::exchange(starting, false)) {
                std::error_code ec;
                std::filesystem::remove(starting_file, ec);
            }
            shown_image = x;
            if (presented) ++g_pictures_shown;
            else seen_at = seen_before;
            if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
            if (presented && frame_came) steer_to_vblank();
        } else {
            if (!vi_new) {
                if (between) std::this_thread::sleep_for(std::chrono::milliseconds(1));  // (frames aren't waited for above)
                continue;
            }
            shown_phase = 1.0;
            if (const qilin::host::Image* x = xfb ? renderer->xfb(xfb) : nullptr) {
                renderer->set_shown(x);  // (kept for the menu: renderer.hpp)
                if (const uint64_t retrace = punchout::last_retrace_ns(); retrace && settings.low_latency && (punchout::prompt_ways() & 8)) {  // (prompt.hpp)
                    const int64_t now = clock_ns(), at = even_show.at(int64_t(retrace), now);
                    if (at > now) qilin::rt::sleep_until(std::chrono::steady_clock::time_point(std::chrono::nanoseconds(at)));
                } else
                    even_show.forget();
                presented = display->present_image(x->image, x->view, x->width, x->height, aspect_for(xfb), h);
                if (const auto it = xfb_serial.find(xfb & 0x1FFFFFFFu); presented && it != xfb_serial.end())
                    punchout::latency::presented(it->second);
                shown_image = x;
                if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
                if (presented) steer_to_vblank();
            } else {
                // (Just after a lost device: this frame buffer's picture isn't drawn again yet, and memory has none of it.)
                if (!losses.empty() && punchout::frame_count() - drawing_again_at < 60) continue;
                uint64_t s2 = sequence - 1;
                if (punchout::take_frame(&s2, 0, rgba, w, h)) {
                    if (renderer) renderer->set_shown(nullptr);
                    presented = display->present(w, h, rgba.data(), console_shape, h);
                    shown_image = nullptr, shown_w = w, shown_h = h;
                    if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
                }
            }
        }
        // The input again straight after the present: with vsync it waits up to a refresh for the
        // display, and a press made meanwhile reached the game only at the next pass's poll.
        // (PUNCHOUT_INPUT_REREAD=0 leaves it out, to measure what it saves: latency.hpp.)
        if (presented && display && !punchout::replay() && punchout::latency::reread() && display->resample())
            map_input(scripted_player2 ? 1 : settings.second_player);
        if (presented && !dump.empty() && ++shown % every == 0 && punchout::frame_count() / 60.0 >= dump_from) {
            // (Read back here; written on the dump's own thread: DumpWriter.)
            const auto write = [&](const char* name, std::vector<uint8_t> px, double phase) {
                g_dump_writer->put(name, std::move(px), sequence, punchout::frame_count() / 60.0, phase);
            };
            char name[80];
            std::snprintf(name, sizeof name, "frame%05llu.ppm", static_cast<unsigned long long>(shown / every));
            write(name, display->read_back(), shown_phase);
            // PUNCHOUT_DUMP_BURST=n, with pictures between frames: the same two frames at phases 1/n
            // to n/n as well (whatever the clock says), for comparing a picture between with its
            // neighbours: frame00012_1of4.ppm ... The last is the newest frame itself. (Mario Kart's.)
            if (const punchout::gx::Frame* kept = between && dump_burst > 1 && vi_xfb ? renderer->held() : nullptr) {
                for (uint32_t k = 1; k <= dump_burst; ++k) {
                    const double phase = double(k) / double(dump_burst);
                    const qilin::host::Image* x = k < dump_burst ? renderer->render_between(float(phase)) : nullptr;
                    const bool blended = x != nullptr;
                    if (!x) {
                        uint32_t at = vi_xfb;
                        for (const auto& c : kept->copies)
                            if (c.to_xfb) at = c.dest;
                        x = renderer->xfb(at);
                    }
                    if (!x) break;
                    renderer->set_shown(x);
                    if (!display->present_image(x->image, x->view, x->width, x->height, console_shape * kept->widening,
                                                vi_h ? vi_h : x->height / renderer_scale)) continue;
                    std::snprintf(name, sizeof name, "frame%05llu_%uof%u%s.ppm", static_cast<unsigned long long>(shown / every), k,
                                  dump_burst, blended || k == dump_burst ? "" : "_unblended");
                    write(name, display->read_back(), phase);
                }
            }
        }
    } catch (const qilin::host::DeviceLost& lost) {
        draw_again(lost.call);
    }
}

#if defined(QILIN_IOS)
namespace {
namespace fs = std::filesystem;

// The game's data on iPadOS. There's no command line: it's the one extracted
// disc in the app's Documents, where the Mac app's "Play on iPad" copies the
// folder the player chose (as Documents/<its name>/...) and the Files app
// shows it (On My iPad, Punch-Out). A folder is one if `qilin identify` would
// take it: sys/main.dol in it. Also taken: the folder of a disc's partitions
// (DATA/sys/main.dol inside: Dolphin's "Extract Entire Disc" makes one), and
// the disc's own sys and files copied straight into Documents. Names
// starting with a dot (the Mac's "._" files) are skipped. None, more than
// one, or one without the rest of the disc: a message saying what to do,
// and "Check again". Empty in the self test.
fs::path disc_folder_in(const fs::path& dir) {
    std::error_code ec;
    if (fs::is_regular_file(dir / "sys" / "main.dol", ec)) return dir;
    if (fs::is_regular_file(dir / "DATA" / "sys" / "main.dol", ec)) return dir / "DATA";
    return {};
}

std::string disc_in_documents() {
    const fs::path documents = qilin::host::ios::documents();
    for (;;) {
        std::vector<fs::path> found;
        std::error_code ec;
        if (const fs::path here = disc_folder_in(documents); !here.empty()) found.push_back(here);
        for (fs::directory_iterator it(documents, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = qilin::utf8_path(it->path().filename());
            if (name.empty() || name[0] == '.' || name == "sys" || name == "files" || name == "root" || name == "DATA") continue;
            std::error_code type_ec;
            if (!it->is_directory(type_ec)) continue;
            if (const fs::path disc = disc_folder_in(it->path()); !disc.empty()) found.push_back(disc);
        }
        std::sort(found.begin(), found.end());
        const auto shown = [&](const fs::path& p) {
            const fs::path rel = p.lexically_relative(documents);
            return rel.empty() || rel == "." ? std::string("the app's own folder") : qilin::utf8_path(rel);
        };
        std::string title, text;
        if (found.size() == 1) {
            const fs::path& disc = found[0];
            std::error_code e1, e2, e3;
            if (fs::is_regular_file(disc / "sys" / "boot.bin", e1) && fs::is_regular_file(disc / "sys" / "fst.bin", e2) &&
                fs::is_directory(qilin::disc_assets(disc), e3))
                return qilin::utf8_path(disc);
            title = "The disc isn't all there";
            text = shown(disc) + " has the game's main.dol but not the rest of the disc (sys/boot.bin, sys/fst.bin and files). Copy "
                   "the whole folder you extracted the disc into (the Files app: On My iPad, Punch-Out; a copy may still be on its "
                   "way), then press Check again.";
        } else if (found.empty()) {
            title = "No game data";
            text = "No extracted disc here yet. Punch-Out!! is built from your own disc (Europe/Australia, R7PP01, revision 1): the "
                   "folder you extracted it into with Dolphin, the one holding sys and files, goes in this app's folder. The Mac "
                   "app's \"Play on iPad\" copies it there; or use the Files app (On My iPad, Punch-Out). Then press Check again.";
        } else {
            title = "More than one disc";
            text = "There's more than one extracted disc in this app's folder:";
            for (const fs::path& f : found) text += " " + shown(f) + ",";
            text.back() = '.';
            text += " Leave only one there (the Files app: On My iPad, Punch-Out), then press Check again.";
        }
        if (qilin::host::ios::self_test()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: no game data: %s\n", text.c_str());
            return {};
        }
        if (!qilin::host::ios::ask(title.c_str(), text.c_str(), "Check again", "Quit")) {
            qilin::rt::flush_log();
            std::fflush(nullptr);
            std::_Exit(0);
        }
    }
}

std::string g_program, g_disc;
char* g_args[3];

}  // namespace

int main(int argc, char** argv) {
    qilin::host::ios::start("punchout.log", "punchout.old.log");
    qilin::rt::on_fatal(qilin::host::ios::show_fatal);
    g_disc = disc_in_documents();
    if (qilin::host::ios::self_test()) {
        // What the game needs of the system before its window: the guest's
        // 4 GB of address space (rt::init's), MEM1 and MEM2 backed in it.
        qilin::rt::GuestMemory memory;
        if (memory.reserve() && memory.commit(0x80000000u, 24u << 20) && memory.commit(0x90000000u, 64u << 20))
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: 4 GB reserved, MEM1 and MEM2 backed\n");
        else
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: can't reserve 4 GB of address space\n");
        qilin::host::ios::self_test_display();
    }
    g_program = argc > 0 && argv[0] ? argv[0] : "punchout";
    g_args[0] = g_program.data(), g_args[1] = g_disc.data(), g_args[2] = nullptr;
    // On a stack as large as Windows gives the desktop game (iOS gives the
    // main thread 1 MB): the renderer, the menu and MoltenVK's shader
    // translation run there.
    return qilin::host::ios::run_on_big_stack([](void*) {
        try {
            return run(2, g_args);
        } catch (const std::exception& e) {  // nothing may be thrown past the stack's switch
            qilin::rt::fatal(nullptr, "%s", e.what());
        } catch (...) {
            qilin::rt::fatal(nullptr, "an exception nobody caught");
        }
    }, nullptr, 16u << 20);
}
#endif

#if defined(QILIN_ANDROID)
// Android: GameActivity (tools/player-kit/android) passes the extracted disc's
// folder, which its launcher copied into the app's files. The game in
// landscape; the main loop's own pause in the background (SDL's would block
// this thread inside its event poll); a touch is the mouse too (the pointer,
// and the settings menu's clicks); a fatal error in a dialog before the app
// closes. Android starts this on a thread with a small stack: the game runs on
// one of 16 MB, as Windows gives the desktop game, with SDL's video started
// there (its window and Vulkan surface stay on that thread).
int main(int argc, char** argv) {
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
    qilin::rt::on_fatal([](const char* message) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Punch-Out!!", message, nullptr); });
    struct Start {
        int argc;
        char** argv;
        int result;
    } start{argc, argv, 1};
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) qilin::rt::fatal(nullptr, "can't set up the game's thread");
    const int sized = pthread_attr_setstacksize(&attr, 16u << 20);
    pthread_t thread;
    const int created = sized == 0 ? pthread_create(&thread, &attr, [](void* arg) -> void* {
        auto& s = *static_cast<Start*>(arg);
        try {
            if (!SDL_Init(SDL_INIT_VIDEO)) qilin::rt::fatal(nullptr, "SDL can't start: %s", SDL_GetError());
            s.result = run(s.argc, s.argv);
        } catch (const std::exception& e) {
            qilin::rt::fatal(nullptr, "%s", e.what());
        } catch (...) {
            qilin::rt::fatal(nullptr, "an exception nobody caught");
        }
        return nullptr;
    }, &start) : sized;
    pthread_attr_destroy(&attr);
    if (created != 0) qilin::rt::fatal(nullptr, "can't start the game's thread (error %d)", created);
    if (pthread_join(thread, nullptr) != 0) qilin::rt::fatal(nullptr, "can't wait for the game's thread");
    return start.result;
}
#endif
