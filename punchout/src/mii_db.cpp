// The Mii database, with its starter Miis, shared with the other Wii ports (mii_db.hpp).
// (Wii Sports and Wii Play QilinRecomp's rp/src/mii_db.cpp.)
#include "mii_db.hpp"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "qilin/host/held_save.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "save_history.hpp"

namespace punchout::mii {
namespace fs = std::filesystem;

uint16_t crc16(std::span<const uint8_t> data) {
    uint16_t crc = 0;
    for (uint8_t byte : data)
        for (int bit = 0; bit < 8; ++bit, byte = static_cast<uint8_t>(byte << 1)) {
            crc = static_cast<uint16_t>((crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1);
            if (byte & 0x80) crc ^= 1;
        }
    return crc;
}

uint32_t be32(std::span<const uint8_t> d, size_t at) {
    return uint32_t{d[at]} << 24 | uint32_t{d[at + 1]} << 16 | uint32_t{d[at + 2]} << 8 | d[at + 3];
}

namespace {
void put32(std::span<uint8_t> d, size_t at, uint32_t v) {
    d[at] = uint8_t(v >> 24), d[at + 1] = uint8_t(v >> 16), d[at + 2] = uint8_t(v >> 8), d[at + 3] = uint8_t(v);
}
size_t slot_at(unsigned i) { return 4 + size_t{kMiiSize} * i; }
bool has_slot(std::span<const uint8_t> db, unsigned i) { return i < kSlots && slot_at(i + 1) <= db.size(); }
}  // namespace

void seal(std::span<uint8_t> db) {
    if (db.size() < kDatabaseSize) return;
    db[kDatabaseSize - 2] = db[kDatabaseSize - 1] = 0;
    const uint16_t crc = crc16(db.first(kDatabaseSize));
    db[kDatabaseSize - 2] = uint8_t(crc >> 8), db[kDatabaseSize - 1] = uint8_t(crc);
}

std::vector<uint8_t> empty_database() {
    std::vector<uint8_t> d(kFileSize, 0);
    put32(d, 0, 0x524E4F44u);           // 'RNOD'
    put32(d, 0x1CEC, 0x80000000u);      // isolation
    put32(d, kHiddenAt, 0x524E4844u);   // 'RNHD'
    put32(d, kHiddenAt + 4, 0xFFFFFFFFu);  // head, tail: -1
    for (uint32_t i = 0; i < kHiddenEntries; ++i) put32(d, kHiddenAt + 8 + 12 * i + 8, 0x7FFF7FFFu);  // next, prev: -1
    seal(d);
    return d;
}

bool valid_database(std::span<const uint8_t> d, std::string& why) {
    if (d.size() < kDatabaseSize) {
        why = "it is " + std::to_string(d.size()) + " bytes, shorter than a Mii database (" + std::to_string(kDatabaseSize) + ")";
        return false;
    }
    if (be32(d, 0) != 0x524E4F44u || be32(d, kHiddenAt) != 0x524E4844u) {
        why = "it isn't a Mii database (no RNOD and RNHD marks)";
        return false;
    }
    if (crc16(d.first(kDatabaseSize)) != 0) {
        why = "its checksum is wrong (the file is damaged)";
        return false;
    }
    return true;
}

bool slot_used(std::span<const uint8_t> db, unsigned i) {
    if (!has_slot(db, i)) return false;
    const size_t id = slot_at(i) + 0x18;
    for (size_t k = 0; k < 8; ++k)
        if (db[id + k]) return true;
    return false;
}

unsigned count_miis(std::span<const uint8_t> d) {
    unsigned n = 0;
    for (unsigned i = 0; has_slot(d, i); ++i) n += slot_used(d, i);
    return n;
}

// ---- one Mii
namespace {
constexpr Field kFields[kFieldCount] = {
    {"Gender", 0x00, 1, 1, 0, 1},
    {"Birth month", 0x00, 2, 4, 0, 12},
    {"Birth day", 0x00, 6, 5, 0, 31},
    {"Favourite colour", 0x00, 11, 4, 0, 11},
    {"Favourite", 0x00, 15, 1, 0, 1},
    {"Height", 0x16, 0, 8, 0, 128},
    {"Weight", 0x16, 8, 8, 0, 128},
    {"Face shape", 0x20, 0, 3, 0, 7},
    {"Skin colour", 0x20, 3, 3, 0, 5},
    {"Face features", 0x20, 6, 4, 0, 11},
    {"Kept on this console", 0x20, 13, 1, 0, 1},
    {"Hair", 0x22, 0, 7, 0, 71},
    {"Hair colour", 0x22, 7, 3, 0, 7},
    {"Hair parted the other way", 0x22, 10, 1, 0, 1},
    {"Eyebrows", 0x24, 0, 5, 0, 23},
    {"Eyebrow angle", 0x24, 5, 5, 0, 11},
    {"Eyebrow colour", 0x26, 0, 3, 0, 7},
    {"Eyebrow size", 0x26, 3, 4, 0, 8},
    {"Eyebrow height", 0x26, 7, 5, 3, 18},
    {"Eyebrow spacing", 0x26, 12, 4, 0, 12},
    {"Eyes", 0x28, 0, 6, 0, 47},
    {"Eye angle", 0x28, 6, 5, 0, 7},
    {"Eye height", 0x28, 11, 5, 0, 18},
    {"Eye colour", 0x2A, 0, 3, 0, 5},
    {"Eye size", 0x2A, 3, 4, 0, 7},
    {"Eye spacing", 0x2A, 7, 4, 0, 12},
    {"Nose", 0x2C, 0, 4, 0, 11},
    {"Nose size", 0x2C, 4, 4, 0, 8},
    {"Nose height", 0x2C, 8, 5, 0, 18},
    {"Mouth", 0x2E, 0, 5, 0, 23},
    {"Lip colour", 0x2E, 5, 2, 0, 2},
    {"Mouth size", 0x2E, 7, 4, 0, 8},
    {"Mouth height", 0x2E, 11, 5, 0, 18},
    {"Glasses", 0x30, 0, 4, 0, 8},
    {"Glasses colour", 0x30, 4, 3, 0, 5},
    {"Glasses size", 0x30, 7, 4, 0, 7},
    {"Glasses height", 0x30, 11, 5, 0, 20},
    {"Mustache", 0x32, 0, 2, 0, 3},
    {"Beard", 0x32, 2, 2, 0, 3},
    {"Beard colour", 0x32, 4, 3, 0, 7},
    {"Mustache size", 0x32, 7, 4, 0, 8},
    {"Mustache height", 0x32, 11, 5, 0, 16},
    {"Mole", 0x34, 0, 1, 0, 1},
    {"Mole size", 0x34, 1, 4, 0, 8},
    {"Mole height", 0x34, 5, 5, 0, 30},
    {"Mole across", 0x34, 10, 5, 0, 16},
};
constexpr unsigned kNameAt = 0x02, kCreateIdAt = 0x18, kCreatorAt = 0x36;
}  // namespace

const Field& field(FieldId f) { return kFields[f]; }

unsigned get(const Raw& m, FieldId f) {
    const Field& d = kFields[f];
    const unsigned word = unsigned(m[d.offset]) << 8 | m[d.offset + 1];
    return (word >> (16 - d.first - d.width)) & ((1u << d.width) - 1);
}

void set(Raw& m, FieldId f, unsigned value) {
    const Field& d = kFields[f];
    const unsigned shift = 16u - d.first - d.width, mask = ((1u << d.width) - 1) << shift;
    unsigned word = unsigned(m[d.offset]) << 8 | m[d.offset + 1];
    word = (word & ~mask) | ((value << shift) & mask);
    m[d.offset] = uint8_t(word >> 8), m[d.offset + 1] = uint8_t(word);
}

namespace {
std::u16string text_at(const Raw& m, unsigned at) {
    std::u16string s;
    for (unsigned i = 0; i < kNameLength; ++i) {
        const char16_t c = char16_t(m[at + 2 * i] << 8 | m[at + 2 * i + 1]);
        if (!c) break;
        s += c;
    }
    return s;
}
void put_text(Raw& m, unsigned at, std::u16string_view s) {
    // Through a zeroed field-sized copy: GCC 14 takes a bounds test inside one
    // loop over the whole field for a read past a short literal (-Warray-bounds).
    std::array<char16_t, kNameLength> field{};
    s.copy(field.data(), std::min<std::size_t>(s.find(u'\0'), kNameLength));
    for (unsigned i = 0; i < kNameLength; ++i) {
        m[at + 2 * i] = uint8_t(field[i] >> 8), m[at + 2 * i + 1] = uint8_t(field[i]);
    }
}
}  // namespace

std::u16string name(const Raw& m) { return text_at(m, kNameAt); }
std::u16string creator(const Raw& m) { return text_at(m, kCreatorAt); }
void set_name(Raw& m, std::u16string_view s) { put_text(m, kNameAt, s); }
void set_creator(Raw& m, std::u16string_view s) { put_text(m, kCreatorAt, s); }
CreateId create_id(const Raw& m) {
    CreateId id;
    std::copy_n(m.begin() + kCreateIdAt, 8, id.begin());
    return id;
}
void set_create_id(Raw& m, const CreateId& id) { std::copy(id.begin(), id.end(), m.begin() + kCreateIdAt); }

std::u16string from_utf8(std::string_view s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = uint8_t(s[i]);
        const size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        uint32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
        bool ok = i + n <= s.size() && (n > 1 || c < 0x80);
        for (size_t k = 1; ok && k < n; ++k) {
            const uint8_t t = uint8_t(s[i + k]);
            ok = (t & 0xC0) == 0x80;
            cp = cp << 6 | (t & 0x3F);
        }
        constexpr uint32_t minimum[] = {0, 0, 0x80, 0x800, 0x10000};
        out += ok && cp >= minimum[n] && cp < 0x10000 && (cp < 0xD800 || cp > 0xDFFF) ? char16_t(cp) : u'?';
        i += ok ? n : 1;
    }
    return out;
}

std::string to_utf8(std::u16string_view s) {
    std::string out;
    for (const char16_t c : s) {
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | (c >> 6)), out += char(0x80 | (c & 0x3F));
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            out += '?';
        } else {
            out += char(0xE0 | (c >> 12)), out += char(0x80 | ((c >> 6) & 0x3F)), out += char(0x80 | (c & 0x3F));
        }
    }
    return out;
}

