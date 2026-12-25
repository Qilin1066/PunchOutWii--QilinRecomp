// The Mii database (mii_db.hpp): its build and CRC, the starter Miis against
// RFL's own checks, edits, random faces, and sharing it between the games.
//
// rfl_takes() below is RFL's check written out a second time, apart from the
// field table mii_db.cpp uses: RFLiGetCharData (RFL_Database.c) with
// RFLiConvertRaw2Info, RFLiCheckValidInfo and RFLiCheckBirthday
// (RFL_DataUtility.c) and RFLiIsValidOnNAND, as the games' June 2007 RFL has
// them (the three games' RFLiCheckValidInfo and RFLiGetCharData are the same
// instructions), on the bit-fields of RFLiCharData (RFLi_Types.h) as the
// compiler lays them out: the first field in the top bits of its halfword.
#include "mii_db.hpp"
#include "held_save_cases.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include <share.h>
#endif

#include "qilin/host/paths.hpp"
#include <fstream>
#include <limits>

#include "qilin/rt/file.hpp"

namespace fs = std::filesystem;
namespace mii = punchout::mii;

namespace {
fs::path folder;
}
namespace qilin::host {
fs::path user_folder() { return folder / "game"; }
}  // namespace qilin::host

namespace {
int failures = 0;
void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

unsigned h(const mii::Raw& m, unsigned at) { return unsigned(m[at]) << 8 | m[at + 1]; }
unsigned bits(unsigned word, unsigned first, unsigned width) { return (word >> (16 - first - width)) & ((1u << width) - 1); }

bool rfl_takes(const mii::Raw& m) {
    // RFLiIsValidID
    bool any = false;
    for (unsigned k = 0; k < 8; ++k) any = any || m[0x18 + k];
    if (!any) return false;
    const unsigned w0 = h(m, 0x00), w20 = h(m, 0x20), w22 = h(m, 0x22), w24 = h(m, 0x24), w26 = h(m, 0x26), w28 = h(m, 0x28),
                   w2a = h(m, 0x2A), w2c = h(m, 0x2C), w2e = h(m, 0x2E), w30 = h(m, 0x30), w32 = h(m, 0x32), w34 = h(m, 0x34);
    // RFLiCheckValidInfo, in its order, with RFLi_Config.h's limits.
    if (bits(w20, 0, 3) > 7 || bits(w20, 3, 3) > 5 || bits(w20, 6, 4) > 11) return false;          // faceline
    if (bits(w22, 0, 7) > 71 || bits(w22, 7, 3) > 7 || bits(w22, 10, 1) > 1) return false;         // hair
    if (bits(w28, 0, 6) > 47 || bits(w2a, 0, 3) > 5 || bits(w2a, 3, 4) > 7 || bits(w28, 6, 5) > 7 ||  // eye
        bits(w2a, 7, 4) > 12 || bits(w28, 11, 5) > 18)
        return false;
    if (bits(w24, 0, 5) > 23 || bits(w26, 0, 3) > 7 || bits(w26, 3, 4) > 8 || bits(w24, 5, 5) > 11 ||  // eyebrow
        bits(w26, 12, 4) > 12 || bits(w26, 7, 5) < 3 || bits(w26, 7, 5) > 18)
        return false;
    if (bits(w2c, 0, 4) > 11 || bits(w2c, 4, 4) > 8 || bits(w2c, 8, 5) > 18) return false;  // nose
    if (bits(w2e, 0, 5) > 23 || bits(w2e, 5, 2) > 2 || bits(w2e, 7, 4) > 8 || bits(w2e, 11, 5) > 18) return false;  // mouth
    if (bits(w32, 0, 2) > 3 || bits(w32, 2, 2) > 3 || bits(w32, 4, 3) > 7 || bits(w32, 7, 4) > 8 || bits(w32, 11, 5) > 16)
        return false;  // beard
    if (bits(w30, 0, 4) > 8 || bits(w30, 4, 3) > 5 || bits(w30, 7, 4) > 7 || bits(w30, 11, 5) > 20) return false;  // glasses
    if (bits(w34, 0, 1) > 1 || bits(w34, 1, 4) > 8 || bits(w34, 10, 5) > 16 || bits(w34, 5, 5) > 30) return false;  // mole
    if (h(m, 0x02) == 0) return false;  // RFLiIsValidName2: name[0] != 0
    if (m[0x16] > 128 || m[0x17] > 128) return false;
    // (sex is one bit: never > RFLSex_Female)
    const unsigned month = bits(w0, 2, 4), day = bits(w0, 6, 5);  // RFLiCheckBirthday
    static const unsigned kDayMax[13] = {0, 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 0 && day != 0) return false;
    if (month != 0 && day == 0) return false;
    if (month > 12 || day > 31) return false;
    if (day > kDayMax[month]) return false;
    if (bits(w0, 11, 4) >= 12) return false;  // favourite colour
    const uint32_t id0 = uint32_t{m[0x18]} << 24 | uint32_t{m[0x19]} << 16 | uint32_t{m[0x1A]} << 8 | m[0x1B];
    const bool temporary = id0 & 0x20000000u;
    const bool special = !temporary && !(id0 & 0x80000000u);  // RFLiIsSpecialID
    if (special && !bits(w20, 13, 1)) return false;           // ... only on a local-only Mii
    if (temporary) return false;                              // RFLiIsValidOnNAND
    return true;
}

std::vector<uint8_t> file(const fs::path& p) {
    std::vector<uint8_t> d;
    mii::read_all(p, d);
    return d;
}
}  // namespace

