// Real NAND replacements over synthetic guest memory and a temporary save tree.
#include "boot.hpp"
#include "build.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "threads.hpp"
#include "save_history.hpp"
#include "mii_db.hpp"
#include "held_save_cases.hpp"
#include "../../recomp/tests/deep_folder.hpp"
#include "qilin/path.hpp"
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include <chrono>
#if !defined(_WIN32)
#include <sys/resource.h>
#include <csignal>
#endif

namespace rt = qilin::rt;
namespace fs = std::filesystem;
namespace {
// (A name joined to it with Windows' own separators: a \\?\C:\... folder takes no '/'.)
struct DataFolder : fs::path {
    using fs::path::path;
    using fs::path::operator=;
    friend fs::path operator/(const DataFolder& folder, const fs::path& name) { return (static_cast<const fs::path&>(folder) / name).make_preferred(); }
};
DataFolder folder;
std::vector<std::function<void(rt::Cpu&)>> pending;
unsigned callbacks = 0;
uint32_t last_callback_result = 0;
}
namespace qilin::host {
fs::path user_folder() { return folder; }
}
namespace punchout {
void post_interrupt(std::function<void(rt::Cpu&)> fn) { pending.push_back(std::move(fn)); }
void guest_callback(rt::Cpu&, uint32_t, uint32_t result, uint32_t) { ++callbacks; last_callback_result = result; }
// Without the OS and thread model (os.cpp, threads.cpp): closes are done on the caller's thread, as
// in a deterministic replay, so each is on the disk when its call returns (the save thread's own
// path is gpu_test's, with the whole runtime).
bool replay_mode = true;
bool replay() { return replay_mode; }
uint64_t game_clock = 1000;  // (the game's own, which stands still while it is parked)
uint64_t time_base() { return game_clock; }
void add_timer_source(std::function<void()>, std::function<uint64_t()>, bool) {}
void wake_idle() {}
void wait_on(rt::Cpu&, uint32_t) {}
void wake_all(rt::Cpu&, uint32_t) {}
bool guest_threads_running() { return false; }
bool set_this_thread_priority(Priority) { return true; }
}
int main(int argc, char** argv) {
    // A data folder named outside the system's code page (Japanese, accents),
    // as a player's own %LOCALAPPDATA% can be: every save goes through it.
    folder = fs::temp_directory_path() / u8"punchout-nand-セーブ-Ærøskøbing-";
    folder += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    // Or one very deep in others, named as the launcher names such a folder on Windows (\\?\C:\...).
    std::optional<deep::Folder> far_down;
    if (argc > 1 && std::strcmp(argv[1], "deep") == 0) folder = far_down.emplace("nand-test").path / u8"セーブ";
    // Or one long enough for the save history's names to pass Windows' limit, named plainly: the second save was refused.
    if (argc > 1 && std::strcmp(argv[1], "long") == 0) folder += "-" + std::string(90, 'x');
    // The shared Mii database in the test's own folder (<PUNCHOUT_SAVE_DIR>/miis), not beside it.
#if defined(_WIN32)
    _wputenv_s(L"PUNCHOUT_SAVE_DIR", folder.c_str());
#else
    setenv("PUNCHOUT_SAVE_DIR", folder.c_str(), 1);
#endif
    folder = qilin::long_folder(folder);  // (the test looks into it without the limit)
    rt::init({{}, {}});
    punchout::build::run_supported();  // R7PP01: its home is /title/00010000/52375050/data
    auto cpu = rt::new_cpu();
    constexpr uint32_t path = 0x80100000, info = path + 0x100, buffer = path + 0x200, result = path + 0x300, block = path + 0x400;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const auto call = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0,
                          uint32_t e = 0, uint32_t f = 0, uint32_t g = 0) {
        cpu.r[3] = a; cpu.r[4] = b; cpu.r[5] = c; cpu.r[6] = d; cpu.r[7] = e; cpu.r[8] = f; cpu.r[9] = g;
        for (const auto& replacement : punchout::nand_replacements())
            if (std::strcmp(name, replacement.name) == 0) { replacement.fn(cpu); return int32_t(cpu.r[3]); }
        std::fprintf(stderr, "unknown test replacement: %s\n", name);
        ++failures;
        return int32_t(-999);
    };
    check(call("NANDInit") == 0, "NAND starts in temporary tree");
    {
        // The Mii database: NANDInit made the shared one, with the starter Miis, and copied it into the
        // flash, where RFL looks (without it the game said "There are no Mii characters available").
        namespace mii = punchout::mii;
        std::vector<uint8_t> db, shared_db;
        std::string why;
        check(mii::read_all(folder / "nand/shared2/menu/FaceLib/RFL_DB.dat", db) && mii::valid_database(db, why) &&
                  mii::count_miis(db) == mii::starter_miis().size() && mii::read_all(folder / "miis/database/RFL_DB.dat", shared_db) &&
                  shared_db == db,
              "a valid Mii database with the starter Miis is made at start, shared, and copied into the flash");
        // RFL writing it (NANDPrivateOpen, write, close): its hidden part reaches the shared one.
        std::vector<uint8_t> written = db;
        written[mii::kHiddenAt + 8] = 0x80, written[mii::kHiddenAt + 15] = 0x42;  // a hidden entry's create ID
        mii::seal(written);
        constexpr uint32_t whole_db = 0x80200000;
        std::memcpy(rt::guest_ptr(whole_db), written.data(), mii::kDatabaseSize);
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/shared2/menu/FaceLib/RFL_DB.dat");
        check(call("NANDPrivateOpen", path, info, 2) == 0 &&
                  call("NANDWrite", info, whole_db, mii::kDatabaseSize) == int32_t(mii::kDatabaseSize) && call("NANDClose", info) == 0,
              "the game writes the Mii database");
        std::vector<uint8_t> now;
        check(mii::read_all(mii::shared_file(folder / "miis"), now) && mii::valid_database(now, why) &&
                  now[mii::kHiddenAt + 8] == 0x80 && now[mii::kHiddenAt + 15] == 0x42 && mii::count_miis(now) == mii::starter_miis().size(),
              "the game's write of the Mii database is shared, its Miis kept");
    }
    // Whether a save would fit: by the disk's free space. One block fits; 0xFFFFFFFF blocks (64 TiB)
    // doesn't, and is said so (NAND_CHECK_SYS_INSSPACE) rather than "fits" (as it was, whatever the disk).
    rt::poke32(result, 0xEEEEEEEEu);
    check(call("NANDCheck", 1, 1, result) == 0 && rt::peek32(result) == 0, "a save the disk can hold fits");
    check(call("NANDCheck", 0xFFFFFFFFu, 1, result) == 0 && rt::peek32(result) == 4, "one the disk can't hold doesn't");
    rt::poke32(result, 0xEEEEEEEEu);
    check(call("NANDCheckAsync", 0xFFFFFFFFu, 1, result, 123, block) == 0 && rt::peek32(result) == 4, "nor asked asynchronously");
    pending.clear();
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "save.dat");
    check(call("NANDCreate", path) == 0 && call("NANDCreate", path) == -6, "create and duplicate");
