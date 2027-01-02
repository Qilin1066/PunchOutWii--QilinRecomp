// The Wii Remote library's replacements (revolution/wpad): a sideways Wii
// Remote on channel 0, buttons only, from the player's pad or keyboard, and a
// second on channel 1 while a second player's controller is there (input.hpp,
// g_player2: Head-to-Head).
//
// The decision for this port: buttons, no Balance Board (docs/roadmap-and-design-targets.md,
// "Audio/Input"). So a remote reports itself as a core controller, resting flat; the first
// points where the mouse or the right stick does, the second where its own controller's right
// stick does, and the other channels are empty. KPAD and WBC stay lifted and see exactly that.
// With [controls] balance_board a Wii Balance Board is on the fourth channel, as the console
// keeps it: the player leans with the cross pad (balance_board_report).
// With [controls] nunchuk the first remote has a Nunchuk in it, the game's "Wii Remote and
// Nunchuk" controls: the cross pad is its stick, and the two punch buttons are thrusts of the
// Nunchuk (left) and the remote (right), made as a short jolt of the accelerometers (thrust_g).
//
// The mapping is the player's, from settings.ini (settings.hpp); by default
//   pad D-pad or left stick -> cross pad (dodge, duck, block)
//   A -> 2 (right punch), B -> 1 (left punch), Y, X or the mouse -> A (Star Punch)
//   Start -> +, View -> -, Guide -> HOME
// Held sideways, the remote's cross pad is turned a quarter: the player's up
// is its RIGHT, left its UP, down its LEFT, right its DOWN.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <charconv>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/file_worker.hpp"
#include "boot.hpp"
#include "build.hpp"
#include "input.hpp"
#include "latency.hpp"
#include "os.hpp"
#include "settings.hpp"
#include "speaker.hpp"
#include "threads.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// WPAD's numbers (wpad.h).
constexpr uint32_t kErrNone = 0, kErrNoController = 0xFFFFFFFFu;  // WPAD_ERR_NONE, WPAD_ERR_NO_CONTROLLER (-1)
constexpr uint32_t kErrInvalid = 0xFFFFFFFCu;  // WPAD_ERR_INVALID (-4)
constexpr uint32_t kErrBusy = 0xFFFFFFFEu;     // WPAD_ERR_BUSY (-2)
constexpr uint32_t kDevCore = 0, kDevFreestyle = 1, kDevBalance = 3, kDevNotFound = 253;  // WPAD_DEV_CORE, _FREESTYLE (the Nunchuk), _BALANCE_CHECKER, _NOT_FOUND
constexpr uint32_t kFormatBalance = 0x0C;  // WPAD_FMT_BALANCE_CHECKER: WPADBLStatus, 0x34 bytes
constexpr uint32_t kBoard = 3;             // the Balance Board's channel (WPAD_CHAN3), as the console's settings put it
// The data formats whose reports hold a Nunchuk's part (WPADFSStatus, 0x32 bytes): WPAD_FMT_FS_BTN,
// _FS_BTN_ACC, _FS_BTN_ACC_DPD. The others are the core's 0x2A bytes, and a report written longer ran
// past the game's buffer.
bool nunchuk_format(uint32_t format) { return format >= 3 && format <= 5; }
constexpr uint32_t kStateSetup = 3;
enum : uint16_t {
    kLeft = 0x0001, kRight = 0x0002, kDown = 0x0004, kUp = 0x0008, kPlus = 0x0010,
    kTwo = 0x0100, kOne = 0x0200, kB = 0x0400, kA = 0x0800, kMinus = 0x1000, kZ = 0x2000, kC = 0x4000, kHome = 0x8000,
};
constexpr int16_t kOneG = 104;  // the accelerometer's 1 g. A real remote keeps its own in its calibration: the reports and WPADGetAccGravityUnit only have to agree
constexpr uint64_t kSampleTicks = kTimerHz / 200;  // the remote reports at 200 Hz
constexpr uint64_t kQueuedSamples = 8;  // At most 40 ms of reports await guest interrupt delivery.

uint32_t g_connect_cb[4] = {}, g_extension_cb[4] = {}, g_sampling_cb[4] = {};
uint32_t g_format[4] = {};
constexpr uint32_t kRemotes = 4;  // channels: 0 and 1 the players' remotes, 3 the Balance Board
bool g_connected[kRemotes] = {};  // once the channel's connect callback has run
bool g_connecting[kRemotes] = {}, g_disconnecting[kRemotes] = {};
uint64_t g_pending_samples[kRemotes] = {}, g_sample_epoch[kRemotes] = {};
bool g_motor_enabled = true, g_dpd[4] = {}, g_speaker[4] = {};
uint8_t g_speaker_volume = 0x40;
uint64_t g_next_sample[kRemotes] = {};
uint64_t g_next_look = 0;  // when to look again for the second player's controller coming or going

// A read of a device's memory (the Balance Board's calibration and registers) in flight: the remote
// answers it a few reports later, and WPAD takes one read a channel at a time, refusing another until
// the answer is in (WPAD_ERR_BUSY). KPAD leans on that: it starts WBC's calibration each sample until a
// start is refused, then waits for it. Answered at once and never busy, KPAD restarted the calibration
// 200 times a second, WBC's "calibrated" flag flickered, and the game took the board for unplugged
// ("the Wii Balance Board is not connected") as soon as the player stepped on it.
struct MemoryRead {
    bool busy = false;
    uint64_t due = 0;          // when the answer comes (time base)
    uint32_t to = 0, size = 0;  // where it lands, how much
    uint8_t data[256] = {};
    uint32_t cb = 0;
};
MemoryRead g_memory_read[4];

bool here(uint32_t ch) { return ch < kRemotes && g_connected[ch]; }

