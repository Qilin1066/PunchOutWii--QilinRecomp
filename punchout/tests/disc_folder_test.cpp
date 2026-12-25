// The disc folder the game is given (punchout/src/disc_folder.hpp): an extracted disc is taken as
// it is, from inside its DATA partition folder, or from its sys folder or main.dol; a disc image,
// a missing folder or one without the disc's files is refused with what to do, naming what lacks.
// Then its header: the PAL disc passes; another region's Punch-Out!! is named as such.
#include "disc_folder.hpp"
#include "../../recomp/tests/deep_folder.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>

namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
void touch(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << "x";
}
// An extracted disc's layout at `root`.
void make_disc(const fs::path& root) {
    for (const char* f : {"sys/main.dol", "sys/boot.bin", "sys/fst.bin", "files/a.arc"}) touch(root / qilin::native_path(f));
}
bool says(const punchout::DiscFolder& d, const char* text) { return d.folder.empty() && d.problem.find(text) != std::string::npos; }

// A disc header (the first 0x20 bytes of sys/boot.bin): the ID, then the revision at byte 7.
std::array<uint8_t, 0x20> header(const char* id, uint8_t revision) {
    std::array<uint8_t, 0x20> h{};
    std::memcpy(h.data(), id, 6);
    h[7] = revision;
    return h;
}
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

}  // namespace

int main() {
    const fs::path top = fs::temp_directory_path() /
                         ("punchout-disc-folder-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                          std::to_string(std::random_device{}()));
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(p, ec);
        }
    } cleanup{top};

    make_disc(top / "plain");
    {
        const punchout::DiscFolder d = punchout::find_disc_folder(top / "plain");
        check(d.folder == top / "plain" && d.problem.empty() && d.note.empty(), "an extracted disc is taken as given");
    }
    {
        const punchout::DiscFolder d = punchout::find_disc_folder(top / "plain" / "sys");
        check(d.folder == top / "plain" && d.problem.empty() && !d.note.empty(), "its sys folder: the disc around it, said in the log");
        const punchout::DiscFolder slash = punchout::find_disc_folder((top / "plain" / "sys").string() + "/");
        check(slash.folder == top / "plain", "its sys folder with a separator after it too");
        const punchout::DiscFolder dol = punchout::find_disc_folder(top / "plain" / "sys" / "main.dol");
        check(dol.folder == top / "plain" && dol.problem.empty(), "its main.dol: the disc two folders up");
    }
    {
        // Very deep in folders, as the launcher names such a folder on Windows (\\?\C:\...).
        const deep::Folder far_down("punchout-disc-folder");
        const fs::path disc = far_down.path / "disc";
        make_disc(disc);
        const punchout::DiscFolder d = punchout::find_disc_folder(disc);
        check(d.folder == disc && d.problem.empty() && d.note.empty(), "an extracted disc very deep in folders is taken as given");
        check(punchout::find_disc_folder(disc / "sys" / "main.dol").folder == disc, "and from its main.dol");
    }
    make_disc(top / "whole" / "DATA");
    fs::create_directories(top / "whole" / "UPDATE" / "sys");
    {
        const punchout::DiscFolder d = punchout::find_disc_folder(top / "whole");
        check(d.folder == top / "whole" / "DATA" && d.problem.empty() && !d.note.empty(),
              "the whole disc's folder (Extract Entire Disc): its DATA partition");
    }
    {
        touch(top / "game.wbfs");
        check(says(punchout::find_disc_folder(top / "game.wbfs"), "is a disc image"), "a disc image is refused, saying how to extract it");
        touch(top / "Game.RVZ");
        check(says(punchout::find_disc_folder(top / "Game.RVZ"), "Extract Entire Disc"), "whatever the extension's case");
        touch(top / "notes.txt");
        check(says(punchout::find_disc_folder(top / "notes.txt"), "is a file"), "another file is refused");
    }
    check(says(punchout::find_disc_folder(top / "nowhere"), "doesn't exist"), "a folder that isn't there is refused");
    {
        make_disc(top / "partial");
        fs::remove(top / "partial" / "sys" / "fst.bin");
        fs::remove_all(top / "partial" / "files");
        const punchout::DiscFolder d = punchout::find_disc_folder(top / "partial");
        check(says(d, "sys/fst.bin") && says(d, "files/") && !says(d, "sys/main.dol"), "an incomplete disc names what it lacks");
    }
    {
        fs::create_directories(top / "empty");
        check(says(punchout::find_disc_folder(top / "empty"), "isn't an extracted disc"), "an empty folder is refused");
        // A folder named sys that isn't a disc's: nothing taken from around it.
        fs::create_directories(top / "empty" / "sys");
        check(says(punchout::find_disc_folder(top / "empty" / "sys"), "isn't an extracted disc"), "a sys folder of no disc is refused");
    }

    {
        const auto problem = [](const std::array<uint8_t, 0x20>& h) { return punchout::disc_header_problem("boot.bin", h); };
        check(problem(header("R7PP01", 0)).empty(), "the PAL disc passes (its revision byte is 0 on revision 1 too)");
        const std::string usa = problem(header("R7PE01", 0));
        check(has(usa, "North America") && has(usa, "R7PE01") && has(usa, "R7PP01") && has(usa, "recompile it from this disc"),
              "another region's release is named so");
        // A program lifted from the USA disc (an unchecked build) plays that disc, and names the European one as another region's.
        check(punchout::disc_header_problem("boot.bin", header("R7PE01", 0), "R7PE01").empty(), "the disc lifted from passes");
        const std::string pal = punchout::disc_header_problem("boot.bin", header("R7PP01", 0), "R7PE01");
        check(has(pal, "Europe and Australia") && has(pal, "disc R7PE01"), "the supported disc, under a USA lift, is named as another region's");
        const std::string stranger = problem(header("RSPE01", 1));
        check(has(stranger, "isn't Punch-Out!!'s disc") && has(stranger, "RSPE01"), "another game's disc is refused, naming its ID");
        std::array<uint8_t, 0x20> junk = header("R7\x01" "P\xFF" "1", 1);
        check(has(problem(junk), "R7?P?1"), "an unprintable ID is shown with its bytes replaced");
        check(has(punchout::disc_header_problem("boot.bin", std::span(junk).first(8)), "too short"), "a short header is refused");
    }

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