unsigned days_in_month(unsigned month) {
    static constexpr uint8_t kDays[13] = {0, 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return month <= 12 ? kDays[month] : 0;
}

bool valid_birthday(unsigned month, unsigned day) {
    if ((month == 0) != (day == 0)) return false;
    if (month > 12 || day > 31) return false;
    return day <= days_in_month(month);
}

bool rfl_accepts(const Raw& m, std::string* why) {
    const auto no = [&](std::string text) {
        if (why) *why = std::move(text);
        return false;
    };
    const CreateId id = create_id(m);
    const uint32_t hi = uint32_t{id[0]} << 24 | uint32_t{id[1]} << 16 | uint32_t{id[2]} << 8 | id[3];
    const uint32_t lo = uint32_t{id[4]} << 24 | uint32_t{id[5]} << 16 | uint32_t{id[6]} << 8 | id[7];
    if (hi == 0 && lo == 0) return no("it has no create ID");  // RFLiIsValidID
    for (unsigned f = 0; f < kFieldCount; ++f) {
        const Field& d = kFields[f];
        const unsigned v = get(m, FieldId(f));
        if (v < d.min || v > d.max)
            return no(std::string(d.label) + " is " + std::to_string(v) + ", outside " + std::to_string(d.min) + "-" + std::to_string(d.max));
    }
    if (name(m).empty()) return no("it has no name");  // RFLiIsValidName2
    if (!valid_birthday(get(m, kBirthMonth), get(m, kBirthDay))) return no("its birthday isn't a day");
    const bool temporary = hi & 0x20000000u, special = !(hi & 0x80000000u);
    if (special && !temporary && !get(m, kLocalOnly)) return no("a special create ID on a Mii that may leave the console");
    if (temporary) return no("a temporary create ID");  // RFLiIsValidOnNAND
    return true;
}

CreateId new_create_id(std::span<const uint8_t> db, int64_t unix_seconds) {
    constexpr int64_t k2006 = 1136073600;  // 2006-01-01 00:00 UTC
    const int64_t elapsed = unix_seconds > k2006 ? unix_seconds - k2006 : 0;
    uint32_t t = uint32_t(elapsed / 4) & 0x0FFFFFFFu;
    const auto taken = [&](const CreateId& id) {
        for (unsigned i = 0; has_slot(db, i); ++i)
            if (std::equal(id.begin(), id.end(), db.data() + slot_at(i) + kCreateIdAt)) return true;
        if (db.size() >= kDatabaseSize)
            for (unsigned i = 0; i < kHiddenEntries; ++i)
                if (std::equal(id.begin(), id.end(), db.begin() + kHiddenAt + 8 + 12 * i)) return true;
        return false;
    };
    for (;; t = (t + 1) & 0x0FFFFFFFu) {
        const uint32_t hi = 0x80000000u | t;  // a normal Mii's: not special, not temporary
        const CreateId id = {uint8_t(hi >> 24), uint8_t(hi >> 16), uint8_t(hi >> 8), uint8_t(hi),
                             kConsoleId[0], kConsoleId[1], kConsoleId[2], kConsoleId[3]};
        if (!taken(id)) return id;
    }
}

// ---- slots
Raw slot(std::span<const uint8_t> db, unsigned i) {
    Raw m{};
    if (has_slot(db, i)) std::copy_n(db.data() + slot_at(i), kMiiSize, m.begin());
    return m;
}
void put_slot(std::span<uint8_t> db, unsigned i, const Raw& m) {
    if (has_slot(db, i)) std::copy(m.begin(), m.end(), db.data() + slot_at(i));
}
void clear_slot(std::span<uint8_t> db, unsigned i) {
    if (has_slot(db, i)) std::fill_n(db.data() + slot_at(i), kMiiSize, uint8_t{0});
}
int first_free_slot(std::span<const uint8_t> db) {
    for (unsigned i = 0; has_slot(db, i); ++i)
        if (!slot_used(db, i)) return int(i);
    return -1;
}

// ---- making Miis
namespace {
// RFL's own tables (RFL_Config.h): how much an eye and an eyebrow type leans,
// to set the angle that makes them level.
constexpr uint8_t kEyeRotOffset[50] = {29, 28, 28, 28, 29, 28, 28, 28, 29, 28, 28, 28, 28, 29, 29, 28, 28,
                                       28, 29, 29, 28, 29, 28, 29, 29, 28, 29, 28, 28, 29, 28, 28, 28, 29,
                                       29, 29, 28, 28, 29, 29, 29, 28, 28, 29, 29, 29, 29, 29, 28, 28};
constexpr uint8_t kEyebrowRotOffset[24] = {26, 26, 27, 25, 26, 25, 26, 25, 28, 25, 26, 24,
                                           27, 27, 26, 26, 25, 25, 26, 26, 27, 26, 25, 27};

// The default positions RFL's random faces get, and level eyes and eyebrows.
void default_positions(Raw& m) {
    const bool female = get(m, kSex);
    const unsigned eye = get(m, kEyeType), brow = get(m, kEyebrowType);
    set(m, kEyeScale, 4);
    set(m, kEyeRotate, (female ? 3u + kEyeRotOffset[4] : 4u + kEyeRotOffset[2]) - kEyeRotOffset[eye]);
    set(m, kEyeX, 2);
    set(m, kEyeY, 12);
    set(m, kEyebrowScale, 4);
    set(m, kEyebrowRotate, 6u + kEyebrowRotOffset[0] - kEyebrowRotOffset[brow]);
    set(m, kEyebrowX, 2);
    set(m, kEyebrowY, 10);
    set(m, kNoseScale, female ? 3 : 4);
    set(m, kNoseY, 9);
    set(m, kMouthScale, 4);
    set(m, kMouthY, 13);
    set(m, kGlassScale, 4);
    set(m, kGlassY, 10);
    set(m, kBeardScale, 4);
    set(m, kBeardY, 10);
    set(m, kMoleScale, 4);
    set(m, kMoleX, 2);
    set(m, kMoleY, 20);
}

struct Starter {
    const char16_t* name;
    uint8_t female, month, day, colour, height, build;
    uint8_t face, skin, features, hair, hair_colour, flip;
    uint8_t eyes, eye_colour, brows, nose, mouth, lips, glasses, glasses_colour, mustache, beard, mole;
};
// Eight originals: four women, four men, every skin colour, young to old.
constexpr Starter kStarters[] = {
    // name     F  mon day col  ht  wt  face skin feat hair hcol flip eyes ecol brow nose mouth lips gl glc mu be mole
    {u"Juniper", 1, 3, 14, 4, 60, 50, 1, 0, 1, 9, 7, 0, 25, 4, 1, 1, 5, 1, 0, 0, 0, 0, 0},
    {u"Otto", 0, 9, 2, 5, 75, 70, 3, 1, 0, 33, 1, 1, 8, 2, 4, 2, 10, 0, 2, 0, 0, 0, 0},
    {u"Priya", 1, 11, 21, 8, 55, 45, 0, 2, 0, 21, 0, 0, 33, 0, 3, 3, 3, 2, 0, 0, 0, 0, 1},
    {u"Bram", 0, 6, 30, 1, 90, 85, 6, 3, 3, 52, 2, 0, 13, 3, 10, 6, 17, 0, 0, 0, 0, 1, 0},
    {u"Wren", 1, 4, 8, 6, 40, 35, 4, 4, 0, 14, 0, 1, 40, 0, 8, 0, 8, 1, 0, 0, 0, 0, 0},
    {u"Kofi", 0, 1, 19, 2, 80, 55, 2, 5, 0, 13, 0, 0, 31, 0, 7, 8, 0, 0, 0, 0, 1, 0, 0},
    {u"Mabel", 1, 2, 29, 7, 30, 70, 5, 0, 11, 5, 4, 0, 37, 1, 15, 9, 12, 1, 3, 2, 0, 0, 0},
    {u"Rufus", 0, 10, 3, 9, 65, 95, 7, 1, 10, 59, 4, 1, 17, 5, 16, 11, 20, 0, 1, 0, 2, 3, 0},
};
}  // namespace

std::vector<Raw> starter_miis() {
    std::vector<Raw> out;
    // Create IDs as a Wii would have made them on 1 December 2026, a minute apart.
    constexpr int64_t kMade = 1796083200;
    for (size_t i = 0; i < std::size(kStarters); ++i) {
        const Starter& s = kStarters[i];
        Raw m{};
        set(m, kSex, s.female);
        set(m, kBirthMonth, s.month);
        set(m, kBirthDay, s.day);
        set(m, kFavoriteColor, s.colour);
        set(m, kHeight, s.height);
        set(m, kBuild, s.build);
        set(m, kFaceType, s.face);
        set(m, kFaceColor, s.skin);
        set(m, kFaceTex, s.features);
        set(m, kHairType, s.hair);
        set(m, kHairColor, s.hair_colour);
        set(m, kHairFlip, s.flip);
        set(m, kEyeType, s.eyes);
        set(m, kEyeColor, s.eye_colour);
        set(m, kEyebrowType, s.brows);
        set(m, kEyebrowColor, s.hair_colour);
        set(m, kNoseType, s.nose);
        set(m, kMouthType, s.mouth);
        set(m, kMouthColor, s.lips);
        set(m, kGlassType, s.glasses);
        set(m, kGlassColor, s.glasses_colour);
        set(m, kMustacheType, s.mustache);
        set(m, kBeardType, s.beard);
        set(m, kBeardColor, s.hair_colour);
        default_positions(m);
        set(m, kMoleType, s.mole);
        if (s.mole) set(m, kMoleX, 11), set(m, kMoleY, 19);
        set_name(m, s.name);
        set_creator(m, u"Qilin");
        const uint32_t hi = 0x80000000u | uint32_t((kMade - 1136073600) / 4 + 15 * i);
        set_create_id(m, {uint8_t(hi >> 24), uint8_t(hi >> 16), uint8_t(hi >> 8), uint8_t(hi), kConsoleId[0], kConsoleId[1],
                          kConsoleId[2], kConsoleId[3]});
        out.push_back(m);
    }
    return out;
}

unsigned add_starters(std::span<uint8_t> db) {
    unsigned n = 0;
    for (Raw m : starter_miis()) {
        const int at = first_free_slot(db);
        if (at < 0) break;
        // A starter whose create ID is already there (kept, or edited) isn't added twice.
        bool there = false;
        for (unsigned i = 0; i < kSlots; ++i) there = there || create_id(slot(db, i)) == create_id(m);
        if (there) continue;
        put_slot(db, unsigned(at), m);
        ++n;
    }
    return n;
}

std::vector<uint8_t> starter_database() {
    std::vector<uint8_t> d = empty_database();
    add_starters(d);
    seal(d);
    return d;
}

void randomise_face(Raw& m, std::mt19937& rng, int sex) {
    const auto pick = [&](std::span<const uint8_t> list) {
        return list[std::uniform_int_distribution<size_t>(0, list.size() - 1)(rng)];
    };
    const auto below = [&](unsigned n) { return unsigned(std::uniform_int_distribution<unsigned>(0, n - 1)(rng)); };
    const bool female = sex == 0 ? false : sex == 1 ? true : below(2) == 1;
    // RFL's lists of the parts that suit each (its adult rows: RFLi_Get*Type).
    static constexpr uint8_t kHairM[] = {13, 23, 30, 31, 32, 33, 34, 36, 37, 38, 39, 40, 43, 44, 45, 47, 48,
                                         49, 50, 51, 52, 53, 54, 55, 56, 58, 59, 60, 64, 65, 66, 67, 68, 70};
    static constexpr uint8_t kHairF[] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18,
                                         19, 20, 21, 22, 24, 25, 26, 27, 29, 42, 50, 58, 60, 62, 63, 64, 69, 71};
    static constexpr uint8_t kEyeM[] = {2,  3,  5,  6,  7,  8,  9,  11, 12, 13, 15, 16, 17, 18, 21,
                                        22, 26, 27, 29, 31, 32, 34, 36, 37, 38, 39, 41, 43, 44, 47};
    static constexpr uint8_t kEyeF[] = {0,  1,  2,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 15, 16, 17, 18, 19, 20, 21, 23,
                                        24, 25, 26, 27, 28, 29, 30, 32, 33, 34, 35, 37, 38, 39, 40, 41, 42, 45, 46, 47};
    static constexpr uint8_t kBrowM[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22};
    static constexpr uint8_t kBrowF[] = {0, 1, 3, 7, 8, 9, 10, 11, 13, 15, 19};
    static constexpr uint8_t kNoseM[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    static constexpr uint8_t kNoseF[] = {0, 1, 3, 4, 6, 8, 9, 10, 11};
    static constexpr uint8_t kMouthM[] = {0, 2, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23};
    static constexpr uint8_t kMouthF[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15, 17, 18, 19, 21, 22, 23};
    static constexpr uint8_t kFeaturesM[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 4, 5, 6, 7, 8, 9, 10};
    static constexpr uint8_t kFeaturesF[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 4, 8, 8};
    static constexpr uint8_t kGlasses[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7};
    set(m, kSex, female);
    set(m, kFaceType, below(female ? 6 : 8));
    set(m, kFaceColor, below(6));
    set(m, kFaceTex, female ? pick(kFeaturesF) : pick(kFeaturesM));
    set(m, kHairType, female ? pick(kHairF) : pick(kHairM));
    set(m, kHairColor, below(8));
    set(m, kHairFlip, below(2));
    set(m, kEyeType, female ? pick(kEyeF) : pick(kEyeM));
    set(m, kEyeColor, below(6));
    set(m, kEyebrowType, female ? pick(kBrowF) : pick(kBrowM));
    set(m, kEyebrowColor, get(m, kHairColor));
    set(m, kNoseType, female ? pick(kNoseF) : pick(kNoseM));
    set(m, kMouthType, female ? pick(kMouthF) : pick(kMouthM));
    set(m, kMouthColor, female ? below(3) : 0);
    set(m, kGlassType, pick(kGlasses));
    set(m, kGlassColor, below(6));
    const bool beard = !female && below(5) == 0;
    set(m, kMustacheType, beard ? below(4) : 0);
    set(m, kBeardType, beard ? below(4) : 0);
    set(m, kBeardColor, get(m, kHairColor));
    default_positions(m);
    // RFL's random faces lift a woman's features a little.
    if (female) {
        const unsigned up = below(3);
        set(m, kEyeY, get(m, kEyeY) + up), set(m, kEyebrowY, get(m, kEyebrowY) + up);
        set(m, kNoseY, get(m, kNoseY) + up), set(m, kMouthY, get(m, kMouthY) + up), set(m, kGlassY, get(m, kGlassY) + up);
    }
    set(m, kMoleType, below(10) == 0);
    set(m, kMoleX, below(17));
    set(m, kMoleY, below(31));
}

Raw random_mii(std::span<const uint8_t> db, std::mt19937& rng, int64_t unix_seconds) {
    Raw m{};
    randomise_face(m, rng);
    set(m, kFavoriteColor, std::uniform_int_distribution<unsigned>(0, 11)(rng));
    set(m, kHeight, std::uniform_int_distribution<unsigned>(20, 108)(rng));
    set(m, kBuild, std::uniform_int_distribution<unsigned>(20, 108)(rng));
    set_name(m, u"New Mii");
    set_creator(m, u"Qilin");
    set_create_id(m, new_create_id(db, unix_seconds));
    return m;
}

// ---- files
// Waited for while another program holds it, `wait` at most; `unread`, if given, is set when the file is
// there and still can't be opened: it may be good, and isn't to be taken for a damaged or missing one.
constexpr std::chrono::milliseconds kStartWait{2000}, kMenuWait{250};  // (the settings menu's thread draws)
static bool read_waiting(const fs::path& p, std::vector<uint8_t>& out, bool* unread, std::chrono::milliseconds wait) {
    FILE* f = qilin::rt::open_file_waiting(p, "rb", wait);
    if (unread) {
        std::error_code ec;
        *unread = !f && fs::status(p, ec).type() != fs::file_type::not_found;
    }
    if (!f) return false;
    std::vector<uint8_t> loaded;
    uint8_t buf[65536];
    // No Mii file is near 4 MB (kFileSize is 760 KB): a backup or video dropped by mistake under
    // that name was read whole, and an out-of-memory then ended the game at every start.
    constexpr size_t kMost = size_t{4} << 20;
    bool too_big = false;
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) {
        if (loaded.size() + n > kMost) {
            too_big = true;
            break;
        }
        loaded.insert(loaded.end(), buf, buf + n);
    }
    bool ok = !too_big && !std::ferror(f);
    ok = std::fclose(f) == 0 && ok;
    if (ok) out.swap(loaded);
    return ok;
}
bool read_all(const fs::path& p, std::vector<uint8_t>& out) { return read_waiting(p, out, nullptr, kStartWait); }

