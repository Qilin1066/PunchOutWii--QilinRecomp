// Starting the program again, for the game's reset (OSRestart, os.cpp): a new
// process with the original command line replaces this one. The game's state,
// threads, window and sound go with the old process; saves are already on disk
// (NAND writes are synchronous).
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX  // MinGW defines it already
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "os.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#include "qilin/host/paths.hpp"
#endif
#if defined(QILIN_ANDROID)
#include <SDL3/SDL_system.h>
#endif

namespace punchout {
namespace {
std::vector<std::string> g_args;  // argv, with argv[0] made absolute if it was a path
}

// argv in UTF-8 (main reads it through qilin::CommandLine).
void set_command_line(int argc, char** argv) {
    g_args.assign(argv, argv + argc);
    // A relative path to the program would break if anything changed folder;
    // a bare name is found on PATH again.
    if (!g_args.empty() && g_args[0].find_first_of("/\\") != std::string::npos)
        g_args[0] = qilin::utf8_path(std::filesystem::absolute(qilin::native_path(g_args[0])));
}

void restart_program() {
    before_exit();  // the pipeline cache, for the program started next
#if defined(QILIN_IOS)
    // An app can't start itself again: the game starts afresh when the
    // player opens it again, and a save chosen in the settings menu is
    // restored then (its request is written already: apply_save_restore, at
    // the start). Said before the app closes.
    std::error_code ec;
    const bool restoring = std::filesystem::exists(qilin::host::user_folder() / "restore-save.txt", ec);
    qilin::host::ios::tell("Punch-Out!!", restoring ? "The save you chose is restored when the game starts again. It closes now: open it "
                                                      "again from the Home Screen."
                                                    : "The game asked to start again. It closes now: open it again from the Home Screen.");
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#elif defined(QILIN_ANDROID)
    // An app can't start its process again. The launcher (LauncherActivity) sees this file when it
    // comes back in front as the game's process ends, and opens the game again: the reset (or a save
    // restore, whose request is written already and done at the start) lands in the game. Before,
    // the app closed with a message to open it again by hand.
    if (const char* files = SDL_GetAndroidInternalStoragePath(); files && *files) {
        const std::string marker = std::string(files) + "/restart-game";
        if (std::FILE* f = std::fopen(marker.c_str(), "w")) {
            std::fputs("the game's reset\n", f);
            std::fclose(f);
        }
    }
    qilin::rt::log("reset: closing the game's Android process; the launcher opens it again");
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);
#elif defined(_WIN32)
    // The command line exactly as this process got it: arguments with spaces
    // (game folders often have them) stay quoted as the user quoted them.
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring line = GetCommandLineW();
    // The data folder's lock goes first: the new process starts before this one ends, and
    // waits for the lock (main.cpp).
    if (g_before_restart) g_before_restart();
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        qilin::rt::fatal(nullptr, "reset: cannot start the program again (error %lu)", GetLastError());
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    qilin::rt::flush_log();
    std::_Exit(0);
#else
    if (g_args.empty()) qilin::rt::fatal(nullptr, "reset: the command line wasn't recorded");
    std::vector<char*> argv;
    for (std::string& a : g_args) argv.push_back(a.data());
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());  // returns only on failure
    // Why (the program moved or deleted while it ran, a folder that no longer lets programs run):
    // something the player can act on, where "cannot start" alone is not.
    int error = errno;
#if defined(__linux__)
    // A bare name that isn't on PATH (started by a program that gave none), or a program moved meanwhile:
    // this one's own file, as the kernel knows it (unless an update has replaced it since).
    if (error == ENOENT || error == EACCES) {
        execv("/proc/self/exe", argv.data());
        error = errno;
    }
#endif
    qilin::rt::fatal(nullptr, "reset: cannot start %s again (%s): start the game again yourself", argv[0], std::strerror(error));
#endif
}

}  // namespace punchout
