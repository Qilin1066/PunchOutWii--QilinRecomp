// What `qilin lift` records of the main.dol it lifted, in the build_record.cpp
// it writes beside the lifted code (recomp/src/main.cpp): the file's hashes,
// the disc's ID and revision (its sys/boot.bin), whether it is a supported
// build, one described from a map, or one taken unchecked, the start-up
// addresses __start gives, and where each SDK function and variable the
// runtime uses was found by its shape (recomp/src/sdk_match.hpp).
//
// The runtime chooses its description of the game by it and takes the
// addresses of an unchecked build from it (Punch-Out!!: punchout/src/build.hpp,
// boot.cpp). A program linked without lifted code (tools/player-kit/link_check.cpp,
// the tests) has none: recorded() is false and the description in the source
// (recomp/src/builds.cpp) is used, as before.
//
// The same file in each of the family's Wii projects. Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <string_view>

namespace qilin::lifted {

struct Symbol {
    const char* name;
    uint32_t address;  // 0: not in this game
};

struct Boot {
    uint32_t stack_top, sda_base, sda2_base, rom_copy_info, bss_init_info, init_user, main, exit;
};

struct Build {
    const char* dol_sha256;  // lower-case hex
    const char* dol_sha1;
    const char* disc_id;     // "RSPE01"; "" when the lift had no disc header (nothing else is recorded then)
    unsigned disc_revision;
    const char* standing;    // "supported", "described" or "experimental" (sdk_match.hpp)
    Boot boot;               // 0 where __start's shape wasn't found
    const Symbol* symbols;
    unsigned symbol_count;

    bool recorded() const { return disc_id && *disc_id; }
    // A symbol's address; 0 if the game has none.
    uint32_t symbol(std::string_view name) const {
        for (unsigned i = 0; i < symbol_count; ++i)
            if (name == symbols[i].name) return symbols[i].address;
        return 0;
    }
};

// The lifted program's record, once its main.cpp has handed it over (before main runs); nullptr before.
inline const Build* g_build = nullptr;
inline const Build* build() { return g_build && g_build->recorded() ? g_build : nullptr; }

}  // namespace qilin::lifted
