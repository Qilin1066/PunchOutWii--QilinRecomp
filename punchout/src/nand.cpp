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
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <memory>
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
#include "qilin/rt/thread.hpp"
#include "qilin/rt/writes_under_way.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "threads.hpp"
#include "qilin/host/held_save.hpp"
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
// By descriptor: its first write in place is the save thread's (Commit::Kind::write), still to be
// waited for before the descriptor is used again (settle). The guest's thread's only.
std::vector<bool> g_write_pending;
constexpr const char* kSafeSuffix = ".safe";

// A save that couldn't be written: in the log, and kept for the window to say on screen
// (take_save_warning) with what to do about it, as few players read the log.
std::mutex g_warning_lock;
std::string g_warning;
std::vector<fs::path> g_unwritten;  // the saves whose last write failed
void save_failed(const fs::path& file, const std::string& why) {
    rt::log("saves: %s couldn't be written (%s)", qilin::utf8_path(file).c_str(), why.c_str());
    const std::lock_guard lock(g_warning_lock);
    if (std::find(g_unwritten.begin(), g_unwritten.end(), file) == g_unwritten.end()) g_unwritten.push_back(file);
    // (In lines: the notice isn't wrapped.)
    g_warning = "A save couldn't be written: " + qilin::utf8_path(file.filename()) + " (" + why + ").\n"
                "Free some disk space, or check that the data folder can be written (not read-only,\n"
                "nor held by a sync or backup program): " + qilin::utf8_path(qilin::host::user_folder()) + "\n"
                "The copies kept from before each save are on the settings menu's Game page.";
}
// ... and written after all (the disk has room again, a sync program let go of it): said too, as nothing else tells
// a player who made room whether that was enough.
void save_written(const fs::path& file) {
    const std::lock_guard lock(g_warning_lock);
    if (!std::erase(g_unwritten, file)) return;
    rt::log("saves: %s is written again", qilin::utf8_path(file).c_str());
    if (!g_unwritten.empty()) return;
    g_warning = "The save was written this time: " + qilin::utf8_path(file.filename()) + ".";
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
// (With Windows' own separators: a \\?\C:\... folder takes no '/'.)
fs::path host_path(const std::string& guest) { return (g_root / one_home(absolute(guest)).substr(1)).make_preferred(); }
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

// What is at a path: OK (a file or a folder), NOEXISTS only where there is nothing, and ACCESS where
// the system can't say. (A file that couldn't be looked at was one that isn't there, and the game
// made a new save over it.)
int32_t look(const fs::path& p) {
    std::error_code ec;
    const fs::file_type type = fs::status(p, ec).type();
    return type == fs::file_type::not_found ? kNoExists : type == fs::file_type::none ? kAccess : kOk;
}
// A save the game couldn't read, as another program holds it, isn't written, replaced, moved or
// deleted before the game has read it (qilin/host/held_save.hpp, as the other ports have it).
bool refuses(const fs::path& p) {
    if (!qilin::saves::unread_saves().refuses(p)) return false;
    rt::log("saves: %s isn't changed: the game couldn't read it, and hasn't since", qilin::utf8_path(p).c_str());
    return true;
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
                // REPLACE_IF_EXISTS, POSIX_SEMANTICS and IGNORE_READONLY_ATTRIBUTE (a save put back from a
                // backup that kept the attribute is still the game's to replace; Wii Fit's).
                info->Flags = 0x1 | 0x2 | 0x40;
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
    g_root = qilin::long_folder(qilin::host::user_folder()) / "nand";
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
int32_t failure(int error) { return no_room(error) ? kMaxBlocks : kAccess; }
int32_t failure(const std::error_code& ec) {
#if defined(EDQUOT)
    if (ec == std::error_code(EDQUOT, std::generic_category())) return kMaxBlocks;
#endif
    return ec == std::errc::no_space_on_device ? kMaxBlocks : kAccess;
}

// Held by every operation that changes the disk (a create, write, close, move or delete, and a
// safe open's copy), and taken for good by finish_saves when the program ends: the window closed or
// Quit in the menu ended the program at once, so a save being written by the game's thread at that
// moment (an in-place write, a safe close's swap) was cut short. Recursive: a move removes.
std::recursive_mutex g_disk;

// ---- closes finished by a thread of their own (the save thread)
// A close puts the file on the disk: flushed (fsync), the save it replaces copied to the history
// (flushed too), and a safe write's copy renamed over it (flushed again). Each flush waits for the
// disk, from a few milliseconds to over a hundred on a busy one, and the game's whole save stood
// still meanwhile: every guest thread, the retraces and the sound (the game saves with
// NANDSafeCloseAsync while its "saving" screen moves). Now the guest's thread does the close's
// bookkeeping and the save thread its disk work, in the order asked; an asynchronous close's
// callback comes when it is done, and NANDClose waits on its own thread only. Every other
// operation that touches the disk (take_disk) first waits for the closes asked before it, so the
// game never sees a file before its close has finished. PUNCHOUT_SAVE_THREAD=0, and PUNCHOUT_REPLAY,
// close on the guest's thread as before.
const bool g_save_threaded = [] {
    const char* e = std::getenv("PUNCHOUT_SAVE_THREAD");
    return !(e && *e == '0') && !replay();
}();
struct Commit {
    // What the save thread does: a close's disk work; the first write over a save kept in place
    // (its history copy first, with a flush of its own, then the write: do_write); or a descriptor
    // left open by an open over its NANDFileInfo let go (flushed, closed: leak_descriptor).
    enum class Kind : uint8_t { close, write, leak } kind = Kind::close;
    size_t fd = 0;               // Kind::write: the descriptor
    std::vector<uint8_t> bytes;  // and what the game wrote, copied as it asked
    FILE* f = nullptr;
    fs::path target;  // a safe write's: the save its copy replaces (empty: written in place)
    fs::path copy;    // and the copy
    fs::path path;    // what the descriptor had open
    bool write_failed = false, dirty = false, warned = false;
    int32_t result = kOk;
    bool mii = false;  // the Mii database was written: told on the guest's thread (mii::game_wrote)
    // Asynchronous: the callback and its block. Synchronous: whether the answer has come (guest's thread).
    uint32_t cb = 0, block = 0;
    bool async = false, answered = false;
};
// Never destroyed: the thread is detached (gpu.cpp).
std::mutex& g_save_lock = *new std::mutex;
std::condition_variable& g_save_cv = *new std::condition_variable;
std::deque<std::shared_ptr<Commit>>& g_save_queue = *new std::deque<std::shared_ptr<Commit>>;  // the first is being done
std::vector<std::shared_ptr<Commit>>& g_save_done = *new std::vector<std::shared_ptr<Commit>>;
std::atomic<bool> g_save_has_done{false};
constexpr uint32_t kCloseQueue = 0x00000300u;  // threads in NANDClose or NANDWrite waiting for the save thread (a key of our own)
// Each disk job's time, for the five-second report (boot.hpp's save_stats).
std::atomic<uint64_t> g_jobs{0}, g_job_ns{0}, g_job_worst_ns{0}, g_job_bytes{0};
void count_job(std::chrono::steady_clock::duration took, uint64_t bytes) {
    const auto ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(took).count());
    g_jobs.fetch_add(1, std::memory_order_relaxed), g_job_ns.fetch_add(ns, std::memory_order_relaxed);
    g_job_bytes.fetch_add(bytes, std::memory_order_relaxed);
    for (uint64_t worst = g_job_worst_ns.load(std::memory_order_relaxed);
         ns > worst && !g_job_worst_ns.compare_exchange_weak(worst, ns, std::memory_order_relaxed);) {
    }
}

// The disk held, and counted as being written meanwhile, so that a crash on another thread waits for
// it (writes_under_way.hpp).
class Disk {
    struct Posted {
        Posted() { rt::write_posted(); }
    } posted_;
    rt::WriteRunning running_;
    std::unique_lock<std::recursive_mutex> held_{g_disk, std::defer_lock};

public:
    explicit Disk(bool after_closes) {
        if (after_closes && g_save_threaded) {
            std::unique_lock l(g_save_lock);
            g_save_cv.wait(l, [] { return g_save_queue.empty(); });
        }
        held_.lock();
    }
};
// The disk, once the closes asked before have finished (the guest's operations).
Disk take_disk() { return Disk(true); }

// When the game last changed one of its files (its own clock, which stands still while it is parked: a menu open over
// a save half made doesn't make it done; 0: never), for save_under_way. (Not under a replay, whose clock each reading moves.)
std::atomic<uint64_t> g_changed_at{0};
void note_change() {
    if (!replay()) g_changed_at.store(std::max<uint64_t>(time_base(), 1), std::memory_order_relaxed);
}

// ---- the operations, each giving a NAND result
int32_t do_create(const std::string& path) {
    note_change();
    const auto disk = take_disk();
    if (odd_path(path) || last_name(path).size() > kNameMax) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (const int32_t there = look(p); there != kNoExists) return there == kOk ? kExists : there;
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
    const auto disk = take_disk();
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
    note_change();
    if (odd_path(path) || absolute(path) == "/") return kInvalid;
    const fs::path p = host_path(path);
    if (const int32_t there = look(p); there != kOk) return there;
    if (refuses(p)) return kAccess;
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
void queue_commit(const std::shared_ptr<Commit>& k);
void run_job(Commit& k);
void leak_descriptor(size_t fd, uint32_t info) {
    const bool safe = !g_safe_targets[fd].empty();
    rt::log("saves: NANDFileInfo %08X opened again without a close: its descriptor %u on %s is left open, as the Wii "
            "leaves it%s", info, static_cast<unsigned>(fd), qilin::utf8_path(g_paths[fd]).c_str(),
            safe ? " (its safe write is never swapped in)" : "");
    // Its flush (and the Mii database's sharing, if it was that) is the save thread's, as a close's
    // is: it was the guest's, every thread held while the disk answered.
    auto k = std::make_shared<Commit>();
    k->kind = Commit::Kind::leak;
    k->f = g_files[fd];
    k->path = g_paths[fd];
    k->dirty = g_dirty[fd] && !safe && !g_write_failed[fd];
    if (safe) k->copy = safe_copy(g_safe_targets[fd], fd);
    if (g_save_threaded) queue_commit(k);
    else run_job(*k);
    g_safe_targets[fd].clear();
    g_files[fd] = nullptr;
    g_owners[fd] = 0;
    g_leaked[fd] = true;
}
// mode: 1 read, 2 write, 3 both. `safe` (and writing): through a copy, swapped in on close.
int32_t do_open(const std::string& path, uint32_t info, uint32_t mode, bool safe = false) {
    if (mode > 1) note_change();
    const auto disk = take_disk();  // (a safe open copies the save)
    if (!info || mode < 1 || mode > 3 || odd_path(path)) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (const int32_t there = look(p); there != kOk) return there;
    if (!fs::is_regular_file(p, ec)) return kInvalid;
    if (mode == 2 && refuses(p)) return kAccess;
    size_t fd = 0;
    while (fd < g_files.size() && (g_files[fd] || g_leaked[fd])) ++fd;
    if (fd >= g_owners.size()) return kMaxFd;  // the Wii's limit on open files
    if (fd == g_files.size()) { g_files.push_back(nullptr); g_safe_targets.emplace_back(); g_paths.emplace_back(); g_modes.push_back(0); g_write_failed.push_back(false); g_dirty.push_back(false); g_leaked.push_back(false); g_warned.push_back(false); g_write_pending.push_back(false); }
    g_write_failed[fd] = g_dirty[fd] = g_warned[fd] = false;
    g_write_pending[fd] = false;  // (take_disk above waited for the save thread)
    safe = safe && mode != 1;
    fs::path open_path = p;
    // Another program (a virus scanner, a cloud folder) can hold the save: waited for, two seconds at
    // most, and then ACCESS, said on screen: told so at once, a game takes its save for damaged.
    bool held = false;
    const auto held_too_long = [&] {
        rt::log("saves: %s can't be opened: another program holds it", qilin::utf8_path(p).c_str());
        if (mode & 1) qilin::saves::unread_saves().add(p);
        else qilin::saves::unread_saves().not_written(p);
        return kAccess;
    };
    if (safe) {
        open_path = safe_copy(p, fd);
        const bool copied = qilin::saves::open_waiting(p, false, &held, [&] {
            fs::copy_file(p, open_path, fs::copy_options::overwrite_existing, ec);
            return !ec || ec == std::errc::no_space_on_device;  // (a full disk: no second try)
        });
        if (!copied && held) {
            fs::remove(open_path, ec);
            return held_too_long();
        }
        if (ec) {
            const int32_t result = failure(ec);
            save_failed(p, "its copy for writing couldn't be made: " + ec.message());
            fs::remove(open_path, ec);  // (a copy cut short isn't left for the next start to report)
            return result;
        }
        // The copy takes a read-only save's attribute along (one copied from a disc or an archive), and
        // then couldn't be opened to write: the copy is the game's to write, whatever the save was.
        fs::permissions(open_path, fs::perms::owner_write, fs::perm_options::add, ec);
    }
    FILE* f = nullptr;
    int open_error = 0;
    (void)qilin::saves::open_waiting(open_path, mode != 1, &held, [&] {
        errno = 0;
        f = open_save(open_path, mode == 1 ? "rb" : "r+b");
        open_error = errno;
        return f != nullptr;
    });
    // A read-only save (one copied from a disc or an archive) opened in place, as this game does at its start: made the
    // game's to write, as the copy above is. Refused, the game stood still on a black picture at every start.
    if (!f && !safe && mode != 1)
        if (const fs::perms now = fs::status(open_path, ec).permissions(); !ec && (now & fs::perms::owner_write) == fs::perms::none) {
            fs::permissions(open_path, fs::perms::owner_write, fs::perm_options::add, ec);
            errno = 0;
            if (!ec) f = open_save(open_path, "r+b"), open_error = errno, held = held && !f;
            if (f) rt::log("saves: %s was read-only: made writable", qilin::utf8_path(p).c_str());
        }
    if (!f && held) {
        if (safe) fs::remove(open_path, ec);
        return held_too_long();
    }
    if (!f) {
        // (A save the game can't open to write is said on screen, as a write that fails is.)
        if (mode != 1) save_failed(p, "opening it for writing failed: " + errno_text(open_error));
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
bool is_mii_database(const fs::path& p) { return qilin::normal_path(p) == qilin::normal_path(mii::database_file(g_root)); }
int32_t write_bytes(size_t fd, FILE* f, const uint8_t* from, uint32_t len);
// A first write in place (Kind::write): the save's history copy, then the write; refused, as
// before, when the copy can't be kept.
void write_in_place(Commit& k) {
    std::string error;
    if (!backup_save(g_root, k.path, error)) {
        if (!g_warned[k.fd]) save_failed(k.path, "a copy of it couldn't be kept before writing over it: " + error);
        g_warned[k.fd] = true;
        k.result = kAccess;
        return;
    }
    k.result = write_bytes(k.fd, k.f, k.bytes.data(), static_cast<uint32_t>(k.bytes.size()));
}
// A descriptor left open (Kind::leak): what a plain open wrote stays written and flushed; a safe
// open's copy is dropped.
void let_go(Commit& k) {
    bool ok = !k.dirty || rt::sync_file(k.f);
    ok = std::fclose(k.f) == 0 && ok;
    std::error_code ec;
    if (!k.copy.empty()) fs::remove(k.copy, ec);
    else if (!ok) rt::log("saves: %s: what the open left behind wrote may not be on the disk", qilin::utf8_path(k.path).c_str());
    k.mii = ok && k.dirty && is_mii_database(k.path);
    k.result = ok ? kOk : kAccess;
}
// The close's disk work (the save thread's, or the guest's without it), under g_disk.
void commit(Commit& k) {
    if (k.kind == Commit::Kind::write) return write_in_place(k);
    if (k.kind == Commit::Kind::leak) return let_go(k);
    if (k.target.empty()) {
        // Written in place: on the disk before the game is told it's closed, as the console's
        // flash is (and as a safe write, the card files and the settings are), so a power cut
        // just after a save doesn't take it.
        errno = 0;
        bool ok = !k.write_failed && (!k.dirty || rt::sync_file(k.f));
        ok = std::fclose(k.f) == 0 && ok;
        const int error = errno;
        // (A failed write was said as it failed; one that only the flush or close finds is said here.)
        if (!ok && !k.warned) save_failed(k.path, "flushing it to the disk failed: " + errno_text(error));
        // The Mii database written (its hidden part): shared with the other games (mii_db.hpp).
        k.mii = ok && k.dirty && is_mii_database(k.path);
        if (ok && k.dirty) save_written(k.path);
        k.result = ok ? kOk : failure(error);
        return;
    }
    // A safe write: on the disk first, then one rename makes it the save.
    errno = 0;
    bool synced = rt::sync_file(k.f) && !k.write_failed;
    synced = std::fclose(k.f) == 0 && synced;
    const int refused = synced ? 0 : errno;  // (a disk found full only now is said as one)
    std::error_code ec;
    if (!k.dirty && synced) {
        fs::remove(k.copy, ec);
        // (Nothing written: the save is as it was, whether or not its unused copy can go now, held by a
        // scanner, say. Told a failure, the game reported a save error for a close with nothing to save.)
        if (ec) rt::log("saves: the unused copy %s couldn't be removed (%s): it goes at the next start", qilin::utf8_path(k.copy).c_str(),
                        ec.message().c_str());
        k.result = kOk;
        return;
    }
    if (synced && !in_tmp(k.target)) {
        std::string error;
        if (!backup_save(g_root, k.target, error)) { rt::log("saves: %s", error.c_str()); synced = false; }
    }
    if (synced) swap_in(k.copy, k.target, ec);
    if (!synced || ec) {
        if (!k.warned)
            save_failed(k.target, (synced ? "replacing it failed: " + ec.message() : std::string("writing, flushing or backing it up failed")) +
                                      "; the one before it is kept");
        k.result = ec ? failure(ec) : failure(refused);
        fs::remove(k.copy, ec);
        return;
    }
    k.mii = is_mii_database(k.target);
    save_written(k.target);
    k.result = kOk;
}
// A job start to end, under g_disk: its disk work, then the Mii database's sharing when the job
// put it on the disk (mii::game_wrote: the game's database read, the shared one locked, merged and
// written with a flush). That was the guest's, at the job's interrupt, with every thread held
// meanwhile; here it is the save thread's too, and still before anything the game does next on
// the disk (take_disk waits for the job), so it reads what the job wrote.
void run_job(Commit& k) {
    const auto t0 = std::chrono::steady_clock::now();
    commit(k);
    if (k.mii) mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
    count_job(std::chrono::steady_clock::now() - t0, k.bytes.size());
}

void save_loop() {
    set_this_thread_priority(Priority::high);  // it mostly waits for the disk; the game's save waits on it
    for (;;) {
        std::shared_ptr<Commit> k;
        {
            std::unique_lock l(g_save_lock);
            g_save_cv.wait(l, [] { return !g_save_queue.empty(); });
            k = g_save_queue.front();
        }
        const auto t0 = std::chrono::steady_clock::now();
        {
            const rt::WriteRunning running;  // (posted by queue_commit)
            const std::lock_guard disk(g_disk);
            run_job(*k);
        }
        // A slow close is said (the first 20), as the game ran on meanwhile.
        static unsigned slow_said = 0;
        if (const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); ms >= 100.0 && slow_said < 20) {
            ++slow_said;
            rt::log("saves: %s %s took %.0f ms on the disk (the game ran on meanwhile)",
                    k->kind == Commit::Kind::write ? "the first write over" : k->kind == Commit::Kind::leak ? "letting go of" : "closing",
                    qilin::utf8_path((k->target.empty() ? k->path : k->target).filename()).c_str(), ms);
        }
        {
            std::lock_guard l(g_save_lock);
            g_save_queue.pop_front();
            g_save_done.push_back(k);
            g_save_has_done.store(true, std::memory_order_release);
        }
        g_save_cv.notify_all();  // take_disk, finish_saves
        wake_idle();             // every guest thread may be waiting for it
    }
}

void queue_commit(const std::shared_ptr<Commit>& k) {
    static const bool started = [] {
        rt::needed_thread("the save thread", save_loop).detach();
        // Each safe point: the closes the save thread finished, as interrupts.
        add_timer_source(
            [] {
                if (!g_save_has_done.load(std::memory_order_acquire)) return;
                std::vector<std::shared_ptr<Commit>> done;
                {
                    std::lock_guard l(g_save_lock);
                    done.swap(g_save_done);
                    g_save_has_done.store(false, std::memory_order_relaxed);
                }
                for (auto& d : done)
                    post_interrupt([d](Cpu& cc) {
                        if (d->async) {
                            if (d->cb) guest_callback(cc, d->cb, static_cast<uint32_t>(d->result), d->block);
                            return;
                        }
                        d->answered = true;  // NANDClose's thread goes on
                        wake_all(cc, kCloseQueue);
                    });
            },
            [] { return UINT64_MAX; });
        return true;
    }();
    (void)started;
    {
        std::lock_guard l(g_save_lock);
        rt::write_posted();  // (a crash waits for it)
        g_save_queue.push_back(k);
    }
    g_save_cv.notify_all();
}

// A descriptor whose first write the save thread has (Kind::write): whatever the game does with it
// next waits for that write, as its file and its flags are the save thread's meanwhile. (The other
// descriptors don't wait: a read of another file goes on as the write is made.)
void settle(uint32_t info) {
    if (!info) return;
    const uint32_t fd = rt::peek32(info);
    if (fd >= g_write_pending.size() || !g_write_pending[fd]) return;
    {
        std::unique_lock l(g_save_lock);
        g_save_cv.wait(l, [] { return g_save_queue.empty(); });
    }
    g_write_pending[fd] = false;
}

// A close: the descriptor let go on the guest's thread, then the disk work (commit). Null with the
// result in `result` when there is nothing to put on the disk (a bad descriptor).
std::shared_ptr<Commit> begin_close(uint32_t info, int32_t& result) {
    settle(info);
    FILE* f = file_of(info);
    if (!f) {
        result = kInvalid;
        return nullptr;
    }
    const uint32_t fd = rt::peek32(info);
    auto k = std::make_shared<Commit>();
    k->f = f;
    k->target = std::move(g_safe_targets[fd]);
    g_safe_targets[fd].clear();
    if (!k->target.empty()) k->copy = safe_copy(k->target, fd);
    k->path = g_paths[fd];
    k->write_failed = g_write_failed[fd], k->dirty = g_dirty[fd], k->warned = g_warned[fd];
    g_files[fd] = nullptr;
    g_owners[fd] = 0;
    rt::poke32(info, 0xFFFFFFFFu);
    result = kOk;
    return k;
}

// NANDClose: the calling thread waits for the disk work; the others run meanwhile.
int32_t do_close(Cpu& c, uint32_t info) {
    int32_t result = kOk;
    const std::shared_ptr<Commit> k = begin_close(info, result);
    if (!k) return result;
    if (!g_save_threaded || !guest_threads_running()) {
        {
            const auto disk = take_disk();
            run_job(*k);
        }
        return k->result;
    }
    queue_commit(k);
    while (!k->answered) wait_on(c, kCloseQueue);
    return k->result;
}
// NANDCloseAsync, NANDSafeCloseAsync: the callback once the disk work is done.
void close_async(Cpu& c, uint32_t info, uint32_t cb, uint32_t block) {
    int32_t result = kOk;
    const std::shared_ptr<Commit> k = begin_close(info, result);
    if (k && g_save_threaded) {
        rt::poke32(block + 4, cb);
        k->async = true, k->cb = cb, k->block = block;
        queue_commit(k);
        c.r[3] = static_cast<uint32_t>(kOk);
        return;
    }
    if (k) {
        {
            const auto disk = take_disk();
            run_job(*k);
        }
        result = k->result;
    }
    reply_async(c, result, cb, block);
}
// A read of a file opened only for writing, or a write of one opened only for reading, is refused
// with ACCESS and changes nothing (IOS's file system checks the descriptor's mode first; the
// SDK's NAND maps its EACCES, -102, to NAND_RESULT_ACCESS): the file isn't touched, no history
// copy is made, and its close is still OK.
int32_t do_read(uint32_t info, uint32_t buf, uint32_t len) {
    settle(info);
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    if (!(g_modes[rt::peek32(info)] & 1)) return kAccess;
    if (!len) return 0;
    uint8_t* to = guest_buffer(buf, len);
    if (!to) return kInvalid;  // (outside guest memory: IOS refuses the buffer)
    std::clearerr(f);  // (one failed read, a network drive's say, failed every later read on this descriptor)
    const size_t n = rt::read_file_to_guest(f, to, len);  // (through a host buffer: see file.hpp)
    if (std::ferror(f)) return kAccess;
    qilin::saves::unread_saves().read(g_paths[rt::peek32(info)]);  // (the game's again to write: refuses)
    return static_cast<int32_t>(n);
}
// The write itself (the guest's thread, or the save thread's for a first write in place).
int32_t write_bytes(size_t fd, FILE* f, const uint8_t* from, uint32_t len) {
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
// `later`, when given: a first write over a save kept in place (the Mii database, opened with
// NANDPrivateOpen and written where it is) needs the save's history copy first, a copy of the
// whole file and a flush, which held every guest thread while the disk answered. That write is then
// handed back to be the save thread's (Kind::write), its bytes copied now, and the call answered
// when it is done; the writes after it on the same descriptor (no copy) stay the guest's.
int32_t do_write(uint32_t info, uint32_t buf, uint32_t len, std::shared_ptr<Commit>* later = nullptr) {
    note_change();
    const auto disk = take_disk();
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    const uint32_t fd = rt::peek32(info);
    if (!(g_modes[fd] & 2)) return kAccess;
    if (!len) return 0;
    const uint8_t* from = guest_buffer(buf, len);
    if (!from) return kInvalid;  // (outside guest memory: IOS refuses the buffer)
    if (!g_dirty[fd] && refuses(g_paths[fd])) return kAccess;  // (opened to read and write, and not read)
    if (!g_dirty[fd] && g_safe_targets[fd].empty() && !in_tmp(g_paths[fd])) {
        if (later) {
            auto k = std::make_shared<Commit>();
            k->kind = Commit::Kind::write;
            k->fd = fd, k->f = f, k->path = g_paths[fd];
            k->bytes.assign(from, from + len);
            g_write_pending[fd] = true;
            *later = std::move(k);
            return kOk;
        }
        std::string error;
        if (!backup_save(g_root, g_paths[fd], error)) {
            // (Refused, as the save would be written over without its copy: said as a failed write.)
            if (!g_warned[fd]) save_failed(g_paths[fd], "a copy of it couldn't be kept before writing over it: " + error);
            g_warned[fd] = true;
            return kAccess;
        }
    }
    return write_bytes(fd, f, from, len);
}
int32_t do_seek(uint32_t info, int32_t offset, uint32_t whence) {  // 0 start, 1 current, 2 end
    settle(info);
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
    settle(info);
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
    note_change();
    const auto disk = take_disk();
    if (odd_path(path) || odd_path(dir)) return kInvalid;
    // Where it goes must fit the console's path limit too (the folder, a slash and its name).
    if (absolute(dir).size() + 1 + last_name(path).size() > kPathMax) return kInvalid;
    const fs::path from = host_path(path), to = host_path(dir) / from.filename();
    std::error_code ec;
    if (const int32_t there = look(from); there != kOk) return there;
    if (const int32_t there = look(host_path(dir)); there == kAccess) return there;
    if (!fs::is_directory(host_path(dir), ec)) return kNoExists;
    if (refuses(from)) return kAccess;
    // Onto a name that is taken: the console's rename replaces what is there when it's of the same
    // kind, a file over a file, a folder over a folder (IOS's FS; Dolphin's HostFileSystem::Rename,
    // "if there is already something of the same type at the new path, delete it"), and refuses a
    // file over a folder or the other way (INVALID). It said EXISTS, so a save the game made in /tmp
    // and moved home over the one before never arrived. What is replaced goes to the save history.
    const int32_t taken = look(to);
    if (taken == kAccess) return taken;
    if (taken == kOk) {
        if (refuses(to)) return kAccess;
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

// prepare_saves: whether init_root runs (or ran) on a thread of its own, and when it is done.
// On a first start mii::prepare writes the starter database twice (the shared copy and the game's,
// each flushed), 127 ms measured, inside NANDInit on the game's thread before the health and
// safety screen: every guest thread and the retraces stood still meanwhile.
std::mutex g_prepare_lock;
std::condition_variable g_prepare_cv;
enum class Prepare : uint8_t { none, running, done } g_prepare = Prepare::none;  // (under g_prepare_lock)

// ---- the API
void NANDInit(Cpu& c) {
    {
        std::unique_lock l(g_prepare_lock);
        g_prepare_cv.wait(l, [] { return g_prepare != Prepare::running; });
    }
    init_root();  // (nothing to do once prepare_saves has)
    reply(c, kOk);
}
void NANDCreate(Cpu& c) { reply(c, do_create(guest_string(c.r[3]))); }                       // (path, perm, attr)
void NANDCreateAsync(Cpu& c) { reply_async(c, do_create(guest_string(c.r[3])), c.r[6], c.r[7]); }  // (path, perm, attr, cb, block)
void NANDDelete(Cpu& c) { reply(c, do_delete(guest_string(c.r[3]))); }
void NANDDeleteAsync(Cpu& c) { reply_async(c, do_delete(guest_string(c.r[3])), c.r[4], c.r[5]); }  // (path, cb, block)
void NANDRead(Cpu& c) { reply(c, do_read(c.r[3], c.r[4], c.r[5])); }                           // (info, buf, len)
void NANDReadAsync(Cpu& c) { reply_async(c, do_read(c.r[3], c.r[4], c.r[5]), c.r[6], c.r[7]); }
// A first write in place is the save thread's (do_write): NANDWrite's thread waits for it, the
// others run; NANDWriteAsync's callback comes when it is done.
void NANDWrite(Cpu& c) {
    std::shared_ptr<Commit> k;
    const int32_t result = do_write(c.r[3], c.r[4], c.r[5], g_save_threaded && guest_threads_running() ? &k : nullptr);
    if (!k) return reply(c, result);
    queue_commit(k);
    while (!k->answered) wait_on(c, kCloseQueue);
    reply(c, k->result);
}
void NANDWriteAsync(Cpu& c) {  // (info, buf, len, cb, block)
    const uint32_t cb = c.r[6], block = c.r[7];
    std::shared_ptr<Commit> k;
    const int32_t result = do_write(c.r[3], c.r[4], c.r[5], g_save_threaded ? &k : nullptr);
    if (!k) return reply_async(c, result, cb, block);
    rt::poke32(block + 4, cb);
    k->async = true, k->cb = cb, k->block = block;
    queue_commit(k);
    c.r[3] = static_cast<uint32_t>(kOk);
}
void NANDSeek(Cpu& c) { reply(c, do_seek(c.r[3], static_cast<int32_t>(c.r[4]), c.r[5])); }       // (info, offset, whence)
void NANDSeekAsync(Cpu& c) { reply_async(c, do_seek(c.r[3], static_cast<int32_t>(c.r[4]), c.r[5]), c.r[6], c.r[7]); }
void NANDMove(Cpu& c) { reply(c, do_move(guest_string(c.r[3]), guest_string(c.r[4]))); }           // (path, destDir)
void NANDGetLength(Cpu& c) { reply(c, do_length(c.r[3], c.r[4])); }                             // (info, u32*)
void NANDGetLengthAsync(Cpu& c) { reply_async(c, do_length(c.r[3], c.r[4]), c.r[5], c.r[6]); }
void NANDSetUserData(Cpu& c) { rt::poke32(c.r[3], c.r[4]); }
void NANDGetUserData(Cpu& c) { c.r[3] = rt::peek32(c.r[3]); }
void NANDOpen(Cpu& c) { reply(c, do_open(guest_string(c.r[3]), c.r[4], c.r[5])); }                 // (path, info, mode)
void NANDOpenAsync(Cpu& c) { reply_async(c, do_open(guest_string(c.r[3]), c.r[4], c.r[5]), c.r[6], c.r[7]); }
void NANDClose(Cpu& c) { reply(c, do_close(c, c.r[3])); }
void NANDCloseAsync(Cpu& c) { close_async(c, c.r[3], c.r[4], c.r[5]); }  // (info, cb, block)
// (path, info, mode, buf, len, cb, block): see the note at the top on "safe".
void NANDPrivateSafeOpenAsync(Cpu& c) { reply_async(c, do_open(guest_string(c.r[3]), c.r[4], c.r[5], true), c.r[8], c.r[9]); }
void NANDSafeCloseAsync(Cpu& c) { close_async(c, c.r[3], c.r[4], c.r[5]); }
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
    if (const int32_t there = look(p); there != kOk) return reply(c, there);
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
    // (The window's thread and the game's own, leaving, may both come.)
    static std::mutex one;
    const std::lock_guard only(one);
    // (Never let go: the program ends after this, and no save may begin in the meantime.)
    static std::unique_lock<std::recursive_mutex> held(g_disk, std::defer_lock);
    if (held.owns_lock()) return true;
    for (int waited = 0; waited < 300; ++waited) {
        // (The save thread's closes count as being written: a queued one would take the lock after.)
        bool closing = false;
        {
            std::lock_guard l(g_save_lock);
            closing = !g_save_queue.empty();
        }
        if (!closing && held.try_lock()) {
            if (waited) rt::log("saves: waited %d ms for the game's save to finish before ending", waited * 10);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    rt::log("saves: the game's save didn't finish within 3 s; ending anyway (the copy kept before it is in the save history)");
    return false;
}

DiskStats take_save_stats() {
    const auto take = [](std::atomic<uint64_t>& v) { return v.exchange(0, std::memory_order_relaxed); };
    DiskStats d;
    d.count = take(g_jobs), d.total_ns = take(g_job_ns), d.worst_ns = take(g_job_worst_ns), d.bytes = take(g_job_bytes);
    d.drive_ns = d.total_ns;
    return d;
}

void prepare_saves() {
    {
        std::lock_guard l(g_prepare_lock);
        if (g_prepare != Prepare::none) return;
        g_prepare = Prepare::running;
    }
    const auto prepare = [] {
        {
            const Disk disk(false);  // (a window closed meanwhile: finish_saves waits for the Miis' writes)
            init_root();
        }
        {
            std::lock_guard l(g_prepare_lock);
            g_prepare = Prepare::done;
        }
        g_prepare_cv.notify_all();
    };
    if (!rt::start_helper(prepare)) prepare();
}

bool save_under_way(std::chrono::milliseconds quiet) {
    {
        const std::lock_guard l(g_save_lock);
        if (!g_save_queue.empty()) return true;
    }
    const auto at = g_changed_at.load(std::memory_order_relaxed);
    if (!at) return false;
    const uint64_t now = time_base();  // (the clock may be a tick behind the other thread's)
    return now <= at || now - at < static_cast<uint64_t>(quiet.count()) * (kTimerHz / 1000);
}
bool wait_for_saves(std::chrono::milliseconds limit) {
    std::unique_lock l(g_save_lock);
    return g_save_cv.wait_for(l, limit, [] { return g_save_queue.empty(); });
}

std::string take_save_warning() {
    if (std::string note = qilin::saves::unread_saves().take_note(); !note.empty()) return note;
    const std::lock_guard lock(g_warning_lock);
    return std::exchange(g_warning, {});
}

}  // namespace punchout
