// The NAND library's replacements (revolution/nand): the Wii's flash file
// system, as a folder tree under this port's user folder (host/paths.hpp),
// <user folder>/nand/... with the guest's paths below it. The game's own data
// lives in its home directory, /title/00010000/<the disc's ID in hex>/data
// (52375050, "R7PP", for the European disc).
//
// One home for every region's disc of the game: the title folders of its
// European, American, Japanese and Korean discs (R7PP, R7PE, R7PJ, R7PK) are
// one folder on the host, the supported build's (52375050), so a save carries
// over from one region's disc to another's. The game is still told its own
// home (NANDGetHomeDir); only where the files are kept is shared (as Wii
// Sports + Wii Play QilinRecomp's). Whether another region's game reads the
// European save as its own is to be tried on such a disc.
//
// Guest structures (RVL SDK, nand.h): a NANDFileInfo holds the file
// descriptor at +0 (here, an index into the open files); a NANDCommandBlock
// holds the user's data at +0 and, for an asynchronous call, its callback at
// +4. Callbacks are cb(result, block), run as an interrupt.
//
// The "safe" open and close work as on the Wii: writes go to a copy in
// /tmp, and the close swaps it in with one rename (after flushing it to the
// disk), so a crash or power cut mid-save leaves the old save whole. Copies
// left by such a stop are deleted at the next start.
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <limits>
#include <mutex>
#include <chrono>
#include <thread>
#include <utility>

#include "boot.hpp"
#include "build.hpp"
#include "mii_db.hpp"
#include "save_history.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "os.hpp"
#include "qilin/host/paths.hpp"
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;
namespace fs = std::filesystem;

