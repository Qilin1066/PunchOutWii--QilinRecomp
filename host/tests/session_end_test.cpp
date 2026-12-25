// Windows signing out (session_end.hpp): its messages, sent to this program's own hidden window and to
// nothing else. Elsewhere there is nothing to watch.
#include "qilin/host/session_end.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
std::atomic<int> g_asked{0};
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
}  // namespace

int main() {
    namespace host = qilin::host;
    check(host::watch_session_end([] { g_asked.fetch_add(1); }, std::chrono::milliseconds(300)), "the session's end is watched");
#if defined(_WIN32)
    for (int k = 0; k < 2000 && !host::session_window(); ++k) Sleep(5);
    const HWND window = static_cast<HWND>(host::session_window());
    DWORD process = 0;
    const DWORD thread = window ? GetWindowThreadProcessId(window, &process) : 0;
    check(window && process == GetCurrentProcessId() && thread != GetCurrentThreadId(), "the hidden window is there, on a thread of its own");
    if (!window || process != GetCurrentProcessId()) return 1;
    check(!IsWindowVisible(window) && GetAncestor(window, GA_PARENT) == GetDesktopWindow(), "not shown, and top-level");
    check(SendMessageW(window, WM_QUERYENDSESSION, 0, 0) == TRUE && g_asked == 0, "asked whether the session may end: yes, and the game goes on");
    SendMessageW(window, WM_ENDSESSION, FALSE, 0);
    SendMessageW(window, WM_CLOSE, 0, 0);
    check(g_asked == 0 && IsWindow(window), "a cancelled sign-out leaves the game running");
    const auto start = std::chrono::steady_clock::now();
    SendMessageW(window, WM_ENDSESSION, TRUE, 0);
    const auto held = std::chrono::steady_clock::now() - start;
    check(g_asked == 1 && held >= std::chrono::milliseconds(280), "the session ends: the ordinary quit is asked for, and the system held for it");
#else
    check(!host::session_window() && g_asked == 0, "no such window outside Windows");
#endif
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
