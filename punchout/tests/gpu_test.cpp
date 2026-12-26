// The GPU's front end (punchout/src/gpu.cpp) without the game: commands written to the
// write-gather pipe and the command processor's registers as GX writes them, decoded
// on the GPU thread as in a game.
//
// A display list begun in the memory of one the GPU thread hasn't reached yet: the
// GPU thread is held up behind full frames (the renderer hasn't taken them), the
// guest calls a list, then builds another in the same memory at once. The GPU thread
// must still decode the list that was called (on the console the GPU has read it
// long before), not the new one: RFL (linked by this game) rebuilds Miis' shape lists
// this way, and in Wii Sports Resort the decoder read a half-built list and lost its place.
//
// punchout_gpu_test --call-past-memory: a call whose end lies past 4 GB is left out, naming it.
//
// punchout_gpu_test --watch-test: the texture cache's page watch, and each writer of guest memory against it.
//
// punchout_gpu_test --bench-dff <file.dff> [times]: punchout --bench-record without the game (the
// recorder's cost on a captured frame; PUNCHOUT_PROFILE=<file> samples it as in the game).
// punchout_gpu_test --render-dff <file.dff> <out.ppm> [loops]: punchout --render-dff without the game
// (main.cpp's steps), for checking that a recorder change leaves the pictures as they were.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "gpu.hpp"
#include "audio.hpp"
#include "boot.hpp"
#include "build.hpp"
#include "gx.hpp"
#include "hw.hpp"
#include "os.hpp"
#include "profile.hpp"
#include "recorder.hpp"
#include "renderer.hpp"
#include "save_history.hpp"
#include "texture.hpp"
#include "video.hpp"
#include "qilin/host/display.hpp"
#include "qilin/rt/cpu.hpp"
#include "qilin/rt/native_memory.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/system.hpp"

namespace rt = qilin::rt;
namespace gx = punchout::gx;

// The pixel engine's interrupt handler the test installs, as GX's: it reads the token register and
// acknowledges its interrupt.
constexpr uint32_t kPeHandler = 0x80001000u;
std::vector<uint32_t> g_handled, g_tokens;  // the interrupts the handler ran for; the token it read each time
void pe_handler(qilin::rt::Cpu& c) {
    const uint32_t n = c.r[3];
    g_handled.push_back(n);
    g_tokens.push_back(qilin::rt::read16(c, 0xCC00100Eu));
    qilin::rt::write16(c, 0xCC00100Au, 3u | (n == 18 ? 4u : 8u));
}

namespace qilin::gen {  // no lifted code but the handler
extern const ::qilin::rt::FunctionEntry kFunctions[] = {{kPeHandler, pe_handler}};
extern const unsigned kFunctionCount = 1;
extern const ::qilin::rt::ReplacedEntry kReplaced[] = {{0, nullptr, false}};
extern const unsigned kReplacedCount = 0;
extern const ::qilin::lifted::Build kLiftedBuild = {"", "", "", 0u, "", {}, nullptr, 0u};  // nothing lifted
}  // namespace qilin::gen

