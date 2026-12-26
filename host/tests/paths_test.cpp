// The data folder when its name has characters outside the system's code
// page, as %LOCALAPPDATA% has for a Japanese or accented Windows user name:
// PUNCHOUT_SAVE_DIR set to such a folder is the one used, created, and a file
// in it is written and read back. (On Windows a narrow getenv would give the
// name in the ANSI code page, with '?' for what it lacks.)
#include "qilin/host/paths.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>
#if defined(_WIN32)
#include <share.h>
#endif

#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"

namespace {
// "move": v0.17.0's folder moved to the new place once (move_old_folder), on folders of its own.
int move_test() {
    namespace fs = std::filesystem;
    fs::path base = fs::temp_directory_path() / u8"qilin-move-データ-";
    base += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    // (SDL's folder is in the roaming AppData on Windows, the new one in the local.)
    const fs::path before = base / "Roaming" / "Qilin" / "PunchOut-QilinComp", now = base / "Local" / "qilin" / "punchout";
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const auto put = [](const fs::path& file, const char* text) {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    };
    const auto read = [](const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    std::error_code ec;
    put(before / "nand" / "save.bin", "saved");
    check(qilin::host::move_old_folder(before, now) == now, "the old folder is moved to the new place");
    check(read(now / "nand" / "save.bin") == "saved" && !fs::exists(before, ec) && !fs::exists(before.parent_path(), ec),
          "with its saves, and SDL's emptied folder above it goes");
    put(before / "other.bin", "old");
    check(qilin::host::move_old_folder(before, now) == now && read(before / "other.bin") == "old" && read(now / "nand" / "save.bin") == "saved",
          "nothing moves onto a new folder that is there already");
    fs::remove_all(before.parent_path(), ec);
    fs::create_directories(before);
    check(qilin::host::move_old_folder(before, now) == now && !fs::exists(before.parent_path(), ec), "an empty old folder (SDL's making) is removed");
#if defined(_WIN32)
    // A file in the old folder held open stops a folder's move on Windows (elsewhere it doesn't).
    fs::remove_all(now, ec);
    put(before / "nand" / "save.bin", "held");
    {
        std::ifstream held(before / "nand" / "save.bin", std::ios::binary);
        check(held && qilin::host::move_old_folder(before, now) == before, "a move refused plays from the old place");
    }
    check(read(before / "nand" / "save.bin") == "held" && !fs::exists(now, ec), "with the saves there, and nothing in the new place");
    check(qilin::host::move_old_folder(before, now) == now && read(now / "nand" / "save.bin") == "held", "the next start moves it");
#endif
    // Another drive (the roaming AppData redirected, as domains do): a rename can't cross
    // (EXDEV; ERROR_NOT_SAME_DEVICE on Windows), and the move failed at every start. Copied, then
    // the old folder deleted.
    const auto other_drive = [](const fs::path&, const fs::path&, std::error_code& e) { e = std::make_error_code(std::errc::cross_device_link); };
#if defined(_WIN32)
    check(std::error_code(17, std::system_category()) == std::errc::cross_device_link, "(Windows' ERROR_NOT_SAME_DEVICE is the same error)");
#endif
    fs::remove_all(base, ec);
    put(before / "nand" / "title" / "save.bin", "saved");
    put(before / "punchout.ini", "[controls]\n");
    put(before / "punchout.lock", "");
    put(now.parent_path() / "punchout.copying-1" / "half.bin", "half");  // a copy cut short before
    check(qilin::host::move_old_folder(before, now, other_drive) == now && read(now / "nand" / "title" / "save.bin") == "saved" &&
              read(now / "punchout.ini") == "[controls]\n" && !fs::exists(now / "punchout.lock", ec),
          "on another drive the old folder is copied to the new place");
    check(!fs::exists(before.parent_path(), ec) && !fs::exists(now.parent_path() / "punchout.copying-1", ec) &&
              std::distance(fs::directory_iterator(now.parent_path()), {}) == 1,
          "then deleted, with SDL's folder above it and a copy cut short before");
#if defined(_WIN32)
    // A file that can't be read (held open, unshared) stops the copy: the old folder stays whole.
    fs::remove_all(base, ec);
    put(before / "nand" / "save.bin", "held");
    put(before / "nand" / "other.bin", "other");
    {
        FILE* held = _wfsopen((before / "nand" / "save.bin").c_str(), L"rb", _SH_DENYRW);
        check(held && qilin::host::move_old_folder(before, now, other_drive) == before, "a copy refused plays from the old place");
        if (held) std::fclose(held);
    }
    check(read(before / "nand" / "save.bin") == "held" && read(before / "nand" / "other.bin") == "other" && !fs::exists(now, ec) &&
              std::distance(fs::directory_iterator(now.parent_path()), {}) == 0,
          "with the old folder whole, and nothing in the new place");
    check(qilin::host::move_old_folder(before, now, other_drive) == now && read(now / "nand" / "save.bin") == "held" && !fs::exists(before, ec),
          "the next start copies it");
    // Half a UTF-16 pair in a name (Windows allows it), in the old folder and beside the new one: the copy is made (it
    // ended the game at every start).
    fs::remove_all(base, ec);
    put(before / "nand" / "save.bin", "saved");
    const fs::path odd = L"odd\xD83D.sav";
    put(before / odd, "odd");
    put(now.parent_path() / odd, "other");
    check(qilin::host::move_old_folder(before, now, other_drive) == now && read(now / "nand" / "save.bin") == "saved" && read(now / odd) == "odd",
          "a file with half a UTF-16 pair in its name comes with the rest");
#endif
    fs::remove_all(base, ec);
    return failures ? 1 : 0;
}
}  // namespace

// With "launcher": the folder named by QILIN_SAVE_DIR alone, as the player kit's launcher passes
// it; without, PUNCHOUT_SAVE_DIR's, which wins over QILIN_SAVE_DIR when both are set. With "move",
// move_test.
int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    if (argc > 1 && std::string(argv[1]) == "move") return move_test();
    const bool launcher = argc > 1 && std::string(argv[1]) == "launcher";
    fs::path want = fs::temp_directory_path() / u8"qilin-paths-データ-Ærøskøbing-";
    want += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    fs::path other = want;
    other += "-not-this-one";
#if defined(_WIN32)
    if (_wputenv_s(L"PUNCHOUT_SAVE_DIR", launcher ? L"" : want.c_str()) != 0) return 2;
    if (_wputenv_s(L"QILIN_SAVE_DIR", launcher ? want.c_str() : other.c_str()) != 0) return 2;
#else
    if ((launcher ? unsetenv("PUNCHOUT_SAVE_DIR") : setenv("PUNCHOUT_SAVE_DIR", want.c_str(), 1)) != 0) return 2;
    if (setenv("QILIN_SAVE_DIR", launcher ? want.c_str() : other.c_str(), 1) != 0) return 2;
#endif
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const fs::path got = qilin::host::user_folder();
    check(got == want, launcher ? "the data folder is the one QILIN_SAVE_DIR names, PUNCHOUT_SAVE_DIR unset"
                                : "the data folder is the one PUNCHOUT_SAVE_DIR names, over QILIN_SAVE_DIR");
    std::error_code ec;
    check(!fs::exists(other, ec), "the other folder isn't made");
    check(fs::is_directory(want, ec), "and it is created");
    const fs::path file = got / u8"セーブ.bin";
    if (FILE* f = qilin::rt::open_file(file, "wb")) {
#if !defined(_WIN32)
        check((fcntl(fileno(f), F_GETFD) & FD_CLOEXEC) != 0, "a file opened isn't kept across an exec (a reset)");
#endif
        std::fputs("saved", f);
        check(std::fclose(f) == 0, "a file in it is written");
    } else {
        check(false, "a file in it is written");
    }
    std::ifstream in(want / u8"セーブ.bin", std::ios::binary);
    check(std::string(std::istreambuf_iterator<char>(in), {}) == "saved", "and read back");
    in.close();
    std::printf("data folder: %s\n", qilin::utf8_path(got).c_str());
    fs::remove_all(want, ec);
    return failures ? 1 : 0;
}
