// PNG and tar, the little of each a capture needs (capture.hpp).
#include "qilin/host/capture.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <new>
#include <initializer_list>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

#include "../../tools/player-kit/launcher/profile_redaction.hpp"

namespace qilin::host {

namespace {

constexpr uint64_t kMaxTarMemberSize = (uint64_t{1} << 33) - 1;  // eleven octal digits

bool capture_destination_vacant(const std::filesystem::path& path) {
    std::error_code ec;
    // A dangling symlink still occupies the destination.
    return std::filesystem::symlink_status(path, ec).type() == std::filesystem::file_type::not_found;
}

bool valid_path(const std::filesystem::path& path) {
    return !path.empty() && path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}
uint32_t crc32(const uint8_t* p, size_t n) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s));
}
void chunk(std::vector<uint8_t>& png, const char* type, const std::vector<uint8_t>& data) {
    put32(png, uint32_t(data.size()));
    const size_t from = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    put32(png, crc32(png.data() + from, png.size() - from));
}

std::FILE* open_staged_tar(const std::filesystem::path& file, std::filesystem::path& stage) {
    static std::atomic<uint64_t> next{0};
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 64; ++attempt) {
        stage = file.parent_path() /
                (".qilin-capture-" + std::to_string(tick) + "-" + std::to_string(next.fetch_add(1, std::memory_order_relaxed)) + ".part");
#if defined(_WIN32)
        auto* out = _wfopen(stage.c_str(), L"wbx");
#else
        auto* out = std::fopen(stage.c_str(), "wbx");
        // Not kept across an exec, as qilin::rt::open_file's: a reset (restart.cpp) during a capture
        // left the staging file open, unseen, in the new copy of the game.
        if (out) (void)fcntl(fileno(out), F_SETFD, FD_CLOEXEC);
#endif
        if (out || errno != EEXIST) return out;
    }
    return nullptr;
}

#if defined(_WIN32)
bool publish_capture_windows(const std::filesystem::path& stage, const std::filesystem::path& destination, bool replace) {
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(stage.c_str(), destination.c_str(), flags)) return true;
        const DWORD error = GetLastError();
        if (attempt == 50 ||
            (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return false;
        const DWORD attributes = GetFileAttributesW(destination.c_str());
        const bool can_retry = attributes == INVALID_FILE_ATTRIBUTES
            ? GetLastError() == ERROR_FILE_NOT_FOUND
            : replace && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY));
        if (!can_retry) return false;
        Sleep(10);
    }
}
#endif

