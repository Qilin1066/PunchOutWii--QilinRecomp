#include "android_touch.hpp"
#include "phone.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#if defined(QILIN_ANDROID)
#include <jni.h>
#include "qilin/host/display.hpp"
#endif

namespace punchout::android_touch {
namespace {
// The overlay's buttons, and its stick packed as two signed bytes (x, then y above it).
std::atomic<uint32_t> g_buttons{0}, g_stick{0};
// The controls of a touch that came, and of one that went, since the main loop last looked: a tap shorter than its pass
// was lost, and two quick ones were one.
std::atomic<uint32_t> g_came{0}, g_went{0};
std::atomic<uint32_t> g_controls_held{0};  // what the overlay's state is as controls
std::atomic<bool> g_one_way{true};

// (Without the stick's direction a high punch's own up would be taken for the one it held.)
uint32_t g_direction = 0;  // the overlay's thread
uint32_t now_held() {
    const uint32_t stick = g_stick.load(std::memory_order_acquire);
    const int x = int8_t(stick & 0xff), y = int8_t(stick >> 8);
    const bool one_way = g_one_way.load(std::memory_order_relaxed);
    g_direction = touch_held(TouchState{0, x, y}, one_way, g_direction);
    return g_direction | touch_held(TouchState{g_buttons.load(std::memory_order_acquire), 0, 0}, one_way);
}
std::atomic<bool> g_enabled{false}, g_tap_a{false}, g_resumed{false}, g_blocked{true}, g_settings{false}, g_request{false};

void release() {
    g_buttons.store(0, std::memory_order_release);
    g_stick.store(0, std::memory_order_release);
    g_controls_held.store(0, std::memory_order_release);
    g_came.store(0, std::memory_order_release), g_went.store(0, std::memory_order_release);
}
}  // namespace

uint32_t held(uint32_t& again) {
    const uint32_t went = g_went.exchange(0), came = g_came.exchange(0);
    if (!g_enabled.load(std::memory_order_acquire) || !g_resumed.load() || g_blocked.load()) return 0;
    const uint32_t now = g_controls_held.load(std::memory_order_acquire) | came;
    again |= went & came & now;
    return now;
}
void stick_one_way(bool on) { g_one_way.store(on, std::memory_order_relaxed); }
bool tap_clicks() { return !g_enabled.load() || g_tap_a.load(); }
void update_ui(bool settings, bool blocked) {
    g_settings.store(settings);
    g_blocked.store(blocked || g_request.load());
    if (settings) release();
}
bool take_menu_request() { return g_request.exchange(false); }
void set_input(int buttons, int x, int y) {
    const uint32_t before = g_controls_held.load(std::memory_order_relaxed);
    g_buttons.store(uint32_t(buttons), std::memory_order_release);
    g_stick.store(uint32_t(uint8_t(int8_t(std::clamp(x, -100, 100)))) | uint32_t(uint8_t(int8_t(std::clamp(y, -100, 100)))) << 8,
                  std::memory_order_release);
    const uint32_t now = now_held();
    g_controls_held.store(now, std::memory_order_release);
    if (const uint32_t went = before & ~now) g_went.fetch_or(went);
    if (const uint32_t came = now & ~before) g_came.fetch_or(came);
}
void configure(bool touch, bool tap_a) {
    release();
    g_tap_a.store(tap_a);
    g_enabled.store(touch, std::memory_order_release);
}
void set_resumed(bool resumed) {
    release();
    g_resumed.store(resumed);
}
void request_menu() {
    release();
    g_blocked.store(true);
    g_request.store(true);
}
int ui_state() { return g_settings.load() ? 1 : 0; }

}  // namespace punchout::android_touch

#if defined(QILIN_ANDROID)
// GameActivity's natives (tools/player-kit/android, io.github.qilin1066.punchout).
extern "C" {
JNIEXPORT void JNICALL Java_io_github_qilin1066_punchout_GameActivity_nativeTouch(JNIEnv*, jclass, jint buttons, jint x, jint y) {
    punchout::android_touch::set_input(buttons, x, y);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_punchout_GameActivity_nativeConfigure(JNIEnv*, jclass, jboolean touch, jboolean tap_a) {
    punchout::android_touch::configure(touch, tap_a);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_punchout_GameActivity_nativeSurface(JNIEnv*, jclass) { qilin::host::Display::surface_renewed(); }
JNIEXPORT void JNICALL Java_io_github_qilin1066_punchout_GameActivity_nativeResumed(JNIEnv*, jclass, jboolean resumed) {
    punchout::android_touch::set_resumed(resumed);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_punchout_GameActivity_nativeSaving(JNIEnv*, jclass, jboolean saving) {
    punchout::phone::set_saving(saving);
}
JNIEXPORT jint JNICALL Java_io_github_qilin1066_punchout_GameActivity_nativeUiState(JNIEnv*, jclass) {
    return punchout::android_touch::ui_state();
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_punchout_GameActivity_nativeSettings(JNIEnv*, jclass) {
    punchout::android_touch::request_menu();
}
}
#endif