bool write_all(const fs::path& p, std::span<const uint8_t> data) {
    const auto bytes = data.empty() ? std::string_view{} : std::string_view(reinterpret_cast<const char*>(data.data()), data.size());
    return qilin::rt::write_file_atomically(p, bytes);
}

fs::path shared_folder() {
    // PUNCHOUT_SAVE_DIR or QILIN_SAVE_DIR (the launcher's: one game, so it names the data folder
    // itself) keeps the Miis inside the folder chosen; otherwise qilin/miis, the folder the Wii
    // Sports, Wii Play and Wii Sports Resort ports share, so their Miis are Punch-Out!!'s too.
#if defined(_WIN32)
    const wchar_t* env = _wgetenv(L"PUNCHOUT_SAVE_DIR");
    if (!env || !*env) env = _wgetenv(L"QILIN_SAVE_DIR");
#else
    const char* env = std::getenv("PUNCHOUT_SAVE_DIR");
    if (!env || !*env) env = std::getenv("QILIN_SAVE_DIR");
#endif
    const fs::path data = qilin::host::user_folder();
    return (env && *env ? data : data.parent_path()) / "miis";
}

fs::path shared_file(const fs::path& shared_dir) { return shared_dir / "database" / kDropName; }

namespace {
std::mutex g_lock;  // the shared file, between the game's thread and the menu's
fs::path g_shared_dir, g_nand;
// The hidden part (kHiddenAt on, without the CRC, which covers the Miis too) of the database the
// game was given at its start, or last shared from it: what game_wrote compares both sides with.
std::vector<uint8_t> g_given_hidden;
std::vector<uint8_t> hidden_part(std::span<const uint8_t> d) {
    std::vector<uint8_t> out;
    if (d.size() < kFileSize) return out;
    out.assign(d.begin() + kHiddenAt, d.begin() + (kDatabaseSize - 2));
    out.insert(out.end(), d.begin() + kDatabaseSize, d.begin() + kFileSize);
    return out;
}

class SharedWriteLock {
public:
    explicit SharedWriteLock(const fs::path& dir) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec) return;
        const fs::path file = dir / "database.lock";
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
#if !defined(_WIN32)
        const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return;
#endif
        do {
#if defined(_WIN32)
            handle_ = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle_ != INVALID_HANDLE_VALUE) return;
            const DWORD error = GetLastError();
            if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) break;
