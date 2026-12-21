// Windows: with the game's manifest (punchout/res), the narrow APIs are UTF-8, so a
// folder named in any script works through fopen, std::filesystem's string()
// (which otherwise throws for a character outside the code page) and getenv; and
// the process is long-path aware.
// With "long": a data folder whose paths pass 260 characters (MAX_PATH) is made, and
// a save in it written, renamed into place and read back, as the game's NAND does.
// Windows allows that only where long paths are turned on (LongPathsEnabled, set
// by an administrator or policy): elsewhere this is skipped (77).
#include <random>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"

namespace {

namespace fs = std::filesystem;
int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}

// The manifest the linker embedded (resource 1, RT_MANIFEST), as text.
std::string_view embedded_manifest() {
    HRSRC info = FindResourceW(nullptr, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24));
    if (!info) return {};
    HGLOBAL loaded = LoadResource(nullptr, info);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    return data ? std::string_view(static_cast<const char*>(data), SizeofResource(nullptr, info)) : std::string_view();
}

bool system_allows_long_paths() {
    using Query = BOOLEAN(WINAPI*)();
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll ? reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlAreLongPathsEnabled"))) : nullptr;
    return query && query();
}

int long_paths() {
    if (!system_allows_long_paths()) {
        std::printf("skipped: this system doesn't allow paths over 260 characters (LongPathsEnabled)\n");
        return 77;
    }
    const fs::path top = fs::temp_directory_path() / ("punchout-long-" + std::to_string(GetCurrentProcessId()));
    const fs::path folder = top / std::string(100, 'a') / std::string(100, 'b') / u8"データ";
    const fs::path save = folder / "title" / "00010000" / "52375050" / "data" / "punchout.dat";
    check(save.native().size() > MAX_PATH, "the save's path passes 260 characters");
    std::error_code ec;
    fs::create_directories(save.parent_path(), ec);
    check(!ec && fs::is_directory(save.parent_path(), ec), "its folders are made");
    fs::path staged = save;
    staged += ".new";
    if (std::FILE* f = qilin::rt::open_file(staged, "wb")) {
        std::fputs("saved", f);
        check(qilin::rt::sync_file(f), "a save is written there and synced");
        check(std::fclose(f) == 0, "and closed");
    } else {
        check(false, "a save is written there and synced");
    }
    qilin::rt::rename_file(staged, save, ec);
    check(!ec && !fs::exists(staged, ec), "renamed into place");
    std::ifstream in(save, std::ios::binary);
    check(std::string(std::istreambuf_iterator<char>(in), {}) == "saved", "and read back");
    in.close();
    if (std::FILE* f = std::fopen(save.string().c_str(), "rb")) {  // the narrow name, UTF-8
        check(std::fgetc(f) == 's', "the narrow fopen opens it too");
        std::fclose(f);
    } else {
        check(false, "the narrow fopen opens it too");
    }
    fs::remove_all(top, ec);
    check(!ec && !fs::exists(top, ec), "and the folder is removed");
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "long") return long_paths();
    check(GetACP() == CP_UTF8, "the process's code page is UTF-8");
    // A name NTFS allows but UTF-8 can't hold (a lone surrogate): written with U+FFFD, no exception.
    check(qilin::utf8_path(fs::path(L"a\xD800.png")) == "a\xEF\xBF\xBD.png" &&
              qilin::utf8_path(fs::path(L"\xD83D\xDE00\x00E9")) == "\xF0\x9F\x98\x80\xC3\xA9",
          "utf8_path writes a lone surrogate as U+FFFD instead of throwing");
    const std::string_view manifest = embedded_manifest();
    const size_t aware = manifest.find("longPathAware");
    check(aware != std::string_view::npos && manifest.substr(aware, manifest.find("</", aware) - aware).find(">true") != std::string_view::npos,
          "the embedded manifest says longPathAware");
    // Cyrillic, CJK and an emoji: outside every legacy code page at once.
    fs::path folder = fs::temp_directory_path() / fs::path(u8"punchout-Дмитрий-測試-\U0001F94A");
    folder += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
    std::error_code ec;
    fs::create_directories(folder, ec);
    check(!ec, "a folder with such a name is made");
    std::string narrow;
    try {
        narrow = (folder / "punchout.log").string();
        check(true, "path::string() doesn't throw");
    } catch (...) {
        check(false, "path::string() doesn't throw");
    }
    if (std::FILE* f = std::fopen(narrow.c_str(), "w")) {
        std::fputs("written\n", f);
        std::fclose(f);
    }
    check(fs::exists(folder / "punchout.log", ec), "fopen with the narrow (UTF-8) name writes the file there");
    _putenv_s("PUNCHOUT_TEST_FOLDER", narrow.c_str());
    const char* back = std::getenv("PUNCHOUT_TEST_FOLDER");
    check(back && fs::path(reinterpret_cast<const char8_t*>(back)) == folder / "punchout.log", "the environment carries it as UTF-8");
    fs::remove_all(folder, ec);
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
