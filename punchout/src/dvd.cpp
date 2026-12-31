// The DVD library's replacements: the disc's file system from sys/fst.bin,
// file data from the extracted files/ folder.
//
// Guest structures (RVL SDK, dvd.h): a DVDCommandBlock is 0x30 bytes, with its
// state at +0x0C (0 done, 1 busy) and the bytes transferred at +0x20; a
// DVDFileInfo is a command block, then the file's start (in 4-byte units, as
// the Wii's FST stores it) at +0x30, its length at +0x34 and the callback for
// asynchronous reads at +0x38.
#include <cstddef>
#include <cstdlib>
#include <set>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <filesystem>
#include <system_error>
#include <thread>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#include "boot.hpp"
#include "build.hpp"
#include "gx.hpp"
#include "qilin/disc_assets.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/thread.hpp"
#include "qilin/rt/options.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "threads.hpp"
#include "video.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

struct Entry {
    bool dir;
    std::string name;
    uint32_t parent;  // dirs: the parent's index; files: the containing dir
    uint32_t start;   // files: offset on the disc / 4; dirs: unused
    uint32_t size;    // files: length; dirs: index after the last entry inside
    std::string path; // relative to files/, with '/'
    std::filesystem::path host;  // path as an extractor names it, under game_folder()/files
};

// An FST name as the file an extractor made: the disc's bytes are Windows-1252 (Shift-JIS on a
// Japanese disc), and Dolphin writes them as Unicode names. The name was given to the host as
// bytes: read in the ANSI code page on Windows (a Japanese system's Shift-JIS took a European
// disc's "é" for something else), and as UTF-8 elsewhere, where 0xE9 alone is no character, so a
// file Dolphin named "café.bin" was "isn't there". ASCII names, as all of the European disc's, are
// unchanged.
std::filesystem::path host_name(const std::string& name) {
    if (std::all_of(name.begin(), name.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x80; })) return name;
#if defined(_WIN32)
    if (build::chosen() && build::running().disc_id[3] == 'J') {
        const int n = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0);
        std::wstring wide(static_cast<size_t>(n > 0 ? n : 0), L'\0');
        if (n > 0 && MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), wide.data(), n) == n) return wide;
    }
#endif
    // Windows-1252's 0x80 to 0x9F (the five it leaves out kept as their Latin-1 controls), Latin-1 above.
    static constexpr char16_t kHigh[32] = {u'\u20AC', 0x81, u'\u201A', u'\u0192', u'\u201E', u'\u2026', u'\u2020', u'\u2021',
                                           u'\u02C6', u'\u2030', u'\u0160', u'\u2039', u'\u0152', 0x8D, u'\u017D', 0x8F,
                                           0x90, u'\u2018', u'\u2019', u'\u201C', u'\u201D', u'\u2022', u'\u2013', u'\u2014',
                                           u'\u02DC', u'\u2122', u'\u0161', u'\u203A', u'\u0153', 0x9D, u'\u017E', u'\u0178'};
    std::u16string wide;
    for (const char ch : name) {
        const auto b = static_cast<unsigned char>(ch);
        wide += b >= 0x80 && b < 0xA0 ? kHigh[b - 0x80] : static_cast<char16_t>(b);
    }
    return std::filesystem::path(wide);
}

std::filesystem::path g_fst_folder, g_files_folder;
// More than one host read may notice the drive's disappearance.
std::atomic<unsigned> disc_waiters{0};

bool files_folder_missing() {
    std::error_code error;
    return !g_files_folder.empty() && !std::filesystem::is_directory(g_files_folder, error);
}

// However long that takes, as the console waits for its disc: the window goes on and says so (disc_folder_away).
void wait_for_files_folder() {
    if (disc_waiters.fetch_add(1) == 0)
        rt::log("DVD: waiting for %s to reconnect", qilin::utf8_path(g_files_folder).c_str());
    while (files_folder_missing()) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (disc_waiters.fetch_sub(1) == 1) rt::log("DVD: the disc's folder is back");
}

std::vector<Entry> g_fst;
std::map<uint32_t, uint32_t> g_by_start;  // a file's start -> its entry
uint32_t g_current_dir = 0;
bool g_auto_invalidation = true;
// Reads on a host thread of their own (below, "the drive's thread"); PUNCHOUT_DVD_THREAD=0 and
// PUNCHOUT_REPLAY (a deterministic run) read on the guest's thread.
const bool g_drive_threaded = [] {
    const char* e = std::getenv("PUNCHOUT_DVD_THREAD");
    return !(e && *e == '0') && !replay();
}();

uint32_t be32(const std::vector<uint8_t>& d, size_t at) {
    return uint32_t{d[at]} << 24 | uint32_t{d[at + 1]} << 16 | uint32_t{d[at + 2]} << 8 | d[at + 3];
}

