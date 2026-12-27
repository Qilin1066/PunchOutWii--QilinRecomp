// A capture's files (capture.hpp): the PNG's structure and checksums read
// back (inflated and unfiltered here), and the tar's headers, by an independent reading of each format.
#include <array>
#include <cstdio>
#include <set>
#include <thread>
#include <cstdlib>
#include <initializer_list>
#include <utility>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "qilin/host/capture.hpp"

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
// CRC-32 bit by bit (the writer uses a table).
uint32_t crc_slow(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}
// Inflate (RFC 1951) as far as these PNGs need: stored blocks and the fixed codes. `at`: where the
// blocks start; `end`: past the last one's bytes.
bool inflate(const std::vector<uint8_t>& z, size_t at, std::vector<uint8_t>& out, size_t& end) {
    size_t bit = at * 8;
    const auto take = [&](unsigned n, uint32_t& v) {
        v = 0;
        for (unsigned i = 0; i < n; ++i, ++bit) {
            if (bit / 8 >= z.size()) return false;
            v |= uint32_t((z[bit / 8] >> (bit % 8)) & 1) << i;
        }
        return true;
    };
    // A fixed code, read from its top bit: the literal or length symbol.
    const auto symbol = [&](uint32_t& s) {
        uint32_t code = 0, b = 0;
        for (unsigned n = 1; n <= 9; ++n) {
            if (!take(1, b)) return false;
            code = code << 1 | b;
            if (n == 7 && code <= 0x17) return s = 256 + code, true;
            if (n == 8 && code >= 0x30 && code <= 0xBF) return s = code - 0x30, true;
            if (n == 8 && code >= 0xC0 && code <= 0xC7) return s = 280 + code - 0xC0, true;
            if (n == 9 && code >= 0x190) return s = 144 + code - 0x190, true;
        }
        return false;
    };
    static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lextra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dextra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (uint32_t last = 0; !last;) {
        uint32_t type = 0;
        if (!take(1, last) || !take(2, type)) return false;
        if (type == 0) {
            bit = (bit + 7) / 8 * 8;
            const size_t p = bit / 8;
            if (p + 4 > z.size()) return false;
            const uint32_t n = z[p] | uint32_t(z[p + 1]) << 8, inv = z[p + 2] | uint32_t(z[p + 3]) << 8;
            if ((n ^ inv) != 0xFFFF || p + 4 + n > z.size()) return false;
            out.insert(out.end(), z.begin() + std::ptrdiff_t(p + 4), z.begin() + std::ptrdiff_t(p + 4 + n));
            bit = (p + 4 + n) * 8;
        } else if (type == 1) {
            for (;;) {
                uint32_t s = 0, extra = 0, d = 0;
                if (!symbol(s)) return false;
                if (s < 256) {
                    out.push_back(uint8_t(s));
                    continue;
                }
                if (s == 256) break;
                if (s > 285 || !take(lextra[s - 257], extra)) return false;
                const size_t length = lbase[s - 257] + extra;
                uint32_t dcode = 0;
                for (int i = 0; i < 5; ++i) {
                    uint32_t b1 = 0;
                    if (!take(1, b1)) return false;
                    dcode = dcode << 1 | b1;
                }
                if (dcode > 29 || !take(dextra[dcode], d)) return false;
                const size_t distance = dbase[dcode] + d;
                if (distance > out.size()) return false;
                for (size_t i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
            }
        } else {
            return false;
        }
    }
    end = (bit + 7) / 8;
    return true;
}
// PNG's five filters undone (3 bytes a pixel): the lines' RGB, or nothing if a line is malformed.
std::vector<uint8_t> unfilter(const std::vector<uint8_t>& raw, uint32_t w, uint32_t h) {
    const size_t line = size_t{w} * 3;
    if (raw.size() != (line + 1) * h) return {};
    std::vector<uint8_t> out(line * h);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t filter = raw[y * (line + 1)];
        if (filter > 4) return {};
        for (size_t i = 0; i < line; ++i) {
            const int left = i >= 3 ? out[y * line + i - 3] : 0, up = y ? out[(y - 1) * line + i] : 0,
                      corner = i >= 3 && y ? out[(y - 1) * line + i - 3] : 0;
            const int p = left + up - corner, pa = std::abs(p - left), pb = std::abs(p - up), pc = std::abs(p - corner);
            const int predicted = filter == 0 ? 0 : filter == 1 ? left : filter == 2 ? up : filter == 3 ? (left + up) / 2
                                : pa <= pb && pa <= pc ? left : pb <= pc ? up : corner;
            out[y * line + i] = uint8_t(raw[y * (line + 1) + 1 + i] + predicted);
        }
    }
    return out;
}
}  // namespace

