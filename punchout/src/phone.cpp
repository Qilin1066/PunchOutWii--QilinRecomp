// The phone's heat, battery saver and motor (phone.hpp).
#include "phone.hpp"

#if defined(QILIN_ANDROID)
#include <android/thermal.h>

#include <SDL3/SDL.h>
#elif defined(QILIN_IOS)
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#include <atomic>

namespace punchout::phone {

#if defined(QILIN_IOS)
namespace {
id process_info() {
    static const id info = [] {
        const auto type = objc_getClass("NSProcessInfo");
        return type ? reinterpret_cast<id (*)(Class, SEL)>(objc_msgSend)(type, sel_registerName("processInfo")) : id{};
    }();
    return info;
}

bool low_power_mode() {
    const id info = process_info();
    return info && reinterpret_cast<BOOL (*)(id, SEL)>(objc_msgSend)(info, sel_registerName("isLowPowerModeEnabled"));
}
}  // namespace
#endif

int thermal_status() {
#if defined(QILIN_ANDROID)
    static AThermalManager* const manager = AThermal_acquireManager();  // (for as long as the program runs)
    const int status = manager ? static_cast<int>(AThermal_getCurrentThermalStatus(manager)) : 0;
    return status > 0 ? status : 0;
#elif defined(QILIN_IOS)
    // [NSProcessInfo.processInfo thermalState]: 0 nominal, 1 fair, 2 serious, 3 critical.
    const id info = process_info();
    if (!info) return 0;
    const long state = reinterpret_cast<long (*)(id, SEL)>(objc_msgSend)(info, sel_registerName("thermalState"));
    return state <= 0 ? 0 : state == 1 ? 1 : static_cast<int>(state) + 1;  // serious: Android's severe
#else
    return 0;
#endif
}

#if defined(QILIN_ANDROID) || defined(QILIN_IOS)
namespace {
std::atomic<bool> g_hot{false}, g_saving{false};
}
bool look() {
    const bool was = g_hot.load(std::memory_order_relaxed), now = hot_after(was, thermal_status());
    g_hot.store(now, std::memory_order_relaxed);
#if defined(QILIN_IOS)
    const bool saving_now = low_power_mode();
    g_saving.store(saving_now, std::memory_order_relaxed);
#endif
    return now != was;
}
bool hot() { return g_hot.load(std::memory_order_relaxed); }
bool saving() { return g_saving.load(std::memory_order_relaxed); }
void set_saving(bool on) { g_saving.store(on, std::memory_order_relaxed); }
#endif

#if defined(QILIN_ANDROID)
void rumble(bool on, unsigned strength) {
    static SDL_Haptic* motor = nullptr;  // (for as long as the program runs)
    static bool asked = false, playing = false;
    static uint64_t again = 0;
    if (!on && !playing) return;
    if (!asked) {
        asked = true;
        int count = 0;
        SDL_HapticID* ids = SDL_InitSubSystem(SDL_INIT_HAPTIC) ? SDL_GetHaptics(&count) : nullptr;
        for (int i = 0; ids && i < count && !motor; ++i) {
            motor = SDL_OpenHaptic(ids[i]);
            if (motor && !SDL_InitHapticRumble(motor)) SDL_CloseHaptic(motor), motor = nullptr;
        }
        SDL_free(ids);
    }
    if (!motor) return;
    const uint64_t now = SDL_GetTicks();
    if (!on || strength == 0) {
        if (playing) SDL_StopHapticRumble(motor);
        playing = false;
    } else if (!playing || now >= again) {  // (each call reaches the system's vibrator service: five a second while it goes on)
        SDL_PlayHapticRumble(motor, float(strength) / 100.0f, 300);
        playing = true, again = now + 200;
    }
}
#endif

}  // namespace punchout::phone