#else
            if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
                handle_ = fd;
                return;
            }
            if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) break;
#endif
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        } while (std::chrono::steady_clock::now() < deadline);
#if !defined(_WIN32)
        close(fd);
#endif
    }
    ~SharedWriteLock() {
#if defined(_WIN32)
        if (*this) CloseHandle(handle_);
#else
        if (*this) close(handle_);
#endif
    }
    SharedWriteLock(const SharedWriteLock&) = delete;
    SharedWriteLock& operator=(const SharedWriteLock&) = delete;
    explicit operator bool() const {
#if defined(_WIN32)
        return handle_ != INVALID_HANDLE_VALUE;
#else
        return handle_ >= 0;
#endif
    }

private:
#if defined(_WIN32)
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int handle_ = -1;
#endif
};

// A whole file: at least kFileSize bytes (RFL writes hidden Miis after the database).
std::vector<uint8_t> whole(std::vector<uint8_t> d) {
    // Exactly the file RFL makes: shorter is padded, and bytes past its end (a tool's padding) are
    // dropped rather than carried into the shared database and the game's flash copy.
    d.resize(kFileSize, 0);
    return d;
}
bool read_valid(const fs::path& p, std::vector<uint8_t>& d, bool* unread = nullptr, std::chrono::milliseconds wait = kStartWait) {
    std::string why;
    std::error_code ec;
    if (const fs::file_type type = fs::status(p, ec).type(); type != fs::file_type::regular) {
        if (unread) *unread = type == fs::file_type::none;
        return false;
    }
    return read_waiting(p, d, unread, wait) && valid_database(d, why);
}
bool has_database_header(std::span<const uint8_t> db) {
    return db.size() >= kDatabaseSize && be32(db, 0) == 0x524E4F44u && be32(db, kHiddenAt) == 0x524E4844u;
}
// Replaces the shared database, the one before kept in <dir>/save-backups.
bool replace_shared(const fs::path& dir, std::span<const uint8_t> d, std::string& error) {
    const fs::path file = shared_file(dir);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (fs::exists(file, ec) && !backup_save(file.parent_path(), file, error)) {
        error = "the Miis there couldn't be kept in the save history (" + error + ")";
        return false;
    }
    if (!write_all(file, d)) {
        error = qilin::utf8_path(file) + " couldn't be written";
        return false;
    }
    return true;
}
unsigned import_drops_locked(const fs::path& data_folder, const fs::path& shared_dir, const Log& log) {
    unsigned imported = 0;
    std::error_code ec;
    // Both folders may hold a drop. Each import replaces the shared database, so the second one
    // used to replace the first without a word; the newer file is imported, the other set aside
    // (renamed .not-imported) and said, so it isn't imported over it at the next start.
    std::vector<fs::path> drops;
    for (const fs::path& drop : {data_folder / kDropName, shared_dir / kDropName})
        if (fs::is_regular_file(drop, ec) &&
            std::none_of(drops.begin(), drops.end(), [&](const fs::path& d) { return fs::equivalent(d, drop, ec); }))
            drops.push_back(drop);
    if (drops.size() == 2) {
        const auto time = [&](const fs::path& p) { std::error_code e; return fs::last_write_time(p, e); };
        const size_t older = time(drops[0]) > time(drops[1]) ? 1 : 0;
        fs::path aside = drops[older];
        aside += ".not-imported";
        qilin::rt::rename_file(drops[older], aside, ec);
        log("Miis: two databases were dropped in (" + qilin::utf8_path(drops[0]) + " and " + qilin::utf8_path(drops[1]) +
            "): only the newer, " + qilin::utf8_path(drops[1 - older]) + ", is imported" +
            (ec ? std::string(" (the other can't be renamed, ") + ec.message() + ")" : " (the other is now " + qilin::utf8_path(aside.filename()) + ")"));
        ec.clear();
        drops.erase(drops.begin() + static_cast<std::ptrdiff_t>(older));
    }
    for (const fs::path& drop : drops) {
        std::vector<uint8_t> d;
        std::string why, error;
        if (!read_all(drop, d)) {
            log("Miis: " + qilin::utf8_path(drop) + " can't be read (it is open in another program, not readable, or over "
                "4 MB, far larger than a Mii database): not imported");
        } else if (!valid_database(d, why)) {
            log("Miis: " + qilin::utf8_path(drop) + " isn't imported: " + why);
        } else if (!replace_shared(shared_dir, whole(d), error)) {
            log("Miis: " + error + ": nothing imported");
        } else {
            fs::path done = drop;
            done += ".imported";
            // Renamed once imported, waiting a moment for a drop that is held (a virus scanner reading
            // the file just copied in): a plain rename failed then, the drop stayed, and every start
            // imported it again, over the Miis made since.
            qilin::rt::rename_file(drop, done, ec);
            log("Miis: imported " + std::to_string(count_miis(d)) + " Miis from " + qilin::utf8_path(drop) + " for every game sharing them" +
                (ec ? " (it can't be renamed, " + ec.message() + ": remove it, or the next start imports it again over any Miis made meanwhile)"
                    : " (now " + qilin::utf8_path(done.filename()) + ")"));
            ec.clear();
            ++imported;
        }
    }
    return imported;
}
}  // namespace

