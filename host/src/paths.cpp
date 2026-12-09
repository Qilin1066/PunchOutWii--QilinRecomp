// Where this port keeps what it writes (paths.hpp).
#include "qilin/host/paths.hpp"

#include <SDL3/SDL.h>

#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "qilin/host/vulkan.hpp"
#include "qilin/path.hpp"
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif

namespace qilin::host {

namespace {
std::filesystem::path user_data_base() {
#if defined(_WIN32)
    // Wide: a narrow getenv gives it in the ANSI code page, which can't hold
    // every user name (Japanese on an English Windows, say).
    if (const wchar_t* p = _wgetenv(L"LOCALAPPDATA"); p && *p) return p;
#elif defined(QILIN_IOS)
    // The app's Documents, which the Files app shows (UIFileSharingEnabled):
    // the player can copy saves in and out, and backups include them.
    return ios::documents();
#elif defined(__APPLE__)
    if (const char* p = std::getenv("HOME"); p && *p) return std::filesystem::path(p) / "Library" / "Application Support";
#else
    if (const char* p = std::getenv("XDG_DATA_HOME"); p && *p) return p;
    if (const char* p = std::getenv("HOME"); p && *p) return std::filesystem::path(p) / ".local" / "share";
#endif
    return {};
}

// v0.17.0's folder, where it is (without creating it). None on iPadOS,
// which v0.17.0 never ran on.
std::filesystem::path old_folder() {
#if defined(QILIN_IOS)
    return {};
#endif
    char* pref = SDL_GetPrefPath("Qilin", "PunchOut-QilinComp");  // this creates it, if missing: removed below when empty
    if (!pref) return {};
    std::filesystem::path p(reinterpret_cast<const char8_t*>(pref));  // SDL paths are UTF-8
    SDL_free(pref);
    // SDL's path ends in a separator: without it, parent_path() is SDL's "Qilin" folder, which
    // user_folder removes once empty (with it, parent_path() was this folder again, and an empty
    // "Qilin" stayed behind).
    if (!p.has_filename()) p = p.parent_path();
    return p;
}
}  // namespace

std::filesystem::path user_folder() {
    static const std::filesystem::path folder = [] {
        std::filesystem::path p;
        std::error_code ec;
        // PUNCHOUT_SAVE_DIR, or QILIN_SAVE_DIR, which the player kit's launcher takes for the same folder
        // (tools/player-kit/launcher/kit.hpp) and passes to the game with data_folder = beside: its disc
        // choice and build cache stay beside the saves. (As Billy Hatcher QilinRecomp's.)
#if defined(_WIN32)
        const wchar_t* env = _wgetenv(L"PUNCHOUT_SAVE_DIR");  // (wide, as LOCALAPPDATA above)
        if (!env || !*env) env = _wgetenv(L"QILIN_SAVE_DIR");
#else
        const char* env = std::getenv("PUNCHOUT_SAVE_DIR");
        if (!env || !*env) env = std::getenv("QILIN_SAVE_DIR");
#endif
        if (env && *env) {
            p = env;
        } else {
            const std::filesystem::path base = user_data_base();
            if (base.empty()) die("can't find a folder for saves: no LOCALAPPDATA, HOME or XDG_DATA_HOME");
            p = base / "qilin" / "punchout";
            const std::filesystem::path before = old_folder();
            if (!before.empty() && std::filesystem::is_directory(before, ec)) {
                if (std::filesystem::is_empty(before, ec)) {
                    std::filesystem::remove(before, ec);  // only SDL's own making, and its parent if that's empty too
                    if (std::filesystem::is_empty(before.parent_path(), ec)) std::filesystem::remove(before.parent_path(), ec);
                } else if (!std::filesystem::exists(p, ec)) {
                    std::filesystem::create_directories(p.parent_path(), ec);
                    std::filesystem::rename(before, p, ec);
                    // A move that fails (a file in it held open by another program, the old folder
                    // on another drive) leaves this run in the old place, and the next start tries
                    // again: before, the run went on in a new, empty folder, whose being there
                    // stopped every later move, so the saves stayed behind for good.
                    if (ec) {
                        std::fprintf(stderr, "punchout: can't move %s to %s (%s): playing from the old place; the move is tried again at the next start\n",
                                     utf8_path(before).c_str(), utf8_path(p).c_str(), ec.message().c_str());
                        p = before;
                    } else {
                        std::fprintf(stderr, "punchout: moved %s to %s\n", utf8_path(before).c_str(), utf8_path(p).c_str());
                    }
                    ec.clear();
                    if (std::filesystem::is_empty(before.parent_path(), ec)) std::filesystem::remove(before.parent_path(), ec);
                    ec.clear();
                }
            }
        }
        std::filesystem::create_directories(p, ec);
        if (ec) die("can't create %s: %s", utf8_path(p).c_str(), ec.message().c_str());
        return p;
    }();
    return folder;
}

namespace {
#if defined(_WIN32)
HANDLE g_lock = INVALID_HANDLE_VALUE;  // the data folder's lock, opened unshared
#else
int g_lock = -1;  // the data folder's lock, under flock (closed on exec: restart.cpp's execvp takes it again)
#endif
}  // namespace

bool lock_user_folder(unsigned wait_ms) {
    const std::filesystem::path path = user_folder() / "punchout.lock";
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
#if defined(_WIN32)
        // No sharing: a second open fails with a sharing violation while this handle lives.
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            g_lock = h;
            return true;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) {
            std::fprintf(stderr, "%s: %s can't be opened (error %lu): another copy of the game on this folder won't be noticed\n", "punchout",
                         utf8_path(path).c_str(), static_cast<unsigned long>(error));
            return true;
        }
#else
        const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) {
            std::fprintf(stderr, "%s: %s can't be opened (%s): another copy of the game on this folder won't be noticed\n", "punchout",
                         path.c_str(), std::strerror(errno));
            return true;
        }
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            g_lock = fd;
            return true;
        }
        const int error = errno;
        close(fd);
        if (error != EWOULDBLOCK) {
            std::fprintf(stderr, "%s: %s can't be locked (%s): another copy of the game on this folder won't be noticed\n", "punchout",
                         path.c_str(), std::strerror(error));
            return true;
        }
#endif
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void unlock_user_folder() {
#if defined(_WIN32)
    if (g_lock != INVALID_HANDLE_VALUE) CloseHandle(g_lock), g_lock = INVALID_HANDLE_VALUE;
#else
    if (g_lock >= 0) close(g_lock), g_lock = -1;
#endif
}

}  // namespace qilin::host