namespace {

constexpr uint32_t kPipe = 0xCC008000u, kCpControl = 0xCC000002u;
constexpr uint32_t kList = 0x80300000u, kPositions = 0x80310000u, kNormals = 0x80311000u;

int g_failures = 0;
// The matrix indices of the vertices the renderer was given (bit 0: position 3 with texture 3's
// matrix 0, as XF's registers set them; bit 1: position 6 with texture 3's 60, as the CP's then).
std::atomic<uint32_t> g_indices_seen{0};
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

void byte(rt::Cpu& c, uint32_t v) { rt::write8(c, kPipe, v); }
void word(rt::Cpu& c, uint32_t v) { rt::write32(c, kPipe, v); }
void cp(rt::Cpu& c, uint32_t reg, uint32_t value) { byte(c, 0x08), byte(c, reg), word(c, value); }
void bp(rt::Cpu& c, uint32_t reg, uint32_t value) { byte(c, 0x61), word(c, reg << 24 | (value & 0xFFFFFF)); }
void flush(rt::Cpu& c) { for (int i = 0; i < 32; ++i) byte(c, 0); }  // as GXFlush: a burst of NOPs

// A display list of one triangle strip of `count` vertices (a position and a normal index each), in 32 bytes.
void write_list(uint32_t at, unsigned count) {
    uint8_t list[32] = {0x98, 0, uint8_t(count)};
    for (unsigned i = 0; i < count; ++i) list[3 + 2 * i] = list[4 + 2 * i] = uint8_t(i);
    std::memcpy(rt::guest_ptr(at), list, sizeof list);
}

// ---- punchout_gpu_test --watch-test: the texture cache's page watch (texture.hpp's PageWatch)
//
// First the watch itself, on pages of its own (Billy Hatcher's watch_test): a write after protect()
// is seen, pages not written stay clean, and with writers on other threads while pages are
// protected again and again, no write is missed. Then each kind of writer of guest memory there is
// besides the guest's own stores, against a texture: looked up, its cache invalidated (as
// GXInvalidateTexAll), looked up again (the watch holds its hash: nothing hashed), written by the
// writer, invalidated and looked up again: it must be decoded again from the new bytes. A writer
// whose write the watch didn't see (the fault not taken, or a kernel read failing on the protected
// page) leaves the old texture, or fails the read.
namespace watch {

void check(bool ok, const std::string& what) { ::check(ok, what.c_str()); }

int pages() {
    const size_t page = gx::PageWatch::page_size();
    constexpr size_t kPages = 9;
    std::vector<uint8_t> memory((kPages + 1) * page);  // (whole pages of its own inside it)
    uint8_t* const base = memory.data() + (page - reinterpret_cast<uintptr_t>(memory.data()) % page) % page;
    gx::PageWatch w;
    if (!w.start(base, kPages * page)) {
        std::puts("watch: write protection can't be used here: skipped");
        return 77;
    }
    check(gx::PageWatch::page_size() % 4096 == 0, "watch: the page size is the system's (" + std::to_string(page) + " bytes)");
    uint64_t m = 0;
    for (size_t i = 0; i < kPages; ++i) m = w.protect(base + i * page, page);  // (a run each: a write marks its page alone)
    check(!w.written_since(base, kPages * page, m), "watch: nothing written, nothing seen");
    uint8_t sum = 0;
    for (size_t i = 0; i < kPages * page; i += 64) sum = uint8_t(sum + base[i]);  // (reading protected pages doesn't fault)
    check(w.faults() == 0 && sum == 0, "watch: reads don't fault");
    reinterpret_cast<volatile uint8_t*>(base)[2 * page + 5] = 7;
    check(base[2 * page + 5] == 7 && w.faults() == 1, "watch: a write to a protected page goes on after its fault");
    check(w.written_since(base + 2 * page + 100, 8, m) && w.written_since(base, kPages * page, m), "watch: the write is seen");
    check(!w.written_since(base, 2 * page, m) && !w.written_since(base + 3 * page, 6 * page, m), "watch: pages not written stay clean");
    reinterpret_cast<volatile uint8_t*>(base)[2 * page + 6] = 8;
    check(w.faults() == 1, "watch: a page written since its fault is writable until protected again");
    const uint64_t m2 = w.protect(base + 2 * page, 1);
    check(!w.written_since(base + 2 * page, page, m2) && w.written_since(base + 2 * page, page, m), "watch: protected again, clean from the new mark");
    // Four writers, two pages each (page 8 left alone), while this thread protects every page again
    // and again and reads it, as the texture cache hashes: a page found clean since its mark must
    // hold what was read then.
    constexpr unsigned kWriters = 4;
    std::atomic<bool> go{false}, done{false};
    std::vector<std::thread> writers;
    for (unsigned t = 0; t < kWriters; ++t)
        writers.emplace_back([&, t] {
            while (!go.load()) std::this_thread::yield();
            for (uint64_t n = 1; n <= 20000; ++n) {
                const size_t at = (2 * t + (n & 1)) * page + 8 * (n % 16);
                std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(base + at)).store(n * kWriters + t, std::memory_order_relaxed);
                if (n % 64 == 0) std::this_thread::yield();
            }
        });
    struct Seen {
        uint64_t mark;
        uint64_t words[16];
    } seen[kPages];
    const auto read = [&](size_t p, Seen& s) {
        s.mark = w.protect(base + p * page, page);
        for (unsigned k = 0; k < 16; ++k) s.words[k] = std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(base + p * page + 8 * k)).load(std::memory_order_relaxed);
    };
    for (size_t p = 0; p < kPages; ++p) read(p, seen[p]);
    go = true;
    unsigned missed = 0, rounds = 0;
    const auto check_all = [&] {
        for (size_t p = 0; p < kPages; ++p) {
            // The words first, then whether the page was written: a write that lands before the words
            // are read was marked before it landed.
            uint64_t now[16];
            for (unsigned k = 0; k < 16; ++k) now[k] = std::atomic_ref<uint64_t>(*reinterpret_cast<uint64_t*>(base + p * page + 8 * k)).load(std::memory_order_seq_cst);
            if (!w.written_since(base + p * page, page, seen[p].mark)) {
                for (unsigned k = 0; k < 16; ++k) missed += now[k] != seen[p].words[k];
            } else {
                read(p, seen[p]);
            }
        }
    };
    // A store that faulted is made again when the handler returns, and a page protected again before
    // that faults it once more. Protected without end by a thread that never waits, the writers stood
    // still for as long as it won that race (the test reached its 60 s on a slow machine). So the pages
    // are protected a bounded number of times, with a pause between the rounds: every store lands.
    std::thread watcher([&] {
        constexpr unsigned kRounds = 2000;
        while (!done.load() && rounds < kRounds) check_all(), ++rounds, std::this_thread::yield();
    });
    for (auto& t : writers) t.join();
    done = true;
    watcher.join();
    check_all();
    check(missed == 0, "watch: four writers on other threads, pages protected again " + std::to_string(rounds) + " times: no write missed (" +
                           std::to_string(w.faults()) + " faults)");
    check(!w.written_since(base + 8 * page, page, m), "watch: the page no writer touched stays clean");
    w.stop();
    const uint64_t faults = w.faults();
    base[3] = 1, base[5 * page] = 1;
    check(w.faults() == faults, "watch: stopped, the pages are writable without faults");
    // What start refuses, and two watches at once.
    check(!w.start(base + 1, page) && !w.start(base, page + 1) && !w.start(base, 0) && !w.on(),
          "watch: a region not of whole pages isn't watched");
    check(w.start(base, 4 * page) && !w.start(base, 4 * page), "watch: started again after stopping; not twice");
    gx::PageWatch other;
    check(other.start(base + 4 * page, 4 * page), "watch: a second watch over other pages");
    const uint64_t a = w.protect(base + page - 8, 16), o = other.protect(base + 4 * page, 4 * page);  // (16 bytes across pages 0 and 1)
    reinterpret_cast<volatile uint8_t*>(base)[page + 3] = 9;
    reinterpret_cast<volatile uint8_t*>(base)[6 * page] = 9;
    check(w.written_since(base + page - 8, 16, a) && w.written_since(base + page, 1, a) && w.written_since(base, page, a) &&
              !w.written_since(base + 2 * page, page, a),
          "watch: a range across a page boundary protects both pages, one run: a write to the second marks both");
    check(other.written_since(base + 6 * page, page, o) && other.written_since(base + 4 * page, 4 * page, o) && other.faults() == 1,
          "watch: the second watch sees its own write");
    const uint64_t faults_before = other.faults();
    for (size_t i = 4; i < 8; ++i) reinterpret_cast<volatile uint8_t*>(base)[i * page + 1] = 3;
    check(other.faults() == faults_before, "watch: the run's first write made all of it writable: one fault for the run");
    // A run whose pages were protected again one by one: a write marks the page's own run alone.
    const uint64_t o2 = other.protect(base + 4 * page, 2 * page), o3 = other.protect(base + 6 * page, page);
    reinterpret_cast<volatile uint8_t*>(base)[6 * page + 2] = 4;
    check(other.written_since(base + 6 * page, page, o3) && !other.written_since(base + 4 * page, 2 * page, o2),
          "watch: runs protected apart are marked apart");
    w.stop();
    other.stop();
    return 0;
}

