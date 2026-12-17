// `qilin identify <extracted disc folder> --json [--build <title>]`: what the
// player's game folder is, for the launcher (tools/player-kit/launcher), as
// the contract every project's recompiler keeps (ADOPTING.md there). One
// JSON object on standard output:
//
//   {"ok": true|false, "title": "...", "id": "...", "version": "...", "checked": true|false, "plan": "...", "message": "..."}
//
// and the exit code: 0 when it is the supported build (`--build`'s, or any
// this port knows without it), or an unchecked build of the same game
// (another region's, another revision's: builds.hpp) whose places the
// runtime uses are all found by their shape (sdk_match.hpp) and that has a
// library plan of its own (data/<ID>_<revision>/plan.tsv, "plan"; "checked"
// false); 3 when it can be read but isn't (the message names what it is, its
// main.dol's SHA-256 and SHA-1, and what's needed: the USA disc, R7PE01, is
// recognised but needs its plan), 2 when it can't be read at all. The
// message is a plain sentence for the player.
//
// Here the input is the folder Dolphin extracts a Wii disc into: sys/main.dol
// (whose SHA-256 names the build, dol.cpp's known builds), sys/boot.bin (the
// disc ID and the game's name), disc/header.bin (the disc's revision: the
// partition's own boot.bin says 0 on revision 1 discs), sys/fst.bin and
// files/ (what the game reads). Nothing is written.
#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "dol.hpp"

namespace qilin {

struct Identity {
    int code = 2;  // 0, 3 or 2, as above
    bool ok = false;
    std::string title, id, version, message;
    bool checked = false;  // a supported build, by main.dol's SHA-256 (an image's header: its disc ID and revision)
    std::string plan;      // the library plan it is lifted with: "R7PP01" (data/R7PP01), "R7PE01_00"; "" for none
};

// A disc header's first bytes (sys/boot.bin, disc/header.bin): "R7PP01", the
// revision (byte 7), the game's name (from 0x20).
struct DiscHeader {
    std::string id;
    unsigned revision = 0;
    std::string title;
};
std::optional<DiscHeader> read_disc_header(const std::filesystem::path& file);

// The library plans this qilin was built with (data/*/plan.tsv's folders: CMakeLists.txt's QILIN_PLANS).
std::span<const std::string_view> planned_builds();

// `want` is a known build's title ("Punch-Out!! (Europe, Australia)"), or
// empty for any; `builds` the builds this port knows, `plans` the library
// plans there are (the tests give their own).
Identity identify(const std::filesystem::path& input, std::string_view want, std::span<const KnownBuild> builds,
                  std::span<const std::string_view> plans);
inline Identity identify(const std::filesystem::path& input, std::string_view want, std::span<const KnownBuild> builds) {
    return identify(input, want, builds, planned_builds());
}
inline Identity identify(const std::filesystem::path& input, std::string_view want) { return identify(input, want, known_builds()); }

std::string to_json(const Identity& identity);

}  // namespace qilin