// Disc names become host path components. Reject names interpreted as paths or devices.
bool fst_host_name(std::string_view name) {
    if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ') return false;
    for (unsigned char c : name)
        if (c < 0x20 || c == 0x7f || std::string_view("/\\:*?\"<>|").find(char(c)) != std::string_view::npos) return false;
    std::string stem(name.substr(0, name.find('.')));
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$") return false;
    return !(stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9');
}

constexpr uintmax_t kMaxFstSize = (24ull + 64ull) << 20;  // Wii MEM1 and MEM2 combined.

bool file_missing(const std::filesystem::path& path);

void load_fst() {
    if (!g_fst.empty()) return;
    const auto path = game_folder() / "sys" / "fst.bin";
    std::error_code size_error;
    const uintmax_t size = std::filesystem::file_size(path, size_error);
    if (!size_error && size > kMaxFstSize)
        rt::fatal(nullptr, "the disc's file table %s is larger than Wii memory", qilin::utf8_path(path).c_str());
    std::vector<uint8_t> d;
    if (FILE* f = rt::open_file(path, "rb")) {
        uint8_t buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) {
            if (n > kMaxFstSize - d.size()) {
                std::fclose(f);
                rt::fatal(nullptr, "the disc's file table %s is larger than Wii memory", qilin::utf8_path(path).c_str());
            }
            d.insert(d.end(), buf, buf + n);
        }
        const bool complete = std::feof(f) != 0 && std::ferror(f) == 0;
        std::fclose(f);
        if (!complete) rt::fatal(nullptr, "cannot finish reading the disc's file table %s", qilin::utf8_path(path).c_str());
    }
    if (d.empty() && file_missing(path))
        rt::fatal(nullptr, "the disc's file table %s isn't there: the game's folder needs sys and files from the whole "
                           "extracted disc", qilin::utf8_path(path).c_str());
    if (d.size() < 12) rt::fatal(nullptr, "cannot read the disc's file table %s (%s): extract the whole disc again",
                                 qilin::utf8_path(path).c_str(), d.empty() ? "it can't be opened, or is empty" : "it is cut short");
    if (d[0] != 1 || be32(d, 4) != 0) rt::fatal(nullptr, "%s has an invalid root directory", qilin::utf8_path(path).c_str());
    const uint32_t count = be32(d, 8);
    const size_t strings = size_t{count} * 12;
    if (count == 0 || strings > d.size()) rt::fatal(nullptr, "%s is malformed", qilin::utf8_path(path).c_str());
    g_fst.resize(count);
    // Directories own the entries up to their end index; walk with a stack of them.
    std::vector<uint32_t> dirs{0};
    g_fst[0] = {true, "", 0, 0, count, "", {}};
    for (uint32_t i = 1; i < count; ++i) {
        while (dirs.size() > 1 && i >= g_fst[dirs.back()].size) dirs.pop_back();
        const size_t e = size_t{i} * 12;
        const uint32_t name_at = be32(d, e) & 0xFFFFFFu;
        if (d[e] > 1) rt::fatal(nullptr, "%s: entry %u has an unknown type", qilin::utf8_path(path).c_str(), i);
        if (name_at >= d.size() - strings) rt::fatal(nullptr, "%s: entry %u has a name outside the table", qilin::utf8_path(path).c_str(), i);
        const auto first = d.begin() + static_cast<std::ptrdiff_t>(strings + name_at);
        const auto end = std::find(first, d.end(), uint8_t{0});
        if (end == d.end() || end == first) rt::fatal(nullptr, "%s: entry %u has an empty or unterminated name", qilin::utf8_path(path).c_str(), i);
        std::string name(first, end);
        if (!fst_host_name(name)) rt::fatal(nullptr, "%s: entry %u has an unsafe host file name", qilin::utf8_path(path).c_str(), i);
        Entry& x = g_fst[i];
        x.dir = d[e] != 0;
        x.name = name;
        x.parent = dirs.back();
        x.start = be32(d, e + 4);
        x.size = be32(d, e + 8);
        x.path = g_fst[x.parent].path.empty() ? name : g_fst[x.parent].path + "/" + name;
        x.host = g_fst[x.parent].host / host_name(name);
        if (x.dir) {
            if (be32(d, e + 4) != x.parent || x.size <= i || x.size > g_fst[x.parent].size || dirs.size() >= 128)
                rt::fatal(nullptr, "%s: entry %u has an invalid directory hierarchy", qilin::utf8_path(path).c_str(), i);
            dirs.push_back(i);
        } else {
            // Empty entries and aliases can share an offset with a longer file.
            const auto [entry, added] = g_by_start.try_emplace(x.start, i);
            if (!added && g_fst[entry->second].size <= x.size) entry->second = i;
        }
    }
    g_fst_folder = game_folder();
    g_files_folder = qilin::disc_assets(g_fst_folder);
}

std::filesystem::path disc_file(const std::filesystem::path& child) {
    const auto& folder = game_folder();
    if (folder.native() == g_fst_folder.native()) return g_files_folder / child;
    return qilin::disc_assets(folder) / child;
}

bool same_name(const std::string& a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

// The SDK's lookup: from the current directory, or the root after a leading
// '/'; "." and ".." step in place and up; names compare without case.
int32_t path_to_entry(std::string_view path) {
    uint32_t dir = g_current_dir;
    if (!path.empty() && path[0] == '/') {
        dir = 0;
        path.remove_prefix(1);
    }
    while (!path.empty()) {
        const size_t slash = path.find('/');
        const std::string_view part = path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            dir = g_fst[dir].parent;
            continue;
        }
        bool found = false;
        for (uint32_t i = dir + 1; i < g_fst[dir].size;) {
            if (same_name(g_fst[i].name, part)) {
                if (!g_fst[i].dir && !path.empty()) return -1;  // a file used as a directory
                dir = i;
                found = true;
                break;
            }
            i = g_fst[i].dir ? g_fst[i].size : i + 1;
        }
        if (!found) return -1;
    }
    return static_cast<int32_t>(dir);
}

// Whether an environment switch is on ("1", not "0" or empty).
bool env_on(const char* name, bool otherwise) {
    const char* v = std::getenv(name);
    return v && *v ? *v != '0' : otherwise;
}

// A disc file opened for reading. On Windows shared for writing, deletion and renaming as well (the
// CRT's fopen shares only reading and writing): a file kept open between reads (OpenFiles) doesn't
// stop a launcher re-extracting the disc folder, or a backup program, from replacing it.
FILE* open_disc_file(const std::filesystem::path& path) {
#if defined(_WIN32)
    if (!rt::valid_file_path(path)) return rt::open_file(path, "rb");
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        errno = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
        return nullptr;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* f = _fdopen(fd, "rb");
    if (!f) _close(fd);
    return f;
#else
    return rt::open_file(path, "rb");
#endif
}

