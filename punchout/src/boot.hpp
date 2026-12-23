// Booting the game (boot.cpp).
#pragma once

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
// What to tell the player about the last save that couldn't be written (a full disk, a read-only
// folder), once: empty if none since the last call (nand.cpp; the window's thread asks each frame).
std::string take_save_warning();
// Before the program ends from the window's thread (the window closed, Quit): waits up to 3 s for a
// save the game's thread is writing to finish, then keeps any other from starting (nand.cpp).
// False if it gave up waiting.
bool finish_saves();

}  // namespace punchout