namespace {

// NAND_RESULT_* (nand.h).
constexpr int32_t kOk = 0, kAccess = -1, kExists = -6, kInvalid = -8, kMaxBlocks = -9, kMaxFd = -10, kNoExists = -12;

fs::path g_root;
std::string g_current;  // (the home, from init_root on)
std::vector<bool> g_write_failed, g_dirty;
std::vector<FILE*> g_files;  // by descriptor
std::array<uint32_t, 15> g_owners{};  // by descriptor: the guest NANDFileInfo it was opened with (0: free)
std::vector<fs::path> g_paths;
std::vector<uint32_t> g_modes;  // by descriptor: NANDOpen's access, 1 read, 2 write, 3 both
std::vector<fs::path> g_safe_targets;  // by descriptor: for a safe open's copy, the file it replaces on close
std::vector<bool> g_leaked;  // by descriptor: left open when its NANDFileInfo was opened again (leak_descriptor)
std::vector<bool> g_warned;  // by descriptor: its failed write was said already (save_failed), so its close isn't again
constexpr const char* kSafeSuffix = ".safe";

// A save that couldn't be written: in the log, and kept for the window to say on screen
// (take_save_warning) with what to do about it, as few players read the log.
std::mutex g_warning_lock;
std::string g_warning;
void save_failed(const fs::path& file, const std::string& why) {
    rt::log("saves: %s couldn't be written (%s)", qilin::utf8_path(file).c_str(), why.c_str());
    const std::lock_guard lock(g_warning_lock);
    // (In lines: the notice isn't wrapped.)
    g_warning = "A save couldn't be written: " + qilin::utf8_path(file.filename()) + " (" + why + ").\n"
                "Free some disk space, or check that the data folder can be written (not read-only,\n"
                "nor held by a sync or backup program): " + qilin::utf8_path(g_root.parent_path()) + "\n"
                "The copies kept from before each save are on the settings menu's Game page.";
}
// What the last failed write's errno says (a full disk, a folder made read-only).
std::string errno_text(int error) { return error ? std::strerror(error) : "the system gave no reason"; }

// The longest path the console's file system takes: 64 bytes with its terminating zero (ISFS's
// FS_MAX_PATH; the SDK's NAND answers INVALID for a longer one). Accepted here, it reached the host
// and made a save a console couldn't hold.
constexpr size_t kPathMax = 63;
// A guest buffer of n bytes, through the cached or uncached view of MEM1 or MEM2; null if it lies
// anywhere else (a bad pointer read or wrote host memory, or faulted, rather than being refused).
uint8_t* guest_buffer(uint32_t a, uint32_t n) {
    if (a >= 0xC0000000u) a -= 0x40000000u;  // (the uncached mirrors: the same memory)
    const uint64_t end = uint64_t{a} + n;
    if ((a >= 0x80000000u && end <= 0x81800000u) || (a >= 0x90000000u && end <= 0x94000000u)) return rt::guest_ptr(a);
    return nullptr;
}
// What a path that can't be read is taken as: one odd_path refuses, so each caller answers INVALID.
const std::string kBadPath = "\\";
// A guest path string, read at most as far as the console's limit allows: one not in memory or not
// ended within it is kBadPath (it was read without a bound, past the end of guest memory for a
// bad pointer).
std::string guest_string(uint32_t a) {
    std::string s;
    for (uint32_t i = 0; i <= kPathMax; ++i) {
        const uint8_t* p = guest_buffer(a + i, 1);
        if (!p) return kBadPath;
        if (!*p) return s;
        s += char(*p);
    }
    return kBadPath;
}

// A guest path, absolute or relative to the current directory, normalised:
// "." and ".." resolved, at most up to the root. Empty if it's malformed.
std::string absolute(const std::string& path) {
    std::vector<std::string> parts;
    auto push = [&](const std::string& p) {
        size_t i = 0;
        while (i <= p.size()) {
            const size_t j = std::min(p.find('/', i), p.size());
            const std::string part = p.substr(i, j - i);
            if (part == "..") {
                if (!parts.empty()) parts.pop_back();
            } else if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
            i = j + 1;
        }
    };
    if (path.empty() || path[0] != '/') push(g_current);
    push(path);
    std::string out;
    for (const auto& p : parts) out += "/" + p;
    return out.empty() ? "/" : out;
}
// The disc's own home, as NANDGetHomeDir tells the game (builds.hpp).
std::string home_dir() { return qilin::home_folder(build::running().disc_id); }
// An absolute guest path with any region's title folder of this game made the supported build's
// (above): /title/00010000/52375045/... (R7PE) is /title/00010000/52375050/... (R7PP).
std::string one_home(std::string path) {
    static constexpr std::string_view kTitles = "/title/00010000/";
    const std::string shared = qilin::shared_title_folder(build::running().disc_id);  // "/title/00010000/52375050"
    if (path.size() < shared.size() || path.compare(0, kTitles.size(), kTitles) != 0) return path;
    if (path.size() > shared.size() && path[shared.size()] != '/') return path;
    // The same game (its first three letters), any region (the fourth).
    if (path.compare(kTitles.size(), 6, shared, kTitles.size(), 6) != 0) return path;
    path.replace(0, shared.size(), shared);
    return path;
}
fs::path host_path(const std::string& guest) { return g_root / one_home(absolute(guest)).substr(1); }
// A path with a character a host reads as a separator or a drive ('\\', ':'): `..\..\x` or `C:x`
// would leave the flash's folder on Windows. The console's own names have neither; the callers
// answer as for any malformed path (as Rhythm Heaven Fever's NAND does).
// So is a name Windows reads as something else: a device (CON, NUL, COM1, "aux.dat" too) or one
// ending in a dot or a space, which Windows drops ("save." would be "save"). The console's own
// names are none of these.
bool odd_path(const std::string& guest) {
    if (guest.find_first_of("\\:") != std::string::npos) return true;
    if (absolute(guest).size() > kPathMax) return true;  // (relative ones too: the console limits the whole path)
    for (size_t at = 0; at <= guest.size();) {
        const size_t end = std::min(guest.find('/', at), guest.size());
        const std::string_view part = std::string_view(guest).substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == "." || part == "..") continue;
        if (part.back() == '.' || part.back() == ' ') return true;
        std::string stem(part.substr(0, part.find('.')));
        for (char& ch : stem) ch = ch >= 'a' && ch <= 'z' ? char(ch - 'a' + 'A') : ch;
        if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return true;
        if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9') return true;
    }
    return false;
}
// The flash's scratch folder (/tmp): its files are no saves, so they have no history (as a
// delete already skipped them; a write made 'Wii data' entries the menu offered to restore).
bool in_tmp(const fs::path& file) {
    const fs::path relative = file.lexically_relative(g_root);
    return !relative.empty() && *relative.begin() == "tmp";
}
// A safe write's copy of `target`, through descriptor fd.
fs::path safe_copy(const fs::path& target, size_t fd) {
    fs::path name = target.filename();
    name += "." + std::to_string(fd) + kSafeSuffix;
    return g_root / "tmp" / name;
}

// The longest name the console's file system takes (ISFS: 12 characters; the SDK's NAND says
// INVALID for a longer one, and Dolphin refuses it too). A host takes longer, so a game could make
// a file here a console couldn't, and its save would not copy back to one.
constexpr size_t kNameMax = 12;
std::string last_name(const std::string& guest) {
    const std::string a = absolute(guest);
    return a.substr(a.rfind('/') + 1);
}

