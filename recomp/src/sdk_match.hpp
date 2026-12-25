// The SDK matcher: where each place the runtime uses (builds.hpp: the SDK's
// functions and variables, and the few of the game's own) sits in a
// main.dol, found at lift time by its shape, so a build of the game this
// project has never run (another region, another revision) gets its own
// addresses rather than the supported build's. Ported from Wii Sports +
// Wii Play QilinRecomp's (the same design; its rows and pins come from the
// descriptions in builds.cpp here rather than a table of their own).
//
// The shapes are sdk_fingerprints.inc (tools/analysis/sdk_fingerprints.py,
// from builds.cpp and the supported disc): for each function of each
// supported build, its length in words and a hash of its code with the
// relocated fields masked out, and for one whose shape isn't unique, its
// distance from the nearest unique functions. A shape found exactly once in
// the main.dol is that function; one next to a found function is checked
// where the distance says. Variables come from the code of the functions that
// use them (a recipe each, worked out by the script from the supported
// build); a site (a call's return address) is at the same offset in its
// function; what __start sets up comes from __start's own shape (find_boot).
//
// A supported build (by its main.dol's SHA-256) must come out exactly as its
// description says; any other build of the game is taken unchecked. Whatever
// the game needs and isn't found is named; what only a feature needs
// (Place::optional) is listed apart.
//
// Developer tool code: std::format is fine here.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "builds.hpp"
#include "dol.hpp"

namespace qilin::sdk {

struct Shape {
    unsigned build;  // the index in builds() of the description it came from
    std::string_view name;
    uint32_t words;
    uint64_t hash;
    std::string_view before;  // a unique function before it ("": none) and how far back
    uint32_t before_distance;
    std::string_view after;   // and after it
    uint32_t after_distance;
};
struct Variable {
    std::string_view name, function, recipe;  // recipe: "pair:N", "pair-after:WORD:N", or "sda" (sdk_match.cpp's run_recipe)
};
struct Source {
    unsigned build;
    std::string_view id, sha256;  // the main.dol the shapes were taken from
};
struct Fingerprints {
    std::span<const Build> builds;
    std::span<const Source> sources;
    std::span<const Shape> shapes;
    std::span<const Variable> variables;
};
// The generated ones (sdk_fingerprints.inc) over builds().
const Fingerprints& fingerprints();

// A Broadway word with its relocated fields masked out (sdk_fingerprints.py's mask_word).
uint32_t mask_word(uint32_t word);
// The hash of a run of masked words (sdk_fingerprints.py's poly).
uint64_t hash_words(std::span<const uint32_t> masked);
// A variable's recipe run on the function at `start`; 0 if it gives nothing.
uint32_t run_recipe(const Dol& dol, uint32_t sda, uint32_t start, std::string_view recipe);

struct Result {
    std::string problem;            // why nothing could be matched (a game this tool has no description of)
    const Build* game = nullptr;    // the game's supported description, whose places these are
    const Build* build = nullptr;   // the supported or described build this main.dol is, if any
    std::vector<std::pair<std::string_view, uint32_t>> found;  // every place, in order (0: not found)
    std::vector<std::string_view> missing;                    // what the game needs and wasn't found
    std::vector<std::string_view> absent;                     // what only a feature needs and wasn't found
    std::vector<std::string> disagree;                         // where a known build's description says otherwise
    bool ok() const { return problem.empty() && missing.empty() && disagree.empty(); }
    uint32_t operator[](std::string_view name) const;
    // "supported", "described" or "experimental"
    std::string_view standing() const { return !build ? "experimental" : build->checked() ? "supported" : "described"; }
};
// Match `dol` (with that SHA-1 of its file) for the game whose disc ID is `game_id`.
Result match(const Dol& dol, std::string_view sha1, std::string_view game_id, const Fingerprints& data = fingerprints());

// What __start (the entry point) gives: __init_registers' stack and small-data bases, __init_data's
// tables, and the calls it ends with (__init_user, main, exit). 0 where its shape isn't found.
struct Boot {
    uint32_t start = 0;  // __start: the entry point
    uint32_t stack_top = 0, sda_base = 0, sda2_base = 0, rom_copy_info = 0, bss_init_info = 0;
    uint32_t init_user = 0, main = 0, exit = 0;
    bool complete() const { return stack_top && sda_base && sda2_base && rom_copy_info && bss_init_info && init_user && main && exit; }
    std::string missing() const;  // the names of what wasn't found, comma separated
    // By its place's name (builds.cpp's Found::start_up ones; __start is the entry point): 0 if none.
    uint32_t place(std::string_view name) const;
};
Boot find_boot(const Dol& dol);

}  // namespace qilin::sdk
