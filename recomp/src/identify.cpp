// `qilin identify` (identify.hpp). Developer tool code: std::format is fine here.
#include "identify.hpp"

#include "builds.hpp"
#include "compressed_disc.hpp"
#include "qilin/disc_assets.hpp"
#include "qilin/rt/file.hpp"
#include "sdk_match.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <system_error>
#include <vector>

// The library plans' folders under data/, comma separated (CMakeLists.txt).
#ifndef QILIN_PLANS
#define QILIN_PLANS ""
#endif

namespace qilin {

namespace fs = std::filesystem;

namespace {

// A file's bytes, at most `limit` of them; nothing if it can't be read.
std::optional<std::vector<uint8_t>> read_bytes(const fs::path& file, size_t limit) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return std::nullopt;
    std::ifstream f(file, std::ios::binary);
    if (!f) return std::nullopt;
    std::vector<uint8_t> bytes;
    bytes.reserve(std::min<size_t>(limit, 1u << 20));
    std::array<uint8_t, 65536> buffer;
    while (bytes.size() < limit) {
        const auto needed = static_cast<std::streamsize>(std::min(buffer.size(), limit - bytes.size()));
        f.read(reinterpret_cast<char*>(buffer.data()), needed);
        if (f.bad() || (f.fail() && !f.eof())) return std::nullopt;
        bytes.insert(bytes.end(), buffer.data(), buffer.data() + f.gcount());
        if (f.eof()) break;
    }
    return bytes;
}

// Whether a file that is there opens for reading. (Not one that another program holds alone, or another account's. What
// isn't a plain file isn't opened: a pipe would wait for its writer.)
bool opens(const fs::path& file) {
    std::error_code ec;
    return !fs::is_regular_file(file, ec) || std::ifstream(file, std::ios::binary).is_open();
}
constexpr const char* kHeld = "another program may have it open, or it isn't yours to read.";

std::string shown(const fs::path& p) {
    const std::u8string text = p.u8string();
    return {text.begin(), text.end()};
}

// "Punch-Out!! (Europe, Australia), disc R7PP01 revision 1"
std::string describe(const KnownBuild& b) {
    return std::format("{}, disc {} revision {}", b.title, b.disc_id, b.revision);
}

// "Punch-Out!!": a build's title without its region.
std::string game_name(const KnownBuild& b) {
    const std::string_view t = b.title;
    const size_t paren = t.find(" (");
    return std::string(paren == std::string_view::npos ? t : t.substr(0, paren));
}

// The region a disc ID's fourth letter names.
std::string_view region_name(char c) {
    switch (c) {
    case 'E': return "North America";
    case 'P': return "Europe and Australia";
    case 'J': return "Japan";
    case 'K': return "Korea";
    case 'W': return "Taiwan and Hong Kong";
    case 'D': return "Germany";
    case 'F': return "France";
    case 'S': return "Spain";
    case 'I': return "Italy";
    case 'U': return "Australia";
    case 'X': case 'Y': case 'Z': return "Europe";
    default: return "";
    }
}

// The library plan a build other than the supported ones needs: "R7PE01_00" (data/R7PE01_00/plan.tsv).
std::string plan_name(std::string_view id, unsigned revision) { return std::format("{}_{:02}", id, revision); }

bool has_plan(std::span<const std::string_view> plans, std::string_view name) {
    return std::ranges::find(plans, name) != plans.end();
}

// The supported build of the same game as disc `id` (its first three letters, any region or
// revision): the wanted one, or (none wanted) any.
const KnownBuild* same_game(std::string_view id, const KnownBuild* wanted, std::span<const KnownBuild> builds) {
    if (id.size() < 3) return nullptr;
    if (wanted) return family(wanted->disc_id) == family(id) ? wanted : nullptr;
    for (const KnownBuild& b : builds)
        if (family(b.disc_id) == family(id)) return &b;
    return nullptr;
}

// "Punch-Out!! (North America)": the game in the region disc `id` names.
std::string region_title(const KnownBuild& same, std::string_view id) {
    const std::string_view region = id.size() > 3 ? region_name(id[3]) : std::string_view();
    return std::format("{} ({})", game_name(same), region.empty() ? "another region" : region);
}

// What the shapes found in an unchecked main.dol (sdk_match.hpp), as a sentence.
std::string shape_sentence(const sdk::Result& r) {
    if (!r.problem.empty()) return " " + r.problem + ".";
    if (r.ok()) return " Every place the runtime uses was found in its main.dol by its shape.";
    std::string text = std::format(" {} of the {} places the runtime uses weren't found by their shape:", r.missing.size(), r.found.size());
    for (const std::string_view m : r.missing) text += std::format(" {}", m);
    for (const std::string& d : r.disagree) text += std::format(" {}", d);
    return text + ".";
}

Identity answer(int code, std::string message) {
    Identity i;
    i.code = code;
    i.ok = code == 0;
    i.message = std::move(message);
    return i;
}

std::string json_string(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (u < 0x20) {
            out += std::format("\\u{:04x}", u);
        } else {
            out += c;  // UTF-8 as it is
        }
    }
    return out + "\"";
}