// A save file opened for the game. On Windows shared for deletion and renaming too (CRT fopen shares
// only reading and writing): as on the console, a file the game holds open, say a save it reads,
// can then still be replaced by a safe close or a move, or deleted (swap_in). Elsewhere fopen.
FILE* open_save(const fs::path& p, const char* mode) {
#if defined(_WIN32)
    const bool write = std::strchr(mode, '+') != nullptr;
    if (!qilin::rt::valid_file_path(p) || std::strchr(mode, 'w') || std::strchr(mode, 'a')) return rt::open_file(p, mode);
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        errno = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
        return nullptr;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), (write ? _O_RDWR : _O_RDONLY) | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* f = _fdopen(fd, mode);
    if (!f) _close(fd);
    return f;
#else
    return rt::open_file(p, mode);
#endif
}
// `from` renamed over `to`, on the disk before it returns (rt::rename_file). On Windows first with
// POSIX semantics, which replace a file that is still open (open_save shares it for that), as the
// console's rename does; MoveFileEx refused that with ACCESS_DENIED, after a second of retries, and
// the save failed. A volume that doesn't take it (FAT) gets rt::rename_file.
void swap_in(const fs::path& from, const fs::path& to, std::error_code& ec) {
#if defined(_WIN32)
    ec.clear();
    if (qilin::rt::valid_file_path(from) && qilin::rt::valid_file_path(to)) {
        const fs::path target = fs::absolute(to, ec);
        if (!ec) {
            const HANDLE h = CreateFileW(from.c_str(), DELETE | GENERIC_WRITE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                const std::wstring& name = target.native();
                std::vector<unsigned char> buffer(sizeof(FILE_RENAME_INFO) + name.size() * sizeof(wchar_t));
                auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
                info->Flags = 0x1 | 0x2;  // FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS
                info->RootDirectory = nullptr;
                info->FileNameLength = static_cast<DWORD>(name.size() * sizeof(wchar_t));
                std::memcpy(info->FileName, name.data(), name.size() * sizeof(wchar_t));
                // FileRenameInfoEx is Win32 information class 22. Some MinGW headers omit its name.
                constexpr auto rename_info_ex = static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);
                const bool renamed = SetFileInformationByHandle(h, rename_info_ex, info, static_cast<DWORD>(buffer.size())) != 0;
                if (renamed) (void)FlushFileBuffers(h);  // (the rename on the disk, as MOVEFILE_WRITE_THROUGH)
                CloseHandle(h);
                if (renamed) return;
            }
        }
        ec.clear();
    }
#endif
    rt::rename_file(from, to, ec);
}

void init_root() {
    if (!g_root.empty()) return;
    g_root = qilin::host::user_folder() / "nand";
    g_current = home_dir();
    std::error_code ec;
    fs::create_directories(host_path(g_current), ec);
    if (!ec) fs::create_directories(g_root / "tmp", ec);  // (not over the first's error: it clears ec when it succeeds)
    if (ec) rt::fatal(nullptr, "can't create the save folder %s: %s", qilin::utf8_path(g_root).c_str(), ec.message().c_str());
    // A safe write cut short last time: its copy goes, the save it would have replaced stays.
    // (Stepped with an error code: a folder that stops answering part way ends the tidy-up, where
    // the range-for's throwing step ended the game.)
    // The console empties /tmp at every start (IOS does; Dolphin too): a file the game left there
    // when it was closed part way through would otherwise make its next NANDCreate there EXISTS.
    std::vector<fs::path> leftovers;
    for (fs::directory_iterator it(g_root / "tmp", ec), end; !ec && it != end; it.increment(ec)) leftovers.push_back(it->path());
    for (const fs::path& leftover : leftovers) {
        if (leftover.extension() == kSafeSuffix)
            rt::log("saves: a save was cut short last time (%s): the one before it is kept", qilin::utf8_path(leftover.filename()).c_str());
        std::error_code removed;
        fs::remove_all(leftover, removed);
    }
    rt::log("saves: %s", qilin::utf8_path(g_root).c_str());
    // The Miis: the shared database (with the starter set on a first start) copied into the flash,
    // where the game's Mii library looks for it (mii_db.hpp).
    mii::prepare(g_root, qilin::host::user_folder(), mii::shared_folder(), [](const std::string& line) { rt::log("%s", line.c_str()); });
}

void reply(Cpu& c, int32_t result) { c.r[3] = static_cast<uint32_t>(result); }
// An asynchronous call: the result goes to cb(result, block), as an interrupt.
void reply_async(Cpu& c, int32_t result, uint32_t cb, uint32_t block) {
    rt::poke32(block + 4, cb);
    post_interrupt([result, cb, block](Cpu& cc) { guest_callback(cc, cb, static_cast<uint32_t>(result), block); });
    c.r[3] = static_cast<uint32_t>(kOk);
}

FILE* file_of(uint32_t info) {
    if (!info) return nullptr;
    const uint32_t fd = rt::peek32(info);
    return fd < g_files.size() ? g_files[fd] : nullptr;
}

