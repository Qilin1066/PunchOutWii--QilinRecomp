// The NAND library's replacements (revolution/nand): the Wii's flash file
// system, as a folder tree under this port's user folder (host/paths.hpp),
// <user folder>/nand/... with the guest's paths below it. The game's own data
// lives in its home directory, /title/00010000/52375050/data ("R7PP").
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
#include <system_error>
#include <vector>
#include <limits>

#include "boot.hpp"
#include "save_history.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "os.hpp"
#include "qilin/host/paths.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;
namespace fs = std::filesystem;

namespace {

// NAND_RESULT_* (nand.h).
constexpr int32_t kOk = 0, kAccess = -1, kExists = -6, kInvalid = -8, kMaxFd = -10, kNoExists = -12;
constexpr const char* kHomeDir = "/title/00010000/52375050/data";

fs::path g_root;
std::string g_current = kHomeDir;
std::vector<bool> g_write_failed, g_dirty;
std::vector<FILE*> g_files;  // by descriptor
std::array<uint32_t, 15> g_owners{};  // by descriptor: the guest NANDFileInfo it was opened with (0: free)
std::vector<fs::path> g_paths;
std::vector<uint32_t> g_modes;  // by descriptor: NANDOpen's access, 1 read, 2 write, 3 both
std::vector<fs::path> g_safe_targets;  // by descriptor: for a safe open's copy, the file it replaces on close
std::vector<bool> g_leaked;  // by descriptor: left open when its NANDFileInfo was opened again (leak_descriptor)
constexpr const char* kSafeSuffix = ".safe";

std::string guest_string(uint32_t a) { return reinterpret_cast<const char*>(rt::guest_ptr(a)); }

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
fs::path host_path(const std::string& guest) { return g_root / absolute(guest).substr(1); }
// A path with a character a host reads as a separator or a drive ('\\', ':'): `..\..\x` or `C:x`
// would leave the flash's folder on Windows. The console's own names have neither; the callers
// answer as for any malformed path (as Rhythm Heaven Fever's NAND does).
bool odd_path(const std::string& guest) { return guest.find_first_of("\\:") != std::string::npos; }
// A safe write's copy of `target`, through descriptor fd.
fs::path safe_copy(const fs::path& target, size_t fd) {
    fs::path name = target.filename();
    name += "." + std::to_string(fd) + kSafeSuffix;
    return g_root / "tmp" / name;
}

void init_root() {
    if (!g_root.empty()) return;
    g_root = qilin::host::user_folder() / "nand";
    std::error_code ec;
    fs::create_directories(g_root / std::string(kHomeDir).substr(1), ec);
    if (!ec) fs::create_directories(g_root / "tmp", ec);  // (not over the first's error: it clears ec when it succeeds)
    if (ec) rt::fatal(nullptr, "can't create the save folder %s: %s", qilin::utf8_path(g_root).c_str(), ec.message().c_str());
    // A safe write cut short last time: its copy goes, the save it would have replaced stays.
    for (const auto& e : fs::directory_iterator(g_root / "tmp", ec))
        if (e.path().extension() == kSafeSuffix) {
            rt::log("saves: a save was cut short last time (%s): the one before it is kept", qilin::utf8_path(e.path().filename()).c_str());
            fs::remove(e.path(), ec);
        }
    rt::log("saves: %s", qilin::utf8_path(g_root).c_str());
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

// ---- the operations, each giving a NAND result
int32_t do_create(const std::string& path) {
    if (odd_path(path)) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (fs::exists(p, ec)) return kExists;
    if (!fs::is_directory(p.parent_path(), ec)) return kNoExists;
    FILE* f = rt::open_file(p, "wbx");
    if (!f) return errno == EEXIST ? kExists : kAccess;
    return std::fclose(f) == 0 ? kOk : kAccess;
}
int32_t do_delete(const std::string& path) {
    if (odd_path(path) || absolute(path) == "/") return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (!fs::exists(p, ec)) return kNoExists;
    // What is deleted goes to the save history first, as a write's old file does (and a delete on the
    // GameCube ports' memory cards): a game that deletes its save before making it again would leave
    // no copy of the one before. Not /tmp's files (a safe write's own copies). A file that can't be
    // kept isn't deleted.
    std::vector<fs::path> files;
    if (fs::is_regular_file(p, ec)) files.push_back(p);
    else
        for (fs::recursive_directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) files.push_back(it->path());
    if (ec) return kAccess;
    for (const fs::path& file : files) {
        const fs::path relative = file.lexically_relative(g_root);
        if (relative.empty() || *relative.begin() == "tmp") continue;
        std::string error;
        if (!backup_save(g_root, file, error)) {
            rt::log("saves: %s: %s isn't deleted", error.c_str(), qilin::utf8_path(p).c_str());
            return kAccess;
        }
    }
    fs::remove_all(p, ec);
    return ec ? kAccess : kOk;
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
    g_safe_targets[fd].clear();
    g_files[fd] = nullptr;
    g_owners[fd] = 0;
    g_leaked[fd] = true;
}
// mode: 1 read, 2 write, 3 both. `safe` (and writing): through a copy, swapped in on close.
int32_t do_open(const std::string& path, uint32_t info, uint32_t mode, bool safe = false) {
    if (!info || mode < 1 || mode > 3 || odd_path(path)) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return fs::exists(p, ec) ? kInvalid : kNoExists;
    size_t fd = 0;
    while (fd < g_files.size() && (g_files[fd] || g_leaked[fd])) ++fd;
    if (fd >= g_owners.size()) return kMaxFd;  // the Wii's limit on open files
    if (fd == g_files.size()) { g_files.push_back(nullptr); g_safe_targets.emplace_back(); g_paths.emplace_back(); g_modes.push_back(0); g_write_failed.push_back(false); g_dirty.push_back(false); g_leaked.push_back(false); }
    g_write_failed[fd] = g_dirty[fd] = false;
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
    FILE* f = rt::open_file(open_path, mode == 1 ? "rb" : "r+b");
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
        bool ok = !g_write_failed[fd] && (!g_dirty[fd] || rt::sync_file(f));
        ok = std::fclose(f) == 0 && ok;
        return ok ? kOk : kAccess;
    }
    // A safe write: on the disk first, then one rename makes it the save.
    const fs::path copy = safe_copy(target, fd);
    bool synced = rt::sync_file(f) && !g_write_failed[fd];
    synced = std::fclose(f) == 0 && synced;
    std::error_code ec;
    if (!g_dirty[fd] && synced) { fs::remove(copy, ec); return ec ? kAccess : kOk; }
    if (synced) {
        std::string error;
        if (!backup_save(g_root, target, error)) { rt::log("saves: %s", error.c_str()); synced = false; }
    }
    if (synced) rt::rename_file(copy, target, ec);
    if (!synced || ec) {
        rt::log("saves: %s couldn't be written (%s): the one before it is kept", qilin::utf8_path(target).c_str(),
                synced ? ec.message().c_str() : "writing, flushing or backing it up failed");
        fs::remove(copy, ec);
        return kAccess;
    }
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
    const size_t n = rt::read_file_to_guest(f, rt::guest_ptr(buf), len);  // (through a host buffer: see file.hpp)
    return std::ferror(f) ? kAccess : static_cast<int32_t>(n);
}
int32_t do_write(uint32_t info, uint32_t buf, uint32_t len) {
    FILE* f = file_of(info);
    if (!f) return kInvalid;
    const uint32_t fd = rt::peek32(info);
    if (!(g_modes[fd] & 2)) return kAccess;
    if (!len) return 0;
    if (!g_dirty[fd] && g_safe_targets[fd].empty()) {
        std::string error;
        if (!backup_save(g_root, g_paths[fd], error)) { rt::log("saves: %s", error.c_str()); return kAccess; }
    }
    // A write after a read needs the stream positioned between them (C's rule for a FILE opened for
    // both: without it the write may land elsewhere or fail); a write is flushed below, so a read
    // after one needs nothing more.
    if (!rt::seek_file(f, 0, SEEK_CUR)) {
        g_write_failed[fd] = true;
        return kAccess;
    }
    const size_t n = std::fwrite(rt::guest_ptr(buf), 1, len, f);
    const bool flushed = std::fflush(f) == 0;
    g_dirty[fd] = true;
    if (!flushed || n != len) g_write_failed[fd] = true;
    return flushed && n == len ? static_cast<int32_t>(n) : kAccess;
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
    if (odd_path(path) || odd_path(dir)) return kInvalid;
    const fs::path from = host_path(path), to = host_path(dir) / from.filename();
    std::error_code ec;
    if (!fs::exists(from, ec) || !fs::is_directory(host_path(dir), ec)) return kNoExists;
    if (fs::exists(to, ec)) return kExists;
    // The new name is on the disk before the game hears "moved" (write-through on Windows, the folder
    // synced elsewhere: rt::rename_file, as the safe close's), so a power cut just after a save made in
    // /tmp and moved home can't leave it in /tmp, where the game doesn't look for it. (A plain rename,
    // as Rhythm Heaven Fever's was. Never over a file: that is EXISTS, above.)
    rt::rename_file(from, to, ec);
    return ec ? kAccess : kOk;
}
int32_t do_change_dir(const std::string& path) {
    if (odd_path(path)) return kInvalid;
    const std::string a = absolute(path);
    std::error_code ec;
    if (!fs::is_directory(g_root / a.substr(1), ec)) return kNoExists;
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
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(c.r[3])), kHomeDir);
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