// The disc's files kept open between reads, the eight used last. Each worker of the drive had its
// own, closed as soon as the queue was empty: a sound stream, which reads one file a block at a
// time with the drive idle between blocks, opened its file again for every block (and a scene's
// loads, spread over three workers, opened each archive up to three times), each open going
// through the path lookup and the virus scanner's look at an opened file (a fraction of a
// millisecond to tens of milliseconds a time). Now they are the drive's, shared: a reader takes a
// file out while it reads (another reading the same file meanwhile opens one of its own, both kept
// after), puts it back when done, and the least recently used is closed past kMost; all are closed
// once the drive has been idle for kIdle (the workers' wait), so between scenes nothing is held. A
// read that fails drops its file, so the retry opens it afresh. Any thread.
// PUNCHOUT_DVD_KEEP_OPEN=0: closed whenever the queue empties, as before (for comparing).
class OpenFiles {
public:
    static constexpr size_t kMost = 8;
    static constexpr auto kIdle = std::chrono::seconds(2);
    // The file at `path` for one read: one kept open, or opened now (`opened`).
    FILE* take(const std::filesystem::path& path, bool& opened) {
        {
            const std::lock_guard l(lock_);
            for (auto it = files_.begin(); it != files_.end(); ++it)
                if (it->path == path) {
                    FILE* f = it->file;
                    files_.erase(it);
                    opened = false;
                    return f;
                }
        }
        opened = true;
        FILE* f = open_disc_file(path);
        if (f) {
            const std::lock_guard l(lock_);
            ++opens_;
            if (path == last_closed_) ++reopens_;
        }
        return f;
    }
    // The read is done with it: kept (unless it failed, `drop`: closed, the retry opens it afresh).
    void give_back(const std::filesystem::path& path, FILE* f, bool drop) {
        const std::lock_guard l(lock_);
        if (drop) return close(path, f);
        if (files_.size() >= kMost) {
            const auto oldest = std::min_element(files_.begin(), files_.end(), [](const Open& a, const Open& b) { return a.used < b.used; });
            close(oldest->path, oldest->file);
            files_.erase(oldest);
        }
        files_.push_back({path, f, std::chrono::steady_clock::now()});
    }
    void close_idle() {
        const std::lock_guard l(lock_);
        const auto now = std::chrono::steady_clock::now();
        for (auto it = files_.begin(); it != files_.end();)
            if (now - it->used >= kIdle) close(it->path, it->file), it = files_.erase(it);
            else ++it;
    }
    void close_all() {
        const std::lock_guard l(lock_);
        for (const Open& o : files_) close(o.path, o.file);
        files_.clear();
    }
    size_t size() {
        const std::lock_guard l(lock_);
        return files_.size();
    }
    // Files opened, and opens of the file closed last (what keeping them open spares): taken for the report.
    void take_counts(uint64_t& opens, uint64_t& reopens) {
        const std::lock_guard l(lock_);
        opens = opens_, reopens = reopens_;
        opens_ = reopens_ = 0;
    }
    const bool keep = env_on("PUNCHOUT_DVD_KEEP_OPEN", true);

private:
    struct Open {
        std::filesystem::path path;
        FILE* file;
        std::chrono::steady_clock::time_point used;
    };
    void close(const std::filesystem::path& path, FILE* f) {
        std::fclose(f);
        last_closed_ = path;
    }
    std::mutex lock_;
    std::vector<Open> files_;
    std::filesystem::path last_closed_;
    uint64_t opens_ = 0, reopens_ = 0;
};
// Never destroyed: a worker is detached and may be reading at exit.
OpenFiles& g_open_files = *new OpenFiles;
std::atomic<bool> g_drive_started{false};  // the drive's workers (which close the files once idle)

// Disc bytes [at, at + count) after a file's end, into out (guest memory): the next files' bytes
// where they lie (the disc packs files 4 bytes apart, so a read rounded up to the drive's 32 bytes
// reaches into the next one), zeros between them. A file that can't be read leaves its part zero.
// Files are read into guest memory through the host's buffer (rt::read_file_to_guest), never
// straight in: the texture cache may have write-protected the pages.
void read_following(uint64_t at, uint8_t* out, uint32_t count) {
    std::memset(out, 0, count);
    auto it = g_by_start.upper_bound(static_cast<uint32_t>(at >> 2));
    if (it != g_by_start.begin()) --it;
    for (; it != g_by_start.end() && (uint64_t{it->first} << 2) < at + count; ++it) {
        const Entry& f = g_fst[it->second];
        const uint64_t lo = std::max(at, uint64_t{f.start} << 2), hi = std::min(at + count, (uint64_t{f.start} << 2) + f.size);
        if (lo >= hi) continue;
        const std::filesystem::path host = disc_file(f.host);
        bool opened = false;
        if (FILE* h = g_open_files.take(host, opened)) {
            const bool ok = rt::seek_file(h, static_cast<int64_t>(lo - (uint64_t{f.start} << 2)), SEEK_SET) &&
                            rt::read_file_to_guest(h, out + (lo - at), static_cast<size_t>(hi - lo)) == hi - lo;
            if (!ok) std::memset(out + (lo - at), 0, static_cast<size_t>(hi - lo));
            g_open_files.give_back(host, h, !ok);
        }
    }
}

bool file_missing(const std::filesystem::path& path) {
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (status.type() != std::filesystem::file_type::not_found) return false;
    if (!ec) return true;
#if defined(_WIN32)
    // MSVC's library and libc++ (llvm-mingw's, zig's) report Windows' own codes, whose generic condition
    // also labels invalid file names as missing, so only the two "not found" codes are taken. MinGW GCC's
    // libstdc++ reports the C runtime's errno instead (an invalid name is EINVAL there): its value is compared.
    if (ec.category() == std::generic_category()) return ec.value() == ENOENT || ec.value() == ENOTDIR;
    return ec == std::error_code(ERROR_FILE_NOT_FOUND, std::system_category()) ||
           ec == std::error_code(ERROR_PATH_NOT_FOUND, std::system_category());
#else
    return ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory;
#endif
}