int main() {
    using namespace qilin::host;
    // 300x250: 225,250 bytes of lines, more than deflate's 32 KB window.
    const uint32_t w = 300, h = 250;
    std::vector<uint8_t> rgba(size_t{w} * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t* p = &rgba[(size_t{y} * w + x) * 4];
            p[0] = uint8_t(x), p[1] = uint8_t(y), p[2] = uint8_t(x ^ y), p[3] = 7;
        }
    const std::vector<uint8_t> png = png_rgb(rgba, w, h);
    const uint8_t signature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    check(png_rgb({}, w, h).empty() && png_rgb(rgba, 0, h).empty() && png_rgb(rgba, UINT32_MAX, h).empty(),
          "invalid dimensions or missing pixels cannot create a PNG");
    check(png_rgb(std::span(rgba).first(rgba.size() - 1), w, h).empty() && png_rgb(rgba, 1, 1).empty(),
          "source pixels must match the dimensions");
    check(png.size() > 8 && std::memcmp(png.data(), signature, 8) == 0, "the PNG signature");
    // Walk the chunks: lengths, CRCs, and the image data inflated by hand (stored blocks).
    std::vector<uint8_t> z;
    bool chunks_ok = true, saw_end = false;
    uint32_t pw = 0, ph = 0;
    for (size_t at = 8; at + 12 <= png.size();) {
        const uint32_t len = be32(&png[at]);
        if (at + 12 + len > png.size()) {
            chunks_ok = false;
            break;
        }
        chunks_ok = chunks_ok && crc_slow(&png[at + 4], len + 4) == be32(&png[at + 8 + len]);
        const std::string type(reinterpret_cast<const char*>(&png[at + 4]), 4);
        if (type == "IHDR") {
            pw = be32(&png[at + 8]), ph = be32(&png[at + 12]);
            chunks_ok = chunks_ok && len == 13 && png[at + 16] == 8 && png[at + 17] == 2;
        }
        if (type == "IDAT") z.insert(z.end(), png.begin() + std::ptrdiff_t(at + 8), png.begin() + std::ptrdiff_t(at + 8 + len));
        if (type == "IEND") saw_end = at + 12 == png.size();
        at += 12 + len;
    }
    check(chunks_ok && saw_end && pw == w && ph == h, "chunks: IHDR, IDAT, IEND, each CRC right");
    std::vector<uint8_t> raw;
    bool z_ok = z.size() > 6 && z[0] == 0x78 && (z[0] * 256 + z[1]) % 31 == 0;
    size_t used = 0;
    z_ok = z_ok && inflate(z, 2, raw, used);
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) a = (a + v) % 65521, b = (b + a) % 65521;
    check(z_ok && used + 4 == z.size() && be32(&z[used]) == (b << 16 | a), "the zlib stream: deflate blocks and Adler-32");
    check(z.size() < raw.size() / 2, "the lines are compressed");
    const std::vector<uint8_t> lines = unfilter(raw, w, h);
    bool pixels = lines.size() == size_t{w} * 3 * h;
    for (uint32_t y = 0; pixels && y < h; ++y)
        for (uint32_t x = 0; pixels && x < w; ++x) {
            const uint8_t* p = &lines[(size_t{y} * w + x) * 3];
            pixels = p[0] == uint8_t(x) && p[1] == uint8_t(y) && p[2] == uint8_t(x ^ y);
        }
    check(pixels, "the lines: RGB as given, once unfiltered");
    {
        // Noise (no matches, filters of every kind) and a single pixel decode back to the same.
        std::mt19937 noise(7);
        for (const auto& [nw, nh] : {std::pair<uint32_t, uint32_t>{97, 61}, {1, 1}, {3, 1}}) {
            std::vector<uint8_t> px(size_t{nw} * nh * 4);
            for (uint8_t& v : px) v = uint8_t(noise());
            const std::vector<uint8_t> p = png_rgb(px, nw, nh);
            std::vector<uint8_t> zz, out;
            for (size_t at = 8; at + 12 <= p.size();) {
                const uint32_t len = be32(&p[at]);
                if (std::memcmp(&p[at + 4], "IDAT", 4) == 0) zz.insert(zz.end(), p.begin() + std::ptrdiff_t(at + 8), p.begin() + std::ptrdiff_t(at + 8 + len));
                at += 12 + len;
            }
            size_t end = 0;
            bool same = zz.size() > 2 && inflate(zz, 2, out, end);
            const std::vector<uint8_t> back = unfilter(out, nw, nh);
            same = same && back.size() == size_t{nw} * nh * 3;
            for (size_t i = 0; same && i < size_t{nw} * nh; ++i) same = std::memcmp(&back[i * 3], &px[i * 4], 3) == 0;
            check(same, "noise and tiny pictures decode back to their pixels");
        }
    }

    // Named for this run: the sister projects' tests, run at once, wrote and removed one file of that name.
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / ("qilin_capture_test-" + std::to_string(std::random_device{}()) + ".tar");
    {
        TarWriter tar(file);
        tar.add("capture/info.txt", "hello\n", 6);
        tar.add("capture/empty", "", 0);
        const std::vector<uint8_t> block(512, 0x55);
        tar.add("capture/block.bin", block.data(), block.size());
        check(!std::filesystem::exists(file), "a capture is hidden until it is complete");
        check(tar.close(), "a tar is written");
        const bool closed = tar.close();
        check(closed, "closing a completed archive confirms the earlier result");
        if (closed) {
            tar.add("capture/late", "x", 1);
            check(!tar.add_file("capture/late-file", file) && tar.ok() && tar.close(),
                  "adding to a closed archive preserves the completed result");
        }
    }
    std::string t;
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream buf;
        buf << in.rdbuf();
        t = buf.str();
    }
    // 512 + 512, 512, 512 + 512, and the two empty blocks at the end.
    check(t.size() == 512 * 7, "headers, contents padded to 512, two empty blocks at the end");
    const auto header_ok = [&](size_t from, const char* name, unsigned long size) {
        if (from + 512 > t.size()) return false;
        const char* hd = t.data() + from;
        unsigned sum = 0;
        for (int i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? 0x20u : static_cast<unsigned char>(hd[i]);
        return std::strcmp(hd, name) == 0 && std::strtoul(hd + 124, nullptr, 8) == size && std::strtoul(hd + 148, nullptr, 8) == sum &&
               hd[156] == 0x30 && std::memcmp(hd + 257, "ustar", 6) == 0 && hd[263] == 0x30 && hd[264] == 0x30;
    };
    check(header_ok(0, "capture/info.txt", 6) && t.compare(512, 6, "hello\n") == 0, "the first file's header, checksum and contents");
    check(header_ok(1024, "capture/empty", 0) && header_ok(1536, "capture/block.bin", 512), "an empty file and one of exactly a block");
    {
        TarWriter tar(file);
        check(!tar.ok() && !tar.close(), "an existing capture is kept");
    }
    check(std::filesystem::exists(file) && std::filesystem::file_size(file) == t.size(),
          "refusing an existing capture preserves its bytes");

    auto invalid = file;
    invalid += ".invalid";
    {
        TarWriter tar(invalid);
        tar.add(std::string(101, 'n'), "x", 1);
        check(!tar.ok() && !tar.close(), "a name too long for the header is refused, not cut short");
    }
    check(!std::filesystem::exists(invalid), "failed captures are removed");
    {
        TarWriter tar(invalid);
        tar.add(std::string("x\0y", 3), "x", 1);
        check(!tar.ok() && !tar.close(), "an embedded NUL is refused");
    }
    for (const char* name : {"/absolute", "capture//empty", "capture/../above", "capture/./dot", "C:/drive", "a\\b", "control\n"}) {
        TarWriter tar(invalid);
        tar.add(name, "x", 1);
        check(!tar.ok() && !tar.close(), "ambiguous member paths are refused");
    }
    {
        TarWriter tar(invalid);
        tar.add("invalid", nullptr, 1);
        check(!tar.ok() && !tar.close(), "a missing data buffer is refused");
    }
    if constexpr (sizeof(size_t) >= 8) {
        TarWriter tar(invalid);
        tar.add("oversize", "x", static_cast<size_t>(uint64_t{1} << 33));
        check(!tar.ok() && !tar.close(), "a size too large for ustar is refused");
    }
    {
        TarWriter tar(invalid);
        check(!tar.add_file("directory", file.parent_path()) && tar.ok(), "a directory is skipped");
        check(tar.add_file("input.tar", file), "the source file is copied into the archive");
    }
    check(!std::filesystem::exists(invalid), "unfinished captures are removed");
    {
        TarWriter first(invalid), second(invalid);
        check(first.ok() && second.ok(), "two captures can stage independently");
        first.add("first", "x", 1);
        second.add("second", "y", 1);
        check(first.close() && !second.close(), "only the first publisher can claim the filename");
        std::ifstream in(invalid, std::ios::binary);
        char name[7]{};
        in.read(name, 6);
        check(in && std::strcmp(name, "first") == 0, "the second publisher preserves the completed archive");
    }
    {
        auto with_prefix = file;
        with_prefix += ".prefix";
        const std::string basename(100, 'n'), prefix(155, 'd');
        TarWriter arch(with_prefix);
        arch.add(basename, "x", 1);
        arch.add(prefix + "/" + basename, "y", 1);
        check(arch.close(), "ustar accepts full-length name and prefix fields");
        std::ifstream in(with_prefix, std::ios::binary);
        char header[512];
        in.read(header, sizeof header);
        check(in && std::string_view(header, 100) == basename && header[345] == '\0',
              "a full filename occupies the entire name field");
        in.seekg(1024);
        in.read(header, sizeof header);
        check(in && std::string_view(header, 100) == basename && std::string_view(header + 345, 155) == prefix,
              "the directory prefix and final name are written in their separate fields");
        in.close();
        std::filesystem::remove(with_prefix);
    }
    {
        auto parent = file.parent_path();
#ifdef _WIN32
        const auto native = parent.native();
        if (!native.starts_with(L"\\\\?\\"))
            parent = native.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + native.substr(2) : L"\\\\?\\" + native;
#endif
        auto name = file.stem().string();
        name.resize(250, 'z');
        const auto long_output = parent / (name + ".tar");
        TarWriter arch(long_output);
        arch.add("frame", "x", 1);
        check(arch.close() && std::filesystem::is_regular_file(long_output), "a valid long basename leaves space for staging");
        std::filesystem::remove(long_output);
    }
    {
        const auto original = std::filesystem::current_path();
        auto directory = file;
        directory += ".cwd";
        const auto first = directory / "first";
        const auto second = directory / "second";
        std::filesystem::create_directories(first);
        std::filesystem::create_directories(second);
        std::filesystem::current_path(first);
        TarWriter relative("capture.tar");
        {
            TarWriter unfinished("unfinished.tar");
            check(relative.ok() && unfinished.ok(), "relative captures stage in the starting directory");
            std::filesystem::current_path(second);
        }
        relative.add("frame", "x", 1);
        check(relative.close() && std::filesystem::is_regular_file(first / "capture.tar") &&
                  std::filesystem::is_empty(second),
              "a working-directory change preserves the intended archive destination");
        check(std::distance(std::filesystem::directory_iterator(first), std::filesystem::directory_iterator{}) == 1,
              "a working-directory change leaves no abandoned staging files");
        std::filesystem::current_path(original);
        std::filesystem::remove_all(directory);
    }
    {
        namespace fs = std::filesystem;
        auto prefix = file;
        prefix += ".nul-fixture";
        auto bad_name = prefix.native();
        bad_name.push_back(fs::path::value_type{});
        bad_name += fs::path("ignored").native();
        const fs::path bad_path(bad_name);
        {
            TarWriter archive(bad_path);
            check(!archive.ok() && !archive.close(), "a destination path with an embedded NUL is refused");
        }
        check(!fs::exists(prefix), "an invalid archive destination cannot create the file before its NUL");
        {
            std::ofstream payload(prefix, std::ios::binary);
            payload << "source bytes";
        }
        auto target = prefix;
        target += ".tar";
        TarWriter archive(target);
        check(archive.ok() && !archive.add_file("source", bad_path) && archive.ok(),
              "an invalid source path cannot read the file before its NUL");
        fs::remove(prefix);
    }
    {
        // Concurrent captures need different basenames without checking the
        // destination first, since the check cannot reserve a name.
        std::array<std::vector<std::string>, 4> generated;
        std::array<std::thread, generated.size()> threads;
        for (size_t i = 0; i < generated.size(); ++i) {
            threads[i] = std::thread([&, i] {
                for (int j = 0; j < 128; ++j) generated[i].push_back(capture_archive_name());
            });
        }
        for (auto& thread : threads) thread.join();
        std::set<std::string> names;
        bool valid = true;
        for (const auto& batch : generated) {
            for (const auto& name : batch) {
                valid = valid && name.starts_with("capture-") && name.size() < 80 &&
                        name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos;
                names.insert(name);
            }
        }
        check(valid && names.size() == 512, "concurrent captures get distinct portable names");
    }
    std::error_code ec;
    std::filesystem::remove(file, ec);
    std::filesystem::remove(invalid, ec);
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