const rt::Provided kReplacements[] = {
    {0x8025D104u, "NANDInit", NANDInit},
    {0x8025AAECu, "NANDCreate", NANDCreate},
    {0x8025ABD4u, "NANDPrivateCreateAsync", NANDCreateAsync},
    {0x8025AC4Cu, "NANDCreateAsync", NANDCreateAsync},
    {0x8025ACC4u, "NANDDelete", NANDDelete},
    {0x8025AE0Cu, "NANDDeleteAsync", NANDDeleteAsync},
    {0x8025AFA4u, "NANDRead", NANDRead},
    {0x8025B00Cu, "NANDReadAsync", NANDReadAsync},
    {0x8025B084u, "NANDWrite", NANDWrite},
    {0x8025B0ECu, "NANDWriteAsync", NANDWriteAsync},
    {0x8025B164u, "NANDSeek", NANDSeek},
    {0x8025B204u, "NANDSeekAsync", NANDSeekAsync},
    {0x8025B600u, "NANDMove", NANDMove},
    {0x8025B664u, "NANDGetLength", NANDGetLength},
    {0x8025B760u, "NANDGetLengthAsync", NANDGetLengthAsync},
    {0x8025BBE4u, "NANDSetUserData", NANDSetUserData},
    {0x8025BBECu, "NANDGetUserData", NANDGetUserData},
    {0x8025BD08u, "NANDOpen", NANDOpen},
    {0x8025BD94u, "NANDPrivateOpen", NANDOpen},
    {0x8025BE20u, "NANDOpenAsync", NANDOpenAsync},
    {0x8025BF88u, "NANDClose", NANDClose},
    {0x8025BFF4u, "NANDCloseAsync", NANDCloseAsync},
    {0x8025C07Cu, "NANDPrivateSafeOpenAsync", NANDPrivateSafeOpenAsync},
    {0x8025C698u, "NANDSafeCloseAsync", NANDSafeCloseAsync},
    {0x8025D59Cu, "NANDChangeDir", NANDChangeDir},
    {0x8025D5E0u, "NANDChangeDirAsync", NANDChangeDirAsync},
    {0x8025D6A4u, "NANDGetCurrentDir", NANDGetCurrentDir},
    {0x8025D720u, "NANDGetHomeDir", NANDGetHomeDir},
    {0x8025DA84u, "NANDGetType", NANDGetType},
    {0x8025DD08u, "NANDCheck", NANDCheck},
    {0x8025DE10u, "NANDCheckAsync", NANDCheckAsync},
};

}  // namespace

std::span<const rt::Provided> nand_replacements() { return kReplacements; }

}  // namespace punchout