#if defined(_WIN32)
    {
        constexpr uint32_t held_path = 0x80140000, held_info = held_path + 0x100, held_dir = held_path + 0x180, held_buffer = held_path + 0x200;
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(held_path)), "held.bin");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(held_dir)), "/tmp");
        held_cases::Game game;
        game.create = [&] { return call("NANDCreate", held_path); };
        game.type = [&] { return call("NANDGetType", held_path, held_buffer); };
        game.remove = [&] { return call("NANDDelete", held_path); };
        game.move = [&] { return call("NANDMove", held_path, held_dir); };
        game.close = [&] { return call("NANDClose", held_info); };
        game.open = [&](uint32_t mode) { return call("NANDOpen", held_path, held_info, mode); };
        game.safe_open = [&] {
            const int32_t started = call("NANDPrivateSafeOpenAsync", held_path, held_info, 3, held_buffer, 32, 123, block);
            if (started != 0) return started;
            const auto due = std::exchange(pending, {});
            for (const auto& fn : due) fn(cpu);
            return static_cast<int32_t>(last_callback_result);
        };
        game.read = [&](uint32_t size) {
            const int32_t got = call("NANDRead", held_info, held_buffer, size);
            return got > 0 ? std::string(reinterpret_cast<const char*>(rt::guest_ptr(held_buffer)), static_cast<size_t>(got)) : std::string();
        };
        game.write = [&](const std::string& bytes) {
            std::memcpy(rt::guest_ptr(held_buffer), bytes.data(), bytes.size());
            return call("NANDWrite", held_info, held_buffer, static_cast<uint32_t>(bytes.size()));
        };
        held_cases::run(game, folder / "nand", check);
        callbacks = 0;
    }
