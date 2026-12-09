// Where this port keeps what it writes (saves, settings, the pipeline cache).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <filesystem>
#include <system_error>

namespace qilin::host {

// The game's data folder, as the other Qilin recomps keep theirs:
// qilin/punchout in the platform's per-user application data (Windows:
// %LOCALAPPDATA%; macOS: ~/Library/Application Support; iPadOS and iOS: the
// app's Documents, which the Files app shows; elsewhere $XDG_DATA_HOME or
// ~/.local/share), or PUNCHOUT_SAVE_DIR if set, else QILIN_SAVE_DIR (the
// launcher's name for it). Created
// if missing. Up to v0.17.0 it was SDL's folder for Qilin/PunchOut-QilinComp:
// what's there moves here once.
std::filesystem::path user_folder();
// user_folder's move of v0.17.0's folder `before` to `now` (given here for the test): the folder to
// play from, `now`, or `before` while the move fails (a file in it held open), and the next start
// tries again. On another drive (a redirected roaming AppData) it is copied, every file synced,
// renamed into place once whole, then `before` deleted. An empty `before` (SDL makes it when asked)
// is removed, with its parent if that's empty too; nothing moves onto a `now` that is there
// already. `rename` stands in for std::filesystem::rename (the test's, for another drive).
std::filesystem::path move_old_folder(const std::filesystem::path& before, const std::filesystem::path& now,
                                      void (*rename)(const std::filesystem::path&, const std::filesystem::path&, std::error_code&) = nullptr);

// One copy of the game to a data folder: two would overwrite each other's settings, saves,
// pipeline cache and log. Takes `punchout.lock` in user_folder() for this process (held until it
// ends, however it ends: the system drops the lock with the process); false if another process
// holds it (after waiting up to `wait_ms` for it to let go). If the folder can't be locked at all
// (a file system without locks), says so on stderr and returns true: the lock guards, it never
// stops the game on its own account. (From Mario Kart: Double Dash!! and Billy Hatcher.)
bool lock_user_folder(unsigned wait_ms);
// Lets go of it, for the program started again in its place (restart.cpp on Windows, where the
// new process starts before this one ends).
void unlock_user_folder();

}  // namespace qilin::host