// `n` bytes of a file from `offset`; nothing if it is shorter or can't be read.
std::optional<std::vector<uint8_t>> read_range(const fs::path& file, uint64_t offset, size_t n) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return std::nullopt;
    f.seekg(static_cast<std::streamoff>(offset));
    std::vector<uint8_t> bytes(n);
    f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(n));
    if (!f || static_cast<size_t>(f.gcount()) != n) return std::nullopt;
    return bytes;
}

std::optional<DiscHeader> parse_disc_header(const std::vector<uint8_t>& bytes);

// A disc image's own disc header (its first bytes: ID, revision, name),
// where the format keeps it plain: an ISO (or GCM) at its start, a WBFS file
// in its first disc slot one of its sectors in, a CISO after its 0x8000-byte
// block map, WIA and RVZ in their second header (0x58), a GCZ in its first
// block (decompressed here). Nothing is decrypted: a Wii disc's header is not
// encrypted. `format` is what the file's contents say it is.
std::optional<DiscHeader> image_disc_header(const fs::path& file, std::string& format) {
    const auto start = read_range(file, 0, 0x60);
    if (!start) return std::nullopt;
    const std::string_view magic(reinterpret_cast<const char*>(start->data()), 4);
    uint64_t at = 0;
    if (magic == "WBFS") {
        format = "WBFS";
        const unsigned shift = (*start)[8];  // the sector size's power of two
        const unsigned wbfs_shift = (*start)[9];  // the WBFS sector's (a whole number of the disc's 32 KiB sectors)
        if (shift < 9 || shift > 16) return std::nullopt;
        // The disc table (one byte a slot, after the 12-byte header) says which slots hold a
        // disc: the first that does, not always slot 0 (a WBFS drive's dump, a slot emptied).
        // Each slot's disc information is a whole number of drive sectors: the 256-byte disc
        // header and two bytes for each WBFS sector of a dual-layer disc's 286,864.
        const uint64_t sector = uint64_t{1} << shift;
        unsigned slot = 0;
        if (const auto table = read_range(file, 12, static_cast<size_t>(std::min<uint64_t>(sector - 12, 500))); table) {
            const auto used = std::find_if(table->begin(), table->end(), [](uint8_t b) { return b != 0; });
            if (used != table->end()) slot = static_cast<unsigned>(used - table->begin());  // (none marked: the first)
        }
        uint64_t info_sectors = 1;
        if (wbfs_shift >= 15 && wbfs_shift < 32) {
            const uint64_t per_disc = 286864ull >> (wbfs_shift - 15);
            info_sectors = (0x100 + per_disc * 2 + sector - 1) >> shift;
        }
        at = sector * (1 + uint64_t{slot} * info_sectors);
    } else if (magic == "CISO") {
        format = "CISO";
        if (!(*start)[8]) return std::nullopt;  // its block map: the disc's first block isn't stored
        at = 0x8000;
    } else if (magic == std::string_view("WIA\x01", 4) || magic == std::string_view("RVZ\x01", 4)) {
        format = std::string(magic.substr(0, 3));
        at = 0x58;
    } else if (read_be32(start->data()) == 0x01C00BB1) {  // 0xB10BC001, little-endian
        format = "GCZ";
        std::FILE* f = rt::open_file(file, "rb");
        if (!f) return std::nullopt;
        std::error_code ec;
        const uint64_t size = fs::file_size(file, ec);
        auto image = compressed::Image::open(
            [f](uint64_t offset, std::span<uint8_t> out) {
                return rt::seek_file(f, static_cast<int64_t>(offset), SEEK_SET) && std::fread(out.data(), 1, out.size(), f) == out.size();
            },
            ec ? 0 : size);
        std::vector<uint8_t> h;
        if (image) h.assign(image->header().begin(), image->header().end());
        std::fclose(f);
        if (h.empty() || (read_be32(h.data() + 0x18) != 0x5D1C9EA3 && read_be32(h.data() + 0x1C) != 0xC2339F3D)) return std::nullopt;
        return parse_disc_header(h);
    } else {
        format = "ISO";
    }
    const auto bytes = at ? read_range(file, at, 0x60) : start;
    if (!bytes) return std::nullopt;
    // A Wii disc says so at 0x18, a GameCube disc at 0x1C.
    if (read_be32(bytes->data() + 0x18) != 0x5D1C9EA3 && read_be32(bytes->data() + 0x1C) != 0xC2339F3D) return std::nullopt;
    return parse_disc_header(*bytes);
}