// A host error that means the disk is full (or the user's quota is): the console's flash full is
// NAND_RESULT_MAXBLOCKS, which the game answers with its own "not enough space" message rather
// than the access error's "the save is damaged".
bool no_room(int error) {
#if defined(EDQUOT)
    if (error == EDQUOT) return true;
#endif
    return error == ENOSPC;
}

// Held by every operation that changes the disk (a create, write, close, move or delete, and a
// safe open's copy), and taken for good by finish_saves when the program ends: the window closed or
// Quit in the menu ended the program at once, so a save being written by the game's thread at that
// moment (an in-place write, a safe close's swap) was cut short. Recursive: a move removes.
std::recursive_mutex g_disk;

// ---- the operations, each giving a NAND result
int32_t do_create(const std::string& path) {
    const std::lock_guard disk(g_disk);
    if (odd_path(path) || last_name(path).size() > kNameMax) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (fs::exists(p, ec)) return kExists;
    if (!fs::is_directory(p.parent_path(), ec)) return kNoExists;
    FILE* f = rt::open_file(p, "wbx");
    if (!f) return errno == EEXIST ? kExists : no_room(errno) ? kMaxBlocks : kAccess;
    return std::fclose(f) == 0 ? kOk : no_room(errno) ? kMaxBlocks : kAccess;
}
// A host file or folder removed, each file in it kept in the save history first, as a write's old
// file is (and a delete on the GameCube ports' memory cards): a game that deletes its save before
// making it again would leave no copy of the one before. Not /tmp's files (a safe write's own
// copies). A file that can't be kept isn't removed.
int32_t remove_kept(const fs::path& p) {
    const std::lock_guard disk(g_disk);
    std::error_code ec;
    std::vector<fs::path> files;
    if (fs::is_regular_file(p, ec)) files.push_back(p);
    else
        for (fs::recursive_directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) files.push_back(it->path());
    if (ec) return kAccess;
    for (const fs::path& file : files) {
        if (in_tmp(file)) continue;
        std::string error;
        if (!backup_save(g_root, file, error)) {
            rt::log("saves: %s: %s isn't deleted", error.c_str(), qilin::utf8_path(p).c_str());
            return kAccess;
        }
    }
    fs::remove_all(p, ec);
    return ec ? kAccess : kOk;
}
int32_t do_delete(const std::string& path) {
    if (odd_path(path) || absolute(path) == "/") return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (!fs::exists(p, ec)) return kNoExists;
    return remove_kept(p);
}
// A NANDFileInfo opened again while it is still open. The SDK's NANDOpen (and its private, async
// and safe opens) never looks at what the info held: on success it writes the new descriptor over
// the old one, which IOS keeps open, out of the game's reach, holding its place among the 15 until
// the console restarts (NANDClose closes only the descriptor the info holds now). So here the old
// descriptor's slot stays taken for good, but its host file is closed: on Windows a file left open
// would make a later safe close's rename onto that save fail, which IOS's rename doesn't. What a
// plain open wrote stays written; a safe open's copy is dropped, never swapped in, as its close
// never comes. Said in the log, as it's the game's leak.
void leak_descriptor(size_t fd, uint32_t info) {
    const bool safe = !g_safe_targets[fd].empty();
    rt::log("saves: NANDFileInfo %08X opened again without a close: its descriptor %u on %s is left open, as the Wii "
            "leaves it%s", info, static_cast<unsigned>(fd), qilin::utf8_path(g_paths[fd]).c_str(),
            safe ? " (its safe write is never swapped in)" : "");
    FILE* f = g_files[fd];
    const bool dirty = g_dirty[fd] && !safe && !g_write_failed[fd];
    bool ok = !dirty || rt::sync_file(f);
    ok = std::fclose(f) == 0 && ok;
    std::error_code ec;
    if (safe) fs::remove(safe_copy(g_safe_targets[fd], fd), ec);
    else if (!ok) rt::log("saves: %s: what the open left behind wrote may not be on the disk", qilin::utf8_path(g_paths[fd]).c_str());
    if (ok && dirty && g_paths[fd].lexically_normal() == (g_root / mii::kDatabasePath).lexically_normal())
        mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
    g_safe_targets[fd].clear();
    g_files[fd] = nullptr;
    g_owners[fd] = 0;
    g_leaked[fd] = true;
}
// mode: 1 read, 2 write, 3 both. `safe` (and writing): through a copy, swapped in on close.
int32_t do_open(const std::string& path, uint32_t info, uint32_t mode, bool safe = false) {
    const std::lock_guard disk(g_disk);  // (a safe open copies the save)
    if (!info || mode < 1 || mode > 3 || odd_path(path)) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return fs::exists(p, ec) ? kInvalid : kNoExists;
    size_t fd = 0;
    while (fd < g_files.size() && (g_files[fd] || g_leaked[fd])) ++fd;
    if (fd >= g_owners.size()) return kMaxFd;  // the Wii's limit on open files
    if (fd == g_files.size()) { g_files.push_back(nullptr); g_safe_targets.emplace_back(); g_paths.emplace_back(); g_modes.push_back(0); g_write_failed.push_back(false); g_dirty.push_back(false); g_leaked.push_back(false); g_warned.push_back(false); }
    g_write_failed[fd] = g_dirty[fd] = g_warned[fd] = false;
    safe = safe && mode != 1;
    fs::path open_path = p;
    if (safe) {
        open_path = safe_copy(p, fd);
        fs::copy_file(p, open_path, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            fs::remove(open_path, ec);  // (a copy cut short isn't left for the next start to report)
            return kAccess;
        }
    }
    FILE* f = open_save(open_path, mode == 1 ? "rb" : "r+b");
    if (!f) {
        // The safe copy made for it goes too: left in tmp, the next start took it for a save cut short.
        if (safe) fs::remove(open_path, ec);
        return kAccess;
    }
    // (Only an open that succeeds writes the info: one that fails leaves its open descriptor usable.)
    if (const auto before = std::find(g_owners.begin(), g_owners.end(), info); before != g_owners.end())
        leak_descriptor(static_cast<size_t>(before - g_owners.begin()), info);
    g_files[fd] = f;
    g_owners[fd] = info;
    g_paths[fd] = p;
    g_modes[fd] = mode;
    g_safe_targets[fd] = safe ? p : fs::path{};
    rt::poke32(info, static_cast<uint32_t>(fd));
    return kOk;
}
int32_t do_close(uint32_t info) {
    const std::lock_guard disk(g_disk);
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    const uint32_t fd = rt::peek32(info);
    const fs::path target = std::move(g_safe_targets[fd]);
    g_safe_targets[fd].clear();
    g_files[fd] = nullptr;
    g_owners[fd] = 0;
    rt::poke32(info, 0xFFFFFFFFu);
    if (target.empty()) {
        // Written in place: on the disk before the game is told it's closed, as the console's
        // flash is (and as a safe write, the card files and the settings are), so a power cut
        // just after a save doesn't take it.
        errno = 0;
        bool ok = !g_write_failed[fd] && (!g_dirty[fd] || rt::sync_file(f));
        ok = std::fclose(f) == 0 && ok;
        // (A failed write was said as it failed; one that only the flush or close finds is said here.)
        if (!ok && !g_warned[fd]) save_failed(g_paths[fd], "flushing it to the disk failed: " + errno_text(errno));
        // The Mii database written (its hidden part): shared with the other games (mii_db.hpp).
        if (ok && g_dirty[fd] && g_paths[fd].lexically_normal() == (g_root / mii::kDatabasePath).lexically_normal())
            mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
        return ok ? kOk : kAccess;
    }
    // A safe write: on the disk first, then one rename makes it the save.
    const fs::path copy = safe_copy(target, fd);
    bool synced = rt::sync_file(f) && !g_write_failed[fd];
    synced = std::fclose(f) == 0 && synced;
    std::error_code ec;
    if (!g_dirty[fd] && synced) { fs::remove(copy, ec); return ec ? kAccess : kOk; }
    if (synced && !in_tmp(target)) {
        std::string error;
        if (!backup_save(g_root, target, error)) { rt::log("saves: %s", error.c_str()); synced = false; }
    }
    if (synced) swap_in(copy, target, ec);
    if (!synced || ec) {
        if (!g_warned[fd])
            save_failed(target, (synced ? "replacing it failed: " + ec.message() : std::string("writing, flushing or backing it up failed")) +
                                    "; the one before it is kept");
        fs::remove(copy, ec);
        return kAccess;
    }
    if (target.lexically_normal() == (g_root / mii::kDatabasePath).lexically_normal())
        mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
    return kOk;
}
// A read of a file opened only for writing, or a write of one opened only for reading, is refused
// with ACCESS and changes nothing (IOS's file system checks the descriptor's mode first; the
// SDK's NAND maps its EACCES, -102, to NAND_RESULT_ACCESS): the file isn't touched, no history
// copy is made, and its close is still OK.
int32_t do_read(uint32_t info, uint32_t buf, uint32_t len) {
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    if (!(g_modes[rt::peek32(info)] & 1)) return kAccess;
    if (!len) return 0;
    uint8_t* to = guest_buffer(buf, len);
    if (!to) return kInvalid;  // (outside guest memory: IOS refuses the buffer)
    std::clearerr(f);  // (one failed read, a network drive's say, failed every later read on this descriptor)
    const size_t n = rt::read_file_to_guest(f, to, len);  // (through a host buffer: see file.hpp)
    return std::ferror(f) ? kAccess : static_cast<int32_t>(n);
}
int32_t do_write(uint32_t info, uint32_t buf, uint32_t len) {
    const std::lock_guard disk(g_disk);
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    const uint32_t fd = rt::peek32(info);
    if (!(g_modes[fd] & 2)) return kAccess;
    if (!len) return 0;
    const uint8_t* from = guest_buffer(buf, len);
    if (!from) return kInvalid;  // (outside guest memory: IOS refuses the buffer)
    if (!g_dirty[fd] && g_safe_targets[fd].empty() && !in_tmp(g_paths[fd])) {
        std::string error;
        if (!backup_save(g_root, g_paths[fd], error)) {
            // (Refused, as the save would be written over without its copy: said as a failed write.)
            if (!g_warned[fd]) save_failed(g_paths[fd], "a copy of it couldn't be kept before writing over it: " + error);
            g_warned[fd] = true;
            return kAccess;
        }
    }
    // A write that fails is said once per open (save_failed), with what the system says of it.
    const auto failed = [&](const char* what) {
        g_write_failed[fd] = true;
        if (!g_warned[fd]) save_failed(g_paths[fd], what + errno_text(errno));
        g_warned[fd] = true;
    };
    // A write after a read needs the stream positioned between them (C's rule for a FILE opened for
    // both: without it the write may land elsewhere or fail); a write is flushed below, so a read
    // after one needs nothing more.
    errno = 0;
    if (!rt::seek_file(f, 0, SEEK_CUR)) {
        failed("positioning it failed: ");
        return kAccess;
    }
    errno = 0;
    const size_t n = std::fwrite(from, 1, len, f);
    const bool flushed = std::fflush(f) == 0;
    const int error = errno;
    g_dirty[fd] = true;
    if (!flushed || n != len) failed("writing it failed: ");
    if (flushed && n == len) return static_cast<int32_t>(n);
    return no_room(error) ? kMaxBlocks : kAccess;  // (a full disk is a full flash to the game)
}
int32_t do_seek(uint32_t info, int32_t offset, uint32_t whence) {  // 0 start, 1 current, 2 end
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    if (whence > 2) return kInvalid;
    // The console's file system takes no position outside the file: one past its end, which a host
    // file allows, is refused (INVALID) and the position stays, as IOS's ISFS_Seek does (Dolphin's
    // HostFileSystem::SeekFile: "differs from POSIX"). Before, the seek succeeded and a read there
    // got nothing, or a write made a file with a gap the console never would.
    const int64_t here = rt::tell_file(f);
    if (here < 0 || !rt::seek_file(f, 0, SEEK_END)) return kInvalid;
    const int64_t size = rt::tell_file(f);
    const int64_t base = whence == 0 ? 0 : whence == 1 ? here : size;
    if (size < 0 || base > int64_t{std::numeric_limits<int32_t>::max()} - offset || base + offset < 0 || base + offset > size) {
        (void)rt::seek_file(f, here, SEEK_SET);
        return kInvalid;
    }
    const int64_t at = base + offset;
    if (rt::seek_file(f, at, SEEK_SET)) return static_cast<int32_t>(at);
    (void)rt::seek_file(f, here, SEEK_SET);
    return kInvalid;
}
int32_t do_length(uint32_t info, uint32_t out) {
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    const int64_t at = rt::tell_file(f);
    if (at < 0 || !rt::seek_file(f, 0, SEEK_END)) return kAccess;
    const int64_t size = rt::tell_file(f);
    if (!rt::seek_file(f, at, SEEK_SET) || size < 0 || uint64_t(size) > std::numeric_limits<uint32_t>::max()) return kAccess;
    rt::poke32(out, static_cast<uint32_t>(size));
    return kOk;
}
int32_t do_move(const std::string& path, const std::string& dir) {
    const std::lock_guard disk(g_disk);
    if (odd_path(path) || odd_path(dir)) return kInvalid;
    // Where it goes must fit the console's path limit too (the folder, a slash and its name).
    if (absolute(dir).size() + 1 + last_name(path).size() > kPathMax) return kInvalid;
    const fs::path from = host_path(path), to = host_path(dir) / from.filename();
    std::error_code ec;
    if (!fs::exists(from, ec) || !fs::is_directory(host_path(dir), ec)) return kNoExists;
    // Onto a name that is taken: the console's rename replaces what is there when it's of the same
    // kind, a file over a file, a folder over a folder (IOS's FS; Dolphin's HostFileSystem::Rename,
    // "if there is already something of the same type at the new path, delete it"), and refuses a
    // file over a folder or the other way (INVALID). It said EXISTS, so a save the game made in /tmp
    // and moved home over the one before never arrived. What is replaced goes to the save history.
    if (fs::exists(to, ec)) {
        if (fs::equivalent(from, to, ec)) return kOk;
        const bool file = fs::is_regular_file(from, ec);
        if (file != fs::is_regular_file(to, ec) || (!file && fs::is_directory(from, ec) != fs::is_directory(to, ec))) return kInvalid;
        if (file) {
            std::string error;
            if (!in_tmp(to) && !backup_save(g_root, to, error)) {
                rt::log("saves: %s: %s isn't replaced", error.c_str(), qilin::utf8_path(to).c_str());
                return kAccess;
            }
        } else if (const int32_t removed = remove_kept(to); removed != kOk) {
            return removed;
        }
    }
    // The new name is on the disk before the game hears "moved" (write-through on Windows, the folder
    // synced elsewhere: swap_in, as the safe close's), so a power cut just after a save made in /tmp
    // and moved home can't leave it in /tmp, where the game doesn't look for it.
    swap_in(from, to, ec);
    return ec ? kAccess : kOk;
}
int32_t do_change_dir(const std::string& path) {
    if (odd_path(path)) return kInvalid;
    const std::string a = absolute(path);
    std::error_code ec;
    if (!fs::is_directory(host_path(a), ec)) return kNoExists;
    g_current = a;
    return kOk;
}