int main() {
    folder = fs::temp_directory_path() / ("punchout-mii-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                                                 std::to_string(std::random_device{}()));
    fs::create_directories(folder / "game");

    // ---- the database's build and CRC
    {
        // RFL's CRC: CRC-16/XMODEM's polynomial from 0 with the bits shifted in last ("123456789" -> 0x31C3
        // as XMODEM, with two zero bytes after it, since the bits go in after the shift).
        const char* text = "123456789";
        std::vector<uint8_t> v(text, text + 9);
        v.push_back(0), v.push_back(0);
        check(mii::crc16(v) == 0x31C3, "the CRC is RFLiCalculateCRC's (XMODEM with the bits shifted in last)");
        std::vector<uint8_t> e = mii::empty_database();
        std::string why;
        check(e.size() == mii::kFileSize && mii::valid_database(e, why) && mii::count_miis(e) == 0 && mii::crc16(std::span(e).first(mii::kDatabaseSize)) == 0,
              "an empty database: whole file, RFL's CRC comes to 0, no Miis");
        check(mii::be32(e, 0) == 0x524E4F44u && mii::be32(e, 0x1CEC) == 0x80000000u && mii::be32(e, 0x1D00) == 0x524E4844u &&
                  mii::be32(e, 0x1D04) == 0xFFFFFFFFu && mii::be32(e, 0x1D08 + 8) == 0x7FFF7FFFu &&
                  mii::be32(e, 0x1D08 + 12 * 9999 + 8) == 0x7FFF7FFFu,
              "an empty database as RFLiClearDBBuffer leaves it (marks, isolation, free hidden list)");
        e[0x500] ^= 0x10;
        check(!mii::valid_database(e, why) && why.find("checksum") != std::string::npos, "a changed byte breaks the CRC");
        mii::seal(e);
        check(mii::valid_database(e, why), "sealing puts the CRC right again");
    }

    // ---- the field layout, against RFLiCharData's bit-fields by hand
    {
        mii::Raw m{};
        mii::set(m, mii::kSex, 1), mii::set(m, mii::kBirthMonth, 3), mii::set(m, mii::kBirthDay, 14);
        mii::set(m, mii::kFavoriteColor, 4), mii::set(m, mii::kFavorite, 1);
        check(h(m, 0) == (1u << 14 | 3u << 10 | 14u << 5 | 4u << 1 | 1u), "personal halfword: sex, month, day, colour, favourite");
        mii::set(m, mii::kEyeType, 47), mii::set(m, mii::kEyeRotate, 7), mii::set(m, mii::kEyeY, 18);
        check(h(m, 0x28) == (47u << 10 | 7u << 5 | 18u), "eye halfword: type, rotate, y");
        mii::set(m, mii::kMoleType, 1), mii::set(m, mii::kMoleScale, 8), mii::set(m, mii::kMoleY, 30), mii::set(m, mii::kMoleX, 16);
        check(h(m, 0x34) == (1u << 15 | 8u << 11 | 30u << 6 | 16u << 1), "mole halfword: type, scale, y, x, padding");
        mii::set(m, mii::kHeight, 100), mii::set(m, mii::kBuild, 7);
        check(m[0x16] == 100 && m[0x17] == 7, "height and build bytes");
        mii::set(m, mii::kLocalOnly, 1);
        check(h(m, 0x20) == 1u << 2, "local-only bit of the face halfword");
        mii::set_name(m, u"Abcdefghijkl");
        check(mii::name(m) == u"Abcdefghij" && h(m, 0x02) == 'A' && h(m, 0x14) == 'j', "a name: UTF-16BE, ten characters at most");
        mii::set_creator(m, u"Zed");
        check(mii::creator(m) == u"Zed" && h(m, 0x36) == 'Z' && h(m, 0x3C) == 0, "the creator at 0x36");
        check(mii::from_utf8("Zoë ✓") == u"Zoë ✓" && mii::to_utf8(u"Zoë ✓") == "Zoë ✓" && mii::from_utf8("\xF0\x9F\x98\x80") == u"?",
              "UTF-8 to and from the Wii's UTF-16");
    }

    {
        mii::Raw m{};
        mii::set_name(m, std::u16string_view(u"A\0Tail", 6));
        check(mii::name(m) == u"A" && h(m, 0x06) == 0, "bytes after a name terminator are cleared");
        check(mii::from_utf8("\xC0\x80" "A\xE0\x80\x80" "B") == u"?A?B", "overlong UTF-8 does not produce embedded terminators");

        std::vector<uint8_t> short_db(4 + mii::kMiiSize + 1, 0);
        mii::put_slot(short_db, 0, m);
        const auto original = short_db;
        mii::put_slot(short_db, 1, m);
        mii::clear_slot(short_db, 1);
        mii::seal(short_db);
        check(short_db == original && mii::slot(short_db, 1) == mii::Raw{} && !mii::slot_used(short_db, 1),
              "an incomplete slot and incomplete database footer are left alone");
        mii::set_create_id(m, mii::new_create_id({}, 0));
        mii::put_slot(short_db, 0, m);
        check(mii::first_free_slot(short_db) == -1 && mii::new_create_id(short_db, 0) != mii::create_id(m),
              "the existing complete slot is considered and no incomplete slot is offered");
        check(mii::new_create_id({}, std::numeric_limits<int64_t>::min()) == mii::new_create_id({}, 0),
              "dates before the Mii epoch use the first timestamp bucket");
    }

    // ---- the starter Miis
    std::vector<mii::Raw> starters = mii::starter_miis();
    {
        check(starters.size() >= 6 && starters.size() <= 10, "six to ten starter Miis");
        std::set<mii::CreateId> ids;
        std::set<std::u16string> names;
        unsigned women = 0;
        for (const mii::Raw& m : starters) {
            std::string why;
            const std::string who = mii::to_utf8(mii::name(m));
            check(mii::rfl_accepts(m, &why), "starter " + who + " passes the runtime's check " + why);
            check(rfl_takes(m), "starter " + who + " passes RFL's check written out");
            const mii::CreateId id = mii::create_id(m);
            check((id[0] & 0xE0) == 0x80 && id[4] == mii::kConsoleId[0] && id[7] == mii::kConsoleId[3],
                  "starter " + who + ": a normal create ID with the console part");
            ids.insert(id), names.insert(mii::name(m));
            women += mii::get(m, mii::kSex);
        }
        check(ids.size() == starters.size() && names.size() == starters.size(), "starters: every create ID and name its own");
        check(women * 2 == starters.size(), "starters: as many women as men");
        std::vector<uint8_t> d = mii::starter_database();
        std::string why;
        check(mii::valid_database(d, why) && mii::count_miis(d) == starters.size(), "the starter database is whole and holds them");
        for (unsigned i = 0; i < starters.size(); ++i) check(mii::slot(d, i) == starters[i], "starter in slot " + std::to_string(i));
    }

    // ---- RFL's checks: both agree on what's wrong
    {
        const mii::Raw good = starters[0];
        struct Bad { const char* what; void (*spoil)(mii::Raw&); };
        const Bad bad[] = {
            {"no create ID", [](mii::Raw& m) { mii::set_create_id(m, {}); }},
            {"a temporary create ID", [](mii::Raw& m) { m[0x18] = 0x20; }},
            {"a special create ID, not local", [](mii::Raw& m) { m[0x18] = 0x00; m[0x19] = 1; }},
            {"no name", [](mii::Raw& m) { mii::set_name(m, u""); }},
            {"30 February", [](mii::Raw& m) { mii::set(m, mii::kBirthMonth, 2); mii::set(m, mii::kBirthDay, 30); }},
            {"a month without a day", [](mii::Raw& m) { mii::set(m, mii::kBirthMonth, 5); mii::set(m, mii::kBirthDay, 0); }},
            {"month 13", [](mii::Raw& m) { mii::set(m, mii::kBirthMonth, 13); mii::set(m, mii::kBirthDay, 1); }},
            {"colour 12", [](mii::Raw& m) { mii::set(m, mii::kFavoriteColor, 12); }},
            {"height 129", [](mii::Raw& m) { mii::set(m, mii::kHeight, 129); }},
            {"hair 72", [](mii::Raw& m) { mii::set(m, mii::kHairType, 72); }},
            {"eye angle 8", [](mii::Raw& m) { mii::set(m, mii::kEyeRotate, 8); }},
            {"eyebrow height 2", [](mii::Raw& m) { mii::set(m, mii::kEyebrowY, 2); }},
            {"glasses 9", [](mii::Raw& m) { mii::set(m, mii::kGlassType, 9); }},
            {"mole across 17", [](mii::Raw& m) { mii::set(m, mii::kMoleX, 17); }},
            {"skin colour 6", [](mii::Raw& m) { mii::set(m, mii::kFaceColor, 6); }},
        };
        for (const Bad& b : bad) {
            mii::Raw m = good;
            b.spoil(m);
            check(!mii::rfl_accepts(m) && !rfl_takes(m), std::string("refused by both: ") + b.what);
        }
        mii::Raw local = good;
        local[0x18] = 0x00, local[0x19] = 1;
        mii::set(local, mii::kLocalOnly, 1);
        check(mii::rfl_accepts(local) && rfl_takes(local), "a special create ID on a local-only Mii is taken by both");
        mii::Raw leap = good;
        mii::set(leap, mii::kBirthMonth, 2), mii::set(leap, mii::kBirthDay, 29);
        mii::Raw none = good;
        mii::set(none, mii::kBirthMonth, 0), mii::set(none, mii::kBirthDay, 0);
        check(mii::rfl_accepts(leap) && rfl_takes(leap) && mii::rfl_accepts(none) && rfl_takes(none), "29 February and no birthday are taken");
        // Every value of every field: the two checks agree.
        bool agree = true;
        for (unsigned f = 0; f < mii::kFieldCount; ++f)
            for (unsigned v = 0; v < (1u << mii::field(mii::FieldId(f)).width); ++v) {
                mii::Raw m = good;
                mii::set(m, mii::FieldId(f), v);
                if (f == mii::kBirthMonth || f == mii::kBirthDay) mii::set(m, f == mii::kBirthMonth ? mii::kBirthDay : mii::kBirthMonth, 1);
                agree = agree && mii::rfl_accepts(m) == rfl_takes(m) && (mii::get(m, mii::FieldId(f)) == v);
            }
        check(agree, "every value of every field: the field table and RFL's check written out agree");
    }

    // ---- random faces and new Miis
    {
        std::mt19937 rng(1234);
        std::vector<uint8_t> d = mii::starter_database();
        bool all = true;
        std::set<mii::CreateId> ids;
        for (unsigned i = 0; i < 2000; ++i) {
            mii::Raw m = mii::random_mii(d, rng, 1796083200 + i / 3);  // (several a second: the IDs still differ)
            all = all && mii::rfl_accepts(m) && rfl_takes(m);
            if (i < 80) {
                const int at = mii::first_free_slot(d);
                mii::put_slot(d, unsigned(at), m);
            }
            ids.insert(mii::create_id(m));
        }
        check(all, "2000 random Miis all pass RFL's check");
        check(ids.size() >= 80, "new create IDs don't repeat one in the database");
        std::set<mii::CreateId> in_db;
        for (unsigned i = 0; i < mii::kSlots; ++i)
            if (mii::slot_used(d, i)) in_db.insert(mii::create_id(mii::slot(d, i)));
        check(in_db.size() == 88 && mii::count_miis(d) == 88, "88 Miis, each its own create ID");
        mii::Raw kept = starters[2];
        mii::randomise_face(kept, rng, 1);
        check(mii::name(kept) == mii::name(starters[2]) && mii::create_id(kept) == mii::create_id(starters[2]) &&
                  mii::get(kept, mii::kBirthDay) == mii::get(starters[2], mii::kBirthDay) && mii::rfl_accepts(kept),
              "a new face keeps the name, birthday and create ID");
        // A full database: no free slot.
        for (int at; (at = mii::first_free_slot(d)) >= 0;) mii::put_slot(d, unsigned(at), mii::random_mii(d, rng, 1796083200));
        check(mii::count_miis(d) == 100 && mii::first_free_slot(d) == -1, "a full database has no free slot");
    }

    // ---- an edit round-trips through the file
    {
        std::vector<uint8_t> d = mii::starter_database();
        mii::Raw m = mii::slot(d, 3);
        mii::set_name(m, mii::from_utf8("Sørina"));
        mii::set_creator(m, u"Tester");
        mii::set(m, mii::kHairType, 70), mii::set(m, mii::kGlassType, 8), mii::set(m, mii::kMoleType, 1);
        mii::set(m, mii::kBirthMonth, 12), mii::set(m, mii::kBirthDay, 31), mii::set(m, mii::kHeight, 128);
        mii::put_slot(d, 3, m);
        mii::clear_slot(d, 5);
        mii::seal(d);
        const fs::path p = folder / "edit" / "RFL_DB.dat";
        fs::create_directories(p.parent_path());
        // Another game writing the shared database at the same moment has its own copy beside it,
        // open: this write neither takes it over nor fails on it.
        fs::path theirs = p;
        theirs += ".new";
        FILE* other = qilin::rt::open_file(theirs, "wb");
        check(other && std::fputs("another game's", other) >= 0 && std::fflush(other) == 0, "another game's copy, open");
        check(mii::write_all(p, d), "edited database written");
        if (other) std::fclose(other);
        const std::string mark = "another game's";
        check(file(theirs) == std::vector<uint8_t>(mark.begin(), mark.end()), "another game's copy is left as it was");
        fs::remove(theirs);
        size_t beside = 0;
        for (const auto& e : fs::directory_iterator(p.parent_path())) beside += e.path() != p;
        check(beside == 0, "and no copy of this write is left beside it");
        std::vector<uint8_t> back = file(p);
        std::string why;
        check(back == d && mii::valid_database(back, why) && mii::slot(back, 3) == m && mii::to_utf8(mii::name(mii::slot(back, 3))) == "Sørina" &&
                  mii::rfl_accepts(mii::slot(back, 3)) && !mii::slot_used(back, 5) && mii::count_miis(back) == 7 &&
                  mii::first_free_slot(back) == 5,
              "an edit and a deletion read back the same; the freed slot is the first free one");
    }

    // ---- sharing between the games
    {
        std::vector<std::string> said;
        const mii::Log log = [&](const std::string& line) { said.push_back(line); };
        const fs::path shared = folder / "miis", sports = folder / "wiisports", play = folder / "wiiplay";
        const fs::path in_sports = sports / "nand" / mii::kDatabasePath, in_play = play / "nand" / mii::kDatabasePath;
        const fs::path shared_db = mii::shared_file(shared);
#if defined(_WIN32)
        _wputenv_s(L"PUNCHOUT_SAVE_DIR", L"");
        _wputenv_s(L"QILIN_SAVE_DIR", L"");
#else
        unsetenv("PUNCHOUT_SAVE_DIR");
        unsetenv("QILIN_SAVE_DIR");
#endif
        check(mii::shared_folder() == folder / "miis", "the shared folder is beside the games' data folders (qilin/miis, as the Wii Sports games')");
        // The launcher's QILIN_SAVE_DIR names Punch-Out!!'s data folder itself (one game): the Miis stay inside it.
#if defined(_WIN32)
        _wputenv_s(L"QILIN_SAVE_DIR", (folder / "game").c_str());
#else
        setenv("QILIN_SAVE_DIR", (folder / "game").c_str(), 1);
#endif
        check(mii::shared_folder() == folder / "game" / "miis", "with QILIN_SAVE_DIR (the launcher's), inside the data folder");
#if defined(_WIN32)
        _wputenv_s(L"QILIN_SAVE_DIR", L"");
#else
        unsetenv("QILIN_SAVE_DIR");
#endif

        mii::prepare(sports / "nand", sports, shared, log);
        std::string why;
        check(mii::valid_database(file(shared_db), why) && mii::count_miis(file(shared_db)) == starters.size() &&
                  file(in_sports) == file(shared_db),
              "first start: the starter Miis, shared and in the game's flash");
        mii::prepare(play / "nand", play, shared, log);
        check(file(in_play) == file(shared_db), "the second game gets the same Miis");

        // The menu changes a Mii while a game runs.
        std::vector<uint8_t> edit = mii::load_shared(shared);
        mii::Raw m = mii::slot(edit, 0);
        mii::set_name(m, u"Edited");
        mii::put_slot(edit, 0, m);
        std::string error;
        check(mii::save_shared(shared, edit, error) && mii::name(mii::slot(file(shared_db), 0)) == u"Edited" &&
                  mii::valid_database(file(shared_db), why) && fs::is_directory(shared / "save-backups" / "RFL_DB.dat.history"),
              "the menu saves an edit (the one before in the shared save history)");
        check(mii::name(mii::slot(file(in_play), 0)) != u"Edited", "the running game's flash copy is left alone");
        const auto previous_play = file(in_play);
        const fs::path play_history = play / "save-backups";
        const bool had_history = fs::exists(play_history);
        const fs::path kept_history = play / "saved-history";
        if (had_history) fs::rename(play_history, kept_history);
        { std::ofstream blocked(play_history); blocked << "obstruction"; }
        mii::prepare(play / "nand", play, shared, log);
        check(file(in_play) == previous_play, "startup preserves the game's Miis when it cannot back them up");
        fs::remove(play_history);
        if (had_history) fs::rename(kept_history, play_history);
        auto invalid = edit;
        invalid[0] = 0;
        const auto previous_shared = file(shared_db);
        check(!mii::save_shared(shared, invalid, error) && file(shared_db) == previous_shared,
              "the editor cannot replace a database with invalid format markers");

        // Then the running game (Wii Play, prepared last) writes its hidden part.
        std::vector<uint8_t> g = file(in_play);
        const mii::CreateId visitor = {0x80, 1, 2, 3, 4, 5, 6, 7};
        std::copy(visitor.begin(), visitor.end(), g.begin() + mii::kHiddenAt + 8);  // hidden entry 0
        g[mii::kHiddenAt + 4] = 0, g[mii::kHiddenAt + 5] = 0, g[mii::kHiddenAt + 6] = 0, g[mii::kHiddenAt + 7] = 0;  // head, tail 0
        g[mii::kDatabaseSize + 0x18] = 0x80;  // its hidden Mii data, after the database
        mii::seal(g);
        check(mii::write_all(in_play, g), "the game writes its database");
        mii::game_wrote(log);
        std::vector<uint8_t> s = file(shared_db);
        check(mii::valid_database(s, why) && mii::name(mii::slot(s, 0)) == u"Edited" &&
                  std::equal(visitor.begin(), visitor.end(), s.begin() + mii::kHiddenAt + 8) && s[mii::kDatabaseSize + 0x18] == 0x80,
              "the game's hidden Miis join the shared database; the menu's edit stays");
        // A second write (its Miis still the ones it read at start).
        g = file(in_play);
        g[mii::kHiddenAt + 8 + 12] = 0x81;
        mii::seal(g);
        mii::write_all(in_play, g);
        mii::game_wrote(log);
        s = file(shared_db);
        check(s[mii::kHiddenAt + 8 + 12] == 0x81 && mii::name(mii::slot(s, 0)) == u"Edited" && mii::valid_database(s, why),
              "a second write from the game is shared too");
        {
            // Another game (or an import) changes the shared hidden part while this one runs; this
            // game then writes back the hidden part it was given, unchanged: the other's is kept
            // (it was overwritten with the game's older copy).
            std::vector<uint8_t> other = file(shared_db);
            other[mii::kHiddenAt + 8 + 24] = 0x82;
            mii::seal(other);
            mii::write_all(shared_db, other);
            mii::game_wrote(log);  // (the game's file is as it last shared it)
            check(file(shared_db) == other, "a game writing back its unchanged hidden Miis leaves another's in the shared database");
            // And the game changing its own meanwhile: the shared one is still kept, and said.
            g = file(in_play);
            g[mii::kHiddenAt + 8 + 36] = 0x83;
            mii::seal(g);
            mii::write_all(in_play, g);
            said.clear();
            mii::game_wrote(log);
            bool told = false;
            for (const std::string& line : said) told = told || line.find("changed while the game ran") != std::string::npos;
            check(file(shared_db) == other && told, "both changed: the shared hidden Miis are kept, and that is said");
        }

        // The next start of Wii Sports gets all of it.
        mii::prepare(sports / "nand", sports, shared, log);
        check(file(in_sports) == file(shared_db), "the next start copies the shared database in");

        // Export.
        fs::path written;
        check(mii::export_shared(shared, written, error) && file(written) == file(shared_db) && file(written).size() == mii::kFileSize,
              "export writes the whole database");

        // Import from a drop in the shared folder.
        std::vector<uint8_t> mine = mii::empty_database();
        mii::put_slot(mine, 7, starters[4]);
        mii::seal(mine);
        std::vector<uint8_t> short_one(mine.begin(), mine.begin() + mii::kDatabaseSize);  // as an older tool might write it
        mii::write_all(shared / mii::kDropName, short_one);
        mii::prepare(play / "nand", play, shared, log);
        check(!fs::exists(shared / mii::kDropName) && fs::exists(shared / "RFL_DB.dat.imported") && file(shared_db) == mine &&
                  file(in_play) == mine && mii::count_miis(file(in_play)) == 1,
              "a dropped database is imported for all games, made whole");
        {
            // A database dropped into both folders: the newer one imported, the other set aside (the
            // second replaced the first without a word, and neither said so).
            std::vector<uint8_t> first = mine, second = mine;
            mii::put_slot(first, 8, starters[0]);
            mii::seal(first);
            mii::put_slot(second, 9, starters[1]);
            mii::seal(second);
            mii::write_all(shared / mii::kDropName, first);
            mii::write_all(play / mii::kDropName, second);
            fs::last_write_time(shared / mii::kDropName, fs::last_write_time(play / mii::kDropName) - std::chrono::hours(1));
            said.clear();
            mii::prepare(play / "nand", play, shared, log);
            bool told = false;
            for (const std::string& line : said) told = told || line.find("two databases were dropped") != std::string::npos;
            check(file(shared_db) == second && file(shared / "RFL_DB.dat.not-imported") == first &&
                      fs::exists(play / "RFL_DB.dat.imported") && !fs::exists(shared / mii::kDropName) && told,
                  "two drops: the newer is imported, the older set aside and said");
            mii::write_all(shared_db, mine);
            mii::write_all(in_play, mine);
        }
        {
            // One with bytes after the file's end (a tool's padding): the database without them, so the
            // game's flash copy stays the size RFL makes.
            std::vector<uint8_t> long_one = mine;
            long_one.insert(long_one.end(), 64, uint8_t{0xAB});
            mii::write_all(shared / mii::kDropName, long_one);
            mii::prepare(play / "nand", play, shared, log);
            check(file(shared_db) == mine && file(in_play) == mine, "a dropped database with extra bytes is imported without them");
        }
#if defined(_WIN32)
        {
            // A drop held by another program for a moment as it is imported (a virus scanner reading
            // the file just copied in; readable, not renamable): renamed once let go, so the next
            // start doesn't import it again over the Miis made meanwhile.
            std::vector<uint8_t> again = mine;
            mii::put_slot(again, 7, starters[3]);
            mii::seal(again);
            mii::write_all(shared / mii::kDropName, again);
            FILE* held = _wfsopen((shared / mii::kDropName).c_str(), L"rb", _SH_DENYWR);
            check(held != nullptr, "a second drop, held for reading");
            std::thread release([held] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                if (held) std::fclose(held);
            });
            mii::prepare(play / "nand", play, shared, log);
            release.join();
            check(!fs::exists(shared / mii::kDropName) && file(shared / "RFL_DB.dat.imported") == again && file(shared_db) == again,
                  "a drop held for a moment is imported and renamed once let go, not imported again at every start");
        }
#endif

        // The game's copy restored from its save history (an older set of Miis): shared, not put
        // back under the shared ones (as Wii Fit QilinRecomp's f08a429).
        {
            std::vector<uint8_t> older = mii::empty_database();
            mii::put_slot(older, 2, starters[1]);
            mii::put_slot(older, 4, starters[2]);
            mii::seal(older);
            const auto before_restore = file(shared_db);
            check(before_restore != older, "the restored Miis differ from the shared ones");
            mii::write_all(in_play, older);
            mii::restored_from_history();
            mii::prepare(play / "nand", play, shared, log);
            check(file(in_play) == older && file(shared_db) == older && mii::count_miis(file(shared_db)) == 2,
                  "a restored database's Miis are shared, not replaced by the shared ones");
            mii::prepare(sports / "nand", sports, shared, log);
            check(file(in_sports) == older, "and the other game gets them");
            mii::write_all(in_play, before_restore);  // (no restore this time: the shared ones are put back)
            mii::prepare(play / "nand", play, shared, log);
            check(file(in_play) == older, "a restore is shared once, at the start after it");
            mii::write_all(shared_db, before_restore);  // (as it was, for what follows)
            mii::write_all(in_play, before_restore);
        }

        // No Miis left: the starters come back, the hidden part kept.
        std::vector<uint8_t> none = file(shared_db);
        mii::clear_slot(none, 7);
        mii::seal(none);
        check(mii::save_shared(shared, none, error) && mii::count_miis(file(shared_db)) == 0, "the menu deletes every Mii");
        mii::prepare(play / "nand", play, shared, log);
        s = file(shared_db);
        check(mii::count_miis(s) == starters.size() && mii::valid_database(s, why) && file(in_play) == s, "with none left, the starters come back");

        // A damaged shared database is set aside, and the game's own Miis (here the starters) taken.
        s[0x300] ^= 1;
        mii::write_all(shared_db, s);
        mii::prepare(play / "nand", play, shared, log);
        check(fs::exists(shared / "database" / "RFL_DB.dat.damaged") && mii::valid_database(file(shared_db), why) &&
                  mii::count_miis(file(shared_db)) == starters.size(),
              "a damaged shared database is set aside; the game's own copy is shared instead");
#if defined(_WIN32)
        // One held by another program (opened sharing nothing) as the game starts: set aside once it
        // is let go, not replaced and kept nowhere; and one held throughout is left as it is.
        const fs::path aside = shared / "database" / "RFL_DB.dat.damaged";
        s = file(shared_db);
        s[0x300] ^= 1;
        mii::write_all(shared_db, s);
        fs::remove(aside);
        FILE* held = _wfsopen(shared_db.c_str(), L"rb", _SH_DENYRW);
        check(held != nullptr, "the shared database is held, sharing nothing");
        std::thread release([held] {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            std::fclose(held);
        });
        mii::prepare(play / "nand", play, shared, log);
        release.join();
        check(file(aside) == s && mii::valid_database(file(shared_db), why),
              "held for a moment, a damaged shared database is set aside once let go, then replaced");
        const auto previous_aside = file(aside);
        s[0x380] ^= 1;
        mii::write_all(shared_db, s);
        held = _wfsopen(shared_db.c_str(), L"rb", _SH_DENYRW);
        said.clear();
        mii::prepare(play / "nand", play, shared, log);
        if (held) std::fclose(held);
        bool told = false;
        for (const std::string& line : said) told = told || line.find("left as it is") != std::string::npos;
        check(told && file(shared_db) == s && file(aside) == previous_aside,
              "held throughout, the shared database and last recovery copy are preserved");
#endif

        // A game's database from an earlier version, with Miis of its own, is shared when there's none yet.
        fs::remove_all(shared);
        std::vector<uint8_t> earlier = mii::empty_database();
        earlier.resize(mii::kDatabaseSize);
        mii::put_slot(earlier, 0, starters[6]);
        mii::seal(earlier);
        mii::write_all(in_sports, earlier);
        mii::prepare(sports / "nand", sports, shared, log);
        check(mii::count_miis(file(shared_db)) == 1 && mii::slot(file(shared_db), 0) == starters[6] && file(shared_db).size() == mii::kFileSize,
              "an earlier version's own Miis become the shared ones");
    }

    {
        const fs::path obstructed = folder / "blocked-export";
        fs::create_directories(obstructed / "child");
        const std::vector<uint8_t> bytes = {1, 2, 3};
        check(!mii::write_all(obstructed, bytes) && fs::is_directory(obstructed / "child"),
              "a failed atomic replacement reports failure and leaves the destination alone");
        std::vector<uint8_t> readback = bytes;
        check(!mii::read_all(folder / "missing", readback) && readback == bytes, "a failed read leaves the previous buffer alone");
        {
            const fs::path huge = folder / "huge.dat";
            {
                std::ofstream out(huge, std::ios::binary);
                const std::vector<char> block(1 << 20, 'x');
                for (int i = 0; i < 5; ++i) out.write(block.data(), std::streamsize(block.size()));
            }
            check(!mii::read_all(huge, readback) && readback == bytes, "a file far larger than any Mii database isn't read whole");
        }

        const fs::path shared = folder / "legacy-miis", data = folder / "legacy-game", nand = data / "nand";
        const mii::Log log = [](const std::string&) {};
        const fs::path database = mii::shared_file(shared);
        fs::create_directories(database.parent_path());
        auto legacy = mii::starter_database();
        legacy.resize(mii::kDatabaseSize);
        check(mii::write_all(database, legacy), "write a legacy database with only its metadata");
        mii::prepare(nand, data, shared, log);
        const auto published = file(nand / mii::kDatabasePath);
        check(published.size() == mii::kFileSize && std::equal(legacy.begin(), legacy.end(), published.begin()),
              "startup installs a whole game database from valid legacy metadata");

        fs::remove(database);
        fs::create_directories(database / "leave-alone");
        mii::prepare(nand, data, shared, log);
        check(fs::is_directory(database / "leave-alone") && !fs::exists(database.parent_path() / "RFL_DB.dat.damaged"),
              "startup leaves a non-file obstruction at the database path untouched");
    }

    {
        const fs::path shared = folder / "concurrent-miis";
        const auto initial = mii::load_shared(shared);
        auto first = initial, second = initial, conflict = initial;
        auto edit_slot = [](std::vector<uint8_t>& db, unsigned i, std::u16string_view name) {
            auto m = mii::slot(db, i);
            mii::set_name(m, name);
            mii::put_slot(db, i, m);
        };
        edit_slot(first, 0, u"First");
        edit_slot(second, 1, u"Second");
        edit_slot(conflict, 0, u"Conflict");
        std::string error;
        check(mii::save_shared_edits(shared, initial, first, error) && mii::save_shared_edits(shared, initial, second, error) &&
                  mii::name(mii::slot(second, 0)) == u"First" && mii::name(mii::slot(second, 1)) == u"Second",
              "two editors' independent slot changes survive both saves");
        check(!mii::save_shared_edits(shared, initial, conflict, error) && error.find("slot 1") != std::string::npos &&
                  mii::name(mii::slot(conflict, 0)) == u"Conflict" && file(mii::shared_file(shared)) == second,
              "two edits to one slot leave the saved change and the pending edit intact");
#if defined(_WIN32)
        const fs::path lock_file = shared / "database.lock";
        FILE* held = _wfsopen(lock_file.c_str(), L"rb", _SH_DENYRW);
        check(held != nullptr, "hold the interprocess lock from a separate file handle");
        auto retry = second;
        edit_slot(retry, 2, u"Retry");
        check(!mii::save_shared_edits(shared, second, retry, error) && file(mii::shared_file(shared)) == second &&
                  error.find("locked") != std::string::npos, "a held database lock prevents writing and explains why");
        if (held) std::fclose(held);
        check(mii::save_shared_edits(shared, second, retry, error) && file(mii::shared_file(shared)) == retry,
              "a save can retry once the database lock is released");
#endif
    }

#if defined(_WIN32)
    {
        // The shared database held by another program (a virus scanner, a cloud folder) as a game starts: a good
        // one was set aside as damaged once it was let go, and starter Miis put in its place.
        const fs::path home = folder / "held-miis", shared = home / "miis", first = home / "first", second = home / "second";
        const auto log = [](const std::string&) {};
        const auto bytes_of = held_cases::text_of;
        mii::prepare(first / "nand", first, shared, log);
        std::vector<uint8_t> db = mii::load_shared(shared);
        mii::Raw renamed = mii::slot(db, 0);
        mii::set_name(renamed, u"Theirs");
        mii::put_slot(db, 0, renamed);
        mii::seal(db);
        std::string error;
        check(mii::save_shared(shared, db, error), "held: a shared database with the player's own Mii");
        mii::prepare(first / "nand", first, shared, log);
        const fs::path file = mii::shared_file(shared);
        const std::string before = bytes_of(file);
        fs::path damaged = file;
        damaged += ".damaged";
        {
            held_cases::Held held(file);
            std::thread release([&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); held.release(); });
            mii::prepare(second / "nand", second, shared, log);
            release.join();
            check(bytes_of(file) == before && !fs::exists(damaged) && bytes_of(second / "nand" / mii::kDatabasePath) == before,
                  "held: for a moment, it is waited for, and the game gets its Miis");
        }
        {
            held_cases::Held held(file);
            mii::prepare(first / "nand", first, shared, log);
            check(qilin::saves::unread_saves().take_note().find("RFL_DB.dat") != std::string::npos, "held: for longer, the player is told");
            check(mii::load_shared(shared) == db, "held: the Mii page shows the game's own copy, not the starters");
            std::vector<uint8_t> edited = db;
            check(!mii::save_shared_edits(shared, db, edited, error) && error.find("can't be opened") != std::string::npos,
                  "held: and saves nothing over what it can't read");
        }
        check(bytes_of(file) == before && !fs::exists(damaged) && bytes_of(first / "nand" / mii::kDatabasePath) == before,
              "held: the shared database and the game's copy are as they were");
    }
#endif

    std::error_code ec;
    fs::remove_all(folder, ec);
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
