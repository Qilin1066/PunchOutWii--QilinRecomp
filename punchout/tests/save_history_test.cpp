#include "save_history.hpp"
#include "qilin/path.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <random>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif
namespace fs = std::filesystem;
int main() {
    fs::path folder = fs::temp_directory_path() / u8"punchout-history-セーブ-é-";  // a name outside the code page
    folder += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    const fs::path nand = folder / "nand", save = nand / "title/game/save.dat";
    fs::create_directories(save.parent_path());
    int failures = 0;
    const auto check = [&](bool ok, const char* what) { std::printf("%s %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++failures; };
    const auto write = [&](const std::string& text) { std::ofstream out(save, std::ios::binary); out << text; };
    const auto read = [&](const fs::path& path) { std::ifstream in(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
    std::string error;
    for (int i = 0; i < 8; ++i) {
        write("version " + std::to_string(i));
        check(punchout::backup_save(nand, save, error), "backup succeeds");
    }
#if defined(_WIN32)
    {
        // An old copy that can't be removed (held open by another program: an editor, a virus
        // scanner) doesn't refuse the save: the new copy is kept, and the old one goes at a later save.
        const fs::path history = folder / "save-backups/title/game/save.dat.history";
        std::vector<fs::path> kept;
        for (const auto& e : fs::directory_iterator(history)) kept.push_back(e.path());
        std::sort(kept.begin(), kept.end());
        {
            std::ifstream held(kept.front(), std::ios::binary);  // (shared for reading and writing, not for deleting)
            write("while the oldest is held");
            check(held && punchout::backup_save(nand, save, error), "a backup is made while the oldest copy can't be removed");
            check(fs::exists(kept.front()), "the held copy stays meanwhile");
        }
        write("after it is let go");
        check(punchout::backup_save(nand, save, error) && !fs::exists(kept.front()) &&
                  std::distance(fs::directory_iterator(history), fs::directory_iterator()) == 5,
              "and goes at the next save");
    }
#endif
    {
        // A read-only save is kept (its copy made writable to flush it), not refused, so the game can
        // still delete it and a backup of it can be restored.
        write("read-only save");
        fs::permissions(save, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        check(punchout::backup_save(nand, save, error), "a read-only save is kept");
        fs::permissions(save, fs::perms::owner_write, fs::perm_options::add);
    }
    auto backups = punchout::save_backups(folder);
    check(backups.size() == 5, "history bounded to five per save");
    const auto check_retention = [&](const char* fixture, bool restore) {
        const auto home = folder / fixture;
        const auto root = home / "nand";
        const auto live = root / "title/game/shared.dat";
        fs::create_directories(live.parent_path());
        const auto write_live = [&](const std::string& data) { std::ofstream(live, std::ios::binary) << data; };
        const std::string prefix(16401, 'a');
        bool saved = true;
        for (int i = 0; i < 5; ++i) {
            write_live(prefix + std::to_string(i));
            saved = punchout::backup_save(root, live, error) && saved;
        }
        const auto original = punchout::save_backups(home);
        check(saved && original.size() == 5 && read(original.back().file) == prefix + "0",
              "distinct saves spanning multiple comparison chunks fill the history");
        if (original.size() != 5) return;
        const auto selected = original.back().file;
        if (!restore) {
            for (int i = 0; i < 7; ++i)
                saved = punchout::backup_save(root, live, error) && saved;
            const auto kept = punchout::save_backups(home);
            check(saved && kept.size() == 5 && read(selected) == prefix + "0",
                  "identical writes preserve distinct restore points");
            return;
        }
#ifdef _WIN32
        write_live("current save before refused restore");
        check(punchout::request_save_restore(home, selected, error), "queue the oldest backup before a refused restore");
        const HANDLE locked = CreateFileW(live.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(locked != INVALID_HANDLE_VALUE, "lock the restore destination without delete sharing");
        if (locked != INVALID_HANDLE_VALUE) {
            check(!punchout::apply_save_restore(home, error) && error.find("cannot restore save") != std::string::npos,
                  "locked destination makes restore fail at replacement");
            CloseHandle(locked);
            check(read(live) == "current save before refused restore" &&
                  read(selected) == prefix + "0" && punchout::save_backups(home).size() == 5,
                  "a failed restore preserves the live save and all previous restore points");
            check(punchout::save_restore_pending(home), "the interrupted restore remains pending");
            check(punchout::apply_save_restore(home, error) && read(live) == prefix + "0" &&
                  !punchout::save_restore_pending(home), "unlocking the live save lets the pending restore finish");
        }
#endif
    };
    check_retention("repeat-fixture", false);
#ifdef _WIN32
    check_retention("restore-fixture", true);
#endif

    {
        const auto fixture = folder / "occupied-stages";
        const auto root = fixture / "nand";
        const auto live = root / "title/game/shared.dat";
        fs::create_directories(live.parent_path());
        std::ofstream(live, std::ios::binary) << "backup";
        const bool backed_up = punchout::backup_save(root, live, error);
        const auto history = punchout::save_backups(fixture);
        std::ofstream(live, std::ios::binary) << "current";
        auto old_stage = live;
        old_stage += ".restore.tmp";
        std::ofstream(old_stage, std::ios::binary) << "neighbor";
        for (int i = 0; i < 64; ++i) {
            auto occupied = live;
            occupied += ".stage" + std::to_string(i);
            fs::create_directory(occupied);
        }
        const bool restored = backed_up && history.size() == 1 &&
            punchout::request_save_restore(fixture, history.front().file, error) &&
            punchout::apply_save_restore(fixture, error);
        auto last_stage = live;
        last_stage += ".stage63";
        bool leaked = false;
        for (const auto& entry : fs::directory_iterator(live.parent_path()))
            leaked |= entry.path().filename().string().starts_with(".qilin-restore-");
        check(restored && read(live) == "backup" && read(old_stage) == "neighbor" &&
              fs::is_directory(last_stage) && !leaked,
              "restore reserves a fresh stage without touching old staging paths");
    }
    {
        // A selection queued after a start claimed an earlier one (not made by the menu, which
        // refuses while a claimed restore is unfinished): both are carried out at the same start,
        // the one chosen last winning, and neither request is lost or left behind.
        const auto fixture = folder / "newer-selection";
        const auto root = fixture / "nand";
        const auto live = root / "title/game/newer.dat";
        fs::create_directories(live.parent_path());
        std::ofstream(live, std::ios::binary) << "claimed";
        bool ok = punchout::backup_save(root, live, error);
        std::ofstream(live, std::ios::binary) << "chosen last";
        ok = ok && punchout::backup_save(root, live, error);
        std::ofstream(live, std::ios::binary) << "current";
        const auto history = punchout::save_backups(fixture);  // newest first
        const auto queued = fixture / "restore-save.txt";
        ok = ok && history.size() == 2 && punchout::request_save_restore(fixture, history[0].file, error);
        const std::string newer = read(queued);
        ok = ok && punchout::request_save_restore(fixture, history[1].file, error);
        fs::rename(queued, fixture / "restore-save.applying.txt");
        std::ofstream(queued, std::ios::binary) << newer;
        std::vector<fs::path> restored_files;
        check(ok && punchout::apply_save_restore(fixture, error, &restored_files) && read(live) == "chosen last" &&
                  !punchout::save_restore_pending(fixture),
              "a newer selection beside a claimed restore is applied after it, not discarded");
        check(restored_files.size() == 2 && fs::equivalent(restored_files[0], live) && fs::equivalent(restored_files[1], live),
              "both restores at that start name the file they replaced");
    }
    {
        const auto fixture = folder / "failure-records";
        const auto request = fixture / "restore-save.txt";
        const auto first = fixture / "restore-save.failed.txt";
        const auto second = fixture / "restore-save.failed.1.txt";
        fs::create_directories(fixture);
        std::ofstream(first, std::ios::binary) << "earlier failure";
        fs::create_directory(second);
        std::ofstream(second / "note", std::ios::binary) << "neighbor";
        std::ofstream(request, std::ios::binary) << "next invalid request";
        const bool failed = !punchout::apply_save_restore(fixture, error);
        check(failed && !fs::exists(request) && read(first) == "earlier failure" &&
              read(second / "note") == "neighbor" &&
              read(fixture / "restore-save.failed.2.txt") == "next invalid request",
              "quarantine preserves prior failed requests and occupied paths");
    }
    const auto selected = backups.back().file; // oldest retained: exercises pruning during restore
    const std::string selected_data = read(selected);
    write("current save");
    const fs::path old_temporary = folder / "restore-save.txt.tmp";
    fs::create_directory(old_temporary);
    const auto pending_request_path = folder / "restore-save.txt";
    check(punchout::request_save_restore(folder, selected, error), "restore request queued");
    // A claim cut short between link() and unlink() (the exclusive rename's fallback): the
    // request under both names.
    fs::copy_file(pending_request_path, folder / "restore-save.applying.txt");
    check(read(save) == "current save", "queued restore leaves running game's save untouched");
    fs::path neighboring_save = save;
    neighboring_save += ".restore.tmp";
    std::ofstream(neighboring_save, std::ios::binary) << "another save";
    fs::path occupied_stage = save;
    occupied_stage += ".stage0";
    fs::create_directory(occupied_stage);
    std::ofstream(occupied_stage / "save", std::ios::binary) << "already there";
    fs::path occupied_file = save;
    occupied_file += ".stage1";
    std::ofstream(occupied_file, std::ios::binary) << "also there";
    std::vector<fs::path> restored_files{folder / "stale"};
    check(punchout::apply_save_restore(folder, error, &restored_files) && read(save) == selected_data, "restore applied before next boot");
    check(restored_files.size() == 1 && fs::equivalent(restored_files[0], save),
          "the restore names the file it replaced (main.cpp: the Miis' restore is shared, not put back)");
    check(punchout::apply_save_restore(folder, error, &restored_files) && restored_files.empty(),
          "a start with no restore names none");
    check(!fs::exists(pending_request_path) && !fs::exists(folder / "restore-save.applying.txt"),
          "a completed restore clears the leftover copy of its own request");
    fs::path owned_stage = save;
    owned_stage += ".stage2";
    check(read(neighboring_save) == "another save" && read(occupied_stage / "save") == "already there" &&
              read(occupied_file) == "also there" && !fs::exists(owned_stage),
          "restore preserves neighboring files and removes only its own stage");
    bool current_preserved = false;
    for (const auto& item : punchout::save_backups(folder)) current_preserved |= read(item.file) == "current save";
    check(current_preserved, "pre-restore save can be recovered");
    check(!fs::exists(folder / "restore-save.txt"), "completed restore request removed");
    check(fs::is_directory(old_temporary), "queueing a restore leaves a pre-existing staging path alone");
    check(!punchout::request_save_restore(folder, folder / "../outside.bak", error), "outside path rejected");
    { std::ofstream invalid(folder / "restore-save.txt"); invalid << "../../outside.bak\n"; }
    check(!punchout::apply_save_restore(folder, error) && read(save) == selected_data, "bad request cannot modify current save");
    check(!fs::exists(folder / "restore-save.txt") && fs::exists(folder / "restore-save.failed.txt") &&
              punchout::apply_save_restore(folder, error),
          "a failed request is set aside: the next start isn't stopped by it again");
    // A request edited on Windows: a byte-order mark and CR LF.
    write("current again");
    const auto second = punchout::save_backups(folder).front().file;
    const std::string second_data = read(second);
    check(punchout::request_save_restore(folder, second, error), "second restore request queued");
    {
        const std::string line = read(folder / "restore-save.txt");
        std::ofstream edited(folder / "restore-save.txt", std::ios::binary);
        edited << "\xEF\xBB\xBF" << line.substr(0, line.size() - 1) << "\r\n";
    }
    check(punchout::apply_save_restore(folder, error) && read(save) == second_data, "request with a byte-order mark and CR LF applied");
    { std::ofstream huge(folder / "restore-save.txt", std::ios::binary); huge << std::string(2000, 'a') << '\n'; }
    check(!punchout::apply_save_restore(folder, error), "oversized request refused");
#if defined(_WIN32)
    { std::ofstream malformed(folder / "restore-save.txt", std::ios::binary); malformed << "\xC3\x28\n"; }
    check(!punchout::apply_save_restore(folder, error) && !fs::exists(folder / "restore-save.txt"),
          "a restore request with an invalid UTF-8 path is set aside");
#endif
    fs::remove(folder / "restore-save.txt");
    // A stale staging file from an interrupted operation is never offered as a backup.
    { fs::path tmp = backups.front().file; tmp += ".tmp"; std::ofstream partial(tmp); partial << "partial"; }
    check(punchout::save_backups(folder).size() == 5, "incomplete backups ignored");
    fs::create_directories(folder / "save-backups/title/game/blocked.dat.history");
    const fs::path blocked = nand / "title/game/blocked.dat";
    fs::create_directory(blocked);
    check(!punchout::backup_save(nand, blocked, error), "non-file destination reports failure");
    {
        // The clock set back: a new copy is named after the newest kept, so the pruning doesn't take it at once.
        for (int i = 0; i < 5; ++i)
            std::ofstream(folder / "save-backups" / "title/game/save.dat.history" /
                          ("00007258118400000000-00000" + std::to_string(i) + ".bak"), std::ios::binary) << "from 2200";
        write("after the clock went back");
        check(punchout::backup_save(nand, save, error), "a backup with the clock set back");
        bool kept = false;
        for (const auto& item : punchout::save_backups(folder)) kept |= read(item.file) == "after the clock went back";
        check(kept, "is kept, not pruned at once as the oldest");
        const auto by_clock = punchout::save_backups(folder);
        check(!by_clock.empty() && read(by_clock.front().file) == "after the clock went back" && by_clock.front().label.find("2200-") == std::string::npos,
              "is offered first, under the date it was made at and not the one it is named by");
        // A copy cut short by a crash left its .tmp under the name the set-back clock gives next.
        std::ofstream(folder / "save-backups" / "title/game/save.dat.history" / "00007258118400000002-000000.bak.tmp", std::ios::binary) << "cut short";
        write("after a copy was cut short");
        check(punchout::backup_save(nand, save, error), "a backup where a crash left a copy under its name");
        check(fs::exists(folder / "save-backups" / "title/game/save.dat.history" / "00007258118400000002-000000.bak.tmp"), "a new snapshot leaves a recent legacy temporary alone");
    }
    {
        // Copies cut short under names that never come round again go at the next start, unless recent.
        const fs::path history = folder / "save-backups" / "title/game/save.dat.history";
        const fs::path stale = history / "00000000000000000001-000000.bak.tmp", recent = history / "00000000000000000002-000000.bak.tmp";
        const fs::path other = history / "notes.tmp";
        fs::create_directories(history);
        for (const fs::path& path : {stale, recent, other}) std::ofstream(path, std::ios::binary) << "cut short";
        fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(1));
        fs::last_write_time(other, fs::file_time_type::clock::now() - std::chrono::hours(1));
        const size_t before = punchout::save_backups(folder).size();
        check(punchout::apply_save_restore(folder, error), "a start with no restore request");
        check(!fs::exists(stale), "an old copy cut short is removed at the start");
        check(fs::exists(recent), "a recent one stays (it may be being written)");
        check(fs::exists(other), "a file that isn't a backup copy stays");
        check(punchout::save_backups(folder).size() == before, "the backups themselves stay");
    }
    {
        const fs::path request = folder / "restore-save.txt";
        const fs::path failed = folder / "restore-save.failed.txt";
        const std::string earlier_failure = "previous failure";
        std::ofstream(failed, std::ios::binary) << earlier_failure;
        fs::create_directory(request);
        std::ofstream(request / "notes", std::ios::binary) << "keep";
        check(!punchout::apply_save_restore(folder, error) && error == "restore request is not a regular file" &&
                  read(request / "notes") == "keep" && read(failed) == earlier_failure,
              "a directory at the request path stays in place");
        fs::remove(request / "notes");
        fs::remove(request);
        fs::remove(failed);

        fs::create_directory(failed);
        std::ofstream(request, std::ios::binary) << "invalid request";
        check(!punchout::apply_save_restore(folder, error) && fs::is_directory(failed) &&
                  (!fs::exists(request) || read(request) == "invalid request"),
              "a directory at the first failure-record path stays in place");
        fs::remove(request);
        fs::remove(failed);

        check(punchout::apply_save_restore(folder, error) && error.empty(),
              "a start with no request clears earlier restore errors");
    }
    {
        const fs::path test_folder = qilin::long_folder(folder / "ordering");
        const fs::path history = test_folder / "save-backups" / "title" / "game";
        const fs::path a = history / "a.history" / "00000000000000000001-000000.bak";
        const fs::path z = history / "z.history" / a.filename();
        fs::create_directories(a.parent_path());
        fs::create_directories(z.parent_path());
        std::ofstream(a, std::ios::binary) << "first";
        std::ofstream(z, std::ios::binary) << "second";
        const auto sorted = punchout::save_backups(test_folder);
        check(sorted.size() == 2 && sorted[0].file == z && sorted[1].file == a,
              "backups with matching timestamps have a stable path order");
    }
    {
        // Besides the newest five, the newest copy of each of the seven days before is kept: a game that
        // saves often left only the last session's.
        const fs::path daily = nand / "title/game/daily.dat", history = folder / "save-backups/title/game/daily.dat.history";
        fs::create_directories(history);
        const long long now = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const auto name = [&](int days_ago) {
            char text[32];
            std::snprintf(text, sizeof text, "%020lld-000000.bak", now - days_ago * 86400LL * 1000000LL);
            return history / text;
        };
        for (int d = 1; d <= 10; ++d) std::ofstream(name(d), std::ios::binary) << "day " << d;
        for (int i = 0; i < 6; ++i) {
            std::ofstream(daily, std::ios::binary) << "today " << i;
            check(punchout::backup_save(nand, daily, error), "a backup of today's save");
        }
        const auto count = std::distance(fs::directory_iterator(history), fs::directory_iterator());
        check(count == 12 && fs::exists(name(1)) && fs::exists(name(7)) && !fs::exists(name(8)) && !fs::exists(name(10)),
              "the newest five and one a day for the week before are kept");
    }
    {
        // A merged history's second copy of one moment ("-2") is the newer of the two, first in the list.
        const fs::path merged = folder / "merged", history = merged / "save-backups/title/game/m.history";
        fs::create_directories(history);
        std::ofstream(history / "00000000000000000001-000000.bak", std::ios::binary) << "first";
        std::ofstream(history / "00000000000000000001-000000-2.bak", std::ios::binary) << "second";
        const auto sorted = punchout::save_backups(merged);
        check(sorted.size() == 2 && sorted[0].file.filename() == "00000000000000000001-000000-2.bak",
              "a copy with a collision suffix is the newer");
    }
    {
        // A data folder so long that the history's names pass Windows' limit: the second save was refused there.
        fs::path deep = folder;
        while (deep.native().size() < 185) deep /= "a folder in a folder";
        const fs::path root = qilin::long_folder(deep), live = root / "nand" / "title" / "game" / "save.dat";
        fs::create_directories(live.parent_path());
        const auto write_live = [&](const std::string& data) { std::ofstream(live, std::ios::binary) << data; };
        write_live("one");
        const bool first = punchout::backup_save(root / "nand", live, error);
        write_live("two");
        const bool again = punchout::backup_save(deep / "nand", deep / "nand" / "title" / "game" / "save.dat", error);
        const auto list = punchout::save_backups(deep);
        check(first && again && list.size() == 2, "a long data folder: each save's copy is kept, whichever way it is named");
        write_live("three");
        const bool chosen = list.size() == 2 && punchout::request_save_restore(deep, deep / list.back().file.lexically_relative(root), error);
        const bool applied = chosen && punchout::apply_save_restore(deep, error);
        check(applied && read(live) == "one", "and one of them restored");
        if (!error.empty()) std::printf("(%s)\n", error.c_str());
        fs::path top = root;
        while (top.parent_path().filename() == "a folder in a folder") top = top.parent_path();
        fs::remove_all(top);
    }
    {
        // A save from elsewhere dropped on the window.
        const fs::path home = folder / "elsewhere", live = home / "nand/title/00010000/525a5445/data/Sports2.dat", from = home / "sports2.DAT";
        fs::create_directories(home);
        const auto put = [](const fs::path& path, const std::string& data) { std::ofstream(path, std::ios::binary) << data; };
        put(from, "WSP2 from the console");
        check(punchout::import_save(home, from, error) == punchout::SaveImport::no_save_yet, "before the game has made a save there is no telling one");
        fs::create_directories(live.parent_path());
        put(live.parent_path() / "banner.bin", "WIBN");
        put(live, "WSP2 played on the PC");
        put(from, "WSP2 from the console, cut");
        const bool size = punchout::import_save(home, from, error) == punchout::SaveImport::not_a_save;
        put(from, "\x12\x34\x56\x78 locked console!!");
        check(size && punchout::import_save(home, from, error) == punchout::SaveImport::not_a_save && !punchout::save_restore_pending(home), "one of another size, or encrypted, is refused");
        put(from, "WSP2 from the console");
        check(punchout::import_save(home, from, error) == punchout::SaveImport::taken && read(live) == "WSP2 played on the PC" && punchout::save_restore_pending(home), "a save of the game's is taken, for the next start");
        put(live, "WSP2 played once more");
        check(punchout::apply_save_restore(home, error) && read(live) == "WSP2 from the console" && read(from) == "WSP2 from the console", "which puts it in place");
        bool kept = false;
        for (const auto& item : punchout::save_backups(home)) kept |= read(item.file) == "WSP2 played once more";
        check(kept, "and keeps the one that was there");
    }
    fs::remove_all(folder);
    return failures ? 1 : 0;
}