// The texture at `address`: I8, 8x4, one 32-byte tile, texture map 0. Its id; decoded into `frame` when new.
int32_t lookup(uint32_t address, gx::Frame& frame) {
    uint32_t bp[256] = {};
    bp[0x88] = 7u | (3u << 10) | (1u << 20);  // 8x4, I8
    bp[0x94] = (address & 0x1FFFFFFFu) >> 5;
    uint32_t w = 0, h = 0;
    return gx::texture_for(bp, 0, frame, w, h);
}

// `what` writes guest memory at `address` (32 bytes, 32-byte aligned) so that its first byte becomes something new.
void writer(const std::string& what, uint32_t address, const std::function<void()>& write) {
    for (uint32_t i = 0; i < 32; ++i) rt::poke8(address + i, uint8_t(0xA0 + i));
    gx::Frame frame;
    gx::textures_invalidated();
    const int32_t before = lookup(address, frame);
    gx::textures_invalidated();
    const uint64_t hashed = gx::recorder_stats().hashed_bytes.load();
    const bool held = lookup(address, frame) == before && gx::recorder_stats().hashed_bytes.load() == hashed;
    write();
    const uint8_t now = *rt::guest_ptr(address);
    gx::textures_invalidated();
    const size_t decoded = frame.textures.size();
    const int32_t after = lookup(address, frame);
    const bool seen = now != 0xA0 && after != before && frame.textures.size() == decoded + 1 && frame.textures.back().rgba[0] == now;
    check(held && seen, what + " (" + (held ? "" : "the hash wasn't held; ") + (now != 0xA0 ? "" : "nothing written; ") +
                            (seen ? "decoded again" : "the old texture kept") + ")");
}

void put_be(std::vector<uint8_t>& d, size_t at, uint32_t v) {
    for (unsigned k = 0; k < 4; ++k) d[at + k] = uint8_t(v >> (24 - 8 * k));
}

