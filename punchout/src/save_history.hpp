// Bounded save history, stored outside the emulated NAND.
#pragma once
#include <filesystem>
#include <string>
#include <vector>
namespace punchout {
struct SaveBackup { std::filesystem::path file; std::string label; };
// Keep the five most recent pre-write copies per NAND file, and the newest of each of the seven days
// before them.
bool backup_save(const std::filesystem::path& nand, const std::filesystem::path& file, std::string& error);
std::vector<SaveBackup> save_backups(const std::filesystem::path& folder);
// A restore is applied on the next start, before any guest file is opened; apply_save_restore also
// removes backup copies a crash cut short (<name>.bak.tmp untouched for ten minutes).
// Cancel any unfinished restore before choosing another backup.
bool request_save_restore(const std::filesystem::path& folder, const std::filesystem::path& backup, std::string& error);
// restored_files, if given: each file a restore replaced at this start (a request finished, even
// when a later one then fails), so the start can follow up on it (the Miis: mii::restored_from_history).
// A save from elsewhere (a Wii's own memory, a copy of an earlier folder): taken where it has the name, the size and
// the first bytes of a save the game keeps here. It joins the history and is restored at the next start, the save there
// is by then kept as by any restore.
enum class SaveImport { taken, not_a_save, no_save_yet, failed };
SaveImport import_save(const std::filesystem::path& folder, const std::filesystem::path& file, std::string& error);
bool apply_save_restore(const std::filesystem::path& folder, std::string& error,
                        std::vector<std::filesystem::path>* restored_files = nullptr);
// A selection waits in the data folder as restore-save.txt until the next start claims it
// (restore-save.applying.txt) and carries it out. Both count as pending, and cancellation
// removes both, with a claimed restore's staged copy: a claimed restore that couldn't finish
// has to be cancelled before another backup can be chosen.
bool save_restore_pending(const std::filesystem::path& folder);
bool cancel_save_restore(const std::filesystem::path& folder, std::string& error);
}  // namespace punchout