// PUNCHOUT_BOARD_LOG=1: the Balance Board's calls (with the guest's caller) and, each second, what the
// game makes of it: its board object (R7PP01's, at the small-data pointer r13-15344: channel 3's
// connected flag +939, its kind +952, 4 once the board reads, the zeroing flags +971/+972 and count
// +976) and WBC's calibration state (r13-12808, 1 when calibrated) and last total (r13-12784).
bool board_log() {
    static const bool on = [] { const char* e = std::getenv("PUNCHOUT_BOARD_LOG"); return e && *e && *e != '0'; }();
    return on;
}
// Whether the game has been told of a Nunchuk in the remote (its extension callback, or the connect).
bool g_attached[kRemotes] = {};
bool attached(uint32_t ch) { return ch != kBoard && here(ch) && g_attached[ch]; }
bool nunchuk_wanted(uint32_t ch) { return ch == 0 && g_nunchuk.load(std::memory_order_relaxed); }
bool board(uint32_t ch) { return ch == kBoard && here(ch); }
extern bool g_on_board;
void step_off_board();
void abandon_read(Cpu& c, uint32_t ch);

bool present(uint32_t ch) {
    return ch == 0 || (ch == 1 && g_player2.load(std::memory_order_relaxed)) ||
           (ch == kBoard && g_balance_board.load(std::memory_order_relaxed));
}

// The player's buttons for this report (input.hpp, Held).
uint32_t held_now(uint32_t ch) { return ch < 2 ? (ch == 0 ? g_controls : g_controls2).sample(time_base() * 1'000'000 / kTimerHz) : 0; }

uint16_t wii_buttons(uint32_t ch, uint32_t held) {
    if (ch >= 2) return 0;  // (the Balance Board's one button is its power)
    static constexpr uint16_t kBits[kControlCount] = {
        kRight, kLeft, kUp, kDown,  // the player's up, down, left, right: the cross pad turned a quarter
        kOne, kTwo, kA, kPlus, kMinus, kHome,
    };
    // With the Nunchuk the cross pad is its stick and the punches are thrusts (nunchuk_stick, thrust_g):
    // the remote's own cross pad and 1 and 2 aren't pressed by them.
    if (attached(ch))
        held &= ~((1u << kCtlUp) | (1u << kCtlDown) | (1u << kCtlLeft) | (1u << kCtlRight) | (1u << kCtlOne) | (1u << kCtlTwo));
    uint16_t b = 0;
    for (unsigned i = 0; i < kControlCount; ++i)
        if (held & (1u << i)) b |= kBits[i];
    return b;
}

// ---- motion: a thrust is the jolt a punch gives the controller it's thrown with, out and back:
// 50 ms at +2.5 g, then 50 ms at -2.5 g, along each axis (the swing's direction differs with how
// the controller is held; the game looks at how hard it moved). A press starts one; holding the
// button doesn't throw another.
struct Thrust {
    uint64_t started = 0;  // time base at the press; 0: none
    bool held = false;
};
Thrust g_thrust[kRemotes][2];  // [remote][0 the Nunchuk, 1 the remote]
constexpr uint64_t kThrustHalf = kTimerHz / 20;  // 50 ms
constexpr double kThrustG = 2.5;

void follow_thrust(Thrust& t, bool pressed, uint64_t now) {
    if (pressed && !t.held) t.started = now ? now : 1;
    t.held = pressed;
}
// The thrust's extra acceleration now, in g (0 when there is none).
double thrust_g(Thrust& t, uint64_t now) {
    if (!t.started) return 0;
    const uint64_t since = now - t.started;
    if (since < kThrustHalf) return kThrustG;
    if (since < 2 * kThrustHalf) return -kThrustG;
    t.started = 0;
    return 0;
}
int16_t acc(double g) { return static_cast<int16_t>(std::clamp(std::lround(g * kOneG), -511l, 511l)); }

// The Nunchuk's stick from the cross pad, as the player holds it (up is up): full push each way.
// Its raw range, as KPAD's default clamp reads it, is about 72 either way from the middle.
void nunchuk_stick(uint32_t held, int8_t& x, int8_t& y) {
    constexpr int8_t kFull = 80;
    x = (held & (1u << kCtlRight)) ? kFull : (held & (1u << kCtlLeft)) ? int8_t(-kFull) : int8_t(0);
    y = (held & (1u << kCtlUp)) ? kFull : (held & (1u << kCtlDown)) ? int8_t(-kFull) : int8_t(0);
}

// Run a guest callback (chan, result) as the Bluetooth stack's interrupt would.
void later(uint32_t cb, uint32_t a0, uint32_t a1) {
    if (cb) post_interrupt([cb, a0, a1](Cpu& c) { guest_callback(c, cb, a0, a1); });
}

// The connect callbacks told of the channel's present connection. WPAD tells a connection once; the
// port tells each callback set while a remote is on (below), but not one put back: the HOME Button
// Menu sets its own and restores the game's as it closes, and telling that again restarted KPAD's
// and the game's Balance Board set-up (calibration, a zero made with the player on the board) each
// time the menu closed.
uint32_t g_told[kRemotes][4] = {};
unsigned g_told_count[kRemotes] = {};
bool told(uint32_t ch, uint32_t cb) {
    for (unsigned i = 0; i < g_told_count[ch]; ++i)
        if (g_told[ch][i] == cb) return true;
    return false;
}
void remember_told(uint32_t ch, uint32_t cb) {
    if (!cb || told(ch, cb)) return;
    if (g_told_count[ch] == std::size(g_told[ch])) {  // (the oldest makes way)
        std::copy(g_told[ch] + 1, g_told[ch] + g_told_count[ch], g_told[ch]);
        --g_told_count[ch];
    }
    g_told[ch][g_told_count[ch]++] = cb;
}

