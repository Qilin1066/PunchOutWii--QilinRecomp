// Threads the program starts. std::thread throws std::system_error where the system has no thread to
// give; uncaught, that ended the game at its start or, worse, as it first saved. A helper's work is
// then done another way by the caller (start_thread throws, start_helper says so); one the game can't
// do without is asked for again for two seconds, then the game stops with the reason (needed_thread).
#pragma once

#include <atomic>
#include <chrono>
#include <system_error>
#include <thread>
#include <utility>

#include "qilin/rt/system.hpp"

namespace qilin::rt {

inline std::atomic<int> g_refuse_threads{0};  // (tests) so many of the next starts are refused

template <class F>
std::thread start_thread(F&& f) {
    if (g_refuse_threads.load(std::memory_order_relaxed) > 0 && g_refuse_threads.fetch_sub(1, std::memory_order_relaxed) > 0)
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again), "start_thread");
    return std::thread(std::forward<F>(f));
}

// A thread left to itself; false if there is none to be had.
template <class F>
bool start_helper(F&& f) {
    try {
        start_thread(std::forward<F>(f)).detach();
        return true;
    } catch (const std::system_error&) {
        return false;
    }
}

// `what`, for the message: "the GPU thread".
template <class F>
std::thread needed_thread(const char* what, const F& f) {
    for (int tries = 0;; ++tries) {
        try {
            return start_thread(f);
        } catch (const std::system_error& e) {
            if (tries >= 40) fatal(nullptr, "%s can't be started: the system has no thread to give (%s). Close other programs and try again", what, e.what());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

}  // namespace qilin::rt
