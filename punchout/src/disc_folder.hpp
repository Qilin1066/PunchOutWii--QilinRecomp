// The extracted disc's folder the player names (main.cpp's argument), as the
// game needs it: the folder holding sys/main.dol, sys/boot.bin, sys/fst.bin
// and files/. The launcher takes the folder Dolphin's Extract Entire Disc made
// or the DATA partition folder inside it (README.md); started by hand, the game
// takes the same, and its sys folder too, and says what is wrong with anything
// else, in words that say what to do, rather than stopping at the first file
// it can't open (a disc image given as the folder said "cannot open
// .../sys/main.dol").
//
// Then the disc's header (sys/boot.bin): which disc it is, said in words that tell the player
// what to do (another region's Punch-Out!!), before main.dol's SHA-256 (boot.cpp), which can
// only say "not the supported build". (From Wii Fit QilinRecomp's.)
//
// Header-only: no runtime, so punchout/tests/disc_folder_test.cpp checks it alone.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <string>
#include <system_error>

#include "qilin/disc_assets.hpp"
#include "qilin/path.hpp"

namespace punchout {

struct DiscFolder {
    std::filesystem::path folder;  // the disc's root (sys/, files/), when found
    std::string note;              // for the log: when that isn't the folder given
    std::string problem;           // what is wrong, and what to do: empty when found
};

namespace disc_folder_detail {
inline bool is_file(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec);
}
inline bool is_folder(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_directory(p, ec);
}
// What the folder lacks of an extracted disc: empty if nothing.
inline std::string missing(const std::filesystem::path& root) {
    std::string out;
    for (const char* f : {"sys/main.dol", "sys/boot.bin", "sys/fst.bin"})
        if (!is_file(root / qilin::native_path(f))) out += std::string(out.empty() ? "" : ", ") + f;
    if (!is_folder(qilin::disc_assets(root))) out += std::string(out.empty() ? "" : ", ") + "files/";
    return out;
}
inline std::string lower(std::string s) {
    for (char& c : s) c = c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c;
    return s;
}
constexpr const char* kHowToExtract =
    "Choose the disc image in the launcher (it unpacks .rvz and .wia images itself, and the others with Dolphin's disc tool), "
    "or extract it in Dolphin: right-click the game, "
    "Properties, the Filesystem tab, right-click the disc, Extract Entire Disc. Then give the folder that holds sys and "
    "files (or the DATA folder inside it).";
}  // namespace disc_folder_detail

inline DiscFolder find_disc_folder(std::filesystem::path given) {
    using namespace disc_folder_detail;
    const std::string shown = qilin::utf8_path(given);
    if (!given.has_filename() && given.has_relative_path()) given = given.parent_path();  // ("disc/sys/": its sys)
    std::error_code ec;
    const auto status = std::filesystem::status(given, ec);
    if (status.type() == std::filesystem::file_type::not_found)
        return {{}, {}, shown + " doesn't exist: give the folder you extracted the disc to. " + kHowToExtract};
    if (status.type() == std::filesystem::file_type::regular) {
        const std::string ext = lower(qilin::utf8_path(given.extension()));
        static constexpr std::array<const char*, 8> kImages = {".iso", ".wbfs", ".rvz", ".wia", ".gcz", ".ciso", ".nkit", ".wad"};
        for (const char* image : kImages)
            if (ext == image) return {{}, {}, shown + " is a disc image: the game runs from the disc's files, extracted. " + kHowToExtract};
        // sys/main.dol itself: its disc is two folders up.
        if (lower(qilin::utf8_path(given.filename())) == "main.dol" && lower(qilin::utf8_path(given.parent_path().filename())) == "sys") {
            const std::filesystem::path root = given.parent_path().parent_path();
            if (missing(root).empty()) return {root, "disc: " + qilin::utf8_path(root) + " (the disc that " + shown + " is in)", {}};
        }
        return {{}, {}, shown + " is a file: give the folder you extracted the disc to. " + kHowToExtract};
    }
    if (!is_folder(given)) return {{}, {}, shown + " can't be read" + (ec ? " (" + ec.message() + ")" : std::string()) + ". " + kHowToExtract};
    const std::string lacks = missing(given);
    if (lacks.empty()) return {given, {}, {}};
    // The DATA partition's folder inside what Dolphin (or wit) extracted from the whole disc, or
    // the disc's own sys folder.
    for (const std::filesystem::path& root : {given / "DATA", given / "data", given.parent_path()}) {
        if (root == given.parent_path() && lower(qilin::utf8_path(given.filename())) != "sys") continue;
        if (is_folder(root) && missing(root).empty())
            return {root, "disc: " + qilin::utf8_path(root) + " (inside or around " + shown + ", the folder given)", {}};
    }
    return {{}, {}, shown + " isn't an extracted disc: it has no " + lacks + ". " + kHowToExtract};
}

// What is wrong with `header` (sys/boot.bin, shown as `shown`): empty if it is the disc ID the
// program was lifted from (`lifted_id`: the supported R7PP01, or an unchecked build of the game,
// such as the USA's R7PE01, lifted from its own disc). (R7PP01's revision byte reads 0 on the
// revision 1 disc too, so only main.dol's SHA-256 tells the two revisions apart: boot.cpp.)
inline std::string disc_header_problem(const std::string& shown, std::span<const uint8_t> header,
                                       std::string_view lifted_id = "R7PP01") {
    if (header.size() < 0x20) return shown + " is too short to be a disc's header: extract the disc again";
    std::string id(reinterpret_cast<const char*>(header.data()), 6);
    for (char& ch : id)
        if (static_cast<unsigned char>(ch) < 0x20 || static_cast<unsigned char>(ch) > 0x7E) ch = '?';
    if (lifted_id.empty()) lifted_id = "R7PP01";
    const std::string want = lifted_id == "R7PP01" ? std::string("Punch-Out!! (Europe and Australia, R7PP01, revision 1)")
                                                   : "Punch-Out!! (disc " + std::string(lifted_id) + ")";
    if (id == lifted_id) return {};
    if (id.compare(0, 3, "R7P") == 0) {
        const char* region = id[3] == 'E' ? "North America" : id[3] == 'J' ? "Japan" : id[3] == 'K' ? "Korea"
                           : id[3] == 'P' ? "Europe and Australia" : "another region";
        return shown + " is Punch-Out!! from " + region + " (disc " + id + "): this game was recompiled from " + want +
               "'s code; recompile it from this disc to play it";
    }
    return shown + " isn't Punch-Out!!'s disc: its header says " + id + "; this game was recompiled from " + want;
}

}  // namespace punchout