unsigned import_drops(const fs::path& data_folder, const fs::path& shared_dir, const Log& log) {
    std::lock_guard hold(g_lock);
    const SharedWriteLock lock(shared_dir);
    if (!lock) {
        log("Miis: the shared database could not be locked for import");
        return 0;
    }
    return import_drops_locked(data_folder, shared_dir, log);
}

namespace {
bool g_restored = false;  // restored_from_history, for the next prepare
}  // namespace

void restored_from_history() {
    std::lock_guard hold(g_lock);
    g_restored = true;
}

void prepare(const fs::path& nand, const fs::path& data_folder, const fs::path& shared_dir, const Log& log) {
    std::lock_guard hold(g_lock);
    g_nand = nand, g_shared_dir = shared_dir;
    // What the game will read when its copy is left as it is (a failed lock or backup, below): the
    // hidden Miis it was given, for game_wrote to compare with. Left empty, its first save put the
    // game's hidden Miis over the shared ones, losing any another game or an import added meanwhile.
    const auto keep_own = [&] {
        std::vector<uint8_t> own;
        std::error_code e;
        g_given_hidden.clear();
        if (!fs::is_regular_file(nand / kDatabasePath, e)) return;
        // (Its copy can't be read: not known, which no hidden part equals, so that the shared ones are kept.)
        g_given_hidden = read_all(nand / kDatabasePath, own) ? hidden_part(own) : std::vector<uint8_t>{0};
    };
    const SharedWriteLock lock(shared_dir);
    if (!lock) {
        log("Miis: the shared database could not be locked; this game's copy is unchanged");
        keep_own();
        return;  // (a restore asked for stays asked for, for the next start: taken here, it was lost)
    }
    const bool restored = std::exchange(g_restored, false);
    const fs::path file = shared_file(shared_dir), target = nand / kDatabasePath;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::create_directories(target.parent_path(), ec);

    // A database another program holds (a virus scanner, a cloud folder) for longer than it is waited for is
    // left as it is, said on screen, and this start changes nothing: a good one was set aside as damaged,
    // and starter Miis took its place.
    const auto leave = [&](const fs::path& held) {
        log("Miis: " + qilin::utf8_path(held) + " can't be opened (another program holds it): left as it is, and this game "
            "plays with its own Miis this time");
        qilin::saves::unread_saves().add(held);
        keep_own();
    };
    bool unread = false;

    // 0. The game's copy restored from its save history (Game, Previous saves): its Miis become the
    // shared ones. Step 4 put the shared ones back over it (filing the restored copy in the history
    // again), so a restore of the Miis never took.
    if (restored) {
        std::vector<uint8_t> own;
        std::string error;
        if (!read_valid(target, own))
            log("Miis: the restored database isn't whole: the shared Miis are kept");
        else if (!replace_shared(shared_dir, whole(own), error))
            log("Miis: the restored Miis couldn't be shared (" + error + ")");
        else
            log("Miis: the restored database's " + std::to_string(count_miis(own)) + " Miis are now shared with the other games");
    }

    // 1. A database the player dropped in.
    import_drops_locked(data_folder, shared_dir, log);

    // 2. No shared database yet, or a damaged one.
    std::vector<uint8_t> shared;
    if (!read_valid(file, shared, &unread)) {
        if (unread) {
            // (A game with no database of its own yet is given one to go on with; the shared one replaces it.)
            if (std::error_code own_ec; fs::status(target, own_ec).type() == fs::file_type::not_found) (void)write_all(target, starter_database());
            return leave(file);
        }
        // Set aside, or left alone: one that couldn't be moved (held open by another program) was
        // said to be set aside all the same, and then replaced below, kept nowhere.
        bool in_the_way = false;
        if (fs::exists(file, ec)) {
            fs::path aside = file;
            aside += ".damaged";
            if (!fs::is_regular_file(file, ec)) {
                in_the_way = true;
                log("Miis: " + qilin::utf8_path(file) + " isn't a database file: left as it is");
            } else if (qilin::rt::rename_file(file, aside, ec); ec) {
                in_the_way = true;
                log("Miis: " + qilin::utf8_path(file) + " can't be read and can't be set aside (" + ec.message() +
                    "): left as it is, and this game plays with its own Miis this time");
            } else {
                log("Miis: " + qilin::utf8_path(file) + " is damaged: set aside as " + qilin::utf8_path(aside.filename()));
            }
        }
        std::vector<uint8_t> own;
        const bool own_valid = read_valid(target, own, &unread);
        if (unread) return leave(target);
        if (own_valid && count_miis(own) > 0) {
            shared = whole(own);
            log("Miis: this game's " + std::to_string(count_miis(own)) + " Miis are now shared with the other games");
        } else {
            shared = starter_database();
            log("Miis: no Miis yet, so " + std::to_string(count_miis(shared)) +
                " starter Miis were made (a Wii Sports port's Mii page, F1, changes them; to bring your own, put a copy of "
                "RFL_DB.dat in " + qilin::utf8_path(shared_dir) + ")");
        }
        if (!in_the_way && !write_all(file, shared)) log("Miis: " + qilin::utf8_path(file) + " couldn't be written");
    }

    // 3. None left: the starters come back.
    if (count_miis(shared) == 0) {
        shared = whole(shared);
        const unsigned n = add_starters(shared);
        seal(shared);
        std::string error;
        if (replace_shared(shared_dir, shared, error))
            log("Miis: the database held no Miis, so the " + std::to_string(n) + " starter Miis were put back");
        else
            log("Miis: " + error);
    }

    // 4. Into the game's flash. A copy there holding other Miis (an import of an
    // earlier version) goes to the game's save history first.
    shared = whole(std::move(shared));
    std::vector<uint8_t> own;
    const bool have = fs::is_regular_file(target, ec) && read_waiting(target, own, &unread, kStartWait);
    if (unread) return leave(target);
    if (!have || own != shared) {
        std::string error;
        if (have && count_miis(own) > 0 && !std::equal(own.data(), own.data() + std::min<size_t>(own.size(), kHiddenAt), shared.data()) &&
            !backup_save(nand, target, error)) {
            log("Miis: the game's own copy couldn't be kept in the save history (" + error + ")");
            keep_own();
            return;
        }
        if (!write_all(target, shared)) log("Miis: " + qilin::utf8_path(target) + " couldn't be written");
    }
    // (What the game reads, written or kept: own when the write above failed or was held back.)
    std::vector<uint8_t> given;
    g_given_hidden = hidden_part(read_all(target, given) ? std::span<const uint8_t>(given) : std::span<const uint8_t>(shared));
}