int writers(rt::Cpu& c, const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    if (!gx::texture_watch_on()) {
        std::puts("watch: the texture cache doesn't watch guest memory here: skipped");
        return 77;
    }
    // What the writers write from, the AX command list and the DVD's file block: on a page of their own,
    // so that only the writer under test writes the texture's page.
    constexpr uint32_t kScratch = 0x8040E000u;
    for (uint32_t i = 0; i < 32; ++i) rt::poke8(kScratch + i, uint8_t(0x30 + i));
    const auto native = [](std::span<const rt::Provided> table, const char* name) {
        for (const rt::Provided& p : table)
            if (std::strcmp(p.name, name) == 0) return p.fn;
        std::printf("FAIL no %s\n", name);
        std::exit(1);
    };
    // The guest's own stores, as lifted code makes them (rt::write32), from a guest thread of its own.
    writer("a lifted store from another guest thread (MEM1)", 0x80400000u, [] {
        std::thread([] {
            rt::Cpu g = rt::new_cpu();
            rt::write32(g, 0x80400000u, 0x11223344u);
        }).join();
    });
    writer("a lifted store from another guest thread (MEM2)", 0x90400000u, [] {
        std::thread([] {
            rt::Cpu g = rt::new_cpu();
            rt::write32(g, 0x90400000u, 0x55667788u);
        }).join();
    });
    writer("a lifted store through the uncached mirror (0xC0000000, the slow branch)", 0x80401000u,
           [&] { rt::write32(c, 0xC0401000u, 0x01020304u); });
    writer("a lifted store through MEM2's uncached mirror (0xD0000000)", 0x90401000u, [&] { rt::write16(c, 0xD0401000u, 0x0506u); });
    // The SDK's memory routines, replaced natively by the lifter (native_memory.hpp).
    writer("the SDK's memcpy, native (try_native_memcpy_2007)", 0x80402000u, [&] {
        rt::g_poll_due.store(false);  // (the native routines leave a due poll to the lifted loop)
        c.r[3] = 0x80402000u, c.r[4] = kScratch, c.r[5] = 32;
        check(rt::try_native_memcpy_2007(c), "  (the native memcpy took it)");
    });
    writer("the SDK's memset, native (try_native_fill_mem)", 0x80403000u, [&] {
        rt::g_poll_due.store(false);
        c.r[3] = 0x80403000u, c.r[4] = 0x5A, c.r[5] = 64;
        check(rt::try_native_fill_mem(c), "  (the native fill took it)");
    });
    // The OS's natives that write memory: the locked cache's DMA to RAM, DCZeroRange.
    writer("LCStoreBlocks (the locked cache's DMA to RAM)", 0x80404000u, [&] {
        std::memset(rt::guest_ptr(0xE0000000u), 0x77, 32);
        c.r[3] = 0x00404000u, c.r[4] = 0xE0000000u, c.r[5] = 1;
        native(punchout::os_replacements(), "LCStoreBlocks")(c);
    });
    writer("DCZeroRange", 0x80405000u, [&] {
        c.r[3] = 0x80405000u, c.r[4] = 32;
        native(punchout::os_replacements(), "DCZeroRange")(c);
    });
    // The write-gather pipe, unlinked from the GPU (GXBeginDisplayList): its bursts go to memory at the
    // CPU FIFO's write pointer, on the guest's thread.
    writer("the write-gather pipe's bursts into a display list's buffer", 0x80406000u, [&] {
        rt::write16(c, kCpControl, 0x00);
        rt::write32(c, 0xCC00300Cu, 0x00406000u), rt::write32(c, 0xCC003010u, 0x00407000u), rt::write32(c, 0xCC003014u, 0x00406000u);
        for (int i = 0; i < 32; ++i) byte(c, uint32_t(0x61 + i));
    });
    // AX, the DSP's microcode run natively: its commands write the remotes' sound (and PBs, mixes) to RAM.
    writer("AX's output to RAM (the DSP's writes: the remotes' samples)", 0x80408000u, [&] {
        punchout::ax::start(0x4CC52064u);
        const uint32_t list = kScratch + 0x100;
        const uint16_t words[] = {13, 0x0040, 0x8000, 0x0040, 0x8100, 0x0040, 0x8200, 0x0040, 0x8300, 14};  // command 13 with 408000 to 408300, then 14
        for (unsigned i = 0; i < std::size(words); ++i) rt::poke16(list + 2 * i, words[i]);
        punchout::ax::mail(c, 0xBABE0000u | uint32_t(sizeof(words)));  // the list's length in bytes
        punchout::ax::mail(c, list);
    });
    // DVD reads: a file read into memory, and the bytes past its end up to the drive's 32 (the next
    // file's), from a disc of two files.
    const fs::path disc = folder / "disc";
    fs::create_directories(disc / "sys"), fs::create_directories(disc / "files");
    {
        std::vector<uint8_t> fst(3 * 12 + 12);
        fst[0] = 1, put_be(fst, 8, 3);                                // the root: 3 entries
        put_be(fst, 12, 0), put_be(fst, 16, 0x400 / 4), put_be(fst, 20, 8);   // a.bin at 0x400, 8 bytes
        put_be(fst, 24, 6), put_be(fst, 28, 0x408 / 4), put_be(fst, 32, 64);  // b.bin at 0x408 (next on the disc)
        std::memcpy(fst.data() + 36, "a.bin\0b.bin\0", 12);
        std::ofstream(disc / "sys" / "fst.bin", std::ios::binary).write(reinterpret_cast<const char*>(fst.data()), std::streamsize(fst.size()));
        std::string a(8, '\0'), b(64, '\0');
        for (unsigned i = 0; i < 8; ++i) a[i] = char(0x10 + i);
        for (unsigned i = 0; i < 64; ++i) b[i] = char(0x40 + i);
        std::ofstream(disc / "files" / "a.bin", std::ios::binary) << a;
        std::ofstream(disc / "files" / "b.bin", std::ios::binary) << b;
    }
    punchout::set_game_folder(disc);
    const uint32_t file_info = kScratch + 0x200;
    c.r[3] = 1, c.r[4] = file_info, native(punchout::dvd_replacements(), "DVDFastOpen")(c);
    check(c.r[3] == 1, "  (the disc's first file opened)");
    writer("a DVD read (DVDReadPrio)", 0x80409000u, [&] {
        c.r[3] = file_info, c.r[4] = 0x80409000u, c.r[5] = 32, c.r[6] = 0, c.r[7] = 2;
        native(punchout::dvd_replacements(), "DVDReadPrio")(c);
        check(c.r[3] == 32 && *rt::guest_ptr(0x80409000u) == 0x10 && *rt::guest_ptr(0x80409008u) == 0x40, "  (the read gave the file and the next file's bytes)");
    });
    // An asynchronous read, made by the drive's thread into a buffer of its own: busy until the drive
    // is done, then the bytes copied in on the guest's thread, at the interrupt a status poll lets in.
    writer("a DVD read on the drive's thread (DVDReadAsyncPrio)", 0x8040B000u, [&] {
        const bool was = punchout::interrupts_enabled();
        punchout::set_interrupts_enabled(true);
        c.r[3] = file_info, c.r[4] = 0x8040B000u, c.r[5] = 32, c.r[6] = 0, c.r[7] = 0, c.r[8] = 2;
        native(punchout::dvd_replacements(), "DVDReadAsyncPrio")(c);
        uint32_t state = 1;
        for (int i = 0; i < 5000 && state != 0; ++i) {
            c.r[3] = file_info;
            native(punchout::dvd_replacements(), "DVDGetCommandBlockStatus")(c);
            state = c.r[3];
            if (state != 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        punchout::set_interrupts_enabled(was);
        check(state == 0 && rt::peek32(file_info + 0x20) == 32 && *rt::guest_ptr(0x8040B000u) == 0x10 && *rt::guest_ptr(0x8040B008u) == 0x40,
              "  (the read completed with the file and the next file's bytes)");
    });
    // NAND reads: a save read back into memory. 8 KB, more than the C library's buffer, which reads
    // straight into the destination: into a protected page that failed in the kernel.
    const uint32_t path = 0x8040F800u, info = 0x8040F900u, buffer = 0x8040C000u;
    const auto nand = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c3 = 0) {
        c.r[3] = a, c.r[4] = b, c.r[5] = c3;
        native(punchout::nand_replacements(), name)(c);
        return int32_t(c.r[3]);
    };
    std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(path)), "watch.dat");
    for (uint32_t i = 0; i < 8192; ++i) rt::poke8(buffer + i, uint8_t(0x20 + i));
    const bool saved = nand("NANDInit") == 0 && nand("NANDCreate", path) == 0 && nand("NANDOpen", path, info, 3) == 0 &&
                       nand("NANDWrite", info, buffer, 8192) == 8192 && nand("NANDClose", info) == 0 && nand("NANDOpen", path, info, 1) == 0;
    check(saved, "  (a save written for the NAND read)");
    writer("a NAND read (NANDRead)", 0x8040A000u, [&] {
        check(nand("NANDRead", info, 0x8040A000u, 8192) == 8192, "  (the NAND read gave the whole save)");
    });
    nand("NANDClose", info);
    // A safe save closed asynchronously: its disk work (the flushes, the history copy, the rename) is
    // the save thread's, and an open of the same file straight after waits for it, so it reads the
    // new save, never the old one.
    {
        const auto natives = punchout::nand_replacements();
        const auto call = [&](const char* name, std::initializer_list<uint32_t> args) {
            unsigned r = 3;
            for (uint32_t a : args) c.r[r++] = a;
            native(natives, name)(c);
            return int32_t(c.r[3]);
        };
        const uint32_t block = 0x8040FA00u;
        for (uint32_t i = 0; i < 64; ++i) rt::poke8(buffer + i, uint8_t(0x90 + i));
        const bool opened = call("NANDPrivateSafeOpenAsync", {path, info, 3, buffer, 32, 0, block}) == 0;
        const bool written = opened && call("NANDWrite", {info, buffer, 64}) == 64 && call("NANDSafeCloseAsync", {info, 0, block}) == 0;
        for (uint32_t i = 0; i < 64; ++i) rt::poke8(buffer + i, 0);
        const bool read = written && call("NANDOpen", {path, info, 1}) == 0 && call("NANDRead", {info, buffer, 64}) == 64 &&
                          *rt::guest_ptr(buffer) == 0x90 && *rt::guest_ptr(buffer + 63) == 0x90 + 63 && call("NANDClose", {info}) == 0;
        // (Their interrupts aren't delivered: there is no guest callback to run here.)
        check(read, "a safe close on the save thread: an open straight after reads the new save");
        // A first write over a save kept in place (as the Mii database's): its history copy and the
        // write are the save thread's, NANDWriteAsync answering at once; a seek and read of the same
        // descriptor straight after wait for it, so they read the new bytes, and the save as it was
        // before is in the history.
        const size_t kept_before = punchout::save_backups(folder / "save").size();
        for (uint32_t i = 0; i < 64; ++i) rt::poke8(buffer + i, uint8_t(0xC0 + i));
        const bool in_place = call("NANDOpen", {path, info, 3}) == 0 && call("NANDWriteAsync", {info, buffer, 64, 0, block}) == 0;
        for (uint32_t i = 0; i < 64; ++i) rt::poke8(buffer + i, 0);
        const bool reread = in_place && call("NANDSeek", {info, 0, 0}) == 0 && call("NANDRead", {info, buffer, 64}) == 64 &&
                            *rt::guest_ptr(buffer) == 0xC0 && *rt::guest_ptr(buffer + 63) == 0xC0 + 63 && call("NANDClose", {info}) == 0;
        check(reread, "a first write in place on the save thread: the same descriptor's read straight after reads what it wrote");
        check(punchout::save_backups(folder / "save").size() == kept_before + 1, "  (the save before that write is in the history)");
        // The game leaving or restarting straight after a safe close: the save thread's work is waited for
        // (before_exit), where the program's end cut it short and the save was lost. Last: no save may begin after it.
        for (uint32_t i = 0; i < 64; ++i) rt::poke8(buffer + i, uint8_t(0x30 + i));
        const bool closed = call("NANDPrivateSafeOpenAsync", {path, info, 3, buffer + 0x100, 32, 0, block}) == 0 &&
                            call("NANDWrite", {info, buffer, 64}) == 64 && call("NANDSafeCloseAsync", {info, 0, block}) == 0;
        punchout::before_exit();
        std::string on_disk;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(folder / "save" / "nand" / "title"))
            if (entry.path().filename() == "watch.dat") {
                std::ifstream in(entry.path(), std::ios::binary);
                on_disk.assign(std::istreambuf_iterator<char>(in), {});
            }
        check(closed && on_disk.size() >= 64 && uint8_t(on_disk[0]) == 0x30 && uint8_t(on_disk[63]) == 0x30 + 63,
              "a safe close and then the program's end: the new save is on the disk");
    }
    std::printf("watch: %llu writes to watched pages caught\n", static_cast<unsigned long long>(gx::texture_watch_faults()));
    return 0;
}

}  // namespace watch

