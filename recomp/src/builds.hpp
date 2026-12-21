// The builds of the game this port knows: one description per main.dol,
// holding every value that belongs to one build rather than to the game
// (docs/runtime.md, "Builds: supported, described, unchecked"). The lifter
// and the runtime take the game's addresses only from here, or from where the
// lift found them by their shape (sdk_match.hpp), never from constants of
// their own.
//
//  - Supported (checked): its main.dol's SHA-256 is recorded, and the port is
//    known to play it. R7PP01 revision 1, Europe and Australia.
//  - Described: a build described from a decompilation's map without its disc
//    here. Punch-Out!! has no decompilation: none so far (the field is kept,
//    as Wii Sports' has one).
//  - Unchecked: any other build of the game (the USA's R7PE01, Japan's
//    R7PJ01, another revision). Its places are the supported description's,
//    found again in its own main.dol by their shape at lift time
//    (sdk_match.hpp); whatever isn't found is named and the lift stops.
//
// Its region (the console's area, its video, its languages) is the disc's,
// from the fourth letter of its game ID (region_of), never assumed to be
// Europe's. Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace qilin {

class Dol;

// How a place is found in another build's main.dol (sdk_match.hpp), and
// checked in the description's own (verify_build).
enum class Found : uint8_t {
    shape,     // a function: by the shape of its code
    start_up,  // what __start sets up and calls (sdk_match.hpp's find_boot)
    witness,   // data: from the code of the function `witness` (a recipe, sdk_fingerprints.inc)
    site,      // an address inside the function `witness` (a call's return address): at the same offset
};

// A place in the build: a function (its first instruction), a datum, or a
// place inside a function. SDK places carry the SDK's names; the game's own
// (Next Level Games' engine, the C library's debugger hooks) have no symbols
// and are named here for what they do.
struct Place {
    std::string_view name;
    uint32_t address;
    bool code;
    Found found;
    std::string_view witness = {};  // Found::witness and Found::site: the function (another place)
    // Only a feature needs it (pictures between frames, a developer check, a
    // fast path): a build without it runs with that off. Anything else not
    // found stops the lift.
    bool optional = false;
};

// An SDK routine lifted with a native fast path (native_memory.hpp): used
// only where the build's routine has the bytes recorded (otherwise it is
// lifted plainly). Its address is the place's in the build being lifted.
struct MemoryRoutine {
    std::string_view place;
    uint32_t size;
    std::string_view digest;  // SHA-256 of its bytes
    const char* helper;       // the try_native_ function the lifter calls
};

// The console the disc is for, by the fourth letter of its game ID (as Wii
// Sports' area_of): what SCGetProductArea, VIGetTvFormat and SCGetEuRgb60Mode
// report and the boot program leaves in low memory, and the languages a disc
// of that region has when its description doesn't say. Every region's
// retrace runs at 60 Hz: a European console in EuRGB60, as a modern
// television takes it.
enum class Area : uint8_t { japan, usa, europe, korea };
struct Region {
    Area area;
    const char* name;           // "Europe"
    uint32_t product_area;      // SC_PRODUCT_AREA_*: Japan 0, USA 1, Europe 2, Korea 7
    bool pal;                   // the boot program's video mode (0x800000CC): PAL 1, NTSC 0
    bool eurgb60;               // SCGetEuRgb60Mode 1, VIGetTvFormat VI_EURGB60 (5); else VI_NTSC (0)
    uint16_t languages;         // SC language codes, one bit each (1 << code): 0 Japanese, 1 English, 2 German,
                                // 3 French, 4 Spanish, 5 Italian, 6 Dutch, 9 Korean
    uint8_t default_language;   // when the settings' language is one the disc hasn't
};
const Region& region_of(std::string_view disc_id);

struct Build {
    std::string_view disc_id;  // "R7PP01"
    unsigned revision;
    std::string_view title;
    std::string_view sha256;  // of main.dol; empty: not supported (described)
    std::string_view sha1;    // of main.dol, as a decompilation records it; may be empty
    std::string_view source;  // where the description comes from, for messages
    std::span<const Place> places;
    std::span<const MemoryRoutine> memory_routines;
    std::string_view plan;    // its library plan (qilin lift --plan), in the source tree
    uint16_t languages;       // the disc's languages (Region::languages' codes)
    uint8_t default_language;

    bool checked() const { return !sha256.empty(); }
    bool offers_language(unsigned code) const { return code < 16 && (languages >> code & 1u) != 0; }
    const Place* place(std::string_view name) const;
    // The address of a place; 0 when the description has none.
    uint32_t address(std::string_view name) const;
};

// The three letters of a game ID that name the game in every region ("R7P" of R7PP01, R7PE01).
inline std::string_view family(std::string_view id) { return id.substr(0, 3); }

// Every build described, the supported ones first.
std::span<const Build> builds();
// The description of main.dol by its hashes (lower-case hex): the supported
// build with this SHA-256, else the described one with this SHA-1; nullptr if
// neither.
const Build* build_for(std::string_view sha256_hex, std::string_view sha1_hex);
// The supported description of the game with this disc ID, in any region (its
// family's first): what an unchecked build of it is taken as. nullptr: no
// build of that game is described.
const Build* game_of(std::string_view disc_id);

// The game's save folder on the flash: one for every region's disc, the
// supported build's title (/title/00010000/<its first four letters in hex>),
// so a save carries over from one release to another (nand.cpp).
std::string shared_title_folder(std::string_view disc_id);
// The disc's own home, as NANDGetHomeDir tells the game: /title/00010000/<hex>/data.
std::string home_folder(std::string_view disc_id);

// Checks what the build's own code can confirm of a description:
//  - __init_registers' lis/ori pairs set r1, r2 and r13 to _stack_addr,
//    _SDA2_BASE_ and _SDA_BASE_;
//  - __start has a bl (exit: a b) to each of DBInit, OSInit, __init_user, main and exit;
//  - every code place is a function's first instruction (is_function: the
//    lifter's function discovery, or the lifted program's table);
//  - every data place with a witness is referred to by the witness's code
//    (a lis/addi, lis/ori or lis/load-store pair, or an r13/r2-relative one);
//  - every site is inside its function, just after a call.
// Empty if all agree, else what doesn't, one line each.
std::string verify_build(const Build& build, const Dol& dol, const std::function<bool(uint32_t)>& is_function);

}  // namespace qilin