// A remote comes on: its connect callback, then its extension callback (none attached). Also
// when a callback is set on a remote that is already on: the console's remotes take seconds to
// connect, after everything has set its callback, so each one set learns of the remote.
void connect(uint32_t ch) {
    if (g_connecting[ch]) return;
    g_connecting[ch] = true;
    post_interrupt([ch](Cpu& c) {
        g_connecting[ch] = false;
        // (The board is on whether or not the game has asked to hear of it: it looks with WPADProbe.)
        if ((!g_connect_cb[ch] && ch != kBoard) || !present(ch)) return;
        const bool was = g_connected[ch];
        if (was && told(ch, g_connect_cb[ch])) return;  // (it has heard of this connection already)
        if (!was) g_next_sample[ch] = 0, g_told_count[ch] = 0;
        remember_told(ch, g_connect_cb[ch]);
        g_connected[ch] = true;
        if (g_connect_cb[ch]) guest_callback(c, g_connect_cb[ch], ch, kErrNone);
        g_attached[ch] = nunchuk_wanted(ch);
        const uint32_t type = ch == kBoard ? kDevBalance : g_attached[ch] ? kDevFreestyle : kDevCore;
        if (ch == kBoard) rt::log("wpad: a Wii Balance Board connected (nobody on it until the cross pad is pushed)%s", was ? " (again)" : "");
        if (ch == kBoard && !was) g_on_board = false;
        if (g_extension_cb[ch]) guest_callback(c, g_extension_cb[ch], ch, type);
    });
}
// The Nunchuk put in or taken out (the setting changed): the game's extension callback, as WPAD calls
// it, with what the remote now has.
bool g_attaching[kRemotes] = {};
void follow_extension(uint32_t ch) {
    if (!here(ch) || g_attaching[ch] || g_attached[ch] == nunchuk_wanted(ch)) return;
    g_attaching[ch] = true;
    post_interrupt([ch](Cpu& c) {
        g_attaching[ch] = false;
        if (!here(ch) || g_attached[ch] == nunchuk_wanted(ch)) return;
        g_attached[ch] = !g_attached[ch];
        g_thrust[ch][0] = g_thrust[ch][1] = Thrust{};
        rt::log("wpad: a Nunchuk %s the Wii Remote %u", g_attached[ch] ? "put in" : "taken out of", ch + 1);
        if (g_extension_cb[ch]) guest_callback(c, g_extension_cb[ch], ch, g_attached[ch] ? kDevFreestyle : kDevCore);
    });
}
void disconnect(uint32_t ch) {
    if (g_disconnecting[ch]) return;
    g_disconnecting[ch] = true;
    post_interrupt([ch](Cpu& c) {
        g_disconnecting[ch] = false;
        if (!g_connected[ch] || present(ch)) return;
        g_connected[ch] = false;
        g_attached[ch] = false;
        g_told_count[ch] = 0;
        ++g_sample_epoch[ch];
        g_pending_samples[ch] = 0;
        g_dpd[ch] = g_speaker[ch] = false;
        abandon_read(c, ch);
        if (ch < 2) g_speakers[ch].reset(), g_speakers[ch].set_muted(false);
        if (ch == 1) g_rumble2.store(false, std::memory_order_relaxed);
        if (g_connect_cb[ch]) guest_callback(c, g_connect_cb[ch], ch, kErrNoController);
    });
}

// The answer to a memory read: its bytes land, then its callback (chan, result) runs, the read no
// longer in flight (so the callback can start the next, as WBC's do).
void answer_reads(uint64_t now) {
    for (uint32_t ch = 0; ch < kRemotes; ++ch) {
        MemoryRead& r = g_memory_read[ch];
        if (!r.busy || r.due == 0 || now < r.due) continue;
        r.due = 0;  // (answered: posted once)
        post_interrupt([ch](Cpu& c) {
            MemoryRead& m = g_memory_read[ch];
            if (!m.busy) return;  // (the device left meanwhile: disconnect answered it)
            m.busy = false;
            std::memcpy(rt::guest_ptr(m.to), m.data, m.size);
            if (m.cb) guest_callback(c, m.cb, ch, kErrNone);
        });
    }
}
// A read in flight when its device leaves: answered "no controller", as WPAD clears its queue.
void abandon_read(Cpu& c, uint32_t ch) {
    MemoryRead& r = g_memory_read[ch];
    if (!r.busy) return;
    const uint32_t cb = r.cb;
    r = MemoryRead{};
    if (cb) guest_callback(c, cb, ch, kErrNoController);
}

void poll_remotes() {
    const uint64_t now = time_base();
    answer_reads(now);
    // The second player's controller, coming or going (looked for 20 times a second).
    if (now >= g_next_look) {
        g_next_look = now + kTimerHz / 20;
        for (const uint32_t ch : {1u, kBoard}) {
            const bool there = present(ch);
            if (there && !g_connected[ch] && (g_connect_cb[ch] || ch == kBoard)) connect(ch);
            if (!there && g_connected[ch]) disconnect(ch);
        }
        follow_extension(0);
    }
    for (uint32_t ch = 0; ch < kRemotes; ++ch) {
        if (!g_connected[ch] || !g_sampling_cb[ch]) continue;
        if (g_next_sample[ch] == 0) g_next_sample[ch] = now;
        if (now < g_next_sample[ch]) continue;
        const uint64_t elapsed = (now - g_next_sample[ch]) / kSampleTicks + 1;
        g_next_sample[ch] += elapsed * kSampleTicks;
        const uint64_t count = std::min(elapsed, kQueuedSamples - g_pending_samples[ch]);
        g_pending_samples[ch] += count;
        for (uint64_t i = 0; i < count; ++i) {
            post_interrupt([ch, epoch = g_sample_epoch[ch]](Cpu& c) {
                if (g_sample_epoch[ch] != epoch) return;
                --g_pending_samples[ch];
                if (g_connected[ch] && g_sampling_cb[ch]) guest_callback(c, g_sampling_cb[ch], ch, 0);
            });
        }
    }
}
uint64_t remotes_deadline() {
    uint64_t t = g_next_look;
    for (uint32_t ch = 0; ch < kRemotes; ++ch) {
        if (g_connected[ch] && g_sampling_cb[ch]) t = std::min(t, g_next_sample[ch]);
        if (g_memory_read[ch].busy && g_memory_read[ch].due) t = std::min(t, g_memory_read[ch].due);
    }
    return t;
}