#if !defined(_WIN32)
bool sync_descriptor(int fd) {
    int result;
    do {
        result = fsync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}
#endif

void remove_staging_file(const std::filesystem::path& path) {
#if defined(_WIN32)
    for (int attempt = 0;; ++attempt) {
        if (DeleteFileW(path.c_str())) return;
        const DWORD error = GetLastError();
        if (attempt == 50 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return;
        Sleep(10);
    }
#else
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
#endif
}

bool publish_tar(const std::filesystem::path& stage, const std::filesystem::path& destination) {
#if defined(_WIN32)
    return publish_capture_windows(stage, destination, false);
#else
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned dont_replace = 1;
    if (syscall(SYS_renameat2, AT_FDCWD, stage.c_str(), AT_FDCWD, destination.c_str(), dont_replace) == 0)
        return true;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return false;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    if (renamex_np(stage.c_str(), destination.c_str(), RENAME_EXCL) == 0) return true;
    if (errno != EINVAL && errno != EOPNOTSUPP && errno != ENOTSUP) return false;
#endif
    // Older systems can publish a new name with a hard link. The caller
    // removes the staging name after publication.
    return link(stage.c_str(), destination.c_str()) == 0;
#endif
}
#if !defined(_WIN32)
void sync_capture_parent(const std::filesystem::path& published) {
    // Persist the directory entry after handing off the staged file.
    // Some filesystems cannot sync directories. Publication still succeeded.
    const int dir = open(published.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        (void)sync_descriptor(dir);
        ::close(dir);
    }
}
#endif

bool sync_capture(std::FILE* file) {
    if (std::fflush(file) != 0) return false;
#if defined(_WIN32)
    return _commit(_fileno(file)) == 0;
#else
    const int fd = fileno(file);
#if defined(__APPLE__) && defined(F_FULLFSYNC)
    int result;
    do {
        result = fcntl(fd, F_FULLFSYNC);
    } while (result == -1 && errno == EINTR);
    if (result == 0) return true;
#endif
    return sync_descriptor(fd);
#endif
}
}  // namespace

std::string capture_archive_name() {
    static std::atomic<uint64_t> serial{0};
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = localtime_s(&local, &now) == 0;
    const auto process = GetCurrentProcessId();
#else
    const bool converted = localtime_r(&now, &local) != nullptr;
    const auto process = getpid();
#endif
    char date[32]{};
    const char* stamp = converted && std::strftime(date, sizeof date, "%Y%m%d-%H%M%S", &local) ? date : "unknown";
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::string("capture-") + stamp + "-" + std::to_string(process) + "-" +
           std::to_string(tick) + "-" + std::to_string(serial.fetch_add(1, std::memory_order_relaxed));
}

namespace {
// The fixed codes, each reversed once here (a Huffman code goes in from its top bit), with its length.
struct Code {
    uint16_t bits;
    uint8_t length;
};
constexpr Code reversed(uint32_t code, unsigned n) {
    uint32_t r = 0;
    for (unsigned i = 0; i < n; ++i) r |= ((code >> i) & 1u) << (n - 1 - i);
    return {uint16_t(r), uint8_t(n)};
}
constexpr std::array<Code, 288> kLiterals = [] {
    std::array<Code, 288> t{};
    for (unsigned v = 0; v < 288; ++v)
        t[v] = v < 144 ? reversed(0x30 + v, 8) : v < 256 ? reversed(0x190 + v - 144, 9) : v < 280 ? reversed(v - 256, 7) : reversed(0xC0 + v - 280, 8);
    return t;
}();
constexpr std::array<Code, 30> kDistances = [] {
    std::array<Code, 30> t{};
    for (unsigned d = 0; d < 30; ++d) t[d] = reversed(d, 5);
    return t;
}();

// Deflate (RFC 1951) with its fixed codes, over LZ77 matches found through a hash of each three
// bytes: no tables to send, and a capture's frames (flat menus, sky, letterboxing) shrink to a
// fraction. Fed in pieces, it keeps the last 32 KB (the farthest a match may reach back) and what
// is still to be coded.
class Deflate {
public:
    explicit Deflate(std::vector<uint8_t>& out) : out_(out), head_(kHashSize, -1), prev_(kWindow, -1) {
        put(1, 1), put(1, 2);  // the one block, final; fixed codes
    }
    void feed(const uint8_t* p, size_t n) {
        data_.insert(data_.end(), p, p + n);
        code(false);
        // What a match can't reach any more goes (once there's a fair amount of it).
        if (at_ - base_ > 4 * kWindow) {
            const size_t drop = at_ - base_ - kWindow;
            data_.erase(data_.begin(), data_.begin() + std::ptrdiff_t(drop));
            base_ += drop;
        }
    }
    void finish() {
        code(true);
        literal(256);  // the block's end
        if (count_) out_.push_back(uint8_t(bits_));
        bits_ = 0, count_ = 0;
    }

private:
    static constexpr size_t kWindow = 32768, kHashSize = 1 << 15, kLongest = 258, kChain = 16, kGoodEnough = 64;
    void put(uint32_t value, unsigned n) {
        bits_ |= uint64_t{value} << count_;
        for (count_ += n; count_ >= 8; count_ -= 8) out_.push_back(uint8_t(bits_)), bits_ >>= 8;
    }
    void literal(unsigned v) { put(kLiterals[v].bits, kLiterals[v].length); }
    void match(unsigned length, unsigned distance) {
        static constexpr uint16_t kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                     31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr uint16_t kDistanceBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                                       193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr uint8_t kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        unsigned l = 28;
        while (kLengthBase[l] > length) --l;
        literal(257 + l);
        put(length - kLengthBase[l], kLengthExtra[l]);
        unsigned d = 29;
        while (kDistanceBase[d] > distance) --d;
        put(kDistances[d].bits, 5);
        put(distance - kDistanceBase[d], kDistanceExtra[d]);
    }
    size_t hash(size_t at) const {
        const uint8_t* p = &data_[at - base_];
        return ((size_t{p[0]} << 10) ^ (size_t{p[1]} << 5) ^ p[2]) & (kHashSize - 1);
    }
    void insert(size_t at, size_t end) {
        if (at + 3 > end) return;
        const size_t h = hash(at);
        prev_[at & (kWindow - 1)] = head_[h];
        head_[h] = static_cast<int64_t>(at);
    }
    // Codes what has the longest match's worth after it (all of it at the end).
    void code(bool last) {
        const size_t end = base_ + data_.size();
        while (at_ < end && (last || end - at_ >= kLongest)) {
            const size_t limit = std::min(end - at_, kLongest);
            const uint8_t* p = &data_[at_ - base_];
            size_t best = 0, distance = 0;
            if (limit >= 3) {
                int64_t candidate = head_[hash(at_)];
                for (size_t chain = 0; candidate >= 0 && at_ - size_t(candidate) <= kWindow && chain < kChain; ++chain) {
                    const uint8_t* q = &data_[size_t(candidate) - base_];
                    size_t n = 0;
                    while (n < limit && q[n] == p[n]) ++n;
                    if (n > best) {
                        best = n, distance = at_ - size_t(candidate);
                        if (n >= std::min(limit, kGoodEnough)) break;
                    }
                    candidate = prev_[size_t(candidate) & (kWindow - 1)];
                }
            }
            if (best >= 3) {
                match(unsigned(best), unsigned(distance));
                for (size_t i = 0; i < best; ++i) insert(at_ + i, end);
                at_ += best;
            } else {
                literal(*p);
                insert(at_, end);
                ++at_;
            }
        }
    }

    std::vector<uint8_t>& out_;
    uint64_t bits_ = 0;
    unsigned count_ = 0;
    std::vector<uint8_t> data_;  // the input from base_ on
    size_t base_ = 0, at_ = 0;   // (positions in the whole input)
    std::vector<int64_t> head_, prev_;
};

uint8_t paeth(uint8_t a, uint8_t b, uint8_t c) {
    const int p = int(a) + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}
}  // namespace

std::vector<uint8_t> png_rgb(std::span<const uint8_t> rgba, uint32_t width, uint32_t height) try {
    if (width == 0 || height == 0 || width > 16384 || height > 16384 || size_t{width} * height * 4 != rgba.size()) return {};
    std::vector<uint8_t> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};  // "\x89PNG", CR LF, ^Z, LF
    std::vector<uint8_t> header;
    put32(header, width), put32(header, height);
    header.insert(header.end(), {8, 2, 0, 0, 0});  // 8 bits a channel, RGB, deflate, the one filter set, not interlaced
    chunk(png, "IHDR", header);
    // Each line filtered as PNG encoders do (the filter of the five whose bytes, taken as signed,
    // sum smallest), then deflated, one line at a time. Stored uncompressed, a capture's frames were
    // 2.7 MB each at 1280x720, and an archive of a few too large for most bug trackers to take.
    const size_t line = size_t{width} * 3, stride = line + 1;
    png.reserve(png.size() + stride * height / 4 + 64);
    put32(png, 0);  // IDAT's length, filled in below
    const size_t idat = png.size();
    png.insert(png.end(), {'I', 'D', 'A', 'T', 0x78, 0x01});
    Deflate deflate(png);
    std::vector<uint8_t> above(line, 0), here(line), trial(stride), best(stride);
    uint32_t a = 1, b = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* source = rgba.data() + size_t{y} * width * 4;
        for (uint32_t x = 0; x < width; ++x) here[size_t{x} * 3] = source[x * 4], here[size_t{x} * 3 + 1] = source[x * 4 + 1], here[size_t{x} * 3 + 2] = source[x * 4 + 2];
        uint64_t best_cost = ~uint64_t{0};
        for (uint8_t filter = 0; filter < 5; ++filter) {
            trial[0] = filter;
            uint64_t cost = 0;
            for (size_t i = 0; i < line; ++i) {
                const uint8_t left = i >= 3 ? here[i - 3] : 0, up = above[i], corner = i >= 3 ? above[i - 3] : 0;
                const uint8_t predicted = filter == 0 ? 0 : filter == 1 ? left : filter == 2 ? up
                                        : filter == 3 ? uint8_t((unsigned(left) + up) / 2) : paeth(left, up, corner);
                const uint8_t v = uint8_t(here[i] - predicted);
                trial[i + 1] = v;
                cost += v < 128 ? v : 256u - v;
            }
            if (cost < best_cost) best_cost = cost, best.swap(trial);
        }
        for (size_t i = 0; i < stride;) {
            const size_t end = std::min(stride, i + 5552);  // (Adler-32's sums stay in 32 bits)
            for (; i < end; ++i) a += best[i], b += a;
            a %= 65521, b %= 65521;
        }
        deflate.feed(best.data(), stride);
        above.swap(here);
    }
    deflate.finish();
    put32(png, b << 16 | a);
    const size_t length = png.size() - idat - 4;
    if (length > 0x7FFFFFFFu) return {};
    for (int i = 0; i < 4; ++i) png[idat - 4 + size_t(i)] = uint8_t(length >> (24 - 8 * i));
    put32(png, crc32(png.data() + idat, png.size() - idat));
    chunk(png, "IEND", {});
    return png;
} catch (const std::bad_alloc&) {
    return {};
}