void game_wrote(const Log& log) {
    std::lock_guard hold(g_lock);
    if (g_nand.empty()) return;
    const SharedWriteLock lock(g_shared_dir);
    if (!lock) {
        log("Miis: the shared database could not be locked to share the game's changes");
        return;
    }
    std::vector<uint8_t> game, shared;
    std::string why;
    if (!read_all(g_nand / kDatabasePath, game) || !valid_database(game, why)) {
        log("Miis: the game's database isn't whole after its write (" + why + "): the shared one is kept");
        return;
    }
    // The games write only the hidden part (RFLiWriteCtrlToHiddenDB; the Miis they
    // write back are the ones they read at start). The shared Miis stay as they
    // are now, changed meanwhile or not (the settings menu, another game).
    // Its hidden part only when the game changed it, and only over the one it was given: a game
    // writing back the hidden Miis it read at start put them over any the shared database got
    // meanwhile (another game's visitors, an import there), which were lost.
    const std::vector<uint8_t> game_hidden = hidden_part(whole(game));
    if (!g_given_hidden.empty() && game_hidden == g_given_hidden) return;
    std::vector<uint8_t> out = whole(game);
    bool unread = false;
    const bool there = read_valid(shared_file(g_shared_dir), shared, &unread);
    if (unread) {
        log("Miis: " + qilin::utf8_path(shared_file(g_shared_dir)) + " can't be opened (another program holds it): left as it is, and the game's "
            "change isn't shared");
        return;
    }
    if (there) {
        shared = whole(shared);
        if (!g_given_hidden.empty() && hidden_part(shared) != g_given_hidden) {
            log("Miis: the shared database's hidden Miis changed while the game ran (another game, or an import): kept, "
                "and the ones this game met aren't shared");
            return;
        }
        std::copy(shared.begin(), shared.begin() + kHiddenAt, out.begin());
        seal(out);
    }
    if (out == shared) return;
    std::string error;
    if (!replace_shared(g_shared_dir, out, error)) log("Miis: the game's change couldn't be shared: " + error);
    else g_given_hidden = game_hidden;
}