// ---- set-up
// The remote's volume and rumble as the HOME Button Menu last left them (WPADSaveConfig), which a
// console keeps in its settings: here in wii-remote.txt in the data folder.
std::filesystem::path remote_file() { return qilin::host::user_folder() / "wii-remote.txt"; }
void read_remote_settings() {
    std::string text;
    if (!rt::read_file(remote_file(), text)) return;
    const auto value = [&text](std::string_view key) -> std::string_view {
        for (size_t at = 0; at < text.size();) {
            const size_t end = std::min(text.find('\n', at), text.size());
            std::string_view line = std::string_view(text).substr(at, end - at);
            at = end + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.starts_with(key) && line.substr(key.size()).starts_with(" = ")) return line.substr(key.size() + 3);
        }
        return {};
    };
    const std::string_view rumble = value("rumble"), volume = value("speaker_volume");
    if (rumble == "on" || rumble == "off") g_motor_enabled = rumble == "on";
    unsigned v = 0;
    if (const auto [end, bad] = std::from_chars(volume.data(), volume.data() + volume.size(), v);
        !volume.empty() && bad == std::errc{} && end == volume.data() + volume.size() && v <= 127) {
        g_speaker_volume = static_cast<uint8_t>(v);
        for (Speaker& s : g_speakers) s.set_volume(v);
    }
}
void write_remote_settings() {
    static bool written = false;
    static bool rumble = true;
    static uint8_t volume = 0;
    if (written && rumble == g_motor_enabled && volume == g_speaker_volume) return;
    written = true, rumble = g_motor_enabled, volume = g_speaker_volume;
    std::string text = "# The Wii Remote's settings, as the HOME Button Menu last left them (a console keeps them itself).\n"
                       "rumble = " + std::string(rumble ? "on" : "off") + "\n"
                       "speaker_volume = " + std::to_string(volume) + "\n";
    // (By the file worker: the write's sync would hold the game up.)
    rt::file_worker().post([file = remote_file(), text = std::move(text)] {
        if (!rt::write_file_atomically(file, text)) rt::log("the Wii Remote's volume and rumble can't be written to %s: kept until the game closes", qilin::utf8_path(file).c_str());
    });
}
void WPADInit(Cpu&) {
    static bool done = false;
    if (done) return;
    done = true;
    if (!replay()) read_remote_settings();
    add_timer_source(poll_remotes, remotes_deadline);
}
void WPADGetStatus(Cpu& c) { c.r[3] = kStateSetup; }
void returns_zero(Cpu& c) { c.r[3] = 0; }
void nothing(Cpu&) {}
uint32_t g_simple_sync_cb = 0;
void WPADSetSimpleSyncCallback(Cpu& c) {
    const uint32_t was = g_simple_sync_cb;
    g_simple_sync_cb = c.r[3];
    c.r[3] = was;
}
void WPADGetRadioSensitivity(Cpu& c) { c.r[3] = here(c.r[3]) ? 100 : 0; }  // (chan): a strong signal
void WPADGetSensorBarPosition(Cpu& c) { c.r[3] = 0; }  // below the TV

// ---- connection
void WPADSetConnectCallback(Cpu& c) {  // (chan, cb) -> the previous one
    const uint32_t ch = c.r[3] & 3, was = g_connect_cb[ch];
    g_connect_cb[ch] = c.r[4];
    if (ch == kBoard && board_log()) rt::log("board: WPADSetConnectCallback(3, %08X) from %08X", c.r[4], c.lr);
    c.r[3] = was;
    // A remote that is already on connects: the first always is, the second while its player's controller is there.
    if (g_connect_cb[ch] && present(ch)) connect(ch);
}
void WPADSetExtensionCallback(Cpu& c) {
    const uint32_t ch = c.r[3] & 3, was = g_extension_cb[ch];
    g_extension_cb[ch] = c.r[4];
    if (ch == kBoard && board_log()) rt::log("board: WPADSetExtensionCallback(3, %08X) from %08X", c.r[4], c.lr);
    c.r[3] = was;
}
void WPADSetSamplingCallback(Cpu& c) {
    const uint32_t ch = c.r[3] & 3, was = g_sampling_cb[ch];
    g_sampling_cb[ch] = c.r[4];
    c.r[3] = was;
}
void WPADProbe(Cpu& c) {  // (chan, u32* type) -> error
    const bool on = here(c.r[3]);
    if (c.r[4]) rt::poke32(c.r[4], !on ? kDevNotFound : board(c.r[3]) ? kDevBalance : attached(c.r[3]) ? kDevFreestyle : kDevCore);
    c.r[3] = on ? kErrNone : kErrNoController;
}
void WPADDisconnect(Cpu& c) {  // (the player's controller stays: so does the remote)
    if (c.r[3] == kBoard && board_log()) rt::log("board: WPADDisconnect(3) from %08X", c.lr);
    // A disconnected remote's motor stops (the game does this before leaving for the Wii Menu):
    // a rumble on at that moment kept the player's controller buzzing.
    if (here(c.r[3]) && c.r[3] < 2) (c.r[3] == 0 ? g_rumble : g_rumble2).store(false, std::memory_order_relaxed);
    c.r[3] = here(c.r[3]) ? kErrNone : kErrNoController;
}
void WPADGetDataFormat(Cpu& c) { c.r[3] = g_format[c.r[3] & 3]; }
void WPADSetDataFormat(Cpu& c) {
    if ((c.r[3] & 3) == kBoard && board_log()) rt::log("board: WPADSetDataFormat(3, %u) from %08X", c.r[4], c.lr);
    g_format[c.r[3] & 3] = c.r[4];
    c.r[3] = here(c.r[3]) ? kErrNone : kErrNoController;
}
void WPADGetInfoAsync(Cpu& c) {  // (chan, WPADInfo*, cb) -> error
    const uint32_t ch = c.r[3], info = c.r[4], cb = c.r[5];
    if (!here(ch)) {
        c.r[3] = kErrNoController;
        return;
    }
    rt::poke32(info + 0, g_dpd[ch]);
    rt::poke32(info + 4, g_speaker[ch]);
    rt::poke32(info + 8, attached(ch) || board(ch));  // an extension in the remote (the board's is its own)
    // The battery, as the player's controller tells it (input.hpp, g_battery; the HOME Button Menu
    // shows it as the remote's bars): its five levels, low at 1 or below and nearly empty at 0. A
    // controller on a cable, or one that doesn't say, is full, as before.
    const int percent = ch < 2 ? g_battery[ch].load(std::memory_order_relaxed) : -1;
    const uint8_t level = percent < 0 ? 4 : percent > 75 ? 4 : percent > 50 ? 3 : percent > 25 ? 2 : percent > 10 ? 1 : 0;
    rt::poke32(info + 12, level <= 1);  // battery low
    rt::poke32(info + 16, percent >= 0 && percent <= 5);  // nearly empty
    rt::poke8(info + 20, level);
    rt::poke8(info + 21, static_cast<uint8_t>(1u << ch));  // LED 1, 2, or the board's 4
    later(cb, ch, kErrNone);
    c.r[3] = kErrNone;
}
void WPADGetAccGravityUnit(Cpu& c) {  // (chan, type, WPADAcc*): 1 g on each axis
    if (c.r[5]) {
        rt::poke16(c.r[5], kOneG);
        rt::poke16(c.r[5] + 2, kOneG);
        rt::poke16(c.r[5] + 4, kOneG);
    }
}

