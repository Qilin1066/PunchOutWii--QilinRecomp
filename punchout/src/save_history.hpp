// Bounded save history, stored outside the emulated NAND.
#pragma once
#include <filesystem>
#include <string>
#include <vector>
namespace punchout {
struct SaveBackup { std::filesystem::path file; std::string label; };
// Keep the five most recent pre-write copies per NAND file.
bool backup_save(const std::filesystem::path& nand, const std::filesystem::path& file, std::string& error);
std::vector<SaveBackup> save_backups(const std::filesystem::path& folder);
// A restore is applied on the next start, before any guest file is opened; apply_save_restore also
// removes backup copies a crash cut short (<name>.bak.tmp untouched for ten minutes).
// Cancel any unfinished restore before choosing another backup.
bool request_save_restore(const std::filesystem::path& folder, const std::filesystem::path& backup, std::string& error);
bool apply_save_restore(const std::filesystem::path& folder, std::string& error);
// A selection waits in the data folder as restore-save.txt until the next start claims it
// (restore-save.applying.txt) and carries it out. Both count as pending, and cancellation
// removes both, with a claimed restore's staged copy: a claimed restore that couldn't finish
// has to be cancelled before another backup can be chosen.
bool save_restore_pending(const std::filesystem::path& folder);
bool cancel_save_restore(const std::filesystem::path& folder, std::string& error);
}  // namespace punchout
