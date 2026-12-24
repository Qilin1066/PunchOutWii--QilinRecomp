// The disc image reader against damaged and made-up images: each compressed format, from one small disc
// made here, altered a few hundred times (fuzz.hpp). Whatever is in a file, the reader reads it or says
// in words why not: no crash, no read out of place (CI's sanitizers), no gigabytes. No game files.
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "compressed_disc.hpp"
#include "compressed_disc_test.hpp"
#include "fuzz.hpp"

namespace packed = qilin::compressed;
namespace made = qilin::compressed::testing;
using fuzz::Bytes;

namespace {

int failures = 0;
void check(bool ok, const char* what, const std::string& detail = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL: %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
}

// Opens it and reads what a game's extraction would: true if it all read; else `why` says something.
bool reads(const Bytes& file, std::string& why) {
    auto image = packed::Image::open(made::reader(file), file.size());
    if (!image) {
        why = image.error();
        return false;
    }
    std::vector<uint8_t> part(0x9000);
    const uint64_t size = image->disc_size();
    for (uint64_t at = 0, step = std::max<uint64_t>(size / 7, 1); at < size; at += step) {
        const size_t n = size_t(std::min<uint64_t>(part.size(), size - at));
        if (auto r = image->read_disc(at, std::span(part).first(n)); !r) {
            // (A Wii partition's encrypted data isn't in a WIA or an RVZ: read_partition reads it, below.)
            if (r.error().find("keeps only decrypted") != std::string::npos) continue;
            why = r.error();
            return false;
        }
    }
    for (size_t p = 0; p < image->partitions().size() && p < 4; ++p) {
        if (!image->partitions()[p].readable) continue;
        const uint64_t bytes = image->partitions()[p].size();
        if (auto r = image->read_partition(p, 0, std::span(part).first(size_t(std::min<uint64_t>(part.size(), bytes)))); !r) {
            why = r.error();
            return false;
        }
    }
    return true;
}

void refused(const Bytes& file, const char* words) {
    std::string why;
    check(!reads(file, why) && why.find(words) != std::string::npos, words, why.empty() ? "it was read" : why);
}

}  // namespace

int main() {
    const made::Source gc = made::gamecube_sample(), wii = made::wii_sample();
    const Bytes images[] = {made::write_wia(gc, {true, made::kZstd, 0x8000}), made::write_wia(gc, {false, made::kLzma2, 0x200000}),
                            made::write_wia(gc, {false, made::kPurge, 0x200000}), made::write_gcz(gc.iso, 0x4000),
                            made::write_wia(wii, {true, made::kZstd, 0x8000}), made::write_wia(wii, {false, made::kBzip2, 0x200000})};
    fuzz::Random random(0x51494C494E);
    for (const Bytes& good : images) {
        std::string why;
        check(reads(good, why), "the image it is all made from reads", why);
        for (int i = 0; i < 150; ++i) {
            why.clear();
            if (!reads(fuzz::altered(good, 0x200, random), why)) check(!why.empty(), "a refusal says why");
        }
    }
    // Small files that ask for far more than they are.
    Bytes rvz = images[0];
    made::put32(rvz, 0x48 + 0xC4, 1u << 24);
    refused(rvz, "more than its disc");
    rvz = images[0];
    rvz[0x24] = 0x10;
    refused(rvz, "more than any disc holds");
    Bytes gcz = images[3];
    gcz[16 + 6] = 1;
    refused(gcz, "more than any disc holds");
    check(fuzz::memory_stayed_under(700), "no image made it take gigabytes");
    std::printf("%s\n", failures ? "FAILED" : "disc fuzz test: all passed");
    return failures ? 1 : 0;
}