// ---- the pointer ----
// What the remote's camera sees of the sensor bar: four objects of 8 bytes at `at` (already zero), each
// x, y and size (16 bits), then the light's number. The bar's two lights are the first two objects, and
// one outside the camera's 1024 by 768 picture stays zero. The player stands 2 m from the bar, whose
// lights are 20 cm apart, and turns the remote with the pointer (thousandths of half the screen, y up):
// turned right and up, it sees the lights further left and down in its picture. The lens and the turn
// are those that put the game's own cursor where the pointer is: change them only together.
void write_dots(uint32_t at, uint32_t ch) {
    if (ch > 1 || (ch == 0 && !g_pointer_on.load(std::memory_order_relaxed))) return;
    const double x = (ch == 0 ? g_pointer_x : g_pointer2_x).load(std::memory_order_relaxed) / 1000.0;
    const double y = (ch == 0 ? g_pointer_y : g_pointer2_y).load(std::memory_order_relaxed) / 1000.0;
    constexpr double kDegree = 3.14159265358979323846 / 180.0;
    constexpr double kHalfWidth = 512, kHalfHeight = 384;                      // the picture, in pixels
    constexpr double kLensAcross = 21 * kDegree, kLensDown = 15.75 * kDegree;  // what half of it covers
    constexpr double kTurn = 8.7 * kDegree;     // the remote's turn when it points at the screen's edge
    constexpr double kTilt = 4.5 * kDegree;     // and up, at the middle: the bar is below the screen
    constexpr double kLightAside = 0.10 / 2.0;  // a light's distance from the bar's middle over the player's
    constexpr uint16_t kSize = 2;
    const long down = std::lround(kHalfHeight + kHalfHeight * std::tan(kTilt + y * kTurn) / std::tan(kLensDown));
    for (uint32_t light = 0; light < 2; ++light) {
        const double angle = std::atan(light == 0 ? kLightAside : -kLightAside) - x * kTurn;
        const long across = std::lround(kHalfWidth + kHalfWidth * std::tan(angle) / std::tan(kLensAcross));
        if (across < 0 || across > 1023 || down < 0 || down > 767) continue;
        const uint32_t object = at + 8 * light;
        rt::poke16(object, static_cast<uint16_t>(across));
        rt::poke16(object + 2, static_cast<uint16_t>(down));
        rt::poke16(object + 4, kSize);
        rt::poke8(object + 6, static_cast<uint8_t>(light));
    }
}

// ---- reading: a WPADStatus is buttons (+0), acceleration x, y, z (+2), four
// pointer objects of 8 bytes (+8), the device type (+0x28) and an error (+0x29).
void balance_board_report(uint32_t s);  // (the board's own report, below)
void board_trace(Cpu& c, uint32_t s) {
    static uint32_t reads = 0, last_kind = 0xFFFFFFFFu, last_cal = 0xFFFFFFFFu;
    const uint32_t obj = rt::peek32(c.r[13] - 15344u), cal = rt::peek32(c.r[13] - 12808u);
    const bool ok = (obj >= 0x80000000u && obj < 0x81800000u - 1024) || (obj >= 0x90000000u && obj < 0x94000000u - 1024);
    const uint32_t kind = ok ? rt::peek32(obj + 952) : 0;
    if (kind != last_kind || cal != last_cal || ++reads % 200 == 0)
        rt::log("board: read from %08X: sensors %u %u %u %u, temp %u; game: on %u kind %u fmt %u zeroed %u zeroing %u (%u); WBC cal %u total %d",
                c.lr, rt::peek16(s + 0x2A), rt::peek16(s + 0x2C), rt::peek16(s + 0x2E), rt::peek16(s + 0x30), *rt::guest_ptr(s + 0x32),
                ok ? *rt::guest_ptr(obj + 939) : 0, kind, ok ? *rt::guest_ptr(obj + 969) : 0, ok ? *rt::guest_ptr(obj + 971) : 0,
                ok ? *rt::guest_ptr(obj + 972) : 0, ok ? rt::peek32(obj + 976) : 0, cal, static_cast<int32_t>(rt::peek32(c.r[13] - 12784u)));
    last_kind = kind, last_cal = cal;
}