// ---- reads
//
// A read is checked on the guest's thread (plan_read: what the SDK and the drive allow), done by
// the drive (perform: the bytes into the read's own buffer, touching no guest memory and stopping
// nothing) and delivered on the guest's thread (deliver: the bytes into guest memory, or the stop
// a failed read calls for). The drive is a host thread of its own (PUNCHOUT_DVD_THREAD=0, and
// PUNCHOUT_REPLAY, read on the guest's thread instead): the guest runs one thread at a time, and a
// read done inside DVDReadAsync held every guest thread, the retraces and the sound until it was
// read, so a scene's loading froze the loading screen and the sound skipped ahead after it.
// Asynchronous reads now complete as the drive finishes them, their callback at the next safe
// point, as the console's drive interrupt; the game's other threads run meanwhile.
struct Read {
    const Entry* e = nullptr;
    uint32_t addr = 0, length = 0, offset = 0;  // addr: the buffer's cached view
    std::vector<uint8_t> data;                   // what the drive returned (length bytes)
    enum class Result : uint8_t { ok, missing, incomplete, failed } result = Result::ok;
    const char* why = "";
    uintmax_t have = 0;  // Result::incomplete: the host file's size
    std::filesystem::path host;
    double ms = 0;       // the drive's time on it
    double open_ms = 0;  // of which opening its file (0: it was kept open)
    bool opened = false;
    uint32_t prio = 2;   // the SDK's: 0 first, 3 last (DVDRead's and DVDReadAsync's 2)
    std::chrono::steady_clock::time_point asked = std::chrono::steady_clock::now();  // (plan_read)
    // When the drive took it up and when it was done (perform): the ask's time split, for the report,
    // into the wait for the reads before it, the drive's own, and the wait to be delivered.
    std::chrono::steady_clock::time_point started{}, finished{};
    // An asynchronous read's command block and the id it was given (g_pending_reads).
    uint32_t block = 0;
    uint64_t id = 0;
    bool async = false;
    // A wipe's first file (is_wipe, wipe_read_due), with the frames shown and the retraces when it was asked for.
    bool wipe = false;
    uint32_t asked_frames = 0, asked_retraces = 0;
    // A synchronous read on the drive's thread: whether its answer has come (the guest's thread
    // reads and writes it, in the completion's interrupt and the waiting DVDReadPrio).
    bool answered = false;
};

// Read from the file whose FST start is `start`: what the drive would return, checked.
std::shared_ptr<Read> plan_read(Cpu& c, uint32_t start, uint32_t addr, uint32_t length, uint32_t offset) {
    const auto it = g_by_start.find(start);
    if (it == g_by_start.end()) rt::fatal(&c, "DVD read from %09llX, which starts no file",
                                             static_cast<unsigned long long>(uint64_t{start} << 2));  // (past 4 GB on a Wii disc)
    const Entry& e = g_fst[it->second];
    // The SDK's own bound (DVDReadAsyncPrio's, checked in its debug build): the read may end up to
    // 31 bytes past the file's end, in what follows it on the disc, whatever the file's size.
    // Rounded up to 32 here, a file whose size was already a multiple of 32 had no tail at all, and
    // a read into it stopped the game. (The release SDK checks nothing, so a read may also start
    // in that tail.)
    if (uint64_t{offset} + length >= uint64_t{e.size} + 32)
        rt::fatal(&c, "DVD read past the end of %s (%u bytes at %u)", e.path.c_str(), length, offset);
    // The drive's DMA takes a physical address (the low 29 bits of any of MEM1's or MEM2's views):
    // a buffer passed through the uncached view, or physically, reached host memory that isn't the
    // guest's. Outside both, the read stops the game naming the buffer, rather than writing past
    // guest memory.
    const uint32_t phys = addr & 0x1FFFFFFFu;
    const uint64_t end = uint64_t{phys} + length;
    if (length && !(end <= 0x01800000u || (phys >= 0x10000000u && end <= 0x14000000u)))
        rt::fatal(&c, "DVD read of %u bytes of %s into %08X: outside MEM1 and MEM2", length, e.path.c_str(), addr);
    auto r = std::make_shared<Read>();
    r->e = &e;
    r->addr = 0x80000000u | phys;
    r->length = length;
    r->offset = offset;
    return r;
}

// The drive's part. Any thread: the drive's workers (several reads at once), or the guest's
// without them.
// keep_open: another read follows at once (the drive's queue), so its files stay open for it.
void perform_one(Read& r);
void perform(Read& r, bool keep_open = false) {
    perform_one(r);
    // (Read on the guest's thread with no drive workers to close them once idle: closed now.)
    if (!keep_open && !g_drive_started.load(std::memory_order_relaxed)) g_open_files.close_all();
}
void perform_one(Read& r) {
    const auto t0 = std::chrono::steady_clock::now();
    r.started = r.finished = t0;
    const auto timed = [&] {
        r.finished = std::chrono::steady_clock::now();
        r.ms = std::chrono::duration<double, std::milli>(r.finished - t0).count();
    };
    if (r.length == 0) return;
    r.data.assign(r.length, 0);
    const Entry& e = *r.e;
    const uint32_t data_size = r.offset < e.size ? std::min(r.length, e.size - r.offset) : 0;
    const auto read_tail = [&] {
        if (data_size < r.length) read_following((uint64_t{e.start} << 2) + r.offset + data_size, r.data.data() + data_size, r.length - data_size);
    };
    if (data_size == 0) {
        read_tail();
        return timed();
    }
    r.host = disc_file(e.host);
    // Read only the bytes owned by this file. Sector padding comes from the
    // following disc ranges and must not depend on bytes outside this file.
    const auto read = [&](const char*& why) {
        const auto opening = std::chrono::steady_clock::now();
        bool opened = false;
        FILE* f = g_open_files.take(r.host, opened);
        if (opened) r.open_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - opening).count();
        r.opened = r.opened || opened;
        if (!f) {
            why = "it can't be opened";
            return false;
        }
        const bool sought = rt::seek_file(f, r.offset, SEEK_SET);
        const size_t got = sought ? rt::read_file_to_guest(f, r.data.data(), data_size) : 0;
        const bool complete = got == data_size && std::ferror(f) == 0;
        why = sought ? "a short read" : "it can't be seeked";
        g_open_files.give_back(r.host, f, !complete);  // (a failed read's file opened afresh for a retry: a network folder that dropped it)
        if (!complete) return false;
        read_tail();
        return true;
    };
    const char* why = "";
    bool ok = read(why);
    const auto reconnect = [&] {
        while (!ok && files_folder_missing()) {
            wait_for_files_folder();
            ok = read(why);
        }
    };
    reconnect();
    if (!ok && file_missing(r.host)) {
        // Development, with part of a disc: PUNCHOUT_DEV_MISSING_FILES=<list> reads a missing file
        // as zeros and adds its name to the list (once), to find what a scene needs.
        if (const char* list = std::getenv("PUNCHOUT_DEV_MISSING_FILES")) {
            static std::mutex said_lock;  // (the drive's workers read at once)
            const std::lock_guard hold_said(said_lock);
            static std::set<std::string> said;
            if (!said.contains(e.path))
                if (FILE* out = std::fopen(list, "a")) {
                    const bool written = std::fprintf(out, "%s\n", e.path.c_str()) >= 0;
                    const bool closed = std::fclose(out) == 0;
                    if (written && closed) said.insert(e.path);
                }
            std::fill(r.data.begin(), r.data.end(), uint8_t{0});
            return timed();
        }
        r.result = Read::Result::missing;
        return timed();
    }
    // A file shorter than the disc's file table says (a copy or extraction cut short, a file
    // replaced): no retry will help. It was waited on for 6 seconds, then blamed on the drive.
    if (std::error_code size_ec; !ok) {
        const uintmax_t have = std::filesystem::file_size(r.host, size_ec);
        if (!size_ec && have < e.size) {
            r.result = Read::Result::incomplete;
            r.have = have;
            return timed();
        }
    }
    // A read that fails from a file that is there is tried again for a few seconds: a folder on a
    // network or USB drive can stop answering for a moment (a drive spinning up, a network hiccup).
    // The game waits, as the console's drive retries a bad sector; only then does it stop, saying
    // why (as Mario Kart: Double Dash's drive does).
    for (unsigned attempt = 0; !ok && attempt < 6; ++attempt) {
        rt::log("DVD read of %u bytes at %u from %s failed (%s): trying again", r.length, r.offset, qilin::utf8_path(r.host).c_str(), why);
        std::this_thread::sleep_for(std::chrono::milliseconds(100u << attempt));  // 0.1 s, then twice as long: 6.3 s in all
        ok = read(why);
        reconnect();
    }
    if (!ok) r.result = Read::Result::failed, r.why = why;
    timed();
}