// ---- the API
void NANDInit(Cpu& c) {
    init_root();
    reply(c, kOk);
}
void NANDCreate(Cpu& c) { reply(c, do_create(guest_string(c.r[3]))); }                       // (path, perm, attr)
void NANDCreateAsync(Cpu& c) { reply_async(c, do_create(guest_string(c.r[3])), c.r[6], c.r[7]); }  // (path, perm, attr, cb, block)
void NANDDelete(Cpu& c) { reply(c, do_delete(guest_string(c.r[3]))); }
void NANDDeleteAsync(Cpu& c) { reply_async(c, do_delete(guest_string(c.r[3])), c.r[4], c.r[5]); }  // (path, cb, block)
void NANDRead(Cpu& c) { reply(c, do_read(c.r[3], c.r[4], c.r[5])); }                           // (info, buf, len)
void NANDReadAsync(Cpu& c) { reply_async(c, do_read(c.r[3], c.r[4], c.r[5]), c.r[6], c.r[7]); }
void NANDWrite(Cpu& c) { reply(c, do_write(c.r[3], c.r[4], c.r[5])); }
void NANDWriteAsync(Cpu& c) { reply_async(c, do_write(c.r[3], c.r[4], c.r[5]), c.r[6], c.r[7]); }
void NANDSeek(Cpu& c) { reply(c, do_seek(c.r[3], static_cast<int32_t>(c.r[4]), c.r[5])); }       // (info, offset, whence)
void NANDSeekAsync(Cpu& c) { reply_async(c, do_seek(c.r[3], static_cast<int32_t>(c.r[4]), c.r[5]), c.r[6], c.r[7]); }
void NANDMove(Cpu& c) { reply(c, do_move(guest_string(c.r[3]), guest_string(c.r[4]))); }           // (path, destDir)
void NANDGetLength(Cpu& c) { reply(c, do_length(c.r[3], c.r[4])); }                             // (info, u32*)
void NANDGetLengthAsync(Cpu& c) { reply_async(c, do_length(c.r[3], c.r[4]), c.r[5], c.r[6]); }
void NANDSetUserData(Cpu& c) { rt::poke32(c.r[3], c.r[4]); }
void NANDGetUserData(Cpu& c) { c.r[3] = rt::peek32(c.r[3]); }
void NANDOpen(Cpu& c) { reply(c, do_open(guest_string(c.r[3]), c.r[4], c.r[5])); }                 // (path, info, mode)
void NANDOpenAsync(Cpu& c) { reply_async(c, do_open(guest_string(c.r[3]), c.r[4], c.r[5]), c.r[6], c.r[7]); }
void NANDClose(Cpu& c) { reply(c, do_close(c.r[3])); }
void NANDCloseAsync(Cpu& c) { reply_async(c, do_close(c.r[3]), c.r[4], c.r[5]); }               // (info, cb, block)
// (path, info, mode, buf, len, cb, block): see the note at the top on "safe".
void NANDPrivateSafeOpenAsync(Cpu& c) { reply_async(c, do_open(guest_string(c.r[3]), c.r[4], c.r[5], true), c.r[8], c.r[9]); }
void NANDSafeCloseAsync(Cpu& c) { reply_async(c, do_close(c.r[3]), c.r[4], c.r[5]); }
void NANDGetHomeDir(Cpu& c) {
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(c.r[3])), home_dir().c_str());
    reply(c, kOk);
}
void NANDGetCurrentDir(Cpu& c) {
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(c.r[3])), g_current.c_str());
    reply(c, kOk);
}
void NANDChangeDir(Cpu& c) { reply(c, do_change_dir(guest_string(c.r[3]))); }
void NANDChangeDirAsync(Cpu& c) { reply_async(c, do_change_dir(guest_string(c.r[3])), c.r[4], c.r[5]); }  // (path, cb, block)
void NANDGetType(Cpu& c) {  // (path, u8* type): 1 file, 2 directory
    if (odd_path(guest_string(c.r[3]))) return reply(c, kInvalid);
    const fs::path p = host_path(guest_string(c.r[3]));
    std::error_code ec;
    if (!fs::exists(p, ec)) return reply(c, kNoExists);
    rt::poke8(c.r[4], fs::is_directory(p, ec) ? 2 : 1);
    reply(c, kOk);
}
// (fsBlocks, inodes, u32* answer): whether that much more would fit. The console answers from its
// flash's free blocks; here from the free space of the disk the folder is on, so that a save the
// disk can't take is said not to fit before it's begun (NAND_CHECK_SYS_INSSPACE), as on a full
// console, rather than failing partway through its writing as an ACCESS error. (It answered "fits"
// whatever the disk had.) Files have no limit here.
uint32_t check_answer(uint32_t blocks) {
    constexpr uint64_t kBlockBytes = 16 * 1024;  // NAND_FSBLOCK_SIZE
    constexpr uint32_t kSystemFull = 0x4;  // NAND_CHECK_SYS_INSSPACE
    std::error_code ec;
    const fs::space_info room = fs::space(g_root, ec);
    return !ec && room.available / kBlockBytes < blocks ? kSystemFull : 0;
}
void NANDCheck(Cpu& c) {
    rt::poke32(c.r[5], check_answer(c.r[3]));
    reply(c, kOk);
}
void NANDCheckAsync(Cpu& c) {
    rt::poke32(c.r[5], check_answer(c.r[3]));
    reply_async(c, kOk, c.r[6], c.r[7]);
}

