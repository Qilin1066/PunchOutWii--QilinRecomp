// Booting the game: main.dol into MEM1, the boot information the disc loader
// leaves in low memory, then what __start does, natively (the plan replaces
// the start-up code: docs/code-analysis.md). Which build main.dol is, and so
// where everything the runtime names is, is chosen here (build.hpp).
#include "qilin/rt/report.hpp"
#include "boot.hpp"
#include "disc_folder.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "build.hpp"
#include "dol.hpp"
#include "os.hpp"
#include "threads.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/system.hpp"

namespace punchout {
namespace rt = qilin::rt;

namespace {

// The disc header's first 0x20 bytes (its ID, version and magic): all the boot information needs
// of sys/boot.bin. Only those are read, so a wrong or damaged file there is neither loaded whole
// nor taken for the header when a read fails part way.
std::array<uint8_t, 0x20> read_disc_header(const std::filesystem::path& p, const qilin::lifted::Build* lifted) {
    std::array<uint8_t, 0x20> header{};
    FILE* f = rt::open_file(p, "rb");
    if (!f)
        rt::fatal(nullptr, "cannot open %s: the game folder needs the whole extracted disc (sys/ and files/)",
                  qilin::utf8_path(p).c_str());
    const size_t got = std::fread(header.data(), 1, header.size(), f);
    const bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed) rt::fatal(nullptr, "cannot read %s (the drive it is on stopped answering?)", qilin::utf8_path(p).c_str());
    if (got < header.size()) rt::fatal(nullptr, "%s is too short to be a disc's header: extract the disc again", qilin::utf8_path(p).c_str());
    // Another region's disc said as such (disc_folder.hpp), not as a damaged header; but not the
    // disc the program was lifted from (an unchecked build of the game: build.hpp).
    const bool lifted_from_it = lifted && std::string_view(lifted->disc_id) == std::string_view(reinterpret_cast<const char*>(header.data()), 6);
    const std::string_view lifted_id = lifted && lifted->recorded() ? std::string_view(lifted->disc_id) : std::string_view("R7PP01");
    if (const std::string problem = disc_header_problem(qilin::utf8_path(p), header, lifted_id); !problem.empty() && !lifted_from_it)
        rt::fatal(nullptr, "%s", problem.c_str());
    return header;
}

// Low memory as the Wii's boot program, IOS53 and the disc's apploader leave
// it for a retail console. The values are Dolphin's (Boot_BS2Emu.cpp,
// IOS/VersionInfo.cpp: hardware observations, GPL-2.0-or-later; facts only,
// docs/prior-art.md). The OS replacements own the OS's own state, so these
// matter for code that reads them directly: lifted code reads only the bus
// clock (docs/runtime-analysis.md).
void write_boot_info(std::span<const uint8_t> disc_header, const qilin::Region& region) {
    std::memcpy(rt::guest_ptr(0x80000000u), disc_header.data(), 0x20);  // disc ID, version, magic
    rt::poke32(0x80000020u, 0x0D15EA5Eu);  // boot magic
    rt::poke32(0x80000024u, 1);
    rt::poke32(0x80000028u, 0x01800000u);  // MEM1 size
    rt::poke32(0x8000002Cu, 0x00000023u);  // console type: retail Wii (RVL retail 3)
    rt::poke32(0x80000030u, 0);            // arena low: none, so OSInit uses the linker's
    rt::poke32(0x80000034u, 0x817FEC60u);  // arena high
    rt::poke32(0x800000ECu, 0x81800000u);  // debug monitor: none (top of MEM1)
    rt::poke32(0x800000F0u, 0x01800000u);  // simulated memory size
    rt::poke32(0x800000F4u, 0);            // BI2: none (no debugger, no arguments)
    rt::poke32(0x800000F8u, 0x0E7BE2C0u);  // bus clock, 243 MHz
    rt::poke32(0x800000FCu, 0x2B73A840u);  // CPU clock, 729 MHz
    rt::poke32(0x800000CCu, region.pal ? 1 : 0);  // video: PAL 1, NTSC 0, as the disc's region's console (the IPL's VI set-up)
    rt::poke32(0x800030D8u, 0xFFFFFFFFu);
    rt::poke16(0x800030E0u, 0);            // PADInit
    rt::poke16(0x800030E6u, 0x8201);
    rt::poke32(0x80003100u, 0x01800000u);  // MEM1 physical and simulated size, end, arena
    rt::poke32(0x80003104u, 0x01800000u);
    rt::poke32(0x80003108u, 0x81800000u);
    rt::poke32(0x8000310Cu, 0);
    rt::poke32(0x80003110u, 0x81800000u);
    rt::poke32(0x80003118u, 0x04000000u);  // MEM2, as IOS53 leaves it
    rt::poke32(0x8000311Cu, 0x04000000u);
    rt::poke32(0x80003120u, 0x93600000u);
    rt::poke32(0x80003124u, 0x90000800u);  // MEM2 arena
    rt::poke32(0x80003128u, 0x935E0000u);
    rt::poke32(0x80003130u, 0x935E0000u);  // IPC buffer
    rt::poke32(0x80003134u, 0x93600000u);
    rt::poke32(0x80003138u, 0x00000011u);  // Hollywood revision
    rt::poke32(0x80003140u, 0x0035161Fu);  // IOS53 version
    rt::poke32(0x80003144u, 0x00030110u);
    rt::poke32(0x80003148u, 0x93600000u);  // IOS's reserved MEM2
    rt::poke32(0x8000314Cu, 0x93620000u);
    rt::poke32(0x80003158u, 0x0000FF01u);  // RAM vendor
    rt::poke8(0x8000315Cu, 0x80);          // boot flag
    rt::poke16(0x8000315Eu, 0x0113);       // boot program version
    std::memcpy(rt::guest_ptr(0x80003180u), disc_header.data(), 4);  // game ID, kept for the OS's check
    rt::poke32(0x80003184u, 0x80000000u);
}

}  // namespace