struct ReadStats {
    std::atomic<uint64_t> count{0}, bytes{0}, total_ns{0}, worst_ns{0}, drive_ns{0}, waited{0}, queue_ns{0}, deliver_ns{0}, open_ns{0}, ahead{0};
};
ReadStats g_read_stats;

// The guest's part, once the drive is done: the bytes into guest memory (through a copy, which
// the texture cache's page watch sees as the guest's own stores), or the stop the read calls for.
int32_t deliver(Cpu& c, const Read& r) {
    switch (r.result) {
    case Read::Result::ok: break;
    case Read::Result::missing:
        rt::fatal(&c, "the game reads %s, which isn't there: extract the whole disc (files/ next to sys/)",
                  qilin::utf8_path(r.host).c_str());
    case Read::Result::incomplete:
        rt::fatal(&c, "%s is %llu bytes, but the disc's file table says %u: the file is incomplete or was replaced; "
                      "extract the whole disc again", qilin::utf8_path(r.host).c_str(), static_cast<unsigned long long>(r.have), r.e->size);
    case Read::Result::failed:
        rt::fatal(&c, "DVD read from %s: %s (the folder was removed, or the drive it is on stopped answering)",
                  qilin::utf8_path(r.host).c_str(), r.why);
    }
    // For the five-second report (disc_stats): from the ask to the bytes going in, the drive's queue
    // and the wait for a safe point included, as the game sees it.
    {
        const auto ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - r.asked).count());
        g_read_stats.count.fetch_add(1, std::memory_order_relaxed);
        g_read_stats.bytes.fetch_add(r.length, std::memory_order_relaxed);
        g_read_stats.total_ns.fetch_add(ns, std::memory_order_relaxed);
        g_read_stats.drive_ns.fetch_add(static_cast<uint64_t>(r.ms * 1e6), std::memory_order_relaxed);
        g_read_stats.open_ns.fetch_add(static_cast<uint64_t>(r.open_ms * 1e6), std::memory_order_relaxed);
        const auto span_ns = [](std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to) {
            return to > from ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count()) : uint64_t{0};
        };
        if (r.started != std::chrono::steady_clock::time_point{}) {
            g_read_stats.queue_ns.fetch_add(span_ns(r.asked, r.started), std::memory_order_relaxed);
            g_read_stats.deliver_ns.fetch_add(span_ns(r.finished, std::chrono::steady_clock::now()), std::memory_order_relaxed);
        }
        if (!r.async) g_read_stats.waited.fetch_add(1, std::memory_order_relaxed);
        if (ns > g_read_stats.worst_ns.load(std::memory_order_relaxed)) g_read_stats.worst_ns.store(ns, std::memory_order_relaxed);  // (one thread delivers)
    }
    // A slow read is said (the first 20), with where its time went and whether the game waited for
    // it; every read with PUNCHOUT_DVD_TRACE=1.
    static unsigned slow_said = 0;
    static const bool trace = env_on("PUNCHOUT_DVD_TRACE", false);
    if (trace || (r.ms >= 100.0 && slow_said < 20)) {
        if (!trace) ++slow_said;
        const auto ms_between = [](std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to) {
            return to > from ? std::chrono::duration<double, std::milli>(to - from).count() : 0.0;
        };
        rt::log("dvd: %u bytes at %u of %s (priority %u, %s): %.1f ms waiting for other reads, %.1f ms opening the file%s, %.1f ms reading",
                r.length, r.offset, r.e->path.c_str(), r.prio,
                !g_drive_threaded ? "the game waited" : r.async ? "the game ran on meanwhile" : "its thread waited, the others ran on",
                r.started != std::chrono::steady_clock::time_point{} ? ms_between(r.asked, r.started) : 0.0, r.open_ms,
                r.opened ? "" : " (kept open)", r.ms - r.open_ms);
    }
    if (r.length) std::memcpy(rt::guest_ptr(r.addr), r.data.data(), r.length);
    return static_cast<int32_t>(r.length);
}

// A read made and delivered on the caller's thread, start to end (the tests' way in).
[[maybe_unused]] int32_t read_file(Cpu& c, uint32_t start, uint32_t addr, uint32_t length, uint32_t offset) {
    const std::shared_ptr<Read> r = plan_read(c, start, addr, length, offset);
    perform(*r);
    return deliver(c, *r);
}

