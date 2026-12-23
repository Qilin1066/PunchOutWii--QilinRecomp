// The response-time probe (latency.hpp). After Billy Hatcher's, for the Wii
// Remote's controls.
#include "latency.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

#include "qilin/rt/options.hpp"
#include "qilin/rt/system.hpp"
#include "settings.hpp"

namespace punchout::latency {
namespace rt = qilin::rt;

namespace {

struct Config {
    bool on = false;
    double start = 0;
    uint32_t fixed = 0;  // a control's bit, or 0: Down and Up in turn
    unsigned ahead = 1;  // frames after the last handed at the read: the first that can show it
};
const Config& config() {
    static const Config c = [] {
        Config cfg;
        const char* option = std::getenv("PUNCHOUT_LATENCY");
        if (!option) return cfg;
        const std::string_view text(option);
        const size_t colon = text.find(':');
        const auto start_text = text.substr(0, colon);
        if (!start_text.empty()) {
            const auto start = rt::parse_finite_real(start_text);
            if (!start || *start < 0) {
                rt::log("PUNCHOUT_LATENCY: expected nonnegative game seconds, then :<control> if you like");
                return cfg;
            }
            cfg.start = *start;
        }
        if (colon != text.npos) {
            constexpr struct {
                std::string_view name;
                Control control;
            } kNames[] = {
                {"Up", kCtlUp}, {"Down", kCtlDown}, {"Left", kCtlLeft}, {"Right", kCtlRight}, {"One", kCtlOne},
                {"Two", kCtlTwo}, {"A", kCtlA}, {"Plus", kCtlPlus}, {"Minus", kCtlMinus},
            };
            const auto name = text.substr(colon + 1);
            for (const auto& n : kNames)
                if (n.name == name) cfg.fixed = 1u << n.control;
            if (!cfg.fixed) {
                rt::log("PUNCHOUT_LATENCY: unknown control (Up, Down, Left, Right, One, Two, A, Plus or Minus)");
                return cfg;
            }
        }
        cfg.on = true;
        cfg.ahead = rt::env_integer<unsigned>("PUNCHOUT_LATENCY_AHEAD").value_or(cfg.ahead);
        rt::log("latency: probing from %.1f game seconds, a press a second", cfg.start);
        return cfg;
    }();
    return c;
}

uint64_t now_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// One press, followed (times in host ns; 0 not yet).
struct Press {
    uint32_t bit = 0;
    uint64_t at = 0, sampled = 0, read = 0, handed = 0, drawn = 0, presented = 0;
    uint64_t frame = 0;  // the first frame that can show it
};
std::mutex g_lock;
Press g_press;  // the one in flight
uint64_t g_next = 0, g_release = 0, g_last_look = 0;
unsigned g_count = 0;
bool g_down_next = true;
std::atomic<uint32_t> g_held{0};
std::atomic<uint64_t> g_handed{0};
std::atomic<bool> g_following{false};
std::vector<Press> g_done;
std::mt19937_64 g_random{0x5E7B0C};

const char* name_of(uint32_t bit) {
    switch (bit) {
    case 1u << kCtlUp: return "Up";
    case 1u << kCtlDown: return "Down";
    case 1u << kCtlLeft: return "Left";
    case 1u << kCtlRight: return "Right";
    case 1u << kCtlOne: return "1";
    case 1u << kCtlTwo: return "2";
    case 1u << kCtlA: return "A";
    case 1u << kCtlPlus: return "+";
    case 1u << kCtlMinus: return "-";
    default: return "a control";
    }
}

void finish_locked() {
    const Press& p = g_press;
    const auto ms = [](uint64_t a, uint64_t b) { return double(b - a) / 1e6; };
    rt::log("latency: press %u (%s): sampled +%.2f, read +%.2f, frame %llu handed +%.2f, drawn +%.2f, presented +%.2f: %.2f ms in all",
            g_count, name_of(p.bit), ms(p.at, p.sampled), ms(p.sampled, p.read), static_cast<unsigned long long>(p.frame),
            ms(p.read, p.handed), ms(p.handed, p.drawn), ms(p.drawn, p.presented), ms(p.at, p.presented));
    g_done.push_back(p);
    if (g_done.size() % 20 == 0) {
        // The median and the 95th percentile beside the average: one press held up by a load moves
        // the average and the range, and hides what a press usually takes.
        const auto stat = [&](const char* what, auto get) {
            std::vector<double> v;
            v.reserve(g_done.size());
            double sum = 0;
            for (const Press& q : g_done) sum += v.emplace_back(get(q));
            std::sort(v.begin(), v.end());
            const auto at = [&](size_t per_cent) { return v[std::min(v.size() - 1, (v.size() * per_cent + 99) / 100 - 1)]; };
            rt::log("latency:   %-10s %6.2f ms on average, median %.2f, 95%% within %.2f (%.2f to %.2f)", what, sum / double(v.size()),
                    at(50), at(95), v.front(), v.back());
        };
        rt::log("latency: over %zu presses (input read again after each present: %s)", g_done.size(), reread() ? "yes" : "no");
        stat("sampled", [&](const Press& q) { return ms(q.at, q.sampled); });
        stat("read", [&](const Press& q) { return ms(q.sampled, q.read); });
        stat("handed", [&](const Press& q) { return ms(q.read, q.handed); });
        stat("drawn", [&](const Press& q) { return ms(q.handed, q.drawn); });
        stat("presented", [&](const Press& q) { return ms(q.drawn, q.presented); });
        stat("in all", [&](const Press& q) { return ms(q.at, q.presented); });
    }
    g_press = {};
    g_following.store(false, std::memory_order_relaxed);
}

}  // namespace

bool enabled() { return config().on; }

bool reread() {
    static const bool on = [] {
        const char* e = std::getenv("PUNCHOUT_INPUT_REREAD");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

void sample(uint32_t& controls, double game_seconds) {
    const Config& c = config();
    if (!c.on || game_seconds < c.start) return;
    const uint64_t now = now_ns();
    std::lock_guard l(g_lock);
    if (g_next == 0) g_next = now + 1'000'000'000;
    if (g_release && now >= g_release) g_release = 0, g_held.store(0, std::memory_order_relaxed);
    // A press the game never read, or never showed (the menu open, a load, the window minimised):
    // given up after 3 s, so the probe goes on.
    if (g_press.at && now - g_press.sampled > 3'000'000'000ull) {
        rt::log("latency: press %u not %s within 3 s: left out", g_count, g_press.read ? "shown" : "read by the game");
        g_press = {};
        g_following.store(false, std::memory_order_relaxed);
    }
    // After a gap in the looks (the main loop held up), the next press is made from now: its
    // moment in the gap, when nothing looked at the input, would count the gap as latency.
    if (g_last_look && now - g_last_look > 100'000'000 && g_next < now) g_next = now;
    const uint64_t last_look = std::exchange(g_last_look, now);
    if (!g_press.at && !g_following.load(std::memory_order_relaxed) && now >= g_next) {
        g_press = {};
        g_press.bit = c.fixed ? c.fixed : g_down_next ? 1u << kCtlDown : 1u << kCtlUp;
        g_down_next = !g_down_next;
        // A moment the input changed since the last look, as a thumb's would.
        g_press.at = g_next > last_look || now <= last_look
                         ? g_next
                         : last_look + std::uniform_int_distribution<uint64_t>(1, now - last_look)(g_random);
        g_press.sampled = now;
        ++g_count;
        g_held.store(g_press.bit, std::memory_order_relaxed);
        g_release = now + 200'000'000;
        g_next = g_press.at + 1'000'000'000 + std::uniform_int_distribution<uint64_t>(0, 50'000'000)(g_random);
        g_following.store(true, std::memory_order_relaxed);
    }
    controls |= g_held.load(std::memory_order_relaxed);
}

void pad_read(uint32_t controls) {
    if (!g_following.load(std::memory_order_relaxed)) return;
    std::lock_guard l(g_lock);
    if (g_press.read || !(controls & g_press.bit)) return;
    g_press.read = now_ns();
    g_press.frame = g_handed.load(std::memory_order_relaxed) + config().ahead;
}

void frame_handed(uint64_t serial) {
    g_handed.store(serial, std::memory_order_relaxed);
    if (!g_following.load(std::memory_order_relaxed)) return;
    std::lock_guard l(g_lock);
    if (g_press.read && !g_press.handed && serial >= g_press.frame) g_press.handed = now_ns();
}
void frame_drawn(uint64_t serial) {
    if (!g_following.load(std::memory_order_relaxed)) return;
    std::lock_guard l(g_lock);
    if (g_press.handed && !g_press.drawn && serial >= g_press.frame) g_press.drawn = now_ns();
}
void presented(uint64_t newest) {
    if (!g_following.load(std::memory_order_relaxed)) return;
    std::lock_guard l(g_lock);
    if (g_press.drawn && newest >= g_press.frame) {
        g_press.presented = now_ns();
        finish_locked();
    }
}

}  // namespace punchout::latency