std::vector<uint8_t> load_shared(const fs::path& shared_dir) {
    std::lock_guard hold(g_lock);
    std::vector<uint8_t> d;
    bool unread = false;
    if (read_valid(shared_file(shared_dir), d, &unread, kMenuWait)) return whole(d);
    // (Held by another program: the game's own copy shows the same Miis; what is changed is put into the
    // shared one once that can be read, save_shared_edits.)
    if (unread && !g_nand.empty() && read_valid(g_nand / kDatabasePath, d, nullptr, kMenuWait)) return whole(d);
    return starter_database();
}

bool save_shared(const fs::path& shared_dir, std::span<const uint8_t> db, std::string& error) {
    std::lock_guard hold(g_lock);
    if (!has_database_header(db)) {
        error = "not a database";
        return false;
    }
    const SharedWriteLock lock(shared_dir);
    if (!lock) {
        error = "the shared database could not be locked";
        return false;
    }
    std::vector<uint8_t> out;
    bool unread = false;
    if (!read_valid(shared_file(shared_dir), out, &unread, kMenuWait)) out = empty_database();
    if (unread) {
        error = qilin::utf8_path(shared_file(shared_dir)) + " can't be opened (another program may have it open): try again in a moment";
        return false;
    }
    out = whole(out);
    std::copy(db.begin(), db.begin() + kHiddenAt, out.begin());
    seal(out);
    std::vector<uint8_t> now;
    if (read_all(shared_file(shared_dir), now) && now == out) return true;
    return replace_shared(shared_dir, out, error);
}

