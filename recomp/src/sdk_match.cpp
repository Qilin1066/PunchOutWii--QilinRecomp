// The SDK matcher (sdk_match.hpp). Developer tool code: std::format is fine here.
#include "sdk_match.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <map>
#include <set>
#include <unordered_map>

namespace qilin::sdk {

namespace {

constexpr uint64_t kBase = 0x100000001B3ull;  // sdk_fingerprints.py's HASH_BASE
constexpr uint32_t kMinSearchWords = 4;        // shorter shapes: only next to a found function

#define SDK_SOURCE(build, id, sha256) {build, id, sha256},
#define SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance)
#define SDK_VARIABLE(name, function, recipe)
constexpr Source kSources[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_SOURCE
#undef SDK_SHAPE
#define SDK_SOURCE(build, id, sha256)
#define SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance) \
    {build, name, words, hash, before, before_distance, after, after_distance},
constexpr Shape kShapes[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_SHAPE
#undef SDK_VARIABLE
#define SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance)
#define SDK_VARIABLE(name, function, recipe) {name, function, recipe},
constexpr Variable kVariables[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_SOURCE
#undef SDK_SHAPE
#undef SDK_VARIABLE

// The text sections as masked words, with the hash of every prefix: any run's hash in O(1).
class Text {
public:
    explicit Text(const Dol& dol) {
        for (const DolSection& s : dol.sections) {
            if (!s.text) continue;
            Section t{s.address, {0}};
            const uint32_t n = s.size / 4;
            t.prefix.reserve(n + 1);
            for (uint32_t i = 0; i < n; ++i) t.prefix.push_back(t.prefix.back() * kBase + mask_word(dol.u32(s.address + 4 * i)));
            sections_.push_back(std::move(t));
        }
    }
    // The hash of the n words at `address`, if they are all in one text section.
    bool at(uint32_t address, uint32_t n, uint64_t& hash) const {
        for (const Section& s : sections_) {
            const uint64_t words = s.prefix.size() - 1;
            if (address < s.address || (address - s.address) % 4 || (address - s.address) / 4 + uint64_t{n} > words) continue;
            const size_t i = (address - s.address) / 4;
            hash = s.prefix[i + n] - s.prefix[i] * power(n);
            return true;
        }
        return false;
    }
    // For each wanted hash of runs of n words: how many runs have it (up to 2) and the first one's address.
    void find(uint32_t n, std::unordered_map<uint64_t, std::pair<unsigned, uint32_t>>& wanted) const {
        // A filter on the hash's low 16 bits first: most runs are no shape's.
        std::array<uint64_t, 1024> filter{};
        for (const auto& [h, hit] : wanted) filter[(h & 0xFFFF) >> 6] |= uint64_t{1} << (h & 63);
        const uint64_t p = power(n);
        for (const Section& s : sections_) {
            const size_t words = s.prefix.size() - 1;
            for (size_t i = 0; i + n <= words; ++i) {
                const uint64_t h = s.prefix[i + n] - s.prefix[i] * p;
                if (!(filter[(h & 0xFFFF) >> 6] >> (h & 63) & 1)) continue;
                const auto it = wanted.find(h);
                if (it == wanted.end()) continue;
                if (it->second.first++ == 0) it->second.second = s.address + static_cast<uint32_t>(4 * i);
            }
        }
    }

private:
    struct Section {
        uint32_t address;
        std::vector<uint64_t> prefix;
    };
    static uint64_t power(uint32_t n) {
        uint64_t r = 1, b = kBase;
        for (; n; n >>= 1, b *= b)
            if (n & 1) r *= b;
        return r;
    }
    std::vector<Section> sections_;
};

// r13 as __init_registers sets it: the first lis r13 / ori r13 of the first text section.
uint32_t small_data_base(const Dol& dol) {
    for (const DolSection& s : dol.sections) {
        if (!s.text) continue;
        for (uint32_t a = s.address; a + 8 <= s.end(); a += 4) {
            const uint32_t w = dol.u32(a), lo = dol.u32(a + 4);
            if (w >> 16 == 0x3DA0 && lo >> 16 == 0x61AD) return (w & 0xFFFF) << 16 | (lo & 0xFFFF);
        }
        break;
    }
    return 0;
}

}  // namespace

const Fingerprints& fingerprints() {
    static const Fingerprints f{builds(), kSources, kShapes, kVariables};
    return f;
}

uint32_t mask_word(uint32_t w) {
    const uint32_t op = w >> 26, ra = (w >> 16) & 31;
    if (op == 18) return w & 0xFC000003u;
    if (op == 12 || op == 13 || op == 14 || op == 15 || op == 24 || op == 25) return op == 14 && ra == 0 ? w : w & 0xFFFF0000u;
    if (op >= 32 && op <= 55) return ra == 1 ? w : w & 0xFFFF0000u;
    if (op == 56 || op == 57 || op == 60 || op == 61) return ra == 1 ? w : w & 0xFFFFF000u;
    return w;
}

uint64_t hash_words(std::span<const uint32_t> masked) {
    uint64_t h = 0;
    for (const uint32_t w : masked) h = h * kBase + w;
    return h;
}

// "pair:N": the N-th address (from 0) the function builds with a lis/addi pair; "pair-after:WORD:N":
// the same, counting from the instruction WORD (hex); "sda": the first r13-relative load or store.
uint32_t run_recipe(const Dol& dol, uint32_t sda, uint32_t start, std::string_view how) {
    uint32_t n = 0, after = 0;
    bool counting = true;
    const auto number = [](std::string_view s, int base) {
        uint32_t v = 0;
        std::from_chars(s.data(), s.data() + s.size(), v, base);
        return v;
    };
    if (how.starts_with("pair-after:")) {
        const std::string_view rest = how.substr(11);
        const size_t colon = rest.find(':');
        after = number(rest.substr(0, colon), 16);
        n = number(rest.substr(colon + 1), 10);
        counting = false;
    } else if (how.starts_with("pair:")) {
        n = number(how.substr(5), 10);
    } else if (how != "sda") {
        return 0;
    }
    std::array<uint32_t, 32> hi{};
    std::array<bool, 32> has_hi{};
    std::vector<uint32_t> pairs;
    for (uint32_t a = start; a < start + 0x800; a += 4) {
        if (!dol.text_section_at(a)) break;
        const uint32_t w = dol.u32(a);
        if (w == 0x4E800020u) break;  // blr: the function's end
        const uint32_t op = w >> 26, rd = (w >> 21) & 31, ra = (w >> 16) & 31, imm = w & 0xFFFF;
        const int32_t simm = static_cast<int16_t>(imm);
        if (how == "sda") {
            if (op >= 32 && op <= 47 && ra == 13) return sda + static_cast<uint32_t>(simm);
            continue;
        }
        if (!counting) {
            counting = w == after;
            continue;
        }
        if (op == 15 && ra == 0) {
            hi[rd] = imm << 16;
            has_hi[rd] = true;
        } else if (op == 14 && ra != 0 && has_hi[ra]) {
            has_hi[ra] = false;
            pairs.push_back(hi[ra] + static_cast<uint32_t>(simm));
            if (pairs.size() > n) return pairs[n];
        }
    }
    return 0;
}

uint32_t Result::operator[](std::string_view name) const {
    for (const auto& [n, a] : found)
        if (n == name) return a;
    return 0;
}

Result match(const Dol& dol, std::string_view sha1, std::string_view game_id, const Fingerprints& data) {
    Result r;
    const std::string_view fam = family(game_id);
    // The game's descriptions (of any region and revision), which of them this main.dol is, and the
    // supported one whose places are the game's.
    std::vector<unsigned> mine;
    for (unsigned i = 0; i < data.builds.size(); ++i) {
        const Build& b = data.builds[i];
        if (family(b.disc_id) != fam) continue;
        mine.push_back(i);
        if (!r.game && b.checked()) r.game = &b;
        if ((!b.sha256.empty() && b.sha256 == dol.sha256) || (b.sha256.empty() && !b.sha1.empty() && b.sha1 == sha1)) r.build = &b;
    }
    if (!r.game) {
        std::string known;
        for (const Build& b : data.builds)
            if (known.find(family(b.disc_id)) == std::string::npos)
                known += std::format("{}{}", known.empty() ? "" : ", ", family(b.disc_id));
        r.problem = std::format("{} is no game this tool has a description of (it knows the games {}...)", game_id, known);
        return r;
    }
    const auto is_mine = [&](unsigned build) { return std::ranges::find(mine, build) != mine.end(); };
    const Build& game = *r.game;
    // The shapes to try: the game's own builds' first.
    std::vector<const Shape*> shapes;
    for (const int pass : {0, 1})
        for (const Shape& s : data.shapes)
            if ((is_mine(s.build) == (pass == 0)) && game.place(s.name)) shapes.push_back(&s);

    const Text text(dol);
    std::map<std::string_view, uint32_t> found;
    // Unique shapes, by their length.
    std::map<uint32_t, std::unordered_map<uint64_t, std::pair<unsigned, uint32_t>>> by_length;
    for (const Shape* s : shapes)
        if (s->words >= kMinSearchWords) by_length[s->words][s->hash];
    for (auto& [n, wanted] : by_length) text.find(n, wanted);
    // A shape that two names share (NANDRead and NANDWrite, the two retrace callbacks' setters:
    // the same code but for an address) tells neither apart: found once, its one place went to both
    // names. Those are left to their neighbours (below), which place them by distance.
    std::map<std::pair<uint32_t, uint64_t>, std::set<std::string_view>> names_of_shape;
    for (const Shape* s : shapes)
        if (s->words >= kMinSearchWords) names_of_shape[{s->words, s->hash}].insert(s->name);
    for (const Shape* s : shapes) {
        if (found.contains(s->name) || s->words < kMinSearchWords) continue;
        if (names_of_shape[{s->words, s->hash}].size() > 1) continue;
        const auto& hit = by_length[s->words][s->hash];
        if (hit.first == 1) found[s->name] = hit.second;
    }
    // Next to found ones, until nothing more is found.
    for (bool more = true; more;) {
        more = false;
        for (const Shape* s : shapes) {
            if (found.contains(s->name)) continue;
            uint32_t at = 0;
            uint64_t h = 0;
            if (const auto b = found.find(s->before); !s->before.empty() && b != found.end() &&
                                                       text.at(b->second + s->before_distance, s->words, h) && h == s->hash)
                at = b->second + s->before_distance;
            else if (const auto a = found.find(s->after); !s->after.empty() && a != found.end() &&
                                                            text.at(a->second - s->after_distance, s->words, h) && h == s->hash)
                at = a->second - s->after_distance;
            if (at) {
                found[s->name] = at;
                more = true;
            }
        }
    }
    // What __start sets up and calls, by __start's shape.
    const Boot boot = find_boot(dol);
    for (const Place& p : game.places)
        if (p.found == Found::start_up)
            if (const uint32_t a = boot.place(p.name)) found[p.name] = a;
    // Variables, from the functions that use them.
    const uint32_t sda = boot.sda_base ? boot.sda_base : small_data_base(dol);
    for (const Variable& v : data.variables)
        if (game.place(v.name))
            if (const auto f = found.find(v.function); f != found.end())
                if (const uint32_t a = run_recipe(dol, sda, f->second, v.recipe)) found[v.name] = a;
    // Sites: at the same offset in their function (whose shape, found, is the same code).
    for (const Place& p : game.places)
        if (p.found == Found::site)
            if (const Place* in = game.place(p.witness))
                if (const auto f = found.find(in->name); f != found.end()) found[p.name] = f->second + (p.address - in->address);

    for (const Place& p : game.places) {
        const auto f = found.find(p.name);
        const uint32_t a = f == found.end() ? 0 : f->second;
        r.found.emplace_back(p.name, a);
        if (!a) (p.optional ? r.absent : r.missing).push_back(p.name);
    }
    // A known build: what is found must be what its description says.
    if (r.build) {
        for (const auto& [name, a] : r.found) {
            const uint32_t pinned = r.build->address(name);
            if (a && pinned && a != pinned)
                r.disagree.push_back(std::format("{} found at {:08X}, {} says {:08X}", name, a, r.build->source, pinned));
            else if (r.build->checked() && a && !pinned)
                r.disagree.push_back(std::format("{} found at {:08X}, not in {}", name, a, r.build->source));
            else if (r.build->checked() && !a && pinned)
                r.disagree.push_back(std::format("{} not found by its shape, {} says {:08X}", name, r.build->source, pinned));
        }
    }
    return r;
}

std::string Boot::missing() const {
    std::string out;
    const auto add = [&](uint32_t v, const char* name) {
        if (!v) out += std::format("{}{}", out.empty() ? "" : ", ", name);
    };
    add(stack_top, "the stack's top (__init_registers' r1)");
    add(sda_base, "_SDA_BASE_ (r13)");
    add(sda2_base, "_SDA2_BASE_ (r2)");
    add(rom_copy_info, "__init_data's copy table");
    add(bss_init_info, "__init_data's zero table");
    add(init_user, "__init_user");
    add(main, "main");
    add(exit, "exit");
    return out;
}

uint32_t Boot::place(std::string_view name) const {
    if (name == "__start") return start;
    if (name == "_stack_addr") return stack_top;
    if (name == "_SDA_BASE_") return sda_base;
    if (name == "_SDA2_BASE_") return sda2_base;
    if (name == "__rom_copy_info") return rom_copy_info;
    if (name == "__bss_init_info") return bss_init_info;
    if (name == "__init_user") return init_user;
    if (name == "main") return main;
    if (name == "exit") return exit;
    return 0;
}

Boot find_boot(const Dol& dol) {
    Boot b;
    const auto in_text = [&](uint32_t a) { return dol.text_section_at(a) != nullptr && dol.text_section_at(a + 3) != nullptr; };
    const auto target = [](uint32_t a, uint32_t w) {
        uint32_t li = w & 0x03FFFFFCu;
        if (li & 0x02000000u) li |= 0xFC000000u;
        return a + li;
    };
    // __start: its calls in order, to the first plain branch right after a call that leaves it
    // (to exit; its own branches stay within it).
    constexpr uint32_t kStartSpan = 0x400;
    std::vector<uint32_t> calls;
    uint32_t a = dol.entry;
    for (bool last_was_call = false; in_text(a) && a < dol.entry + kStartSpan; a += 4) {
        const uint32_t w = dol.u32(a);
        if (w >> 26 == 18 && (w & 3) == 1) {
            calls.push_back(target(a, w));
            last_was_call = true;
            continue;
        }
        if (w >> 26 == 18 && (w & 3) == 0 && last_was_call && target(a, w) - dol.entry >= kStartSpan) {
            b.exit = target(a, w);
            break;
        }
        last_was_call = false;
    }
    if (!b.exit || calls.size() < 5) return Boot{};
    b.start = dol.entry;
    b.main = calls[calls.size() - 1];
    b.init_user = calls[calls.size() - 2];
    // __init_registers (its first call): lis/ori of r1, r2 and r13, then blr.
    for (uint32_t p = calls[0]; in_text(p + 4) && p < calls[0] + 0x200; p += 4) {
        const uint32_t w = dol.u32(p), lo = dol.u32(p + 4);
        if (w == 0x4E800020u) break;
        const uint32_t reg = (w >> 21) & 31;
        if (w >> 26 == 15 && (w >> 16 & 31) == 0 && lo >> 26 == 24 && ((lo >> 21) & 31) == reg && ((lo >> 16) & 31) == reg) {
            const uint32_t v = (w & 0xFFFF) << 16 | (lo & 0xFFFF);
            if (reg == 1) b.stack_top = v;
            else if (reg == 2) b.sda2_base = v;
            else if (reg == 13) b.sda_base = v;
        }
    }
    // __init_data (its third call, after __init_hardware; Wii Party's __start calls it second, before
    // __init_hardware, which builds no address): the first two addresses it builds with lis/addi, the
    // copy table then the zero table.
    for (size_t i = 1; i <= 2 && !b.rom_copy_info; ++i) {
        std::array<uint32_t, 32> hi{};
        std::array<bool, 32> has{};
        std::vector<uint32_t> pairs;
        for (uint32_t p = calls[i]; in_text(p) && p < calls[i] + 0x200 && pairs.size() < 2; p += 4) {
            const uint32_t w = dol.u32(p), op = w >> 26, rd = (w >> 21) & 31, ra = (w >> 16) & 31;
            if (w == 0x4E800020u) break;
            if (op == 15 && ra == 0) hi[rd] = (w & 0xFFFF) << 16, has[rd] = true;
            else if (op == 14 && ra && has[ra]) has[ra] = false, pairs.push_back(hi[ra] + static_cast<uint32_t>(static_cast<int16_t>(w & 0xFFFF)));
        }
        if (pairs.size() == 2) b.rom_copy_info = pairs[0], b.bss_init_info = pairs[1];
    }
    return b;
}

}  // namespace qilin::sdk