// With a Nunchuk and a Nunchuk format, WPADFSStatus goes on: its acceleration x, y, z (+0x2A) and
// its stick x, y (+0x30).
void WPADRead(Cpu& c) {
    if (c.r[3] == 0) {  // (it may wait here within the frame: prompt.hpp)
        const uint32_t to = c.r[4];
        before_pad_read(c, running_thread());
        c.r[3] = 0, c.r[4] = to;
    }
    const uint32_t ch = c.r[3], s = c.r[4];
    const bool fs = attached(ch) && nunchuk_format(g_format[ch & 3]);
    const bool bl = board(ch) && g_format[ch & 3] == kFormatBalance;
    std::memset(rt::guest_ptr(s), 0, bl ? 0x34 : fs ? 0x32 : 0x2A);
    if (bl) {
        balance_board_report(s);
        if (board_log()) board_trace(c, s);
        return;
    }
    if (here(ch)) {
        const uint32_t held = held_now(ch);
        rt::poke16(s, wii_buttons(ch, held));
        if (ch == 0 && !in_interrupt()) latency::pad_read(held);  // PUNCHOUT_LATENCY (latency.hpp)
        double jolt = 0, jolt_fs = 0;
        if (attached(ch)) {
            const uint64_t now = time_base();
            follow_thrust(g_thrust[ch][0], held & (1u << kCtlOne), now);
            follow_thrust(g_thrust[ch][1], held & (1u << kCtlTwo), now);
            jolt_fs = thrust_g(g_thrust[ch][0], now);
            jolt = thrust_g(g_thrust[ch][1], now);
        }
        rt::poke16(s + 2, static_cast<uint16_t>(acc(jolt)));
        rt::poke16(s + 4, static_cast<uint16_t>(acc(jolt)));
        rt::poke16(s + 6, static_cast<uint16_t>(acc(1.0 + jolt)));  // resting flat: 1 g on z
        if (g_dpd[ch]) write_dots(s + 8, ch);
        rt::poke8(s + 0x28, board(ch) ? kDevBalance : attached(ch) ? kDevFreestyle : kDevCore);
        if (fs) {
            rt::poke16(s + 0x2A, static_cast<uint16_t>(acc(jolt_fs)));
            rt::poke16(s + 0x2C, static_cast<uint16_t>(acc(jolt_fs)));
            rt::poke16(s + 0x2E, static_cast<uint16_t>(acc(1.0 + jolt_fs)));
            int8_t x = 0, y = 0;
            nunchuk_stick(held, x, y);
            rt::poke8(s + 0x30, static_cast<uint8_t>(x));
            rt::poke8(s + 0x31, static_cast<uint8_t>(y));
        }
    } else {
        rt::poke8(s + 0x28, kDevNotFound);
        rt::poke8(s + 0x29, 0xFF);  // WPAD_ERR_NO_CONTROLLER
    }
}
void WPADIsUsedCallbackByKPAD(Cpu& c) { c.r[3] = 0; }

// ---- rumble
void WPADControlMotor(Cpu& c) {  // (chan, cmd): 1 on, 0 off (the board has no motor)
    if (here(c.r[3]) && c.r[3] < 2) (c.r[3] == 0 ? g_rumble : g_rumble2).store(g_motor_enabled && c.r[4] == 1, std::memory_order_relaxed);
}
void WPADEnableMotor(Cpu& c) {
    g_motor_enabled = c.r[3] != 0;
    if (!g_motor_enabled) g_rumble.store(false, std::memory_order_relaxed), g_rumble2.store(false, std::memory_order_relaxed);
}
void WPADIsMotorEnabled(Cpu& c) { c.r[3] = g_motor_enabled; }
void WPADSaveConfig(Cpu& c) {  // (cb) -> BOOL
    if (!replay()) write_remote_settings();
    later(c.r[3], 0, 0);
    c.r[3] = 1;
}

// ---- the speaker: its sound is decoded and mixed into the PC's (speaker.hpp)
void WPADIsSpeakerEnabled(Cpu& c) { c.r[3] = g_speaker[c.r[3] & 3]; }
void WPADControlSpeaker(Cpu& c) {  // (chan, cmd, cb): 0 off, 1 on, others mute/play/...
    const uint32_t ch = c.r[3];
    if (!here(ch) || ch >= 2) {
        c.r[3] = kErrNoController;
        return;
    }
    // WPAD's commands: 0 off, 1 on, 2 mute, 3 unmute, 4 play, 5 (a register write). On, the remote's
    // decoder starts afresh, as the game's encoder does with the first block it sends after.
    switch (c.r[4]) {
    case 0: g_speaker[ch] = false, g_speakers[ch].reset(); break;
    case 1: g_speaker[ch] = true, g_speakers[ch].reset(); break;
    case 2: g_speakers[ch].set_muted(true); break;
    case 3: g_speakers[ch].set_muted(false); break;
    default: break;
    }
    later(c.r[5], ch, kErrNone);
    c.r[3] = kErrNone;
}
void WPADGetSpeakerVolume(Cpu& c) { c.r[3] = g_speaker_volume; }
void WPADSetSpeakerVolume(Cpu& c) {
    g_speaker_volume = static_cast<uint8_t>(c.r[3]);
    for (Speaker& s : g_speakers) s.set_volume(g_speaker_volume);
}
void WPADCanSendStreamData(Cpu& c) { c.r[3] = here(c.r[3]) && c.r[3] < 2; }
void WPADSendStreamData(Cpu& c) {  // (chan, data, length): 20 bytes of 4-bit ADPCM, 40 samples at 6 kHz
    const uint32_t ch = c.r[3], n = c.r[5] & 0xFFFF;  // (the length is a u16: the register's upper half isn't it)
    if (!here(ch) || ch >= 2) {
        c.r[3] = kErrNoController;
        return;
    }
    // More than a report can hold: the SDK refuses it (WPAD_ERR_INVALID) and sends nothing; it stopped
    // the game. Said once.
    if (n > 64) {
        static bool said = false;
        if (!said) rt::log("wpad: WPADSendStreamData(%u, %08X, %u): more than 64 bytes, refused", ch, c.r[4], n), said = true;
        c.r[3] = kErrInvalid;
        return;
    }
    if (g_speaker[ch]) g_speakers[ch].send(rt::guest_ptr(c.r[4]), n);
    c.r[3] = kErrNone;
}
// ---- the pointer's camera
void WPADGetDpdSensitivity(Cpu& c) { c.r[3] = 3; }
void WPADIsDpdEnabled(Cpu& c) { c.r[3] = g_dpd[c.r[3] & 3]; }
void WPADGetDpdFormat(Cpu& c) { c.r[3] = 0; }
void WPADControlDpd(Cpu& c) {  // (chan, cmd, cb)
    const uint32_t ch = c.r[3];
    if (!here(ch)) {
        c.r[3] = kErrNoController;
        return;
    }
    g_dpd[ch] = c.r[4] != 0;
    later(c.r[5], ch, kErrNone);
    c.r[3] = kErrNone;
}