bool save_shared_edits(const fs::path& shared_dir, std::span<const uint8_t> original,
                       std::vector<uint8_t>& edited, std::string& error) {
    if (!has_database_header(original) || !has_database_header(edited)) {
        error = "not a database";
        return false;
    }
    std::lock_guard hold(g_lock);
    const SharedWriteLock lock(shared_dir);
    if (!lock) {
        error = "the shared database could not be locked";
        return false;
    }
    std::vector<uint8_t> current;
    bool unread = false;
    if (!read_valid(shared_file(shared_dir), current, &unread, kMenuWait)) current = starter_database();
    if (unread) {
        error = qilin::utf8_path(shared_file(shared_dir)) + " can't be opened (another program may have it open): try again in a moment";
        return false;
    }
    current = whole(std::move(current));
    auto merged = current;
    for (unsigned i = 0; i < kSlots; ++i) {
        const Raw before = slot(original, i), local = slot(edited, i), remote = slot(current, i);
        if (before == local || local == remote) continue;
        if (before != remote) {
            error = "Mii slot " + std::to_string(i + 1) + " changed in another editor";
            return false;
        }
        put_slot(merged, i, local);
    }
    if (merged != current) {
        seal(merged);
        if (!replace_shared(shared_dir, merged, error)) return false;
    }
    edited.swap(merged);
    error.clear();
    return true;
}

bool export_shared(const fs::path& shared_dir, fs::path& written, std::string& error) {
    std::lock_guard hold(g_lock);
    std::vector<uint8_t> d;
    bool unread = false;
    if (!read_valid(shared_file(shared_dir), d, &unread, kMenuWait)) {
        if (unread) {
            error = qilin::utf8_path(shared_file(shared_dir)) + " can't be opened (another program may have it open): try again in a moment";
            return false;
        }
        error = "there is no shared Mii database yet (it is made when a game starts)";
        return false;
    }
    written = shared_dir / "export" / kDropName;
    std::error_code ec;
    fs::create_directories(written.parent_path(), ec);
    if (!write_all(written, whole(d))) {
        error = qilin::utf8_path(written) + " couldn't be written";
        return false;
    }
    return true;
}

}  // namespace punchout::mii
