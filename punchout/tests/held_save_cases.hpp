// A save another program holds, as a virus scanner, a cloud folder or a backup does on Windows (held_save.hpp):
// nand_test.cpp's and mii_test.cpp's cases. The same file in the ports that have a console's flash.
#pragma once
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <utility>

#include "qilin/host/held_save.hpp"

namespace held_cases {
namespace fs = std::filesystem;

// The file as another program has it: nobody else may open it.
class Held {
public:
    explicit Held(const fs::path& file) : handle_(CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~Held() { release(); }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    void release() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE handle_;
};
inline std::string text_of(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// The game's calls on its save "held.bin", with their results (0 or more: OK).
struct Game {
    std::function<int32_t()> create, type, remove, move, close;
    std::function<int32_t(uint32_t mode)> open;
    std::function<int32_t()> safe_open;             // to read and write
    std::function<std::string(uint32_t)> read;      // so many bytes, "" if refused
    std::function<int32_t(const std::string&)> write;
};
inline void run(const Game& game, const fs::path& nand, const std::function<void(bool, const char*)>& check) {
    constexpr int32_t kAccess = -1;
    auto& saves = qilin::saves::unread_saves();
    (void)saves.take_note();
    bool made = game.create() == 0 && game.open(2) == 0 && game.write("theirs") == 6 && game.close() == 0;
    fs::path file;
    for (const auto& entry : fs::recursive_directory_iterator(nand))
        if (entry.path().filename() == "held.bin") file = entry.path();
    check(made && text_of(file) == "theirs", "held: a save to hold");
    {
        Held held(file);
        std::thread release([&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); held.release(); });
        const bool read = game.open(1) == 0 && game.read(6) == "theirs" && game.close() == 0;
        release.join();
        check(read && saves.take_note().empty(), "held: for a moment, it is waited for and read");
    }
    {   // two held at once: both are named, each once; and one deeper in folders than Windows' usual limit is held too
        saves.add(file);
        saves.add(file.parent_path() / "other.bin");
        saves.add(file);
        const std::string said = saves.take_note();
        const auto first = said.find("held.bin");
        check(first != std::string::npos && said.find("other.bin") != std::string::npos && said.find("held.bin", first + 1) == std::string::npos,
              "held: two saves held at once are both named, each once");
        saves.read(file), saves.read(file.parent_path() / "other.bin");
        const std::wstring whole = fs::absolute(nand).make_preferred().native();
        const std::wstring top = (whole.starts_with(L"\\\\?\\") ? L"" : L"\\\\?\\") + whole + L"\\deep";
        std::wstring deep = top;
        CreateDirectoryW(deep.c_str(), nullptr);
        for (int i = 0; i < 3; ++i) CreateDirectoryW((deep += L"\\" + std::wstring(100, L'd')).c_str(), nullptr);
        deep += L"\\save.bin";
        const HANDLE h = CreateFileW(deep.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        const fs::path plain(deep.substr(4));
        const bool held = qilin::saves::held_by_another(plain) && qilin::saves::held_by_another(fs::path(deep)) &&
                          qilin::saves::held_by_another(fs::path(top + L"\\..\\deep" + deep.substr(top.size())));  // (in either form, and with "..")
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        check(h != INVALID_HANDLE_VALUE && held && !qilin::saves::held_by_another(plain), "held: a save with a very long path is known as held, and let go");
        DeleteFileW(deep.c_str());
        for (; deep.size() >= top.size(); deep.resize(deep.rfind(L'\\'))) RemoveDirectoryW(deep.c_str());
    }
    const unsigned wait = std::exchange(qilin::saves::held_wait_ms, 300u);
    {
        Held held(file);
        check(game.type() == 0 && game.open(1) == kAccess, "held: for longer, it is there and can't be read, not missing");
        check(saves.take_note().find("held.bin") != std::string::npos, "held: and the player is told which save");
    }
    // Let go again, and not read yet: nothing changes it.
    check(game.open(2) == kAccess && game.remove() == kAccess && game.move() == kAccess, "held: not opened to write, deleted or moved before the game has read it");
    check(game.open(3) == 0 && game.write("a new one") == kAccess && game.close() == 0 && game.safe_open() == 0 &&
              game.write("a new one") == kAccess,
          "held: nor written where it is opened to read and write too");
    (void)game.close();
    check(!saves.take_note().empty() && text_of(file) == "theirs", "held: which is said, and it is as it was");
    check(game.open(1) == 0 && game.read(6) == "theirs" && game.close() == 0, "held: then the game reads it");
    check(game.open(2) == 0 && game.write("newer!") == 6 && game.close() == 0 && text_of(file) == "newer!", "held: and writes it again");
    {
        Held held(file);
        check(game.safe_open() == kAccess && !saves.take_note().empty(), "held: a safe write's copy isn't made of a save that can't be read");
    }
    check(game.open(1) == 0 && game.read(6) == "newer!" && game.close() == 0 && game.remove() == 0, "held: read, it can be deleted");
    (void)saves.take_note();
    qilin::saves::held_wait_ms = wait;
}

}  // namespace held_cases
#endif