constexpr uint32_t kCanceled = 10;  // DVD_STATE_CANCELED

struct PendingRead {
    uint64_t id;
    uint32_t callback;
};
std::map<uint32_t, PendingRead> g_pending_reads;  // DVDFileInfo address -> completion still due
uint64_t g_next_read_id = 0;

void finish(uint32_t block, int32_t result) {
    rt::poke32(block + 0x20, result < 0 ? 0 : static_cast<uint32_t>(result));
    rt::poke32(block + 0x0C, result < 0 ? 0xFFFFFFFFu : 0);  // DVD_STATE_END, or FATAL_ERROR
}

// An asynchronous read the drive has done, on the guest's thread with interrupts off: unless it
// was cancelled (DVDClose, DVDFastOpen of its block) its bytes go in and its callback is told.
void complete(Cpu& c, const Read& r) {
    // A cancelled read's block may already hold another command.
    const auto it = g_pending_reads.find(r.block);
    if (it == g_pending_reads.end() || it->second.id != r.id) return;
    const uint32_t callback = it->second.callback;
    g_pending_reads.erase(it);
    const int32_t n = deliver(c, r);
    finish(r.block, n);
    if (callback) guest_callback(c, callback, static_cast<uint32_t>(n), r.block);
}

// ---- a wipe's file is never there in the frame that asks for it.
// Rematch, on the screen after a lost fight, blacks out everything under the HUD (the game's
// BlackOutScreen: its 2D view clears the picture) and asks for the round's wipe, whose first event,
// FadeFromBlack, ends that. One frame later the menu's background goes, and as it does it sets the
// same clear once more. The disc's drive needs several frames for a wipe, so the event comes last.
// Read inside the call (every version until 0.26.5, and still PUNCHOUT_REPLAY and
// PUNCHOUT_DVD_THREAD=0) the wipe was there at once, its event came first, and nothing ended the
// background's clear: the whole fight stayed black under the HUD (PunchOutWii #3). With the drive's
// thread a wipe's seven or so reads, each asked for when the one before is in, take a frame each,
// which was enough, but only by the threads' timing. So a wipe's first file, its .dict, is answered
// once the game has shown three more frames, or after half a second without them (a load that shows
// none). Its .data is asked for only then and isn't held: with every read held, each wipe came a
// third of a second later, and up to half a second a read later where no frames are shown.
// All of this is on the guest's thread.
constexpr uint32_t kWipeFrames = 3, kWipeRetraces = 30;

bool is_wipe(const Entry& e) {
    static constexpr std::string_view folder = "art/nis/transitions/", first = ".dict";
    return e.path.size() > folder.size() + first.size() && same_name(e.path.substr(0, folder.size()), folder) &&
           same_name(e.path.substr(e.path.size() - first.size()), first);
}

bool wipe_read_due(uint32_t frames, uint32_t retraces) { return frames >= kWipeFrames || retraces >= kWipeRetraces; }

std::vector<std::shared_ptr<Read>> g_wipe_reads;  // read, not yet answered

// The interrupt that says an asynchronous read is done: now, or a wipe's when it is due.
void answer(const std::shared_ptr<Read>& r) {
    if (r->wipe && !wipe_read_due(frame_count() - r->asked_frames, gx::g_retraces_seen.load(std::memory_order_relaxed) - r->asked_retraces))
        g_wipe_reads.push_back(r);
    else
        post_interrupt([r](Cpu& c) { complete(c, *r); });
}

void answer_wipes() {
    if (g_wipe_reads.empty()) return;
    std::vector<std::shared_ptr<Read>> reads;
    reads.swap(g_wipe_reads);
    for (const auto& r : reads) answer(r);
}

// Threads in DVDReadPrio waiting for the drive's thread (a key of our own, as vi.cpp's).
constexpr uint32_t kDriveQueue = 0x00000200u;

// ---- the drive: reads answered in the order the console's drive takes them.
// One thread read them one after another, so in a scene's load (the game asks for tens of reads at
// once) each waited for every read before it: 227 reads averaged 33 ms from the ask to the bytes in
// against 5 ms of the drive's own, and a run of this wave measured 30 of 35 ms spent behind earlier
// reads. Now PUNCHOUT_DVD_WORKERS threads (3; 1 for the one thread) each take the next read not
// yet taken; a read that is done waits for those asked before it, so the answers still come in
// the order asked (the callbacks, a DVDReadPrio's wake), only sooner.
// That order is the SDK's drive queue's: a list for each of the four priorities (0 the highest),
// and when the drive is done with a command it takes the oldest of the highest priority waiting;
// the command it is running is never stopped for a better one. Here the first of the queue is the
// one the drive is running (the oldest not yet answered), and a read asked for goes behind it and
// every read waiting of its priority or a higher one (drive_order_place). It went behind all of
// them, so a stream's block asked for at priority 1 waited for every load of priority 2 or 3 asked
// before it, where on the console it waits only for the one being read.
// PUNCHOUT_DVD_PRIORITY=0: in the order asked, as before (for comparing).
// Never destroyed: the threads are detached and may still be waiting on them at exit (gpu.cpp).
std::mutex& g_drive_lock = *new std::mutex;
std::condition_variable& g_drive_cv = *new std::condition_variable;
// Asked and not yet answered, in the order asked: each taken by a worker (taken) and then read (read).
struct Queued {
    std::shared_ptr<Read> read;
    bool taken = false, done = false;
};
std::deque<Queued>& g_drive_queue = *new std::deque<Queued>;
std::vector<std::shared_ptr<Read>>& g_drive_done = *new std::vector<std::shared_ptr<Read>>;  // answered, not yet posted
std::atomic<bool> g_drive_has_done{false};
const bool g_drive_by_priority = env_on("PUNCHOUT_DVD_PRIORITY", true);

// Where a read of priority `prio` goes in the queue (the reads asked and not yet answered, the
// first the one the drive is running): after the first, and after every one of `prio` or better.
template <typename Queue, typename Prio>
size_t drive_order_place(const Queue& queue, uint32_t prio, Prio prio_of) {
    size_t at = queue.empty() ? 0 : 1;
    while (at < queue.size() && prio_of(queue[at]) <= prio) ++at;
    return at;
}

