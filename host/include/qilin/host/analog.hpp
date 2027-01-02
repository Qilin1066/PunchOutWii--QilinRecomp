// Analogue inputs without SDL: shared by the host and regression tests.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace qilin::host {
// Separate press and release thresholds prevent a noisy axis repeatedly
// pressing a dodge or a trigger at the threshold. Percentages of full travel.
// The release level sits a quarter of the press level below it, at most 5% of
// the travel: at a low threshold (5-9%) it was 0-4%, inside an ordinary
// stick's drift, so a stick let go could stay "pressed" where it came to rest.
inline bool axis_pressed(int value, unsigned threshold, bool held) {
    const int press = static_cast<int>(std::clamp(threshold, 5u, 95u)) * 32767 / 100;
    const int release = press - std::min(press / 4, 32767 * 5 / 100);
    return value > (held ? release : press);
}
inline float pointer_axis(int value, unsigned deadzone) {
    const float zone = float(std::min(deadzone, 95u)) / 100.0f;
    const float f = std::clamp(float(value) / 32767.0f, -1.0f, 1.0f);
    return std::fabs(f) <= zone ? 0.0f : (f - std::copysign(zone, f)) / (1.0f - zone);
}

// A stick as a pointer: the dead zone is round, and what is past it is
// rescaled along the stick's own direction (each axis on its own snapped the
// pointer to the axes: 20 degrees above level with a 25% zone moved it a third
// as far up as it should, and small diagonal pushes did nothing).
inline void pointer_stick(int x, int y, unsigned deadzone, float& out_x, float& out_y) {
    const float zone = float(std::min(deadzone, 95u)) / 100.0f;
    const float fx = std::clamp(float(x) / 32767.0f, -1.0f, 1.0f), fy = std::clamp(float(y) / 32767.0f, -1.0f, 1.0f);
    const float m = std::sqrt(fx * fx + fy * fy);
    if (m <= zone || m <= 0.0f) {
        out_x = out_y = 0.0f;
        return;
    }
    const float scale = std::min(1.0f, (m - zone) / (1.0f - zone)) / m;
    out_x = fx * scale, out_y = fy * scale;
}

// A stick as a cross pad (SDL's axes: x right, y down). Pushed past the
// threshold (its whole travel, not each axis's: a diagonal on a round gate
// reaches only 71% on each axis, so above a 70% threshold diagonals pressed
// nothing, and at 90% anything over 25 degrees off an axis dropped out), the
// directions within 67.5 degrees of the push are held: eight even sectors, as
// a pad's cross. A direction already held is kept to 77.5 degrees and to the
// release level, so a push on a sector's edge doesn't flicker.
struct StickBits {
    uint32_t left, right, up, down;
};
inline uint32_t stick_directions(int x, int y, unsigned threshold, uint32_t held, StickBits bits) {
    const float fx = std::clamp(float(x) / 32767.0f, -1.0f, 1.0f), fy = std::clamp(float(y) / 32767.0f, -1.0f, 1.0f);
    const float m = std::min(1.0f, std::sqrt(fx * fx + fy * fy));
    const float press = float(std::clamp(threshold, 5u, 95u)) / 100.0f;
    const float release = press - std::min(press / 4.0f, 0.05f);
    const uint32_t all = bits.left | bits.right | bits.up | bits.down;
    if (m <= ((held & all) ? release : press) || m <= 0.0f) return 0;
    constexpr float kIn = 0.38268343f, kKept = 0.21643961f;  // cos 67.5 and 77.5 degrees
    uint32_t out = 0;
    const auto direction = [&](float along, uint32_t bit) {
        if (along / m > ((held & bit) ? kKept : kIn)) out |= bit;
    };
    direction(-fx, bits.left), direction(fx, bits.right), direction(-fy, bits.up), direction(fy, bits.down);
    return out;
}

// ... as a cross pad that presses one direction at a time: the one the stick is nearest to, and the one held until the
// stick is ten degrees past the corner between them (a stick's "up" is seldom straight up).
inline uint32_t stick_direction(int x, int y, unsigned threshold, uint32_t held, StickBits bits) {
    const float fx = float(x) / 32767.0f, fy = float(y) / 32767.0f;
    const uint32_t across = fx < 0 ? bits.left : bits.right, along = fy < 0 ? bits.up : bits.down;
    const uint32_t both = stick_directions(x, y, threshold, held, bits);
    if (!both) return 0;
    constexpr float kPast = 1.4281480f;  // tan 55 degrees
    const float ax = std::fabs(fx), ay = std::fabs(fy);
    if ((held & across) && !(held & along)) return ay > ax * kPast ? along : across;
    if ((held & along) && !(held & across)) return ax > ay * kPast ? across : along;
    return ax > ay ? across : along;
}

// A pointer moved by a cross pad, for a player whose controller has no right stick (or plays at the number pad):
// -0.6 to 0.6 each way, x right and y up, as a stick two thirds over.
inline void cross_stick(uint32_t held, StickBits bits, float& x, float& y) {
    const auto on = [&](uint32_t bit) { return held & bit ? 1.0f : 0.0f; };
    x = on(bits.right) - on(bits.left), y = on(bits.up) - on(bits.down);
    const float k = x != 0.0f && y != 0.0f ? 0.42426407f : 0.6f;
    x *= k, y *= k;
}
}  // namespace qilin::host
