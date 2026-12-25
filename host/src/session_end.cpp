#include "qilin/host/session_end.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>

namespace qilin::host {
namespace {
constexpr wchar_t kSessionClass[] = L"QilinSessionEnd";
std::atomic<HWND> g_session_window{nullptr};
std::atomic<void (*)()> g_ask{nullptr};
std::atomic<DWORD> g_limit{0};

LRESULT CALLBACK session_message(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_QUERYENDSESSION: return TRUE;  // (another program may still refuse: nothing is done yet)
    case WM_ENDSESSION:
        if (w) {
            if (void (*const ask)() = g_ask.load()) ask();
            // The system may end the process as soon as this returns: the main loop ends it first (it
            // doesn't return from that). This thread holds nothing the loop could want.
            Sleep(g_limit.load());
        }
        return 0;
    case WM_CLOSE: return 0;  // (the program's own window gets one too, and answers it)
    default: return DefWindowProcW(window, message, w, l);
    }
}

DWORD WINAPI session_thread(void*) {
    const HINSTANCE program = GetModuleHandleW(nullptr);
    WNDCLASSW kind{};
    kind.lpfnWndProc = session_message;
    kind.hInstance = program;
    kind.lpszClassName = kSessionClass;
    if (!RegisterClassW(&kind)) return 0;
    // A top-level window (a message-only one doesn't get these messages), never shown: no place in the
    // taskbar, no focus.
    const HWND window = CreateWindowExW(0, kSessionClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, program, nullptr);
    if (!window) return 0;
    g_session_window = window;
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    return 0;
}
}  // namespace

bool watch_session_end(void (*ask)(), std::chrono::milliseconds limit) {
    if (g_ask.exchange(ask)) return true;  // (watched already)
    g_limit = static_cast<DWORD>(limit.count());
    const HANDLE thread = CreateThread(nullptr, 0, session_thread, nullptr, 0, nullptr);
    if (!thread) return false;
    CloseHandle(thread);  // (it runs until the program ends)
    return true;
}
void* session_window() { return g_session_window.load(); }
}  // namespace qilin::host
#else
namespace qilin::host {
bool watch_session_end(void (*)(), std::chrono::milliseconds) { return true; }
void* session_window() { return nullptr; }
}  // namespace qilin::host
#endif