static bool write_capture(const std::filesystem::path& file, const std::function<bool(std::FILE*)>& emit, bool replace) {
    if (!valid_path(file) || !emit) return false;
    std::error_code ec;
    auto destination = std::filesystem::absolute(file, ec);
    if (ec) return false;
    if (replace) {
        std::error_code status_error;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(destination, status_error))) {
            destination = std::filesystem::canonical(destination, ec);
            if (ec) return false;
        }
    } else if (!capture_destination_vacant(destination)) {
        return false;
    }
    std::filesystem::path stage;
    std::FILE* out = open_staged_tar(destination, stage);
    if (!out) return false;
    bool ok;
    try {
        ok = emit(out) && !std::ferror(out) && sync_capture(out);
    } catch (...) {
        std::fclose(out);
        remove_staging_file(stage);
        throw;
    }
    ok = std::fclose(out) == 0 && ok;
    if (ok && replace) {
#if defined(_WIN32)
        ok = publish_capture_windows(stage, destination, true);
#else
        std::filesystem::rename(stage, destination, ec);
        ok = !ec;
#endif
    } else if (ok) {
        ok = publish_tar(stage, destination);
    }
    remove_staging_file(stage);
#if !defined(_WIN32)
    if (ok) sync_capture_parent(destination);
#endif
    return ok;
}