const build::Native kNatives[] = {
    {"NANDInit", NANDInit},
    {"NANDCreate", NANDCreate},
    {"NANDPrivateCreateAsync", NANDCreateAsync},
    {"NANDCreateAsync", NANDCreateAsync},
    {"NANDDelete", NANDDelete},
    {"NANDDeleteAsync", NANDDeleteAsync},
    {"NANDRead", NANDRead},
    {"NANDReadAsync", NANDReadAsync},
    {"NANDWrite", NANDWrite},
    {"NANDWriteAsync", NANDWriteAsync},
    {"NANDSeek", NANDSeek},
    {"NANDSeekAsync", NANDSeekAsync},
    {"NANDMove", NANDMove},
    {"NANDGetLength", NANDGetLength},
    {"NANDGetLengthAsync", NANDGetLengthAsync},
    {"NANDSetUserData", NANDSetUserData},
    {"NANDGetUserData", NANDGetUserData},
    {"NANDOpen", NANDOpen},
    {"NANDPrivateOpen", NANDOpen},
    {"NANDOpenAsync", NANDOpenAsync},
    {"NANDClose", NANDClose},
    {"NANDCloseAsync", NANDCloseAsync},
    {"NANDPrivateSafeOpenAsync", NANDPrivateSafeOpenAsync},
    {"NANDSafeCloseAsync", NANDSafeCloseAsync},
    {"NANDChangeDir", NANDChangeDir},
    {"NANDChangeDirAsync", NANDChangeDirAsync},
    {"NANDGetCurrentDir", NANDGetCurrentDir},
    {"NANDGetHomeDir", NANDGetHomeDir},
    {"NANDGetType", NANDGetType},
    {"NANDCheck", NANDCheck},
    {"NANDCheckAsync", NANDCheckAsync},
};

}  // namespace

std::span<const rt::Provided> nand_replacements() {
    static std::vector<rt::Provided> resolved;
    return build::resolve(kNatives, resolved);
}

bool finish_saves() {
    // (Never let go: the program ends after this, and no save may begin in the meantime.)
    static std::unique_lock<std::recursive_mutex> held(g_disk, std::defer_lock);
    if (held.owns_lock()) return true;
    for (int waited = 0; waited < 300; ++waited) {
        if (held.try_lock()) {
            if (waited) rt::log("saves: waited %d ms for the game's save to finish before ending", waited * 10);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    rt::log("saves: the game's save didn't finish within 3 s; ending anyway (the copy kept before it is in the save history)");
    return false;
}

std::string take_save_warning() {
    const std::lock_guard lock(g_warning_lock);
    return std::exchange(g_warning, {});
}

}  // namespace punchout
