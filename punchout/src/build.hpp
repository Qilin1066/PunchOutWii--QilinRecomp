// The build being run: every place in the game's code or data the runtime
// names comes from here, by its name (recomp/src/builds.cpp), never from a
// constant of its own (docs/runtime.md, "Builds: supported, described,
// unchecked").
//
//  - A supported build (R7PP01 revision 1, by main.dol's SHA-256): its
//    description as it stands; the lift found every place where the
//    description says (or it would have stopped).
//  - Any other build of the game (the USA's R7PE01, another revision): taken
//    unchecked, its places where the lift found them by their shape
//    (qilin/rt/lifted_build.hpp, build_record.cpp), its region the disc's.
//
// boot.cpp's load_game chooses it from main.dol and the lift's record before
// anything is provided or run; the tests choose the supported build
// (run_supported). Header-only. Runtime code: no std::format.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "builds.hpp"
#include "qilin/rt/lifted_build.hpp"
#include "qilin/rt/system.hpp"

namespace punchout::build {

struct Running {
    const qilin::Build* game = nullptr;            // the description whose places these are (the supported one)
    const qilin::Build* build = nullptr;           // this main.dol's own description; nullptr: unchecked
    const qilin::lifted::Build* record = nullptr;  // where the lift found the places (nullptr: none, the tests)
    char disc_id[7] = {};                          // the disc's (its header's), "R7PE01"
    unsigned revision = 0;
    const qilin::Region* region = nullptr;         // the disc's (qilin::region_of)

    // "supported", "described" or "experimental" (sdk_match.hpp)
    const char* standing() const { return !build ? "experimental" : build->checked() ? "supported" : "described"; }
    // The languages the disc has: its description's, else its region's.
    uint16_t languages() const {
        if (build) return build->languages;
        if (game && region == &qilin::region_of(game->disc_id)) return game->languages;
        return region ? region->languages : uint16_t(1u << 1);
    }
    uint8_t default_language() const {
        if (build) return build->default_language;
        if (game && region == &qilin::region_of(game->disc_id)) return game->default_language;
        return region ? region->default_language : uint8_t(1);
    }
    bool offers_language(unsigned code) const { return code < 16 && (languages() >> code & 1u) != 0; }
};

namespace detail {
inline Running g_running{};
inline bool g_chosen = false;
}  // namespace detail

inline void set_running(const Running& r) {
    detail::g_running = r;
    detail::g_chosen = true;
}
// The running build; stops if main.dol hasn't chosen one yet.
inline const Running& running() {
    if (!detail::g_chosen) qilin::rt::fatal(nullptr, "a place in the game was asked for before main.dol chose its build");
    return detail::g_running;
}
inline bool chosen() { return detail::g_chosen; }
// The tests (and tools that run no disc): the supported build of `disc_id`, its description as it stands.
inline void run_supported(std::string_view disc_id = "R7PP01") {
    Running r;
    for (const qilin::Build& b : qilin::builds())
        if (b.checked() && b.disc_id == disc_id) r.game = r.build = &b;
    if (!r.game) qilin::rt::fatal(nullptr, "no supported build %.*s", int(disc_id.size()), disc_id.data());
    std::memcpy(r.disc_id, r.game->disc_id.data(), std::min<size_t>(6, r.game->disc_id.size()));
    r.revision = r.game->revision;
    r.region = &qilin::region_of(r.game->disc_id);
    set_running(r);
}

// The address of a place in the running build; 0 when it has none (a place
// only a feature needs, not found in an unchecked build).
inline uint32_t find(std::string_view place) {
    const Running& r = running();
    if ((!r.build || !r.build->checked()) && r.record) return r.record->symbol(place);
    return r.game->address(place);
}
// The same, stopping when it has none: for what the runtime can't do without.
inline uint32_t at(std::string_view place) {
    const uint32_t a = find(place);
    if (!a) {
        const std::string name(place);
        qilin::rt::fatal(nullptr, "%s (%s build): no address for %s (recomp/src/builds.cpp, or the lift's build_record.cpp)",
                         running().disc_id, running().standing(), name.c_str());
    }
    return a;
}

// A native replacement, by the place it replaces.
struct Native {
    const char* place;            // builds.cpp's name
    qilin::rt::Replacement fn;
    const char* label = nullptr;  // for messages; nullptr: the place's name
};

// The natives at the running build's addresses (kept in `out`, which the span shows).
inline std::span<const qilin::rt::Provided> resolve(std::span<const Native> natives, std::vector<qilin::rt::Provided>& out) {
    out.clear();
    for (const Native& n : natives) out.push_back({at(n.place), n.label ? n.label : n.place, n.fn});
    return out;
}

}  // namespace punchout::build