#endif
    check(call("NANDOpen", path, info, 0) == -8 && call("NANDOpen", path, info, 4) == -8, "invalid open modes rejected");
    // A name a host would read as a separator or a drive never reaches the host's folders.
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), "..\\..\\outside.dat");
    check(call("NANDCreate", buffer) == -8 && call("NANDOpen", buffer, info, 1) == -8 && call("NANDDelete", buffer) == -8,
          "a path with a backslash is invalid");
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), "C:outside.dat");
    check(call("NANDCreate", buffer) == -8 && call("NANDGetType", buffer, result) == -8 && call("NANDChangeDir", buffer) == -8,
          "a path with a colon is invalid");
    // Names Windows reads as a device, or with a trailing dot or space it drops, never reach the host.
    for (const char* odd : {"CON", "aux.dat", "nul.txt", "COM1", "lpt9.bin", "save.", "save "}) {
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), odd);
        check(call("NANDCreate", buffer) == -8 && call("NANDOpen", buffer, info, 1) == -8, odd);
    }
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), "console.dat");
    check(call("NANDCreate", buffer) == 0 && call("NANDDelete", buffer) == 0, "a name merely starting like a device is fine");
    check(call("NANDOpen", path, info, 3) == 0, "read-write open");
    rt::poke32(result, 0xEEEEEEEE);
    check(call("NANDGetLength", info, result) == 0 && rt::peek32(result) == 0, "the open descriptor is usable");
    check(call("NANDRead", info, 0, 0) == 0 && call("NANDWrite", info, 0, 0) == 0,
          "zero-byte transfers do not touch a guest buffer");
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), "/");
    check(call("NANDDelete", buffer) == -8 && fs::is_directory(folder / "nand"), "NAND deletion protects the root directory");
    std::memcpy(rt::guest_ptr(buffer), "old-save", 8);
    check(call("NANDWrite", info, buffer, 8) == 8, "write original save");
    check(call("NANDSeek", info, 3, 0) == 3 && call("NANDGetLength", info, result) == 0 && rt::peek32(result) == 8,
          "length query reads correct length");
    check(call("NANDSeek", info, 0, 1) == 3, "length query preserves position");
    check(call("NANDSeek", info, 0, 7) == -8, "invalid seek origin rejected");
    // Outside the file: refused, as the console's file system does, and the position kept.
    check(call("NANDSeek", info, 9, 0) == -8 && call("NANDSeek", info, 1, 2) == -8 && call("NANDSeek", info, uint32_t(-4), 1) == -8,
          "a seek past the end or before the start is refused");
    check(call("NANDSeek", info, 0, 1) == 3, "and the position stays");
    check(call("NANDSeek", info, 0, 2) == 8 && call("NANDSeek", info, uint32_t(-2), 1) == 6, "the end itself, and back from there");
    check(call("NANDSeek", info, 3, 0) == 3, "back to where it was");
    // A read, then a write with no seek between: the write goes where the read stopped.
    check(call("NANDSeek", info, 0, 0) == 0 && call("NANDRead", info, buffer + 16, 3) == 3, "read the first three bytes");
    std::memcpy(rt::guest_ptr(buffer + 16), "X", 1);
    const auto now_reads = [&](const char* want) {
        return call("NANDSeek", info, 0, 0) == 0 && call("NANDRead", info, buffer + 32, 8) == 8 &&
               std::memcmp(rt::guest_ptr(buffer + 32), want, 8) == 0;
    };
    check(call("NANDWrite", info, buffer + 16, 1) == 1 && now_reads("oldXsave"), "a write after a read lands where the read ended");
    std::memcpy(rt::guest_ptr(buffer + 16), "-", 1);
    check(call("NANDSeek", info, 3, 0) == 3 && call("NANDWrite", info, buffer + 16, 1) == 1 && now_reads("old-save"), "and put back");
    check(call("NANDClose", info) == 0 && rt::peek32(info) == 0xFFFFFFFFu, "close invalidates descriptor");
    check(call("NANDClose", info) == -8 && call("NANDRead", info, buffer, 1) == -8 &&
              call("NANDSeek", info, 0, 0) == -8 && call("NANDGetLength", info, result) == -8,
          "operations on a closed descriptor report INVALID");
    {
        // The new file was empty when first written: no copy of nothing in the history (it took one
        // of the five places and restoring it wiped the save).
        size_t copies = 0;
        for (const auto& b : punchout::save_backups(folder)) copies += b.label.find("save.dat") != std::string::npos;
        check(copies == 0, "a new file's first write keeps no empty copy in the history");
    }
    const size_t backups = punchout::save_backups(folder).size();
    check(call("NANDOpen", path, info, 1) == 0, "read-only open");
    check(call("NANDWrite", info, buffer, 8) == -1, "a write of a file opened for reading is refused (ACCESS)");
    check(punchout::save_backups(folder).size() == backups, "and takes no history copy");
    check(call("NANDClose", info) == 0, "the refused write leaves the close OK");
    check(call("NANDOpen", path, info, 2) == 0 && call("NANDRead", info, buffer + 16, 3) == -1 && call("NANDClose", info) == 0,
          "a read of a file opened for writing is refused (ACCESS)");
    const auto saved = folder / "nand/title/00010000/52375050/data/save.dat";
    const auto content = [&] { std::ifstream file(saved, std::ios::binary); return std::string(std::istreambuf_iterator<char>(file), {}); };
    check(content() == "old-save", "failed write leaves save intact");
    check(call("NANDPrivateSafeOpenAsync", path, info, 3, buffer, 32, 123, block) == 0 && callbacks == 0 && pending.size() == 1,
          "safe open queues rather than invokes callback");
    for (auto& fn : pending) fn(cpu);
    pending.clear();
    std::memcpy(rt::guest_ptr(buffer), "new-save", 8);
    check(call("NANDWrite", info, buffer, 8) == 8 && content() == "old-save", "safe write keeps old save until close");
    check(call("NANDSafeCloseAsync", info, 123, block) == 0 && content() == "new-save", "safe close commits complete replacement");
    check(fs::is_empty(folder / "nand/tmp"), "successful safe save leaves no temporary copies");
    check(punchout::take_save_warning().empty(), "a save that is written leaves nothing to tell the player");
    check(call("NANDOpen", path, info, 1) == 0 && call("NANDRead", info, buffer, 32) == 8 &&
          std::memcmp(rt::guest_ptr(buffer), "new-save", 8) == 0, "short read at EOF returns bytes, not an error");
    call("NANDClose", info);