const unsigned g_drive_workers = [] {
    return std::clamp(rt::env_integer<unsigned>("PUNCHOUT_DVD_WORKERS").value_or(3u), 1u, 8u);
}();

void drive_loop() {
    set_this_thread_priority(Priority::high);  // it mostly waits for the disk; its answer is what a loading screen waits on
    for (;;) {
        std::shared_ptr<Read> r;
        {
            std::unique_lock l(g_drive_lock);
            Queued* next = nullptr;
            const auto found = [&] {
                for (Queued& q : g_drive_queue)
                    if (!q.taken) return (next = &q) != nullptr;
                return false;
            };
            // Idle: the files kept open are closed once it has been so for a while.
            while (!found()) {
                if (g_open_files.size() == 0) {
                    g_drive_cv.wait(l, found);
                } else if (!g_drive_cv.wait_for(l, OpenFiles::kIdle, found)) {
                    l.unlock();
                    g_open_files.close_idle();
                    l.lock();
                }
            }
            next->taken = true;
            r = next->read;
        }
        perform(*r, true);
        bool answered = false;
        {
            std::lock_guard l(g_drive_lock);
            for (Queued& q : g_drive_queue)
                if (q.read == r) q.done = true;
            // (PUNCHOUT_DVD_KEEP_OPEN=0: the files closed whenever nothing more is waiting, as before.)
            if (!g_open_files.keep && std::none_of(g_drive_queue.begin(), g_drive_queue.end(), [](const Queued& q) { return !q.taken; }))
                g_open_files.close_all();
            while (!g_drive_queue.empty() && g_drive_queue.front().done) {
                g_drive_done.push_back(std::move(g_drive_queue.front().read));
                g_drive_queue.pop_front();
                answered = true;
            }
            if (answered) g_drive_has_done.store(true, std::memory_order_release);
        }
        g_drive_cv.notify_all();  // (read_now without the thread model waits for the queue to empty)
        if (answered) wake_idle();  // every guest thread may be waiting for it
    }
}

void queue_read(const std::shared_ptr<Read>& r) {
    static const bool started = [] {
        g_drive_started.store(true, std::memory_order_relaxed);
        rt::needed_thread("the disc's reading thread", drive_loop).detach();
        for (unsigned i = 1; i < g_drive_workers && rt::start_helper(drive_loop); ++i) {}  // (fewer do as well)
        // Each safe point: the reads the drive finished, as interrupts.
        add_timer_source(
            [] {
                if (!g_drive_has_done.load(std::memory_order_acquire)) return;
                std::vector<std::shared_ptr<Read>> done;
                {
                    std::lock_guard l(g_drive_lock);
                    done.swap(g_drive_done);
                    g_drive_has_done.store(false, std::memory_order_relaxed);
                }
                for (auto& d : done) {
                    if (d->async) {
                        answer(d);
                        continue;
                    }
                    post_interrupt([d](Cpu& cc) {
                        d->answered = true;  // DVDReadPrio's thread delivers it
                        wake_all(cc, kDriveQueue);
                    });
                }
            },
            [] { return UINT64_MAX; });
        return true;
    }();
    (void)started;
    {
        std::lock_guard l(g_drive_lock);
        Queued q;
        q.read = r;
        const size_t at = drive_order_place(g_drive_queue, r->prio, [](const Queued& w) { return w.read->prio; });
        if (at < g_drive_queue.size()) g_read_stats.ahead.fetch_add(1, std::memory_order_relaxed);  // (with PUNCHOUT_DVD_PRIORITY=0: it would have)
        g_drive_queue.insert(g_drive_queue.begin() + static_cast<std::ptrdiff_t>(g_drive_by_priority ? at : g_drive_queue.size()), std::move(q));
    }
    g_drive_cv.notify_all();
}

// A read the caller waits for, after those asked before it, as the drive would take it. As the
// SDK's DVDReadPrio (an asynchronous read, then OSSleepThread until its callback), only the
// calling thread waits: the others run meanwhile (the sound engine's bank streaming reads this
// way, and with every thread held the sound skipped ahead after each slow read).
int32_t read_now(Cpu& c, const std::shared_ptr<Read>& r) {
    if (!g_drive_threaded) {
        perform(*r);
    } else if (!guest_threads_running()) {
        // No thread model yet (nothing else to run; the tests): after the reads asked before it,
        // read here. Only this thread queues reads, so the drive stays idle meanwhile.
        {
            std::unique_lock l(g_drive_lock);
            g_drive_cv.wait(l, [] { return g_drive_queue.empty(); });
        }
        perform(*r);
    } else {
        queue_read(r);
        while (!r->answered) wait_on(c, kDriveQueue);
    }
    return deliver(c, *r);
}

// ---- the API
void DVDInit(Cpu&) {
    load_fst();
    static const bool started = [] {
        add_timer_source(answer_wipes, [] { return UINT64_MAX; });
        return true;
    }();
    (void)started;
}

void DVDConvertPathToEntrynum(Cpu& c) {
    load_fst();
    // The path read no further than guest memory goes (it was read to its zero wherever that was:
    // past the end of memory for a bad pointer). A path that doesn't end there is no file (-1).
    std::string path;
    for (uint32_t a = c.r[3];; ++a) {
        const uint32_t phys = a & 0x1FFFFFFFu;
        if (a < 0x80000000u || !(phys < 0x01800000u || (phys >= 0x10000000u && phys < 0x14000000u)) || path.size() > 4096) {
            rt::log("dvd: DVDConvertPathToEntrynum(%08X): the path isn't in guest memory", c.r[3]);
            c.r[3] = 0xFFFFFFFFu;
            return;
        }
        const char ch = static_cast<char>(*rt::guest_ptr(0x80000000u | phys));
        if (!ch) break;
        path += ch;
    }
    c.r[3] = static_cast<uint32_t>(path_to_entry(path));
}

