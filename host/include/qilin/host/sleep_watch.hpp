// Whether the computer slept (its lid closed, the power button), from two of the system's clocks: one
// that goes on while it sleeps and one that doesn't. No notice of the system's is needed, so it is the
// same on every system; a stall, a debugger or a busy computer moves both alike.
#pragma once

#include <cstdint>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

namespace qilin::host {

// Milliseconds the computer has slept since it was started (-1: not known).
inline int64_t slept_ms() {
#if defined(_WIN32)
    ULONGLONG awake = 0;  // (in 100 ns)
    if (!QueryUnbiasedInterruptTime(&awake)) return -1;
    return int64_t(GetTickCount64()) - int64_t(awake / 10000);
#else
#if defined(__APPLE__)
    constexpr clockid_t all = CLOCK_MONOTONIC_RAW, awake = CLOCK_UPTIME_RAW;
#elif defined(CLOCK_BOOTTIME)
    constexpr clockid_t all = CLOCK_BOOTTIME, awake = CLOCK_MONOTONIC;
#else
    constexpr clockid_t all = CLOCK_MONOTONIC, awake = CLOCK_MONOTONIC;
#endif
    timespec a{}, b{};
    if (clock_gettime(awake, &b) != 0 || clock_gettime(all, &a) != 0) return -1;
    return (int64_t(a.tv_sec) - int64_t(b.tv_sec)) * 1000 + (int64_t(a.tv_nsec) - int64_t(b.tv_nsec)) / 1000000;
#endif
}

class SleepWatch {
public:
    static constexpr int64_t kLeastMs = 2000;  // (the two clocks tick up to 16 ms apart on Windows)
    // `slept`: slept_ms() now. True once after a sleep of kLeastMs or more since the last call.
    bool woke(int64_t slept) {
        const int64_t before = before_;
        before_ = slept;
        return before >= 0 && slept >= 0 && slept - before >= kLeastMs;
    }

private:
    int64_t before_ = -1;
};

}  // namespace qilin::host