#if !defined(_WIN32)
    // Simulate a full/limited filesystem after a safe copy has been opened.
    // A later successful close must not commit a partially written copy.
    check(call("NANDPrivateSafeOpenAsync", path, info, 3, buffer, 32, 123, block) == 0, "safe open before injected write error");
    struct rlimit previous{};
    if (getrlimit(RLIMIT_FSIZE, &previous) == 0) {
        auto limited = previous; limited.rlim_cur = 8;
        const auto signal_before = std::signal(SIGXFSZ, SIG_IGN);
        if (setrlimit(RLIMIT_FSIZE, &limited) == 0) {
            std::memset(rt::guest_ptr(buffer), 'x', 16);
            const auto result_write = call("NANDWrite", info, buffer, 16);
            setrlimit(RLIMIT_FSIZE, &previous);
            check(result_write == -1, "failed flush reports write failure");
            check(call("NANDSafeCloseAsync", info, 123, block) == 0, "async close queues failed result");
            check(content() == "new-save", "failed safe write never replaces last complete save");
            for (auto& fn : pending) fn(cpu);
            pending.clear();
            check(int32_t(last_callback_result) == -1, "failed safe close reaches its callback");
            {
                const std::string said = punchout::take_save_warning();
                check(said.find("save.dat") != std::string::npos && said.find("disk space") != std::string::npos,
                      "a failed write is told to the player, naming the save and what to do");
                check(punchout::take_save_warning().empty(), "and told once");
            }
        } else { call("NANDClose", info); }
        std::signal(SIGXFSZ, signal_before);
    } else { call("NANDClose", info); }