void load_game(const std::filesystem::path& folder) {
    set_game_folder(folder);
    // The header first: another region's disc is named as such, where main.dol's SHA-256 below
    // could only say it isn't the supported build. (The disc the program was lifted from is let
    // through: an unchecked build of the game.)
    const qilin::lifted::Build* lifted = qilin::lifted::build();
    const auto header = read_disc_header(folder / "sys" / "boot.bin", lifted);
    const auto dol_path = folder / "sys" / "main.dol";
    auto dol = qilin::Dol::load(dol_path);
    if (!dol) rt::fatal(nullptr, "%s: %s", qilin::utf8_path(dol_path).c_str(), dol.error().c_str());
    // The build: main.dol's description by its SHA-256 (a supported build), else, for the main.dol the
    // program was lifted from, the game's description with the places the lift found by their shape
    // (an unchecked build). The program runs only the main.dol it was lifted from.
    build::Running running;
    std::memcpy(running.disc_id, header.data(), 6);
    running.region = &qilin::region_of(running.disc_id);
    running.build = qilin::build_for(dol->sha256, lifted ? lifted->dol_sha1 : "");
    running.record = lifted;
    if (lifted && dol->sha256 != lifted->dol_sha256)
        rt::fatal(nullptr, "%s isn't the main.dol this program was built from (disc %s, SHA-256 %s): its SHA-256 is %s. Build the game "
                  "again from this disc's folder (the launcher does so when the disc changes)",
                  qilin::utf8_path(dol_path).c_str(), lifted->disc_id, lifted->dol_sha256, dol->sha256.c_str());
    if (running.build) {
        running.game = running.build->checked() ? running.build : qilin::game_of(running.build->disc_id);
        running.revision = running.build->revision;
    } else if (lifted) {
        running.game = qilin::game_of(lifted->disc_id);
        running.revision = lifted->disc_revision;
        if (std::string_view(lifted->standing) == "supported")  // (a description changed since the lift)
            rt::fatal(nullptr, "%s: the lift took it for a supported build, which the program doesn't know: lift it again",
                      qilin::utf8_path(dol_path).c_str());
    }
    if (!running.game)
        rt::fatal(nullptr, "%s isn't the supported build (Punch-Out!! PAL Rev 1, R7PP01): SHA-256 %s. The disc is the PAL one: "
                  "another revision of it (Dolphin shows a disc's revision on the Info tab of its Properties), or a changed main.dol",
                  qilin::utf8_path(dol_path).c_str(), dol->sha256.c_str());
    build::set_running(running);
    std::string languages;
    for (unsigned code = 0; code < 16; ++code)
        if (running.offers_language(code)) languages += (languages.empty() ? "" : " ") + std::to_string(code);
    rt::log("build: %s revision %u, a%s %s build (%s%s); console: %s, %s, languages %s", running.disc_id, running.revision,
            running.build ? "" : "n", running.standing(), std::string(running.game->title).c_str(),
            running.build ? "" : ", its places found by their shape when it was lifted", running.region->name,
            running.region->eurgb60 ? "PAL at 60 Hz (EuRGB60)" : running.region->pal ? "PAL" : "NTSC (60 Hz)", languages.c_str());
    // The image covers every section and the BSS; bytes outside the sections are zero.
    std::memcpy(rt::guest_ptr(dol->base()), dol->image().data(), dol->image().size());

    write_boot_info(header, *running.region);
}

[[noreturn]] void start_game() {
    rt::Cpu c = rt::new_cpu();
    rt::set_thread_cpu(&c);  // for a crash report's call stack
    init_threads(c);
    // __init_registers: the stack and the two small-data bases.
    c.r[1] = build::at("_stack_addr");
    c.r[2] = build::at("_SDA2_BASE_");
    c.r[13] = build::at("_SDA_BASE_");
    // __init_hardware (FP on, paired singles on, FPRs and caches cleared) has
    // nothing left to do: the Cpu starts zeroed, with both on.
    // The outermost frame: a back chain and LR of -1 end the stack.
    c.r[1] -= 8;
    rt::poke32(c.r[1], 0xFFFFFFFFu);
    rt::poke32(c.r[1] + 4, 0xFFFFFFFFu);
    // __init_data: copy each ROM section to its address (none moves in a DOL),
    // zero each BSS range.
    for (uint32_t e = build::at("__rom_copy_info"); rt::peek32(e + 8) != 0; e += 12) {
        const uint32_t rom = rt::peek32(e), to = rt::peek32(e + 4), size = rt::peek32(e + 8);
        if (rom != to) std::memmove(rt::guest_ptr(to), rt::guest_ptr(rom), size);
    }
    for (uint32_t e = build::at("__bss_init_info"); rt::peek32(e + 4) != 0; e += 8)
        std::memset(rt::guest_ptr(rt::peek32(e)), 0, rt::peek32(e + 4));
    rt::poke32(0x80000044u, 0);  // the debugger's exception mask
    // DBInit, OSInit: native (os.cpp). No debugger, so no MetroTRK.
    rt::call(c, build::at("DBInit"));
    rt::call(c, build::at("OSInit"));
    // __check_pad3 resets when the buttons that ask for it are held at boot: none are.
    rt::call(c, build::at("__init_user"));  // static constructors
    c.r[3] = 0;                 // argc
    c.r[4] = 0;                 // argv
    rt::call(c, build::at("main"));
    rt::call(c, build::at("exit"));  // exit(main's result)
    rt::fatal(&c, "exit returned");
}

}  // namespace punchout