// ---- the Balance Board: four pressure sensors (top right, bottom right, top left, bottom left, as
// its reports and calibration order them), calibrated at 0, 17 and 34 kg. The player stands at 60 kg,
// even on all four, and moves as the game's Balance Board tutorial shows, with the cross pad (the
// D-pad, the left stick or the arrow keys, as the player has bound them):
//   left, right  dodge: the weight shifts onto that foot (85% of it), held while the push is
//   down         duck: a squat, the weight dipping as the player drops (80 ms at 60%) and then
//                pressing into the board while the push is held (135%), easing as they rise
// The board starts empty, as the game's calibration wants it ("step off the board and select OK"),
// and the player steps on with the first push of the cross pad: a board that always weighed 60 kg
// zeroed itself at 60 and then found no one on it ("could not recognise the weight").
constexpr uint16_t kCal[3] = {0x0800, 0x0F00, 0x1600};  // each sensor's reading at 0, 17 and 34 kg
constexpr uint8_t kBoardTemperature = 0x19;              // and the temperature it was calibrated at

uint16_t board_raw(double kg) {  // a sensor's reading for that much weight on it (the calibration's lines)
    const double per = double(kCal[1] - kCal[0]) / 17.0;
    return static_cast<uint16_t>(std::clamp(std::lround(kCal[0] + kg * per), 0l, 65535l));
}
constexpr double kBoardWeight = 60.0;  // the player's weight, kg
constexpr double kLean = 0.85;         // a dodge: the share of the weight on the foot leaned onto
// A duck's squat: the share of the player's weight on the board now, with down held or not. Pressed:
// the drop (less weight while the body falls), then the push into the board while it's held;
// let go: a moment lighter as the player stands up again.
constexpr uint64_t kSquatDrop = kTimerHz * 80 / 1000, kSquatRise = kTimerHz * 120 / 1000;
bool g_squat_held = false;
uint64_t g_squat_at = 0;  // when down was pressed, or let go
double squat_share(bool down, uint64_t now) {
    if (down != g_squat_held) g_squat_held = down, g_squat_at = now;
    const uint64_t since = now - g_squat_at;
    if (down) return since < kSquatDrop ? 0.6 : 1.35;
    return g_squat_at && since < kSquatRise ? 0.85 : 1.0;
}
bool g_on_board = false;  // the player stands on the board (set by the cross pad; the connect clears it)
bool g_board_cross = false;  // the cross pad was held at the last report (a push steps on as it starts)
void step_off_board() {
    if (g_on_board && board_log()) rt::log("board: the player steps off for the zero");
    g_on_board = false;
}
void balance_board_report(uint32_t s) {
    const uint32_t held = held_now(0);
    constexpr uint32_t kCross = (1u << kCtlUp) | (1u << kCtlDown) | (1u << kCtlLeft) | (1u << kCtlRight);
    // A push of the cross pad as it starts steps on: one already held when the player was stepped off
    // (for a zero) doesn't put them straight back on.
    const bool cross = (held & kCross) != 0;
    if (cross && !g_board_cross) g_on_board = true;
    g_board_cross = cross;
    const double total = !g_on_board ? 0.0 : kBoardWeight * squat_share(held & (1u << kCtlDown), time_base());
    double left = 0.5;
    if (held & (1u << kCtlLeft)) left = kLean;
    else if (held & (1u << kCtlRight)) left = 1 - kLean;
    const double side[2] = {total * (1 - left) / 2, total * left / 2};  // each sensor on the right, on the left
    rt::poke16(s, 0);
    rt::poke16(s + 6, static_cast<uint16_t>(kOneG));
    rt::poke8(s + 0x28, kDevBalance);
    rt::poke16(s + 0x2A, board_raw(side[0]));  // top right
    rt::poke16(s + 0x2C, board_raw(side[0]));  // bottom right
    rt::poke16(s + 0x2E, board_raw(side[1]));  // top left
    rt::poke16(s + 0x30, board_raw(side[1]));  // bottom left
    rt::poke8(s + 0x32, kBoardTemperature);
    rt::poke8(s + 0x34 - 1, 0xC0);  // the battery: full (0x82 and up)
}