#endif
    // A history-storage failure must preserve the last complete save too.
    check(call("NANDPrivateSafeOpenAsync", path, info, 3, buffer, 32, 123, block) == 0, "safe open before blocked backup");
    std::memcpy(rt::guest_ptr(buffer), "bad-save", 8);
    check(call("NANDWrite", info, buffer, 8) == 8, "replacement staged before history failure");
    fs::rename(folder / "save-backups", folder / "saved-history");
    { std::ofstream obstruction(folder / "save-backups"); obstruction << "blocked"; }
    call("NANDSafeCloseAsync", info, 123, block);
    for (auto& fn : pending) fn(cpu);
    pending.clear();
    check(int32_t(last_callback_result) == -1 && content() == "new-save", "backup failure aborts save replacement");
    check(punchout::take_save_warning().find("save.dat") != std::string::npos, "a save that can't be swapped in is told to the player");
    fs::remove(folder / "save-backups"); fs::rename(folder / "saved-history", folder / "save-backups");
    // The cause gone, the next save goes through, and the player is told that too, once.
    for (int again = 0; again < 2; ++again) {
        check(call("NANDPrivateSafeOpenAsync", path, info, 3, buffer, 32, 123, block) == 0, "safe open after the failure");
        std::memcpy(rt::guest_ptr(buffer), "new-save", 8);
        call("NANDWrite", info, buffer, 8);
        call("NANDSafeCloseAsync", info, 123, block);
        for (auto& fn : pending) fn(cpu);
        pending.clear();
        check(content() == "new-save" && punchout::take_save_warning() == (again ? "" : "The save was written this time: save.dat."),
              again ? "a save like any other says nothing" : "a save that goes through after a failed one is said");
    }
    // Descriptor limit, followed by reuse of a released slot.
    for (uint32_t i = 0; i < 15; ++i) check(call("NANDOpen", path, info + i * 4, 1) == 0, "open within descriptor limit");
    check(call("NANDOpen", path, info + 60, 1) == -10, "sixteenth open reports descriptor limit");
    for (uint32_t i = 0; i < 15; ++i) call("NANDClose", info + i * 4);
    check(call("NANDOpen", path, info, 1) == 0, "released descriptor is reusable");
    call("NANDClose", info);
    {
        // A NANDFileInfo opened again while still open: the SDK writes the new descriptor over the old
        // one, which stays open out of reach. A safe write left so is never swapped in, and its copy goes.
        check(call("NANDPrivateSafeOpenAsync", path, info, 3, buffer, 32, 123, block) == 0, "a safe open");
        for (auto& fn : pending) fn(cpu);
        pending.clear();
        const uint32_t safe_fd = rt::peek32(info);
        std::memcpy(rt::guest_ptr(buffer), "lost-sav", 8);
        check(call("NANDWrite", info, buffer, 8) == 8, "written to");
        check(call("NANDOpen", path, info, 3) == 0 && rt::peek32(info) != safe_fd, "the same file info opened again: a new descriptor");
        check(content() == "new-save" && fs::is_empty(folder / "nand/tmp"), "the safe write left open is never swapped in");
        check(call("NANDRead", info, buffer, 8) == 8 && std::memcmp(rt::guest_ptr(buffer), "new-save", 8) == 0 &&
                  call("NANDClose", info) == 0, "the new descriptor reads and closes");
        // A plain open left so doesn't hold the save open: a safe save onto it still swaps in (Windows
        // refuses a rename onto an open file).
        check(call("NANDOpen", path, info, 1) == 0, "a plain open");
        const uint32_t plain_fd = rt::peek32(info);
        // An open that fails writes nothing to the info: the descriptor it holds stays its own.
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), "missing.dat");
        check(call("NANDOpen", buffer, info, 1) == -12 && rt::peek32(info) == plain_fd &&
                  call("NANDGetLength", info, result) == 0 && rt::peek32(result) == 8,
              "a failed open again leaves the info's descriptor open and usable");
        check(call("NANDOpen", path, info, 1) == 0 && rt::peek32(info) != plain_fd && call("NANDClose", info) == 0,
              "a plain open opened again");
        check(call("NANDPrivateSafeOpenAsync", path, info, 3, buffer, 32, 123, block) == 0, "a safe open after it");
        for (auto& fn : pending) fn(cpu);
        pending.clear();
        std::memcpy(rt::guest_ptr(buffer), "re-saved", 8);
        check(call("NANDWrite", info, buffer, 8) == 8 && call("NANDSafeCloseAsync", info, 123, block) == 0, "written");
        for (auto& fn : pending) fn(cpu);
        pending.clear();
        check(last_callback_result == 0 && content() == "re-saved", "and swapped in");
        // The two left open keep their places among the 15.
        for (uint32_t i = 0; i < 13; ++i) check(call("NANDOpen", path, info + i * 4, 1) == 0, "open beside those left open");
        check(call("NANDOpen", path, info + 52, 1) == -10, "the fourteenth reports the descriptor limit");
        for (uint32_t i = 0; i < 13; ++i) call("NANDClose", info + i * 4);
    }
    {
        // A save deleted goes to the save history first (a game that deletes it and makes it again).
        const size_t before = punchout::save_backups(folder).size();
        check(call("NANDDelete", path) == 0 && !fs::exists(saved), "a save deleted");
        bool kept = false;
        for (const auto& backup : punchout::save_backups(folder)) kept |= [&] {
            std::ifstream in(backup.file, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {}) == "re-saved";
        }();
        check(punchout::save_backups(folder).size() == before + 1 && kept, "is in the save history");
    }
    {
        // NANDMove: a file made in /tmp moved home (a save's last step), the name taken; a folder too.
        const auto home = saved.parent_path();
        { std::ofstream(folder / "nand/tmp/moved.dat", std::ios::binary) << "moved-save"; }
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/tmp/moved.dat");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), "/title/00010000/52375050/data");
        const auto read = [](const fs::path& p) { std::ifstream in(p, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
        check(call("NANDMove", path, buffer) == 0 && read(home / "moved.dat") == "moved-save" && !fs::exists(folder / "nand/tmp/moved.dat"),
              "a file is moved from /tmp into the save's folder");
        { std::ofstream(folder / "nand/tmp/moved.dat", std::ios::binary) << "second"; }
        // Onto a file that is there: replaced, as the console's rename does (it said EXISTS, so a save
        // made in /tmp and moved home over the one before never arrived); the one before in the history.
        const size_t kept_before = punchout::save_backups(folder).size();
        check(call("NANDMove", path, buffer) == 0 && read(home / "moved.dat") == "second" && !fs::exists(folder / "nand/tmp/moved.dat") &&
                  punchout::save_backups(folder).size() == kept_before + 1,
              "onto a file that is there: replaced, the one before kept in the save history");
        { std::ofstream(folder / "nand/tmp/moved.dat", std::ios::binary) << "third"; }
        fs::create_directories(home / "taken");
        fs::rename(folder / "nand/tmp/moved.dat", folder / "nand/tmp/taken");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/tmp/taken");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(buffer)), "/title/00010000/52375050/data");
        check(call("NANDMove", path, buffer) == -8 && fs::is_directory(home / "taken") && read(folder / "nand/tmp/taken") == "third",
              "a file onto a folder: INVALID, both left as they were");
        fs::remove(folder / "nand/tmp/taken");
        fs::remove(home / "taken");
        fs::create_directories(folder / "nand/tmp/folder");
        { std::ofstream(folder / "nand/tmp/folder/inside.dat", std::ios::binary) << "inside"; }
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/tmp/folder");
        check(call("NANDMove", path, buffer) == 0 && read(home / "folder" / "inside.dat") == "inside" && !fs::exists(folder / "nand/tmp/folder"),
              "a folder is moved with what it holds");
    }
    {
        // A save the game holds open for reading while a safe write replaces it (the console allows
        // it): on Windows the open file blocked the swap (ACCESS after a second's retries), and the save
        // failed.
        const uint32_t reader = info + 0x40, writer = info + 0x80;
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/title/00010000/52375050/data/held.dat");
        check(call("NANDCreate", path) == 0 && call("NANDOpen", path, writer, 2) == 0 && call("NANDWrite", writer, buffer, 4) == 4 &&
                  call("NANDClose", writer) == 0,
              "a save made");
        check(call("NANDOpen", path, reader, 1) == 0, "and held open for reading");
        std::memcpy(rt::guest_ptr(buffer + 64), "newer", 5);
        pending.clear();
        last_callback_result = 0xEEEEEEEEu;
        check(call("NANDPrivateSafeOpenAsync", path, writer, 3, buffer, 32, 123, block) == 0 &&
                  call("NANDWrite", writer, buffer + 64, 5) == 5 && call("NANDSafeCloseAsync", writer, 123, block) == 0,
              "a safe write of it meanwhile");
        for (auto& fn : pending) fn(cpu);
        pending.clear();
        std::ifstream in(folder / "nand/title/00010000/52375050/data/held.dat", std::ios::binary);
        check(last_callback_result == 0 && std::string(std::istreambuf_iterator<char>(in), {}) == "newer",
              "replaces it while it is held open");
        in.close();
        check(call("NANDClose", reader) == 0, "and the reader's close is fine");
        // A name longer than the console's twelve characters is refused, as the SDK's NAND does.
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "thirteen.char");
        check(call("NANDCreate", path) == -8 && !fs::exists(folder / "nand/title/00010000/52375050/data/thirteen.char"),
              "a name of 13 characters is INVALID");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "twelve.chars");
        check(call("NANDCreate", path) == 0 && call("NANDDelete", path) == 0, "one of 12 is made");
    }
    {
        // A save marked read-only (put back from a disc or an archive that keeps the attribute): the safe
        // copy took it along and couldn't be opened to write, so no save was ever written again.
        const auto own = saved.parent_path() / "locked.dat";
        { std::ofstream(own, std::ios::binary) << "locked"; }
        fs::permissions(own, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/title/00010000/52375050/data/locked.dat");
        std::memcpy(rt::guest_ptr(buffer + 64), "opened", 6);
        last_callback_result = 0xEEEEEEEEu;
        check(call("NANDPrivateSafeOpenAsync", path, info, 3, buffer, 32, 123, block) == 0 && call("NANDWrite", info, buffer + 64, 6) == 6 &&
                  call("NANDSafeCloseAsync", info, 123, block) == 0,
              "a safe write of a read-only save");
        for (auto& fn : pending) fn(cpu);
        pending.clear();
        std::ifstream in(own, std::ios::binary);
        check(last_callback_result == 0 && std::string(std::istreambuf_iterator<char>(in), {}) == "opened", "replaces it");
        in.close();
        // Opened in place to read and write, as the game opens its save at every start: refused, it stood still.
        fs::permissions(own, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        check(call("NANDOpen", path, info, 1) == 0 && call("NANDClose", info) == 0 && (fs::status(own).permissions() & fs::perms::owner_write) == fs::perms::none,
              "a read-only save opened to read stays as it is");
        std::memcpy(rt::guest_ptr(buffer + 64), "placed", 6);
        check(call("NANDOpen", path, info, 3) == 0 && call("NANDWrite", info, buffer + 64, 6) == 6 && call("NANDClose", info) == 0,
              "a read-only save opened in place to read and write");
        std::ifstream again(own, std::ios::binary);
        check(std::string(std::istreambuf_iterator<char>(again), {}) == "placed", "and written");
    }
    {
        // Another region's disc (the USA's, an unchecked build): told its own home, its files kept in
        // the one folder every region's disc of the game shares, the European disc's (builds.hpp).
        punchout::build::Running usa = punchout::build::running();
        usa.build = nullptr;
        std::memcpy(usa.disc_id, "R7PE01", 6);
        usa.region = &qilin::region_of("R7PE01");
        punchout::build::set_running(usa);
        check(call("NANDGetHomeDir", buffer) == 0 &&
                  std::string(reinterpret_cast<const char*>(rt::guest_ptr(buffer))) == "/title/00010000/52375045/data",
              "another region's disc is told its own home (R7PE: 52375045)");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/title/00010000/52375045/data/region.dat");
        check(call("NANDCreate", path, 0x30, 0) == 0 && fs::exists(saved.parent_path() / "region.dat"),
              "and its files are kept in the shared folder (52375050), where the European disc's save is");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/title/00010000/52375050/data/region.dat");
        check(call("NANDOpen", path, info, 1) == 0 && call("NANDClose", info) == 0,
              "the European disc's path to it is the same file");
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/title/00010000/52535045/data/other.dat");
        check(call("NANDCreate", path, 0x30, 0) != 0 || !fs::exists(saved.parent_path() / "other.dat"),
              "another game's title folder (Wii Sports, RSPE) isn't this game's");
        punchout::build::run_supported();
    }
    {   // A save under way: by the game's own clock, so a menu open over it for longer doesn't make it done.
        using std::chrono::milliseconds;
        check(!punchout::save_under_way(milliseconds(500)), "no save is under way in a replay");
        punchout::replay_mode = false;
        std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "/tmp/under-way.dat");
        (void)call("NANDCreate", path);
        punchout::replay_mode = true;
        check(punchout::wait_for_saves(milliseconds(5000)) && punchout::save_under_way(milliseconds(500)), "a file just made is a save under way");
        std::this_thread::sleep_for(milliseconds(30));
        check(punchout::save_under_way(milliseconds(10)), "and still is while the game's clock stands");
        punchout::game_clock += punchout::kTimerHz / 2;
        check(!punchout::save_under_way(milliseconds(500)), "done once the game has run on for half a second");
    }
    fs::remove_all(folder);
    return failures ? 1 : 0;
}