bool write_new_capture(const std::filesystem::path& file, const std::function<bool(std::FILE*)>& emit) {
    return write_capture(file, emit, false);
}

bool replace_capture(const std::filesystem::path& file, const std::function<bool(std::FILE*)>& emit) {
    return write_capture(file, emit, true);
}

TarWriter::TarWriter(const std::filesystem::path& file) {
    if (!valid_path(file)) return;
    std::error_code ec;
    file_ = std::filesystem::absolute(file, ec);
    if (ec || !capture_destination_vacant(file_)) return;
    out_ = open_staged_tar(file_, temporary_);
    ok_ = out_ != nullptr;
}

TarWriter::~TarWriter() {
    if (!out_) return;
    std::fclose(out_);
    remove_staging_file(temporary_);
}

bool TarWriter::header(const std::string& name, uint64_t size) {
    constexpr std::size_t name_bytes = 100, prefix_bytes = 155;
    if (name.empty() || name.size() > prefix_bytes + 1 + name_bytes || size > kMaxTarMemberSize) return false;
    for (const unsigned char c : name)
        if (c < 0x20 || c == 0x7f || c == '\\' || c == ':') return false;
    std::string_view components(name);
    for (;;) {
        const auto slash = components.find('/');
        const auto component = components.substr(0, slash);
        if (component.empty() || component == "." || component == "..") return false;
        if (slash == components.npos) break;
        components.remove_prefix(slash + 1);
    }
    char h[512] = {};
    std::string_view member(name);
    if (member.size() > name_bytes) {
        const auto split = member.rfind('/', prefix_bytes);
        if (split == member.npos || member.size() - split - 1 > name_bytes) return false;
        std::memcpy(h + 345, member.data(), split);
        member.remove_prefix(split + 1);
    }
    std::memcpy(h, member.data(), member.size());
    std::snprintf(h + 100, 8, "%07o", 0644u);
    std::snprintf(h + 108, 8, "%07o", 0u);
    std::snprintf(h + 116, 8, "%07o", 0u);
    std::snprintf(h + 124, 12, "%011llo", static_cast<unsigned long long>(size));
    const auto utc = std::time(nullptr);
    const auto stamp = utc > 0 ? std::min(static_cast<uint64_t>(utc), kMaxTarMemberSize) : 0;
    std::snprintf(h + 136, 12, "%011llo", static_cast<unsigned long long>(stamp));
    std::memset(h + 148, 0x20, 8);  // the checksum's own field counts as spaces
    h[156] = 0x30;                  // "0": a file
    std::memcpy(h + 257, "ustar", 6);
    h[263] = h[264] = 0x30;
    unsigned sum = 0;
    for (const char c : h) sum += static_cast<unsigned char>(c);
    std::snprintf(h + 148, 7, "%06o", sum);
    h[155] = 0x20;
    return std::fwrite(h, 1, sizeof h, out_) == sizeof h;
}