// `qilin identify` given a disc image (the launcher asks before it is
// unpacked): what its header says, against the builds wanted. Exit 0 for a
// wanted build's disc ID and revision (the folder it is unpacked into is
// checked by main.dol's SHA-256 then), 3 for another game, region or
// revision, 2 when the header can't be read. RVZ and WIA images are read
// directly (`qilin extract`); the encrypted formats (ISO, WBFS, CISO, GCZ)
// are unpacked by Dolphin's disc tool, which the launcher fetches.
Identity identify_image(const fs::path& input, const KnownBuild* wanted, std::span<const KnownBuild> builds,
                        std::span<const std::string_view> plans) {
    std::string format;
    const std::optional<DiscHeader> h = image_disc_header(input, format);
    std::string supported;
    if (wanted) {
        supported = describe(*wanted);
    } else {
        for (size_t k = 0; k < builds.size(); ++k)
            supported += (k == 0 ? "" : k + 1 == builds.size() ? " or " : "; ") + describe(builds[k]);
    }
    const std::string for_text = supported.empty() ? std::string() : " This download is for " + supported + ".";
    if (!h) {
        // (An empty file, or one that couldn't be opened, was called no disc image, which sent the player looking for another copy.)
        std::error_code ec;
        const uintmax_t size = fs::file_size(input, ec);
        if (!ec && size == 0)
            return answer(2, "This file is empty (0 bytes): the download or copy didn't finish. Copy the disc image again." + for_text);
        if (!opens(input)) return answer(2, "Can't read " + shown(input.filename()) + ": " + kHeld + for_text);
        if (format == "GCZ")
            return answer(2, "This is a GCZ image whose disc header can't be read: it may be cut short or damaged." + for_text);
        return answer(2, "This file isn't a Wii or GameCube disc image: no disc header in it (as an ISO, WBFS, CISO, WIA or RVZ image)." +
                             for_text);
    }
    const std::string kind = std::format("{} {} image", format == "ISO" || format == "RVZ" ? "an" : "a", format);
    Identity i = answer(3, "");
    i.id = h->id;
    i.title = h->title;
    i.version = std::to_string(h->revision);
    // The wanted build of this disc ID and revision, any supported build of the same game (another
    // region's: one download per game), or (none wanted) any.
    for (const KnownBuild& b : builds)
        if (b.disc_id == h->id && b.revision == h->revision && (!wanted || wanted == &b || family(wanted->disc_id) == family(b.disc_id))) {
            const bool direct = format == "RVZ" || format == "WIA";
            i = answer(0, std::format("This is {}, {}: the right disc. {}, and its main.dol is checked then.", describe(b), kind,
                                      direct ? "It is read directly" : "Dolphin's disc tool unpacks it (fetched automatically)"));
            i.title = std::string(b.title);
            i.id = std::string(b.disc_id);
            i.version = std::to_string(b.revision);
            i.checked = true;
            i.plan = std::string(b.disc_id);
            return i;
        }
    // Another game's build this port knows (a download of one of several games).
    for (const KnownBuild& b : builds)
        if (b.disc_id == h->id && b.revision == h->revision) {
            i.title = std::string(b.title);
            i.message = std::format("This is {}, {}.{}", describe(b), kind, for_text);
            return i;
        }
    // The same game in another region or revision: an unchecked build, taken when it has a library
    // plan of its own (its main.dol is checked once unpacked), else named as recognised but not yet
    // supported (Punch-Out!!'s USA disc, R7PE01, until someone makes its plan).
    if (const KnownBuild* game = same_game(h->id, wanted, builds)) {
        i.title = h->id == game->disc_id ? std::string(game->title) : region_title(*game, h->id);
        i.plan = plan_name(h->id, h->revision);
        const std::string what = std::format("This is {}, disc {} revision {}, {}: a build that isn't officially supported (this project "
                                             "supports {}).",
                                             i.title, h->id, h->revision, kind, describe(*game));
        if (h->id == game->disc_id && !has_plan(plans, i.plan)) {
            i.code = 0;
            i.ok = true;
            i.message = what + " After extraction, this revision can build if its main.dol exactly matches the supported revision.";
            i.plan.clear();
        } else if (has_plan(plans, i.plan)) {
            const bool direct = format == "RVZ" || format == "WIA";
            i.code = 0;
            i.ok = true;
            i.message = what + std::format(" It has a library plan of its own (data/{}/plan.tsv): {}, then its main.dol is checked: "
                                           "whether every place the runtime uses is found in it by its shape.",
                                           i.plan, direct ? "it is read directly" : "Dolphin's disc tool unpacks it (fetched automatically)");
        } else {
            i.message = what + std::format(" It is recognised, but can't be built yet: it needs a library plan of its own (data/{}/plan.tsv, "
                                           "made from its main.dol with tools/analysis/identify_libraries.py --plan-out). Please report "
                                           "it, with its main.dol's SHA-256 (qilin identify on the extracted disc names it).",
                                           i.plan);
            i.plan.clear();
        }
        return i;
    }
    // Another game.
    const KnownBuild* same = wanted;
    if (!same)
        for (const KnownBuild& b : builds)
            if (std::string_view(b.disc_id).substr(0, 3) == std::string_view(h->id).substr(0, 3)) same = &b;
    if (same && h->id == same->disc_id) {
        i.title = std::string(same->title);
        i.message = std::format("This is {}, disc {} revision {}, {}. This download is for revision {} of that disc.", same->title, h->id,
                                h->revision, kind, same->revision);
    } else if (same && std::string_view(h->id).substr(0, 3) == std::string_view(same->disc_id).substr(0, 3)) {
        const std::string_view region = region_name(h->id[3]);
        i.title = std::format("{} ({})", game_name(*same), region.empty() ? "another region" : region);
        i.message = std::format("This is {} for {} ({}), revision {}, {}.{}", game_name(*same), region.empty() ? "another region" : region,
                                h->id, h->revision, kind, for_text);
    } else {
        i.message = std::format("This is {} ({}), revision {}, {}: another game.{}", h->title.empty() ? "a disc" : h->title, h->id,
                                h->revision, kind, for_text);
    }
    return i;
}

}  // namespace

