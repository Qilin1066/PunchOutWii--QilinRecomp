// Booting the game (boot.cpp).
#pragma once

#include <chrono>
#include <filesystem>
#include <span>
#include <string>

#include "qilin/rt/system.hpp"

namespace punchout {

// main.dol (checked against the supported build) into MEM1, and the boot
// information in low memory. `folder` holds the extracted disc: sys/, files/.
void load_game(const std::filesystem::path& folder);

// __start, natively: registers, data, DBInit, OSInit, constructors, main, exit.
[[noreturn]] void start_game();

// Each library's replacements (os.cpp, ...).
std::span<const qilin::rt::Provided> os_replacements();
std::span<const qilin::rt::Provided> dvd_replacements();
std::span<const qilin::rt::Provided> vi_replacements();
// The console settings the game reads (sc.cpp), from the settings file; before the game starts.
void set_console(unsigned language, bool widescreen, unsigned sound);
std::span<const qilin::rt::Provided> sc_replacements();
std::span<const qilin::rt::Provided> wpad_replacements();
std::span<const qilin::rt::Provided> nand_replacements();
// The save folder made ready (the copies cut short last time deleted, /tmp emptied, the Miis'
// database put in the flash: mii_db.hpp) on a host thread of its own, from before the game starts;
// the game's NANDInit waits for it (nand.cpp). Without it, NANDInit does it on the game's thread.
void prepare_saves();
// What to tell the player about the last save that couldn't be written (a full disk, a read-only
// folder), once: empty if none since the last call (nand.cpp; the window's thread asks each frame).
std::string take_save_warning();
bool disc_folder_away();
// The game is in the middle of a save: one of its files was made, written, moved or deleted within `quiet`, or is being
// written now (nand.cpp; any thread). For the app sent to the background, which parks the game once it isn't.
bool save_under_way(std::chrono::milliseconds quiet);
// Until what the game has asked to be written is on the disk, `limit` at most. False if it isn't.
bool wait_for_saves(std::chrono::milliseconds limit);

// The disc's and the saves' disk work since the last call, for the five-second report (vi.cpp).
// Reads (dvd.cpp): count, bytes, time from the ask to the bytes in memory (in all, and the worst),
// the drive's own time, and how many a game thread waited for (DVDReadPrio, DVDRead). Saves
// (nand.cpp): the disk jobs (closes, first writes in place, descriptors let go), their time in all
// and the worst; bytes are those of first writes, the only ones a job carries.
// The disc's ask-to-in time is also split: waiting behind the reads asked before (queue_ns), the
// drive's own (drive_ns, of which opening files open_ns), and from the drive's end to the bytes in
// guest memory (deliver_ns). The disc's files opened (opens; reopens: of the file closed last), and
// the reads that went ahead of one waiting, by priority (ahead).
struct DiskStats {
    uint64_t count = 0, bytes = 0, total_ns = 0, worst_ns = 0, drive_ns = 0, waited = 0, queue_ns = 0, deliver_ns = 0;
    uint64_t open_ns = 0, opens = 0, reopens = 0, ahead = 0;
};
DiskStats take_disc_stats();
// The last file the game opened and how long ago, in words (any thread).
std::string dvd_last_open();
DiskStats take_save_stats();

}  // namespace punchout