bool TarWriter::pad(uint64_t size) {
    static const char zeros[512] = {};
    const size_t bytes = static_cast<size_t>((512 - size % 512) % 512);
    return bytes == 0 || std::fwrite(zeros, 1, bytes, out_) == bytes;
}

void TarWriter::add(const std::string& name, const void* data, size_t size) {
    if (!out_) return;
    ok_ = ok_ && (!size || data) && header(name, size) && (!size || std::fwrite(data, 1, size, out_) == size) && pad(size);
}

void TarWriter::add_text(const std::string& name, std::string text) {
    const qilin::ProfileRedaction privacy;
    privacy.redact(text);
    add(name, text.data(), text.size());
}

bool TarWriter::add_text_file(const std::string& name, const std::filesystem::path& file) {
    const qilin::ProfileRedaction privacy;
    if (!privacy.active()) return add_file(name, file);
    if (!out_ || !ok_ || !valid_path(file)) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return false;
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size < 0) return false;
    constexpr std::streamoff limit = 16 << 20;
    const auto count = std::min(size, limit + static_cast<std::streamoff>(privacy.lookbehind()));
    std::string tail(static_cast<std::size_t>(count), '\0');
    if (!in.seekg(size - count) || !in.read(tail.data(), count)) return false;
    privacy.redact(tail);
    if (tail.size() > static_cast<std::size_t>(limit)) tail.erase(0, tail.size() - static_cast<std::size_t>(limit));
    add(name, tail.data(), tail.size());
    return ok_;
}

bool TarWriter::add_file(const std::string& name, const std::filesystem::path& file) {
    if (!valid_path(file)) return false;
    if (!out_ || !ok_) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return false;
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    const auto length = in.tellg();
    if (length < 0) return false;
    const auto size = static_cast<uint64_t>(length);
    // An optional log that cannot fit in ustar must not invalidate the capture.
    if (size > kMaxTarMemberSize || !in.seekg(0)) return false;
#if defined(_WIN32)
    const auto member_start = _ftelli64(out_);
#else
    const auto member_start = ftello(out_);
#endif
    if (member_start < 0 || !header(name, size)) return ok_ = false;
    char block[65536];
    for (uint64_t remaining = size; remaining;) {
        const size_t bytes = static_cast<size_t>(std::min<uint64_t>(remaining, sizeof block));
        if (!in.read(block, static_cast<std::streamsize>(bytes))) {
            // The optional source changed or became unreadable after its
            // header was written. Discard the whole member, including any
            // blocks already copied. An output error still fails the archive.
            ok_ = std::fflush(out_) == 0;
#if defined(_WIN32)
            ok_ = ok_ && _chsize_s(_fileno(out_), member_start) == 0 &&
                  _fseeki64(out_, member_start, SEEK_SET) == 0;
#else
            ok_ = ok_ && ftruncate(fileno(out_), member_start) == 0 &&
                  fseeko(out_, member_start, SEEK_SET) == 0;
#endif
            return false;
        }
        if (std::fwrite(block, 1, bytes, out_) != bytes) return ok_ = false;
        remaining -= bytes;
    }
    return ok_ = pad(size);
}

bool TarWriter::close() {
    if (!out_) return ok_;
    static const char zeros[1024] = {};
    ok_ = ok_ && std::fwrite(zeros, 1, sizeof zeros, out_) == sizeof zeros;
    ok_ = ok_ && sync_capture(out_);
    ok_ = std::fclose(out_) == 0 && ok_;
    out_ = nullptr;
    ok_ = ok_ && publish_tar(temporary_, file_);
    remove_staging_file(temporary_);
#if !defined(_WIN32)
    if (ok_) sync_capture_parent(file_);
#endif
    return ok_;
}

}  // namespace qilin::host