// The board's extension registers (WPAD_EXT_REG_EXTENSION, 0xA4): its calibration at 0x24-0x3B with
// its CRC-32 at 0x3C (over 0x24-0x3B, 0x20-0x21 and 0x60-0x61), the reference temperature at 0x60,
// and its identity at 0xFE (0x0402).
void board_registers(uint8_t (&r)[256]) {
    std::memset(r, 0, sizeof r);
    r[0x20] = 0x01, r[0x21] = 0x69;
    for (unsigned point = 0; point < 3; ++point)
        for (unsigned sensor = 0; sensor < 4; ++sensor) {
            r[0x24 + 8 * point + 2 * sensor] = static_cast<uint8_t>(kCal[point] >> 8);
            r[0x25 + 8 * point + 2 * sensor] = static_cast<uint8_t>(kCal[point]);
        }
    r[0x60] = kBoardTemperature, r[0x61] = 0x01;
    uint8_t in[28];
    std::memcpy(in, r + 0x24, 24);
    in[24] = r[0x20], in[25] = r[0x21], in[26] = r[0x60], in[27] = r[0x61];
    uint32_t crc = 0xFFFFFFFFu;
    for (const uint8_t b : in) {
        crc ^= b;
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    crc = ~crc;
    for (int k = 0; k < 4; ++k) r[0x3C + k] = static_cast<uint8_t>(crc >> (24 - 8 * k));
    r[0xFE] = 0x04, r[0xFF] = 0x02;
}

// A read of the board's memory starts (chan, guest buffer, address, size, callback): refused while
// another is in flight (WPAD_ERR_BUSY), and answered a report after each 16 bytes it asks for, with
// one more for the request (answer_reads).
uint32_t start_read(uint32_t ch, uint32_t buf, uint32_t at, uint32_t size, uint32_t cb) {
    if (!board(ch)) return kErrNoController;
    const uint32_t to = buf >= 0xC0000000u ? buf - 0x40000000u : buf;  // (the uncached mirrors: the same memory)
    const uint64_t end = uint64_t{to} + size;
    const bool in_memory = (to >= 0x80000000u && end <= 0x81800000u) || (to >= 0x90000000u && end <= 0x94000000u);
    if (size == 0 || at > 0xFF || at + size > 0x100 || !in_memory) return kErrInvalid;
    MemoryRead& r = g_memory_read[ch];
    if (r.busy) return kErrBusy;
    uint8_t regs[256];
    board_registers(regs);
    r.busy = true;
    r.to = to, r.size = size, r.cb = cb;
    std::memcpy(r.data, regs + at, size);
    r.due = time_base() + kSampleTicks * ((size + 15) / 16 + 1);
    return kErrNone;
}
// What the SDK fingerprints name WPADReadExtReg is, by how its one caller (WBC's calibration) uses
// it, the board's calibration read: (chan, buf, address, size, cb), 16 bytes at 0x24, 8 at 0x34,
// the CRC at 0x3C and 16 at 0x60. Other channels have nothing kept to read.
void WPADReadExtReg(Cpu& c) {
    const uint32_t ch = c.r[3], at = c.r[5] & 0xFFFF, size = c.r[6] & 0xFFFF;
    c.r[3] = start_read(ch, c.r[4], at, size, c.r[7]);
    if (board_log()) rt::log("board: calibration read %02X, %u bytes, from %08X: %d", at, size, c.lr, static_cast<int32_t>(c.r[3]));
}
// ... and WPADWriteExtReg there is the board's one-byte register read, (chan, u8* buf, address, cb):
// WBC reads 0x21 and 0x20 with it, for the CRC.
void WPADWriteExtReg(Cpu& c) {
    const uint32_t ch = c.r[3], at = c.r[5] & 0xFF;
    c.r[3] = start_read(ch, c.r[4], at, 1, c.r[6]);
    if (board_log()) rt::log("board: register read %02X from %08X: %d", at, c.lr, static_cast<int32_t>(c.r[3]));
}
// WPADControlBLC(chan, command, cb): the board's sensors on (0xAA) or off (0x55), or 0, which this game
// sends as it zeroes the board (its "Starting up... please do not step on the Wii Balance Board yet",
// and KPAD's own zero when the board connects). Done at once; a command WPAD doesn't know is refused
// (WPAD_ERR_BUSY), and the callback hears the error too, as WPAD's does.
void WPADControlBLC(Cpu& c) {
    const uint32_t ch = c.r[3], cmd = c.r[4] & 0xFF;
    if (board_log()) rt::log("board: WPADControlBLC(%u, %02X, %08X) from %08X", ch, cmd, c.r[5], c.lr);
    if (!board(ch) || (cmd != 0 && cmd != 0x55 && cmd != 0xAA)) {
        const uint32_t error = board(ch) ? kErrBusy : kErrNoController;
        later(c.r[5], ch, error);
        c.r[3] = error;
        return;
    }
    // The zero is made with nobody on the board: the player standing on it (by the cross pad) steps
    // off, and steps on again with the next lean. A zero made under the player's weight left the game
    // reading nobody on a board with someone on it, and its set-up waiting forever.
    if (cmd == 0) step_off_board();
    later(c.r[5], ch, kErrNone);
    c.r[3] = kErrNone;
}

const build::Native kNatives[] = {
    {"WPADInit", WPADInit},
    // One-instruction branches into WUD, the Bluetooth device layer (their targets name them).
    {"WPADStartSimpleSync", returns_zero},
    {"WPADStopSimpleSync", returns_zero},
    {"WPADSetSimpleSyncCallback", WPADSetSimpleSyncCallback},
    {"WPADRegisterAllocator", nothing},
    {"WPADGetStatus", WPADGetStatus},
    {"WPADGetRadioSensitivity", WPADGetRadioSensitivity},
    {"WPADGetSensorBarPosition", WPADGetSensorBarPosition},
    {"WPADGetAccGravityUnit", WPADGetAccGravityUnit},
    {"WPADDisconnect", WPADDisconnect},
    {"WPADProbe", WPADProbe},
    {"WPADSetSamplingCallback", WPADSetSamplingCallback},
    {"WPADSetConnectCallback", WPADSetConnectCallback},
    {"WPADSetExtensionCallback", WPADSetExtensionCallback},
    {"WPADGetDataFormat", WPADGetDataFormat},
    {"WPADSetDataFormat", WPADSetDataFormat},
    {"WPADGetInfoAsync", WPADGetInfoAsync},
    {"WPADControlMotor", WPADControlMotor},
    {"WPADEnableMotor", WPADEnableMotor},
    {"WPADIsMotorEnabled", WPADIsMotorEnabled},
    {"WPADSaveConfig", WPADSaveConfig},
    {"WPADRead", WPADRead},
    {"WPADIsSpeakerEnabled", WPADIsSpeakerEnabled},
    {"WPADControlSpeaker", WPADControlSpeaker},
    {"WPADGetSpeakerVolume", WPADGetSpeakerVolume},
    {"WPADSetSpeakerVolume", WPADSetSpeakerVolume},
    {"WPADCanSendStreamData", WPADCanSendStreamData},
    {"WPADSendStreamData", WPADSendStreamData},
    {"WPADGetDpdSensitivity", WPADGetDpdSensitivity},
    {"WPADIsDpdEnabled", WPADIsDpdEnabled},
    {"WPADGetDpdFormat", WPADGetDpdFormat},
    {"WPADControlDpd", WPADControlDpd},
    {"WPADControlBLC", WPADControlBLC},
    {"WPADWriteExtReg", WPADWriteExtReg},
    {"WPADReadExtReg", WPADReadExtReg},
    {"WPADIsUsedCallbackByKPAD", WPADIsUsedCallbackByKPAD},
};

}  // namespace

std::span<const rt::Provided> wpad_replacements() {
    static std::vector<rt::Provided> resolved;
    return build::resolve(kNatives, resolved);
}

}  // namespace punchout
