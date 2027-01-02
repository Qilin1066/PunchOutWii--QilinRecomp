#include "qilin/host/analog.hpp"
#include <cstdio>
#include <cmath>
int main() {
    using namespace qilin::host;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    check(!axis_pressed(16000, 50, false), "resting below threshold");
    check(axis_pressed(17000, 50, false), "crossing press threshold");
    check(axis_pressed(15500, 50, true), "jitter does not release a held input");
    check(!axis_pressed(14000, 50, true), "releasing below hysteresis");
    check(!axis_pressed(15500, 50, false), "jitter cannot press it again");
    check(axis_pressed(32768, 95, false), "negative stick endpoint (negated INT16_MIN)");
    check(!axis_pressed(0, 5, true), "centre always releases");
    check(pointer_axis(8000, 25) == 0, "pointer drift removed");
    check(pointer_axis(-32768, 25) == -1 && pointer_axis(32767, 25) == 1, "both endpoints normalised");
    check(std::fabs(pointer_axis(20000, 25) + pointer_axis(-20000, 25)) < 1e-6f, "pointer symmetry");
    check(std::isfinite(pointer_axis(32767, 100)), "invalid dead zone cannot divide by zero");
    // A low threshold still lets go above an ordinary stick's drift.
    check(!axis_pressed(1000, 5, true), "low threshold releases above drift");
    check(axis_pressed(1400, 5, true), "low threshold keeps a held push");
    // The pointer's dead zone is round and keeps the push's direction.
    {
        float x = 0, y = 0;
        pointer_stick(8000, 8000, 25, x, y);
        check(x > 0 && y > 0 && std::fabs(x - y) < 1e-6f, "pointer diagonal past a round dead zone moves both ways");
        pointer_stick(5000, 5000, 25, x, y);
        check(x == 0 && y == 0, "pointer inside the round dead zone");
        pointer_stick(30000, 11000, 25, x, y);
        check(std::fabs(std::atan2(y, x) - std::atan2(11000.0f, 30000.0f)) < 1e-4f, "pointer keeps the stick's angle");
        pointer_stick(32767, 32767, 25, x, y);
        check(std::sqrt(x * x + y * y) <= 1.0001f, "pointer at most full speed");
        pointer_stick(32767, 0, 100, x, y);
        check(std::isfinite(x) && std::isfinite(y), "pointer with an invalid dead zone stays finite");
    }
    // The stick as a cross: diagonals at a high threshold, eight even sectors, held edges kept.
    {
        const StickBits b{1, 2, 4, 8};
        check(stick_directions(23000, -23000, 90, 0, b) == (2u | 4u), "diagonal pressed at a 90% threshold");
        check(stick_directions(32767, 0, 50, 0, b) == 2u, "straight right is right alone");
        check(stick_directions(-30000, 4000, 50, 0, b) == 1u, "near level stays left alone");
        check(stick_directions(10000, 0, 50, 0, b) == 0u, "short of the threshold");
        check(stick_directions(0, 0, 5, 15u, b) == 0u, "centre releases everything");
        // 70 degrees below level (between the 67.5 degree edge and 77.5): only kept if held.
        const int x70 = int(32767 * 0.342f), y70 = int(32767 * 0.9397f);
        check(stick_directions(x70, y70, 50, 0, b) == 8u, "70 degrees presses down alone");
        check(stick_directions(x70, y70, 50, 2u | 8u, b) == (2u | 8u), "a held right is kept to 77.5 degrees");
    }
    {  // The pointer by the cross pad.
        const StickBits b{1, 2, 4, 8};
        float x = 9, y = 9;
        qilin::host::cross_stick(0, b, x, y);
        check(x == 0 && y == 0, "nothing held, no move");
        qilin::host::cross_stick(4, b, x, y);
        check(x == 0 && y > 0.5f, "up is up");
        qilin::host::cross_stick(1 | 8, b, x, y);
        check(x < 0 && y == x && x > -0.5f, "a diagonal is no faster");
    }
    {  // One direction at a time: a stick's "up" at 30 degrees from it is up alone, and a corner doesn't tremble.
        const StickBits b{1, 2, 4, 8};
        check(stick_directions(16384, -28377, 50, 0, b) == (2u | 4u) && qilin::host::stick_direction(16384, -28377, 50, 0, b) == 4u, "30 degrees off up is up");
        check(qilin::host::stick_direction(24000, -23000, 50, 4, b) == 4u && qilin::host::stick_direction(24000, -23000, 50, 2, b) == 2u, "at the corner the held one stays");
        check(qilin::host::stick_direction(28377, -16384, 50, 4, b) == 2u, "well past it the other");
        check(qilin::host::stick_direction(9000, 0, 50, 0, b) == 0u && qilin::host::stick_direction(0, 0, 5, 15u, b) == 0u, "the centre presses nothing");
    }
    return failures ? 1 : 0;
}
