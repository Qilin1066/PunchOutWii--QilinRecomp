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
// Pending selections live beside the save history. A restore already claimed
// by startup is kept separately and is never removed by cancellation.
bool save_restore_pending(const std::filesystem::path& folder);
bool cancel_save_restore(const std::filesystem::path& folder, std::string& error);
}  // namespace punchout