std::optional<DiscHeader> read_disc_header(const fs::path& file) {
    const auto bytes = read_bytes(file, 0x60);
    if (!bytes) return std::nullopt;
    return parse_disc_header(*bytes);
}

namespace {

std::optional<DiscHeader> parse_disc_header(const std::vector<uint8_t>& bytes_in) {
    const auto* bytes = &bytes_in;
    if (bytes->size() < 0x20) return std::nullopt;
    DiscHeader h;
    for (size_t i = 0; i < 6; ++i) {
        const char c = static_cast<char>((*bytes)[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return std::nullopt;  // not a disc ID
        h.id += c;
    }
    h.revision = (*bytes)[7];
    for (size_t i = 0x20; i < bytes->size() && (*bytes)[i]; ++i) {
        const auto c = static_cast<char>((*bytes)[i]);
        h.title += c >= 0x20 && c < 0x7F ? c : '?';
    }
    while (!h.title.empty() && h.title.back() == ' ') h.title.pop_back();
    return h;
}

}  // namespace

std::span<const std::string_view> planned_builds() {
    static const std::vector<std::string_view> plans = [] {
        std::vector<std::string_view> out;
        for (std::string_view all = QILIN_PLANS; !all.empty();) {
            const size_t comma = all.find(',');
            if (comma) out.push_back(all.substr(0, comma));
            all = comma == std::string_view::npos ? std::string_view() : all.substr(comma + 1);
        }
        return out;
    }();
    return plans;
}

Identity identify(const fs::path& input, std::string_view want, std::span<const KnownBuild> builds,
                  std::span<const std::string_view> plans) {
    const KnownBuild* wanted = nullptr;
    if (!want.empty()) {
        for (const KnownBuild& b : builds)
            if (b.title == want) wanted = &b;
        if (!wanted) return answer(2, std::format("This recompiler knows no build called {}.", want));
    } else if (builds.size() == 1) {
        wanted = &builds.front();
    }
    const std::string for_text = wanted ? " This download is for " + describe(*wanted) + "." : std::string();
    const std::string extract =
        " In Dolphin, right-click the game, choose Properties, and on the Filesystem tab right-click the disc and choose Extract Entire Disc.";
    std::error_code ec;
    if (!fs::exists(input, ec)) return answer(2, "Can't find " + shown(input) + ".");
    if (!fs::is_directory(input, ec)) {
        std::string name = shown(input.filename()), ext = shown(input.extension());
        std::ranges::transform(name, name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
        std::ranges::transform(ext, ext.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
        if (name == "main.dol")
            return answer(2, "This is main.dol on its own: choose the folder you extracted the whole disc into, the one holding sys and either files or root.");
        for (const std::string_view image : {".iso", ".wbfs", ".rvz", ".wia", ".gcz", ".ciso", ".gcm", ".nkit"})
            if (ext == image) return identify_image(input, wanted, builds, plans);
        // The contents, whatever the name says (an .img, a renamed image, one with no extension).
        {
            std::string format;
            if (image_disc_header(input, format)) return identify_image(input, wanted, builds, plans);
        }
        if (!opens(input)) return answer(2, "Can't read " + shown(input.filename()) + ": " + kHeld + for_text);
        return answer(2, "This is a file, not the folder of an extracted disc." + extract);
    }

    // The folder: the one holding sys/ and files/ (a step too deep, sys/
    // itself, or one too high, Dolphin's partitions, are named as such).
    const fs::path sys = input / "sys", dol_path = sys / "main.dol";
    if (!fs::is_regular_file(dol_path, ec)) {
        if (fs::is_regular_file(input / "main.dol", ec) && fs::is_regular_file(input / "boot.bin", ec))
            return answer(2, "This is the disc's sys folder: choose the folder above it, the one holding sys and either files or root.");
        if (fs::is_regular_file(input / "DATA" / "sys" / "main.dol", ec))
            return answer(2, "This folder holds the disc's partitions: choose the DATA folder inside it.");
        // A folder holding a disc image (the image itself is what to choose).
        for (auto it = fs::directory_iterator(input, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::string ext = shown(it->path().extension());
            std::ranges::transform(ext, ext.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
            for (const std::string_view image : {".iso", ".wbfs", ".rvz", ".wia", ".gcz", ".ciso", ".gcm", ".nkit"})
                if (ext == image && it->is_regular_file(ec))
                    return answer(2, "This folder holds a disc image, " + shown(it->path().filename()) +
                                         ", not an extracted disc: choose the image itself (it is unpacked for you), or extract it and choose "
                                         "that folder." + extract);
        }
        return answer(2, "There's no sys/main.dol in this folder: choose the folder you extracted the whole disc into." + extract);
    }
    const auto dol_bytes = read_bytes(dol_path, size_t(kMem1Size) + 0x101);
    if (!dol_bytes)
        return answer(2, std::string("Can't read sys/main.dol in this folder: ") +
                             (opens(dol_path) ? "the drive stopped in the middle of it. Try again, or extract the disc again." : kHeld));
    const auto dol = Dol::parse(*dol_bytes);
    if (!dol) return answer(2, "Can't read sys/main.dol in this folder: " + dol.error() + ". Extract the disc again.");

    // What the disc says it is: its ID and name from sys/boot.bin, its
    // revision from disc/header.bin (Dolphin writes both).
    const std::optional<DiscHeader> boot = read_disc_header(sys / "boot.bin");
    const std::optional<DiscHeader> disc = read_disc_header(input / "disc" / "header.bin");
    const std::optional<DiscHeader>& says = boot ? boot : disc;
    const std::optional<unsigned> revision = disc && (!boot || boot->id == disc->id) ? std::optional(disc->revision) : std::nullopt;

    const KnownBuild* build = nullptr;
    for (const KnownBuild& b : builds)
        if (b.sha256 == dol->sha256) build = &b;
    if (!build) {
        Identity i = answer(3, "");
        if (says) {
            i.title = says->title;
            i.id = says->id;
        }
        if (revision) i.version = std::to_string(*revision);
        const std::string sha1 = sha1_hex(*dol_bytes);
        // Another build of the game (builds.hpp: a described one by its SHA-1, else unchecked). Its
        // revision is the one `qilin lift` takes: the disc header's (disc/header.bin), else the
        // description's, else sys/boot.bin's.
        const Build* described = build_for("", sha1);
        const std::string id = says ? says->id : described ? std::string(described->disc_id) : std::string();
        const unsigned rev = described ? described->revision : revision ? *revision : boot ? boot->revision : 0;
        const KnownBuild* game = same_game(id, wanted, builds);
        // The supported build's disc ID and revision with another main.dol: changed or damaged, most likely.
        const bool damaged = game && !described && id == game->disc_id && (!revision || *revision == game->revision);
        if (game && !damaged) {
            const sdk::Result r = sdk::match(*dol, sha1, id);
            i.title = id == game->disc_id ? std::string(game->title) : region_title(*game, id);
            i.id = id;
            i.version = std::to_string(rev);
            const std::string text =
                std::format("This is {}, disc {} revision {}, main.dol SHA-256 {} (SHA-1 {}): {} (this project supports {}).", i.title, id,
                            rev, dol->sha256, sha1,
                            described ? std::format("described ({}), not officially supported", described->source)
                                      : std::string("a build that isn't officially supported"),
                            describe(*game)) +
                shape_sentence(r);
            const std::string plan = plan_name(id, rev);
            if (!r.ok()) {
                i.message = text + " It can't be built. Please report it with its SHA-256.";
                return i;
            }
            if (!has_plan(plans, plan)) {
                i.message = text + std::format(" It is recognised, but can't be built yet: it needs a library plan of its own (data/{}/plan.tsv, "
                                               "made from this main.dol with tools/analysis/identify_libraries.py --plan-out). Please "
                                               "report it with its SHA-256.",
                                               plan);
                return i;
            }
            const auto fst_root = read_bytes(sys / "fst.bin", 12);
            if (!boot || !fst_root || fst_root->size() != 12 || (*fst_root)[0] != 1 || !fs::is_directory(qilin::disc_assets(input), ec)) {
                i.code = 2;
                i.message = text + " But this folder doesn't hold the rest of the disc (sys/boot.bin, sys/fst.bin and either files or root)." + extract;
                return i;
            }
            i.code = 0;
            i.ok = true;
            i.plan = plan;
            i.message = text + std::format(" It has a library plan of its own (data/{}/plan.tsv): it is recompiled as an experimental build, with {}'s "
                                           "description at its own addresses.",
                                           plan, describe(*game));
            return i;
        }
        if (!says) {
            i.message = "This folder's main.dol isn't a version this download knows (SHA-256 " + dol->sha256 + ", SHA-1 " + sha1 + ")." +
                        for_text;
        } else if (damaged) {
            i.message = std::format("This is disc {}, but its main.dol isn't revision {}'s (SHA-256 {}, SHA-1 {}): it may be another "
                                    "revision, or changed or damaged. If your disc is revision {}, extract it again.",
                                    says->id, game->revision, dol->sha256, sha1, game->revision);
        } else {
            i.message = std::format("This is {} ({}), another game.{}", says->title.empty() ? "a disc" : says->title, says->id,
                                    for_text);
        }
        return i;
    }

    Identity i = answer(0, "");
    i.title = std::string(build->title);
    i.id = std::string(build->disc_id);
    i.version = std::to_string(build->revision);
    i.checked = true;
    i.plan = std::string(build->disc_id);
    if (!boot) {
        i.code = 2;
        i.ok = false;
        i.message = opens(sys / "boot.bin") ? "This folder has the right main.dol but sys/boot.bin is missing or damaged." + extract
                                            : std::string("Can't read sys/boot.bin in this folder: ") + kHeld;
        return i;
    }
    if (boot->id != build->disc_id) {
        i.code = 3;
        i.ok = false;
        i.id = boot->id;
        i.title = boot->title;
        i.version = revision ? std::to_string(*revision) : std::string();
        i.checked = false;
        i.plan.clear();
        i.message = std::format("sys/boot.bin says disc {}, but main.dol belongs to {}. Extract both from the same disc.",
                                boot->id, describe(*build));
        return i;
    }
    // Another game's build (one download of several games); a supported build of the wanted game in
    // another region is that game's too, lifted with its own plan.
    if (wanted && wanted != build && family(wanted->disc_id) != family(build->disc_id)) {
        i.code = 3;
        i.ok = false;
        i.message = "This is " + describe(*build) + "." + for_text;
        return i;
    }
    // The right main.dol: the game reads the rest of the disc from the folder too.
    const auto fst_path = sys / "fst.bin";
    if (!fs::is_regular_file(fst_path, ec) || !fs::is_directory(qilin::disc_assets(input), ec)) {
        i.code = 2;
        i.ok = false;
        i.message = "This folder has the right main.dol but not the rest of the disc (sys/boot.bin, sys/fst.bin and either files or root): "
                    "extract the whole disc, not only main.dol." + extract;
        return i;
    }
    const auto fst_root = read_bytes(fst_path, 12);
    const uint32_t entries = fst_root && fst_root->size() == 12 ? read_be32(fst_root->data() + 8) : 0;
    const uintmax_t fst_size = fs::file_size(fst_path, ec);
    if (!entries || (*fst_root)[0] != 1 || read_be32(fst_root->data() + 4) != 0 || ec ||
        uint64_t{entries} * 12 > fst_size) {
        i.code = 2;
        i.ok = false;
        i.message = "This folder has the right main.dol but sys/fst.bin is incomplete or malformed." + extract;
        return i;
    }
    if (revision && *revision != build->revision) {
        i.version = std::to_string(*revision);
        i.checked = false;
        i.message = std::format("This is {}, disc {} revision {}. Its main.dol matches revision {} exactly. The port can build it, "
                                "but this revision isn't officially supported.", build->title, build->disc_id, *revision, build->revision);
        return i;
    }
    i.message = "This is " + describe(*build) + ": the right disc.";
    return i;
}

std::string to_json(const Identity& i) {
    return std::string("{\"ok\": ") + (i.ok ? "true" : "false") + ", \"title\": " + json_string(i.title) + ", \"id\": " + json_string(i.id) +
           ", \"version\": " + json_string(i.version) + ", \"checked\": " + (i.checked ? "true" : "false") +
           ", \"plan\": " + json_string(i.plan) + ", \"message\": " + json_string(i.message) + "}\n";
}

}  // namespace qilin