// The last file opened and when (steady clock, ns), for the watchdog's line about a game that stands
// still (dvd_last_open, any thread).
std::atomic<int32_t> g_last_opened{-1};
std::atomic<int64_t> g_last_opened_ns{0};
int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void DVDFastOpen(Cpu& c) {  // (entrynum, fileInfo) -> TRUE, or FALSE for a directory or a bad number
    load_fst();
    const uint32_t n = c.r[3], fi = c.r[4];
    if (n == 0 || n >= g_fst.size() || g_fst[n].dir) {
        c.r[3] = 0;
        return;
    }
    g_last_opened_ns.store(steady_ns(), std::memory_order_relaxed);
    g_last_opened.store(static_cast<int32_t>(n), std::memory_order_release);
    g_pending_reads.erase(fi);
    rt::poke32(fi + 0x20, 0);
    rt::poke32(fi + 0x30, g_fst[n].start);
    rt::poke32(fi + 0x34, g_fst[n].size);
    rt::poke32(fi + 0x38, 0);
    rt::poke32(fi + 0x0C, 0);  // DVD_STATE_END
    c.r[3] = 1;
}

// (fileInfo) -> TRUE. The SDK's (801E27E0) is DVDCancel of the file's block (801E7068), which for a
// read still waiting for its interrupt stops the drive and sleeps until the read has been told
// DVD_RESULT_CANCELED (-3) and the block set canceled: here that is done at once, interrupts off,
// and the read's interrupt then does nothing.
void DVDClose(Cpu& c) {
    const uint32_t block = c.r[3];
    if (rt::peek32(block + 0x0C) == 1) {
        rt::poke32(block + 0x0C, kCanceled);
        const auto read = g_pending_reads.extract(block);
        if (read && read.mapped().callback) {
            const bool enabled = interrupts_enabled();
            set_interrupts_enabled(false);
            guest_callback(c, read.mapped().callback, 0xFFFFFFFDu, block);
            set_interrupts_enabled(enabled);
        }
    }
    c.r[3] = 1;
}

void DVDReadPrio(Cpu& c) {  // (fileInfo, addr, length, offset, prio) -> bytes read
    const uint32_t fi = c.r[3];
    g_pending_reads.erase(fi);
    const std::shared_ptr<Read> r = plan_read(c, rt::peek32(fi + 0x30), c.r[4], c.r[5], c.r[6]);
    r->prio = std::min(c.r[7], 3u);
    const int32_t n = read_now(c, r);
    finish(fi, n);
    c.r[3] = static_cast<uint32_t>(n);
}

void DVDReadAsyncPrio(Cpu& c) {  // (fileInfo, addr, length, offset, callback, prio) -> TRUE
    const uint32_t fi = c.r[3], callback = c.r[7];
    const std::shared_ptr<Read> r = plan_read(c, rt::peek32(fi + 0x30), c.r[4], c.r[5], c.r[6]);
    rt::poke32(fi + 0x20, 0);
    rt::poke32(fi + 0x38, callback);
    rt::poke32(fi + 0x0C, 1);  // busy until the "interrupt" says it's done
    r->block = fi;
    r->id = ++g_next_read_id;
    r->async = true;
    r->prio = std::min(c.r[8], 3u);
    r->wipe = is_wipe(*r->e);
    r->asked_frames = frame_count();
    r->asked_retraces = gx::g_retraces_seen.load(std::memory_order_relaxed);
    g_pending_reads[fi] = {r->id, callback};
    if (g_drive_threaded) {
        queue_read(r);  // its interrupt when the drive has read it
    } else {
        perform(*r);
        answer(r);
    }
    c.r[3] = 1;
}

void DVDGetCommandBlockStatus(Cpu& c) {
    deliver_interrupts(c);  // a polling loop: let a pending completion arrive
    const uint32_t s = rt::peek32(c.r[3] + 0x0C);
    c.r[3] = s == 3 ? 1 : s;  // DVD_STATE_COVER_CLOSED reads as busy
}

void DVDGetDriveStatus(Cpu& c) {
    deliver_interrupts(c);
    c.r[3] = g_pending_reads.empty() ? 0u : 1u;
}

void DVDSetAutoInvalidation(Cpu& c) {
    const bool was = g_auto_invalidation;
    g_auto_invalidation = c.r[3] != 0;
    c.r[3] = was;
}

const build::Native kNatives[] = {
    {"DVDInit", DVDInit},
    {"DVDConvertPathToEntrynum", DVDConvertPathToEntrynum},
    {"DVDFastOpen", DVDFastOpen},
    {"DVDClose", DVDClose},
    {"DVDReadPrio", DVDReadPrio},
    {"DVDReadAsyncPrio", DVDReadAsyncPrio},
    {"DVDGetCommandBlockStatus", DVDGetCommandBlockStatus},
    {"DVDGetDriveStatus", DVDGetDriveStatus},
    {"DVDSetAutoInvalidation", DVDSetAutoInvalidation},
};

}  // namespace

bool disc_folder_away() { return disc_waiters.load(std::memory_order_relaxed) != 0; }

DiskStats take_disc_stats() {
    const auto take = [](std::atomic<uint64_t>& v) { return v.exchange(0, std::memory_order_relaxed); };
    DiskStats d;
    d.count = take(g_read_stats.count), d.bytes = take(g_read_stats.bytes), d.total_ns = take(g_read_stats.total_ns);
    d.worst_ns = take(g_read_stats.worst_ns), d.drive_ns = take(g_read_stats.drive_ns), d.waited = take(g_read_stats.waited);
    d.queue_ns = take(g_read_stats.queue_ns), d.deliver_ns = take(g_read_stats.deliver_ns);
    d.open_ns = take(g_read_stats.open_ns), d.ahead = take(g_read_stats.ahead);
    g_open_files.take_counts(d.opens, d.reopens);
    return d;
}

std::string dvd_last_open() {
    const int32_t n = g_last_opened.load(std::memory_order_acquire);
    if (n < 0) return "the game has opened no file on the disc yet";
    char text[512];
    std::snprintf(text, sizeof text, "the last file the game opened: %s, %.1f s ago", g_fst[static_cast<size_t>(n)].path.c_str(),
                  double(steady_ns() - g_last_opened_ns.load(std::memory_order_relaxed)) / 1e9);
    return text;
}

std::span<const rt::Provided> dvd_replacements() {
    static std::vector<rt::Provided> resolved;
    return build::resolve(kNatives, resolved);
}

}  // namespace punchout