// --render-dff: the frame replayed through the recorder, drawn, shown a pixel for a pixel (in the
// middle of the 1280x720 read back) and written.
int render_dff(const char* path, const char* out, unsigned loops) {
    qilin::host::Display::Options o;
    o.title = "punchout_gpu_test";
    o.headless = true;
    o.picture.scaling = qilin::host::Scaling::integer;
    o.picture.smooth = false;
    qilin::host::Display display(o);
    unsigned scale = 1;
    if (const char* e = std::getenv("PUNCHOUT_SCALE")) scale = static_cast<unsigned>(std::clamp(std::atoi(e), 1, 8));
    punchout::Renderer renderer(display.gpu(), scale, 1);
    if (const char* e = std::getenv("PUNCHOUT_MSAA")) renderer.set_msaa(static_cast<unsigned>(std::clamp(std::atoi(e), 1, 8)));
    renderer.set_true_color(std::getenv("PUNCHOUT_TRUE_COLOR") != nullptr);
    uint32_t shown_w = 0, shown_h = 0;
    punchout::replay_dff(path, loops, [&](punchout::gx::Frame& f) {
        f.captured = true;
        renderer.render(f);
        for (const auto& copy : f.copies)
            if (const qilin::host::Image* x = copy.to_xfb ? renderer.xfb(copy.dest) : nullptr) {
                shown_w = x->width / scale, shown_h = x->height / scale;
                display.present_image(x->image, x->view, x->width, x->height, float(shown_w) / float(shown_h), shown_h);
            }
    });
    if (!shown_w || shown_w > 1280 || shown_h > 720) {
        std::printf("FAIL --render-dff: %s has no picture that fits\n", path);
        return 1;
    }
    const std::vector<uint8_t> px = display.read_back();
    if (const punchout::EfbTraffic e = renderer.efb_traffic(); e.frames)
        std::printf("the EFB's passes, a frame: %.1f, reading %.2f MB and writing %.2f MB of it\n", double(e.passes) / double(e.frames),
                    double(e.read) / double(e.frames) / 1048576.0, double(e.written) / double(e.frames) / 1048576.0);
    FILE* fp = std::fopen(out, "wb");
    if (!fp) {
        std::printf("FAIL --render-dff: %s can't be written\n", out);
        return 1;
    }
    std::fprintf(fp, "P6\n%u %u\n255\n", shown_w, shown_h);
    const uint32_t x0 = (1280 - shown_w) / 2, y0 = (720 - shown_h) / 2;
    for (uint32_t y = 0; y < shown_h; ++y)
        for (uint32_t x = 0; x < shown_w; ++x) std::fwrite(&px[(size_t(y0 + y) * 1280 + x0 + x) * 4], 1, 3, fp);
    std::fclose(fp);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    // --watch-test: saves (the NAND read's) in a folder of its own, set before anything asks for it.
    const bool watch_test = argc >= 2 && std::strcmp(argv[1], "--watch-test") == 0;
    std::filesystem::path watch_folder;
    if (watch_test) {
        watch_folder = std::filesystem::temp_directory_path() /
                       ("punchout-watch-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(watch_folder / "save");
#if defined(_WIN32)
        _wputenv_s(L"PUNCHOUT_SAVE_DIR", (watch_folder / "save").c_str());
#else
        setenv("PUNCHOUT_SAVE_DIR", (watch_folder / "save").c_str(), 1);
#endif
    }
    rt::init({std::span(qilin::gen::kFunctions, qilin::gen::kFunctionCount),
              std::span(qilin::gen::kReplaced, qilin::gen::kReplacedCount)});
    punchout::build::run_supported();  // (the natives at R7PP01's places)
    punchout::init_hardware();
    punchout::gx::set_rendering(true);  // frames are queued for a renderer, two at most
    if (argc >= 3 && (std::strcmp(argv[1], "--bench-dff") == 0 || std::strcmp(argv[1], "--render-dff") == 0)) {
        punchout::start_profiler();  // (PUNCHOUT_PROFILE)
        const int code = std::strcmp(argv[1], "--bench-dff") == 0
                             ? punchout::bench_recording(argv[2], argc >= 4 ? unsigned(std::max(1, std::atoi(argv[3]))) : 200)
                         : argc >= 4 ? render_dff(argv[2], argv[3], argc >= 5 ? unsigned(std::max(1, std::atoi(argv[4]))) : 1)
                                     : 2;
        qilin::rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(code);  // (the GPU thread is waiting, and exit's destructors would wait for it)
    }
    rt::Cpu c = rt::new_cpu();
    if (watch_test) {
        std::setvbuf(stdout, nullptr, _IONBF, 0);  // (a run that is stopped has said how far it came)
        int code = watch::pages();
        if (code == 0) code = watch::writers(c, watch_folder);
        std::error_code ec;
        std::filesystem::remove_all(watch_folder, ec);
        if (code == 0) std::printf("%s\n", g_failures ? "FAILED" : "all passed");
        qilin::rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(code ? code : g_failures ? 1 : 0);
    }
    rt::write16(c, kCpControl, 0x10);  // the command processor reads the CPU's FIFO

    // punchout_gpu_test --call-past-memory: a display list call whose end lies past 4 GB (a stream the
    // decoder has lost its place in) is left out, naming it once (CMake expects the message), where the
    // bounds' sum wrapped to a small number and the decoder read on past MEM2. The stream goes on after it.
    if (argc >= 2 && std::strcmp(argv[1], "--call-past-memory") == 0) {
        byte(c, 0x40), word(c, 0x10000000u), word(c, 0x70000000u);  // MEM2's start, 1.75 GB
        flush(c);
        punchout::catch_up_gpu();
        std::printf("the call was left out\n");
        return 0;
    }

    // Vertices: a position and a normal index (CP 50), floats (VAT 0); their arrays.
    cp(c, 0x50, 0x1400), cp(c, 0x60, 0), cp(c, 0x70, 0x1009), cp(c, 0x80, 0), cp(c, 0x90, 0);
    cp(c, 0xA0, kPositions & 0x1FFFFFFFu), cp(c, 0xB0, 12), cp(c, 0xA1, kNormals & 0x1FFFFFFFu), cp(c, 0xB1, 12);
    bp(c, 0x49, 0), bp(c, 0x4A, (15u << 10) | 15u);  // a 16x16 copy source
    // Three frames: the renderer takes none for now, so the GPU thread waits at the third.
    for (int i = 0; i < 3; ++i) bp(c, 0x52, 1u << 14);
    std::atomic<bool> renderer_on{false}, stop{false};
    std::thread renderer([&] {
        while (!renderer_on.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        while (!stop.load())
            if (auto f = punchout::gx::next_frame(5)) {
                const auto note = [](const uint32_t (&m)[3]) {
                    const uint32_t pos = m[0] & 0xFF, tex3 = m[1] & 0xFF;
                    if (pos == 3 && tex3 == 0) g_indices_seen.fetch_or(1);
                    if (pos == 6 && tex3 == 60) g_indices_seen.fetch_or(2);
                };
                for (const auto& v : f->vertices) note(v.matrices);
                for (const auto& v : f->small) note(v.matrices);
                punchout::gx::recycle_frame(std::move(f));
            }
    });

    write_list(kList, 3);
    const punchout::Stats before = punchout::gpu_stats();
    // First a list that sets a vertex format of its own (a position matrix index too: 3 bytes a
    // vertex), by the descriptor's alias 0x58, and draws 3 vertices; then the FIFO's draw of 2 in
    // that format after it. The list's memory is cleared before the GPU thread reaches the call (a
    // game freeing it). The guest's side follows the formats to find the calls after it, and the GPU
    // thread decodes the copy.
    constexpr uint32_t kFreedList = 0x80300100u;
    {
        const uint8_t list[32] = {0x08, 0x58, 0x00, 0x00, 0x14, 0x01, 0x98, 0x00, 0x03, 0, 0, 0, 0, 1, 1, 0, 2, 2};
        std::memcpy(rt::guest_ptr(kFreedList), list, sizeof list);
    }
    byte(c, 0x40), word(c, kFreedList & 0x1FFFFFFFu), word(c, 32);
    byte(c, 0x98), byte(c, 0), byte(c, 2), byte(c, 0), byte(c, 1), byte(c, 1), byte(c, 0), byte(c, 2), byte(c, 2);
    cp(c, 0x50, 0x1400);
    byte(c, 0x40), word(c, kList & 0x1FFFFFFFu), word(c, 32);  // GXCallDisplayList
    flush(c);
    std::memset(rt::guest_ptr(kFreedList), 0, 32);
    // The renderer takes the frames a while later: until then the GPU thread hasn't reached the call.
    std::thread later([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        renderer_on.store(true);
    });
    // GXBeginDisplayList at the list's memory: the command processor no longer reads the CPU's
    // FIFO, and the new list is written over the old one.
    rt::write16(c, kCpControl, 0x00);
    write_list(kList, 5);
    rt::write16(c, kCpControl, 0x10);  // GXEndDisplayList
    punchout::catch_up_gpu();
    const punchout::Stats after = punchout::gpu_stats();
    check(after.display_lists - before.display_lists == 2, "the display lists called are decoded once each");
    check(after.display_lists_copied - before.display_lists_copied == 2, "both from the copies made as the calls were sent");
    check(after.vertices - before.vertices == 3 + 2 + 3,
          "each as it was when it was called (3 vertices from the one cleared since, 2 in the format it set, "
          "3 from the one written again, not the new list's 5)");

    // A vertex colour in format 6 or 7, which GX doesn't define: four bytes, as the recorder reads it
    // (as RGBA8). The decoder took none, and lost its place in the vertices after the first.
    cp(c, 0x50, (1u << 9) | (1u << 13));  // position and colour 0, inline
    for (uint32_t format = 6; format < 8; ++format) {
        cp(c, 0x71, 1u | (4u << 1) | (format << 14));  // VAT 1: xyz floats, the colour in `format`
        byte(c, 0x91), byte(c, 0), byte(c, 3);         // triangles in VAT 1, three vertices
        for (int v = 0; v < 3; ++v) word(c, 0x3F800000u), word(c, 0x3F800000u), word(c, 0xBF000000u), word(c, 0xFF8040FFu);
    }
    flush(c);
    punchout::catch_up_gpu();
    const punchout::Stats colors = punchout::gpu_stats();
    check(colors.draws - after.draws == 2 && colors.vertices - after.vertices == 6,
          "vertex colours in the undefined formats 6 and 7 take four bytes (two primitives of 3 vertices)");

    // The matrix indices of vertices without their own: XF's registers 0x1018 and 0x1019 set them
    // as the CP's 0x30 and 0x40 do, the last written of either counting. Wii Sports' golf sets its
    // ground's shadow texgens' matrix in XF's alone; taken from the CP's, the shadows were lost.
    const auto triangle = [&] {
        byte(c, 0x91), byte(c, 0), byte(c, 3);  // VAT 1 as above: xyz floats and a colour
        for (int v = 0; v < 3; ++v) word(c, 0x3F800000u), word(c, 0x3F800000u), word(c, 0xBF000000u), word(c, 0xFF8040FFu);
    };
    cp(c, 0x30, 0u | (60u << 24)), cp(c, 0x40, 0);         // position 0, texture 3 from matrix 60
    byte(c, 0x10), word(c, 0x1018), word(c, 3u | (0u << 24));  // XF: position 3, texture 3 from matrix 0
    triangle();
    cp(c, 0x30, 6u | (60u << 24));                          // the CP's again: position 6, texture 3 from 60
    triangle();
    bp(c, 0x52, 1u << 14);                                  // the frame's end
    flush(c);
    punchout::catch_up_gpu();
    // (Until the renderer thread has looked at the frame: 30 s bounds a hang. A 2 s budget of 200 tries
    // could run out while other builds kept the renderer from a core.)
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
         g_indices_seen.load() != 3 && std::chrono::steady_clock::now() < until;)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(g_indices_seen.load() == 3, "matrix indices written to XF's registers, then to the CP's: the last written is the vertices'");

    // The pixel engine's interrupts are levels until GX acknowledges them, as on the console: two
    // tokens and two draw-dones that arrive before one poll make one token and one finish interrupt
    // (the handler reads the later token once), not one each; after the acknowledgement the next
    // token raises again.
    const auto native = [](const char* name) {
        for (const rt::Provided& p : punchout::os_replacements())
            if (std::strcmp(p.name, name) == 0) return p.fn;
        std::printf("FAIL no %s\n", name);
        std::exit(1);
    };
    c.r[1] = 0x80200000u;  // a stack for the handler
    for (uint32_t n : {18u, 19u}) c.r[3] = n, c.r[4] = kPeHandler, native("__OSSetInterruptHandler")(c);
    c.r[3] = (0x80000000u >> 18) | (0x80000000u >> 19), native("__OSUnmaskInterrupts")(c);
    rt::write16(c, 0xCC00100Au, 0xF);  // both interrupts on, both acknowledged (as GXInit)
    const auto pe_round = [&](std::initializer_list<std::pair<uint32_t, uint32_t>> writes) {
        for (const auto& [reg, value] : writes) bp(c, reg, value);
        flush(c);
        punchout::catch_up_gpu();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));  // (past the GPU's latency)
        punchout::deliver_interrupts_idle(c);
    };
    pe_round({{0x48, 0x1111}, {0x48, 0x2222}, {0x45, 2}, {0x45, 2}});
    check(g_handled == std::vector<uint32_t>{18, 19} && g_tokens[0] == 0x2222,
          "two tokens and two draw-dones in one poll: one token interrupt (reading the later token) and one finish interrupt");
    pe_round({{0x48, 0x3333}});
    check(g_handled.size() == 3 && g_handled[2] == 18 && g_tokens[2] == 0x3333, "after the acknowledgement the next token raises again");

    // The video interface as the SDK's shadow registers: VISetNextFrameBuffer, VISetBlack and
    // VIConfigure reach the screen at the retrace after VIFlush, not before (VIFlush copies them
    // and sets its flush flag, the retrace interrupt applies them).
    const auto vi = [](const char* name) {
        for (const rt::Provided& p : punchout::vi_replacements())
            if (std::strcmp(p.name, name) == 0) return p.fn;
        std::printf("FAIL no %s\n", name);
        std::exit(1);
    };
    uint64_t sequence = 0;
    uint32_t xfb = 0, width = 0, height = 0;
    const auto shown = [&] {  // the frame buffer the next retrace shows
        std::this_thread::sleep_for(std::chrono::milliseconds(20));  // past a retrace's time
        punchout::deliver_interrupts_idle(c);
        return punchout::take_xfb(&sequence, 1000, xfb, width, height) ? xfb : 0xFFFFFFFFu;
    };
    constexpr uint32_t kMode = 0x80320000u, kFbA = 0x80400000u, kFbB = 0x80500000u;
    rt::poke16(kMode + 4, 640), rt::poke16(kMode + 8, 480);  // fbWidth, xfbHeight
    vi("VIInit")(c);
    c.r[3] = kMode, vi("VIConfigure")(c);
    c.r[3] = kFbA, vi("VISetNextFrameBuffer")(c);
    c.r[3] = 0, vi("VISetBlack")(c);
    check(shown() == 0, "before VIFlush the picture stays black");
    vi("VIFlush")(c);
    check(shown() == kFbA && width == 640 && height == 480, "the retrace after VIFlush shows the frame buffer, at the mode's size");
    c.r[3] = kFbB, vi("VISetNextFrameBuffer")(c);
    check(shown() == kFbA, "a frame buffer set without VIFlush isn't shown");
    vi("VIFlush")(c);
    check(shown() == kFbB, "until it is flushed");

    stop.store(true);
    later.join();
    renderer.join();
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
