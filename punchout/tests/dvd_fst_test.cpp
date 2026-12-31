// Exercise the actual extracted-disc loader with synthetic FST bytes and no game files.
#include "../src/gx.hpp"
#include "../src/dvd.cpp"
#include <cstring>
#include <fstream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace { fs::path folder; unsigned failures = 0; }
namespace qilin::rt {
[[noreturn]] void fatal(Cpu*, const char*, ...) { throw std::runtime_error("invalid disc table"); }
void log(const char*, ...) {}
// 4 KB of MEM1 from 80000000, where the test's addresses are (dvd.cpp checks that a buffer or path
// is in guest memory: the cached view 80000000 is where the SDK keeps them).
uint8_t* guest_base() {
    static uint8_t memory[4096];
    return reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(memory) - 0x80000000u);
}
}
namespace punchout {
const fs::path& game_folder() { return folder; }
std::vector<std::function<void(rt::Cpu&)>> posted;  // the interrupts, run when the test says
std::vector<std::pair<uint32_t, int32_t>> called;    // guest callbacks: (function, result)
void post_interrupt(std::function<void(rt::Cpu&)> work) { posted.push_back(std::move(work)); }
void deliver_interrupts(rt::Cpu&) {}
bool enabled = true, called_enabled = true;  // the interrupts, and as the last callback found them
bool interrupts_enabled() { return enabled; }
void set_interrupts_enabled(bool on) { enabled = on; }
void guest_callback(rt::Cpu&, uint32_t fn, uint32_t a0, uint32_t) { called.emplace_back(fn, static_cast<int32_t>(a0)); called_enabled = enabled; }
// Without the OS and thread model: reads on the caller's thread, as in a deterministic replay.
// With DVD_TEST_DRIVE=1 (a run of its own, drive_checks) on the drive's threads, as players have them.
bool replay() { return std::getenv("DVD_TEST_DRIVE") == nullptr; }
std::vector<std::function<void()>> polls;  // what the DVD library does at each safe point
void add_timer_source(std::function<void()> poll, std::function<uint64_t()>, bool) { polls.push_back(std::move(poll)); }
uint32_t frames_shown = 0;
uint32_t frame_count() { return frames_shown; }
void wake_idle() {}
void wait_on(rt::Cpu&, uint32_t) {}
void wake_all(rt::Cpu&, uint32_t) {}
bool guest_threads_running() { return false; }
bool set_this_thread_priority(Priority) { return true; }
}
// Reads on the drive's threads, as players have them (DVD_TEST_DRIVE=1): a wipe's first file waits for its three
// frames after the drive has read it, whatever else is asked for, closed or read meanwhile.
void drive_checks() {
    namespace rt = qilin::rt;
    using Bytes = std::vector<uint8_t>;
    using Calls = std::vector<std::pair<uint32_t, int32_t>>;
    const auto put = [](Bytes& data, size_t at, uint32_t value) {
        for (unsigned k = 0; k < 4; ++k) data[at + k] = uint8_t(value >> (24 - 8 * k));
    };
    const std::string names("art\0NIS\0Transitions\0one.dict\0two.dict\0face.data\0", 48);
    Bytes data(7 * 12 + names.size());
    data[0] = 1, put(data, 8, 7);
    put(data, 12, 0x01000000), put(data, 16, 0), put(data, 20, 7);              // art/
    put(data, 24, 0x01000004), put(data, 28, 1), put(data, 32, 7);              // art/NIS/
    put(data, 36, 0x01000008), put(data, 40, 2), put(data, 44, 7);              // art/NIS/Transitions/
    put(data, 48, 20), put(data, 52, 0x20), put(data, 56, 4);                   // .../one.dict
    put(data, 60, 29), put(data, 64, 0x30), put(data, 68, 4);                   // .../two.dict
    put(data, 72, 38), put(data, 76, 0x40), put(data, 80, 4);                   // .../face.data
    std::copy(names.begin(), names.end(), data.begin() + 84);
    const fs::path wipes = folder / "files" / "art" / "NIS" / "Transitions";
    fs::create_directories(wipes);
    std::ofstream(folder / "sys" / "fst.bin", std::ios::binary).write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    std::ofstream(wipes / "one.dict", std::ios::binary) << "ONE1";
    std::ofstream(wipes / "two.dict", std::ios::binary) << "TWO2";
    std::ofstream(wipes / "face.data", std::ios::binary) << "FACE";
    rt::Cpu cpu;
    punchout::DVDInit(cpu);
    constexpr uint32_t kOne = 4, kTwo = 5, kFace = 6;  // their entries
    constexpr uint32_t kBlock = 0x80000100u, kOther = 0x80000180u, kBuffer = 0x80000200u, kSecond = 0x80000240u;
    const auto expect = [](bool ok, const char* what) {
        if (!ok) std::fprintf(stderr, "FAIL the drive's thread: %s\n", what), ++failures;
    };
    const auto ask = [&](uint32_t entry, uint32_t block, uint32_t buffer, uint32_t callback) {
        cpu.r[3] = entry, cpu.r[4] = block, punchout::DVDFastOpen(cpu);
        std::memset(rt::guest_ptr(buffer), 0xEE, 4);
        cpu.r[3] = block, cpu.r[4] = buffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = callback, cpu.r[8] = 2;
        punchout::DVDReadAsyncPrio(cpu);
    };
    const auto close = [&](uint32_t block) { cpu.r[3] = block, punchout::DVDClose(cpu); };
    const auto holds = [](uint32_t buffer, const char* bytes) { return std::memcmp(rt::guest_ptr(buffer), bytes, 4) == 0; };
    const auto safe_point = [&] {
        for (const auto& poll : punchout::polls) poll();
        const auto work = std::exchange(punchout::posted, {});
        for (const auto& w : work) w(cpu);
    };
    // Safe points until the drive has read everything asked for and the game's thread has taken it.
    const auto drive_done = [&] {
        for (int i = 0; i < 5000; ++i) {
            bool idle;
            {
                std::lock_guard l(punchout::g_drive_lock);
                idle = punchout::g_drive_queue.empty();
            }
            safe_point();
            if (idle) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    const auto calls = [] { return std::exchange(punchout::called, {}); };
    expect(punchout::g_drive_threaded, "the reads aren't on it");

    // Read by the drive at once, and held: busy, its bytes not in, until the third frame.
    ask(kOne, kBlock, kBuffer, 0x11);
    bool ok = drive_done();
    for (int frame = 0; frame < 3; ++frame) {
        safe_point();
        ok = ok && calls().empty() && rt::peek32(kBlock + 0x0C) == 1 && holds(kBuffer, "\xEE\xEE\xEE\xEE");
        ++punchout::frames_shown;
    }
    safe_point();
    expect(ok && calls() == Calls{{0x11, 4}} && holds(kBuffer, "ONE1") && rt::peek32(kBlock + 0x0C) == 0, "a wipe's file isn't answered at the third frame");

    // A drive that takes longer than the three frames: answered when it is done, once.
    ask(kOne, kBlock, kBuffer, 0x12);
    punchout::frames_shown += 3;
    ok = drive_done();
    safe_point();
    expect(ok && calls() == Calls{{0x12, 4}} && holds(kBuffer, "ONE1"), "a wipe's file from a slow drive isn't answered once");

    // No frames shown: after half a second of retraces.
    ask(kOne, kBlock, kBuffer, 0x13);
    ok = drive_done() && calls().empty();
    punchout::gx::g_retraces_seen += 29;
    safe_point();
    ok = ok && calls().empty();
    ++punchout::gx::g_retraces_seen;
    safe_point();
    expect(ok && calls() == Calls{{0x13, 4}}, "a wipe's file isn't answered after 30 retraces without a frame");

    // Two wipes, then another file (a wipe's .data): that one at once, waited for or not, and the wipes in the order asked.
    ask(kOne, kBlock, kBuffer, 0x21), ask(kTwo, kOther, kSecond, 0x22);
    ok = drive_done() && calls().empty();
    constexpr uint32_t kFaceBlock = 0x80000300u, kFaceBuffer = 0x80000380u;
    ask(kFace, kFaceBlock, kFaceBuffer, 0x23);
    ok = drive_done() && calls() == Calls{{0x23, 4}} && holds(kFaceBuffer, "FACE") && ok;
    cpu.r[3] = kFaceBlock, cpu.r[4] = kFaceBuffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = 2;
    punchout::DVDReadPrio(cpu);
    ok = cpu.r[3] == 4 && calls().empty() && ok;
    punchout::frames_shown += 3;
    safe_point();
    expect(ok && calls() == Calls{{0x21, 4}, {0x22, 4}} && holds(kBuffer, "ONE1") && holds(kSecond, "TWO2"),
           "two wipes with another file between them: held up, or not in the order asked");

    // Closed while held, its block and buffer used for another file: told -3 once, and never heard of again.
    ask(kOne, kBlock, kBuffer, 0x31);
    ok = drive_done();
    close(kBlock);
    ok = ok && calls() == Calls{{0x31, -3}};
    ask(kFace, kBlock, kBuffer, 0x32);
    ok = drive_done() && calls() == Calls{{0x32, 4}} && ok;
    punchout::frames_shown += 3;
    safe_point();
    expect(ok && calls().empty() && holds(kBuffer, "FACE") && punchout::g_wipe_reads.empty() && punchout::g_pending_reads.empty(),
           "a wipe closed while it is held isn't cancelled");
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    folder = fs::absolute(argv[1]).lexically_normal();
    if (folder.parent_path() != fs::current_path() || !folder.filename().string().starts_with("dvd-fst-")) return 2;
    fs::create_directories(folder / "sys");
    struct Cleanup { ~Cleanup() { punchout::g_open_files.close_all(); std::error_code ec; fs::remove_all(folder,ec); } } cleanup;
    if (!punchout::replay()) {
        drive_checks();
        punchout::g_open_files.close_all();
        std::error_code ec;
        fs::remove_all(folder, ec);
        std::fflush(nullptr);
        std::_Exit(failures ? 1 : 0);  // (as the game leaves: the drive's threads are still there)
    }
    using Bytes = std::vector<uint8_t>;
    const auto put = [](Bytes& data, size_t at, uint32_t value) {
        for (unsigned k = 0; k < 4; ++k) data[at+k] = uint8_t(value >> (24-8*k));
    };
    const auto fixture = [&](std::string name, bool directory = false) {
        Bytes data(24 + name.size() + 1); data[0] = 1; put(data,8,2);
        data[12] = uint8_t(directory); put(data,20,directory ? 2 : 4);
        std::copy(name.begin(),name.end(),data.begin()+24); return data;
    };
    const auto check = [&](const Bytes& data, bool valid, const char* what) {
        punchout::g_fst.clear(); punchout::g_by_start.clear(); punchout::g_current_dir = 0;
        { std::ofstream file(folder/"sys"/"fst.bin",std::ios::binary|std::ios::trunc);
          file.write(reinterpret_cast<const char*>(data.data()),std::streamsize(data.size())); }
        bool accepted = true;
        try { punchout::load_fst(); } catch (const std::runtime_error&) { accepted = false; }
        if (accepted != valid) { std::fprintf(stderr,"FAIL %s\n",what); ++failures; }
    };
    auto data = fixture("file.dat"); check(data,true,"valid file");
    data = fixture("dir",true); check(data,true,"valid directory");
    data = fixture("file.dat"); data[0] = 0; check(data,false,"file root");
    data = fixture("file.dat"); data[12] = 2; check(data,false,"unknown entry type");
    data = fixture("file.dat"); put(data,12,0xffffff); check(data,false,"name offset outside table");
    data = fixture("file.dat"); data.pop_back(); check(data,false,"unterminated name");
    check(fixture(""),false,"empty name");
    for (const char* name : {"..",".","../secret","..\\secret","C:secret","/secret","bad\nname","tail.","tail ","NUL","COM1.txt"})
        check(fixture(name),false,name);
    data = fixture("dir",true); put(data,20,1); check(data,false,"directory ends at itself");
    data = fixture("dir",true); put(data,20,3); check(data,false,"directory ends outside root");
    data = fixture("dir",true); put(data,16,1); check(data,false,"directory names itself as parent");
    data = Bytes(3*12+4); data[0]=1; put(data,8,3); data[12]=1; put(data,20,2); data[24]=1; put(data,28,1); put(data,32,3);
    data[36]='a'; data[38]='b'; put(data,24,0x01000002); check(data,false,"directory names expired sibling as parent");
    // Root -> folder -> file, followed by a root sibling, exercises stack unwinding.
    data = Bytes(4*12+6); data[0]=1; put(data,8,4); data[12]=1; put(data,20,3);
    put(data,24,2); put(data,32,4); put(data,36,4); put(data,44,4);
    data[48]='a'; data[50]='b'; data[52]='c'; check(data,true,"valid nested table and sibling");
    data = Bytes(4*12+6); data[0]=1; put(data,8,4); data[12]=1; put(data,20,3); data[24]=1; put(data,28,1); put(data,32,4);
    put(data,36,4); data[48]='a'; data[50]='b'; data[52]='c'; check(data,false,"child directory escapes parent");

    // The SDK's path lookup (DVDConvertPathToEntrynum), which every file the game opens goes
    // through: names without case, "." and "..", a leading '/' for the root, and -1 for a name
    // that isn't there or a file used as a directory. Root -> Sub/ -> Inner.bin, then top.dat.
    data = Bytes(4*12 + 22); data[0] = 1; put(data,8,4);
    put(data,12,0x01000000); put(data,16,0); put(data,20,3);  // Sub/, in the root, up to entry 3
    put(data,24,4); put(data,28,0x10); put(data,32,4);         // Sub/Inner.bin
    put(data,36,14); put(data,40,0x20); put(data,44,4);        // top.dat
    std::memcpy(data.data()+48, "Sub\0Inner.bin\0top.dat", 22);
    check(data,true,"a folder and two files");
    const auto lookup = [](uint32_t from, const char* path) {
        punchout::g_current_dir = from;
        const int32_t found = punchout::path_to_entry(path);
        punchout::g_current_dir = 0;
        return found;
    };
    const struct { uint32_t from; const char* path; int32_t want; } lookups[] = {
        {0, "/sub/INNER.BIN", 2}, {0, "Sub/./Inner.bin", 2}, {0, "Sub//Inner.bin", 2}, {0, "Sub/../top.dat", 3},
        {0, "/", 0}, {0, "..", 0}, {0, "TOP.DAT", 3}, {0, "/top.dat/x", -1}, {0, "missing.bin", -1}, {0, "Sub/top.dat", -1},
        {1, "inner.bin", 2}, {1, "../top.dat", 3}, {1, "/top.dat", 3}, {1, "top.dat", -1}, {1, ".", 1},
    };
    for (const auto& l : lookups)
        if (lookup(l.from, l.path) != l.want) {
            std::fprintf(stderr, "FAIL path lookup of \"%s\" from entry %u: %d, not %d\n", l.path, l.from, lookup(l.from, l.path), l.want);
            ++failures;
        }
    {
        constexpr uint32_t path_at = 0x80000300u;
        std::memcpy(qilin::rt::guest_ptr(path_at), "/SUB/inner.bin", 15);
        qilin::rt::Cpu lookup_cpu;
        lookup_cpu.r[3] = path_at;
        punchout::DVDConvertPathToEntrynum(lookup_cpu);
        if (lookup_cpu.r[3] != 2) {
            std::fprintf(stderr, "FAIL DVDConvertPathToEntrynum: entry %d, not 2\n", static_cast<int32_t>(lookup_cpu.r[3]));
            ++failures;
        }
    }

    // A read rounded up to the drive's 32 bytes past a file's end gets what follows it on the
    // disc: the gap after a.dat's five bytes (zeros), then b.dat, 4-byte aligned after it.
    data = Bytes(4*12 + 24); data[0] = 1; put(data,8,4);
    put(data,16,0x10); put(data,20,5);                  // a.dat at 0x40, 5 bytes
    put(data,24,6); put(data,28,0x12); put(data,32,8);  // b.dat at 0x48, 8 bytes
    put(data,36,12); put(data,40,0x12);   // an empty entry sharing b.dat's offset
    std::memcpy(data.data()+48, "a.dat\0b.dat\0empty.dat", 22);
    check(data,true,"two packed files and an empty alias");
    fs::create_directories(folder/"files");
    { std::ofstream file(folder/"files"/"a.dat",std::ios::binary); file.write("AAAAA",5); }
    { std::ofstream file(folder/"files"/"b.dat",std::ios::binary); file.write("BBBBBBBB",8); }
    qilin::rt::Cpu cpu;
    constexpr uint32_t fi = 0x80000100u, buffer = 0x80000200u;
    qilin::rt::poke32(fi + 0x30, 0x10);
    std::memset(qilin::rt::guest_ptr(buffer), 0xEE, 32);
    cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 32, cpu.r[6] = 0, cpu.r[7] = 2;
    punchout::DVDReadPrio(cpu);
    const std::string want_bytes = std::string("AAAAA") + std::string(3, '\0') + "BBBBBBBB" + std::string(16, '\0');
    if (cpu.r[3] != 32 || std::memcmp(qilin::rt::guest_ptr(buffer), want_bytes.data(), 32) != 0) {
        std::fprintf(stderr, "FAIL a read past a file's end: not the next file's bytes\n");
        ++failures;
    }
    fs::rename(folder / "files", folder / "root");
    check(data, true, "assets under root");
    if (punchout::read_file(cpu, 0x12, buffer, 8, 0) != 8 ||
        std::memcmp(qilin::rt::guest_ptr(buffer), "BBBBBBBB", 8) != 0) {
        std::fprintf(stderr, "FAIL reading disc data under root/\n");
        ++failures;
    }
    fs::rename(folder / "root", folder / "files");
    check(data, true, "assets under files again");
    // The requested range is wholly in the padding after a.dat. Its bytes
    // come from b.dat even when the nominal file is not present.
    fs::remove(folder / "files" / "a.dat");
    bool tail_ok = false;
    try {
        tail_ok = punchout::read_file(cpu, 0x10, buffer, 8, 8) == 8 &&
                  std::memcmp(qilin::rt::guest_ptr(buffer), "BBBBBBBB", 8) == 0;
    } catch (const std::runtime_error&) {}
    if (!tail_ok) {
        std::fprintf(stderr, "FAIL a padding-only read still needed the nominal file\n");
        ++failures;
    }
    { std::ofstream file(folder / "files" / "a.dat", std::ios::binary); file.write("AAAAA", 5); }

    // DVDClose of a file whose read waits for its interrupt cancels the read, as the SDK's
    // DVDCancel does: the read hears -3 before it returns, interrupts off, the block reads
    // canceled, and the read's interrupt then does nothing. A read that has ended is left alone.
    const auto read_async = [&](uint32_t callback) {
        cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = callback, cpu.r[8] = 2;
        punchout::DVDReadAsyncPrio(cpu);
    };
    read_async(0x111);
    cpu.r[3] = fi; punchout::DVDClose(cpu);
    const bool told = punchout::called == std::vector<std::pair<uint32_t, int32_t>>{{0x111, -3}} && !punchout::called_enabled &&
                      punchout::enabled;
    for (auto& work : punchout::posted) work(cpu);
    punchout::posted.clear();
    if (cpu.r[3] != 1 || !told || qilin::rt::peek32(fi + 0x0C) != 10 || punchout::called.size() != 1) {
        std::fprintf(stderr, "FAIL DVDClose of a file with a read in flight: the read not cancelled (-3) before it returns\n");
        ++failures;
    }
    punchout::called.clear();
    read_async(0x222);
    for (auto& work : punchout::posted) work(cpu);
    punchout::posted.clear();
    cpu.r[3] = fi; punchout::DVDClose(cpu);
    if (punchout::called != std::vector<std::pair<uint32_t, int32_t>>{{0x222, 4}} || qilin::rt::peek32(fi + 0x0C) != 0) {
        std::fprintf(stderr, "FAIL DVDClose of a file whose read has ended: the read not left as it ended\n");
        ++failures;
    }
    cpu.r[3] = 1, cpu.r[4] = fi;
    punchout::DVDFastOpen(cpu);
    if (cpu.r[3] != 1 || qilin::rt::peek32(fi + 0x20) != 0) {
        std::fprintf(stderr, "FAIL a newly opened file retained the last transfer count\n");
        ++failures;
    }
    qilin::rt::poke32(fi + 0x20, 32);
    cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = 0, cpu.r[8] = 2;
    punchout::DVDReadAsyncPrio(cpu);
    punchout::DVDGetDriveStatus(cpu);
    if (cpu.r[3] != 1 || qilin::rt::peek32(fi + 0x20) != 0) {
        std::fprintf(stderr, "FAIL an async read awaiting its interrupt reported stale status or count\n");
        ++failures;
    }
    for (auto& work : punchout::posted) work(cpu);
    punchout::posted.clear();
    punchout::DVDGetDriveStatus(cpu);
    if (cpu.r[3] != 0 || qilin::rt::peek32(fi + 0x20) != 4) {
        std::fprintf(stderr, "FAIL an async read's interrupt did not publish the final status and count\n");
        ++failures;
    }

    // A wipe's first file (art/NIS/Transitions/*.dict) is answered three frames after the ask, as no disc drive has it
    // in the frame that asks: there at once, the round's wipe after a rematch ended the black under the
    // HUD before the menu's background set it once more, and the fight stayed black. Any other file, its .data too, is
    // answered at once, and a wipe's too after half a second in which no frame is shown.
    {
        const std::string names("Art\0NIS\0Transitions\0wipe.dict\0face.data\0", 40);
        data = Bytes(6*12 + names.size()); data[0] = 1; put(data,8,6);
        put(data,12,0x01000000); put(data,16,0); put(data,20,6);      // Art/
        put(data,24,0x01000004); put(data,28,1); put(data,32,6);      // Art/NIS/
        put(data,36,0x01000008); put(data,40,2); put(data,44,5);      // Art/NIS/Transitions/
        put(data,48,20); put(data,52,0x20); put(data,56,4);           // Art/NIS/Transitions/wipe.dict
        put(data,60,30); put(data,64,0x30); put(data,68,4);           // Art/NIS/face.data
        std::copy(names.begin(), names.end(), data.begin() + 72);
        check(data, true, "the wipes' folder");
        fs::create_directories(folder / "files" / "Art" / "NIS" / "Transitions");
        { std::ofstream file(folder / "files" / "Art" / "NIS" / "Transitions" / "wipe.dict", std::ios::binary); file.write("WIPE", 4); }
        { std::ofstream file(folder / "files" / "Art" / "NIS" / "face.data", std::ios::binary); file.write("FACE", 4); }
        punchout::DVDInit(cpu);
        const auto answered = [&] {
            for (const auto& poll : punchout::polls) poll();
            for (auto& work : punchout::posted) work(cpu);
            punchout::posted.clear();
            return std::exchange(punchout::called, {}).size() == 1;
        };
        const auto ask = [&](uint32_t start) {
            punchout::called.clear();
            qilin::rt::poke32(fi + 0x30, start);
            read_async(0x333);
        };
        bool ok = true;
        ask(0x30);
        ok = answered() && ok;  // not a wipe's
        ask(0x20);
        for (int frame = 0; frame < 3; ++frame) ok = !answered() && ok, ++punchout::frames_shown;
        ok = answered() && std::memcmp(qilin::rt::guest_ptr(buffer), "WIPE", 4) == 0 && ok;
        ask(0x20);
        ok = !answered() && ok;
        punchout::gx::g_retraces_seen += 30;
        ok = answered() && ok;
        if (!ok) {
            std::fprintf(stderr, "FAIL a wipe's file is answered three frames after the ask (or half a second without any), others at once\n");
            ++failures;
        }
    }

    // A name with a letter outside ASCII (Windows-1252 on the disc, as a European disc's): read from
    // the file an extractor named in Unicode (Dolphin's "café.dat"), not through the system's code
    // page (Windows) or as bytes that are no UTF-8 (elsewhere), where it "wasn't there".
    {
        Bytes accented = Bytes(2*12 + 10); accented[0] = 1; put(accented,8,2);
        put(accented,16,0x40); put(accented,20,4);
        std::memcpy(accented.data()+24, "caf\xE9\x80.dat", 10);
        check(accented,true,"a name outside ASCII");
        { std::ofstream file(folder/"files"/qilin::native_path("caf\xC3\xA9\xE2\x82\xAC.dat"),std::ios::binary); file.write("CAFE",4); }
        bool read_ok = false;
        try { read_ok = punchout::read_file(cpu, 0x40, buffer, 4, 0) == 4 && std::memcmp(qilin::rt::guest_ptr(buffer), "CAFE", 4) == 0; }
        catch (const std::runtime_error&) {}
        if (!read_ok) {
            std::fprintf(stderr, "FAIL a disc file named outside ASCII isn't read from its Unicode name\n");
            ++failures;
        }
        fs::remove(folder/"files"/qilin::native_path("caf\xC3\xA9\xE2\x82\xAC.dat"));
        // (the table the tests below read, again)
        data = Bytes(4*12 + 24); data[0] = 1; put(data,8,4);
        put(data,16,0x10); put(data,20,5);
        put(data,24,6); put(data,28,0x12); put(data,32,8);
        put(data,36,12); put(data,40,0x12);
        std::memcpy(data.data()+48, "a.dat\0b.dat\0empty.dat", 22);
        check(data,true,"two packed files and an empty alias, again");
    }
    // A disconnected storage folder is different from a missing file on an available drive.
    {
        punchout::g_open_files.close_all();
        std::error_code moved;
        fs::rename(folder / "files", folder / "detached", moved);
        if (moved) {
            std::fprintf(stderr, "FAIL could not detach fixture folder\n");
            ++failures;
        } else {
            bool waiting_seen = false;
            std::error_code restored;
            std::thread back([&] {
                for (int i = 0; i < 400 && !waiting_seen; ++i) {
                    waiting_seen = punchout::disc_folder_away();
                    if (!waiting_seen) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                fs::rename(folder / "detached", folder / "files", restored);
            });
            bool read = false;
            try { read = punchout::read_file(cpu, 0x12, buffer, 8, 0) == 8; } catch (const std::runtime_error&) {}
            catch (...) { back.join(); throw; }
            back.join();
            if (!read || !waiting_seen || restored || punchout::disc_folder_away() ||
                std::memcmp(qilin::rt::guest_ptr(buffer), "BBBBBBBB", 8) != 0) {
                std::fprintf(stderr, "FAIL a disconnected disc folder did not resume correctly\n");
                ++failures;
            }
        }
    }
    // A missing-file report can be temporarily unwritable. A later read
    // retries logging, and the first successful append marks it as reported.
    fs::remove(folder/"files"/"b.dat");
    const fs::path log = folder/"missing-files.log";
    fs::create_directory(log);
#if defined(_WIN32)
    if (_putenv_s("PUNCHOUT_DEV_MISSING_FILES", log.string().c_str()) != 0) return 2;
#else
    if (setenv("PUNCHOUT_DEV_MISSING_FILES", log.c_str(), 1) != 0) return 2;
#endif
    const auto missing_read = [&] { return punchout::read_file(cpu, 0x12, buffer, 8, 0); };
    const bool blocked_read = missing_read() == 8;
    fs::remove(log);
    const bool retry_read = missing_read() == 8;
    const bool duplicate_read = missing_read() == 8;
    std::ifstream report(log);
    std::string line, extra;
    if (!blocked_read || !retry_read || !duplicate_read || !std::getline(report, line) || line != "b.dat" || std::getline(report, extra)) {
        std::fprintf(stderr, "FAIL missing-file report did not retry or was duplicated\n");
        ++failures;
    }
    const fs::path original_folder = folder;
#if defined(_WIN32)
    folder /= "invalid|folder";
#else
    folder /= std::string(5000, 'x');
#endif
    std::error_code status_error;
    (void)fs::status(folder/"files"/"b.dat", status_error);
    if (status_error) {
        bool failed = false;
        try { (void)missing_read(); } catch (const std::runtime_error&) { failed = true; }
        if (!failed) {
            std::fprintf(stderr, "FAIL a filesystem error was treated as a missing disc file\n");
            ++failures;
        }
    }
    folder = original_folder;

    // The drive's queue, as the SDK's: a read goes behind the one the drive is running (the first)
    // and every one waiting of its priority or a higher one, ahead of those of a lower one.
    {
        using Prios = std::deque<uint32_t>;
        const auto place = [](const Prios& q, uint32_t prio) { return punchout::drive_order_place(q, prio, [](uint32_t p) { return p; }); };
        Prios q;
        const auto ask = [&](uint32_t prio) { q.insert(q.begin() + static_cast<std::ptrdiff_t>(place(q, prio)), prio); };
        ask(3), ask(2), ask(3), ask(1), ask(2), ask(0);  // the first 3 is running when the others come
        if (q != Prios{3, 0, 1, 2, 2, 3} || place(Prios{}, 0) != 0 || place(Prios{2}, 0) != 1) {
            std::fprintf(stderr, "FAIL the drive's queue is not in the SDK's order (the running read, then by priority, then as asked):");
            for (const uint32_t p : q) std::fprintf(stderr, " %u", p);
            std::fprintf(stderr, "\n");
            ++failures;
        }
    }
    // The drive's files kept open: a file read again is taken from them, not opened again; two
    // readers of one file at once each have one; past eight the least recently used is closed; a
    // failed read's is dropped; all are closed on the idle close's close_all.
    {
        punchout::g_open_files.close_all();
        uint64_t opens = 0, reopens = 0;
        punchout::g_open_files.take_counts(opens, reopens);
        std::vector<fs::path> paths;
        for (int k = 0; k < 10; ++k) {
            paths.push_back(folder / ("keep" + std::to_string(k) + ".dat"));
            std::ofstream(paths.back(), std::ios::binary).write("KEEP", 4);
        }
        bool opened = false, ok = true;
        FILE* first = punchout::g_open_files.take(paths[0], opened);
        ok = ok && first && opened;
        FILE* second = punchout::g_open_files.take(paths[0], opened);  // (another reader of it meanwhile)
        ok = ok && second && opened && second != first;
        punchout::g_open_files.give_back(paths[0], first, false);
        punchout::g_open_files.give_back(paths[0], second, false);
        for (int k = 0; k < 3; ++k) {
            FILE* again = punchout::g_open_files.take(paths[0], opened);
            ok = ok && again && !opened;
            punchout::g_open_files.give_back(paths[0], again, false);
        }
        for (int k = 1; k < 10; ++k) {
            FILE* f = punchout::g_open_files.take(paths[size_t(k)], opened);
            ok = ok && f && opened;
            punchout::g_open_files.give_back(paths[size_t(k)], f, false);
        }
        const size_t kept = punchout::g_open_files.size();
        FILE* failed = punchout::g_open_files.take(paths[9], opened);
        ok = ok && failed && !opened;
        punchout::g_open_files.give_back(paths[9], failed, true);
        FILE* afresh = punchout::g_open_files.take(paths[9], opened);
        ok = ok && afresh && opened;
        punchout::g_open_files.give_back(paths[9], afresh, false);
        punchout::g_open_files.take_counts(opens, reopens);
        punchout::g_open_files.close_all();
        if (!ok || kept != punchout::OpenFiles::kMost || opens != 12 || reopens != 1 || punchout::g_open_files.size() != 0) {
            std::fprintf(stderr, "FAIL the drive's open files: %s, %zu kept (8 wanted), %llu opens (12 wanted), %llu of the file closed last (1 wanted)\n",
                         ok ? "taken as they should be" : "not taken as they should be", kept, static_cast<unsigned long long>(opens),
                         static_cast<unsigned long long>(reopens));
            ++failures;
        }
        for (const fs::path& p : paths) fs::remove(p);
    }
    return failures ? 1 : 0;
}
