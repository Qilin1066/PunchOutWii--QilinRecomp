#pragma once
// UTF-8/native filesystem conversion, with no platform API headers.
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace qilin {
// On Windows with '\' between the folders: in a \\?\C:\... path, as the launcher names a folder very deep in others,
// '/' separates nothing and the file isn't found. (Text joined to a path with a '/' in it goes through here too.)
inline std::filesystem::path native_path(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end())).make_preferred();
}
// The path without "." and "..", also in Windows' form without the length limit (\\?\C:\...), as the launcher names a
// folder very deep in others. (libc++, which the downloads are built with, takes that beginning off, and "C:folder" is
// another place.)
inline std::filesystem::path normal_path(const std::filesystem::path& path) {
#if defined(_WIN32)
    if (path.native().starts_with(L"\\\\?\\"))
        return std::filesystem::path(L"\\\\?\\" +
                                     std::filesystem::path(path.native().substr(4)).lexically_normal().make_preferred().native());
#endif
    return path.lexically_normal();
}
// A folder whose files' names may pass Windows' limit of 260 characters: once the folder's own is long, whole and in
// the form without the limit (\\?\ before it). The save history's names add over a hundred characters, so in a long data
// folder no copy could be kept, and every save after the first was refused for want of one. Shorter ones, and other
// systems', stay as they are.
inline std::filesystem::path long_folder(const std::filesystem::path& folder) {
#if defined(_WIN32)
    const auto unlimited = [](const std::filesystem::path& p) {
        return p.native().starts_with(L"\\\\?\\") || p.native().starts_with(L"\\\\.\\");
    };
    if (folder.empty() || unlimited(folder)) return folder;
    std::error_code ec;
    std::filesystem::path whole = std::filesystem::absolute(folder, ec);
    if (ec) return folder;
    if (unlimited(whole)) return whole;
    whole = whole.lexically_normal().make_preferred();
    const std::wstring& name = whole.native();
    if (name.size() < 100) return folder;
    return std::filesystem::path(name.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + name.substr(2) : L"\\\\?\\" + name);
#else
    return folder;
#endif
}
// `file`, named in `from`, as it is named in `to`: the same folder in long_folder's form. One elsewhere stays.
inline std::filesystem::path in_folder(const std::filesystem::path& file, const std::filesystem::path& from, const std::filesystem::path& to) {
    if (from == to) return file;
    const std::filesystem::path relative = file.lexically_relative(from);
    if (relative.empty() || *relative.begin() == "..") return file;
    return (to / relative).make_preferred();
}
// Never throws: a Windows name can hold a lone UTF-16 surrogate (NTFS allows it), which
// u8string() refuses with an exception (MSVC: "No mapping for the Unicode character"); such a
// unit is written as U+FFFD. (A file named so in a folder the game reads ended it unexplained.)
inline std::string utf8_path(const std::filesystem::path& path) {
    try {
        const auto text = path.u8string();
        return {text.begin(), text.end()};
    } catch (const std::exception&) {
#if defined(_WIN32)
        std::string out;
        const auto& w = path.native();
        for (size_t i = 0; i < w.size(); ++i) {
            char32_t c = static_cast<char16_t>(w[i]);
            if (c >= 0xD800 && c <= 0xDBFF && i + 1 < w.size() && static_cast<char16_t>(w[i + 1]) >= 0xDC00 &&
                static_cast<char16_t>(w[i + 1]) <= 0xDFFF)
                c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<char16_t>(w[++i]) - 0xDC00);
            else if (c >= 0xD800 && c <= 0xDFFF)
                c = 0xFFFD;
            if (c < 0x80) {
                out += static_cast<char>(c);
            } else if (c < 0x800) {
                out += static_cast<char>(0xC0 | (c >> 6)), out += static_cast<char>(0x80 | (c & 0x3F));
            } else if (c < 0x10000) {
                out += static_cast<char>(0xE0 | (c >> 12)), out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (c & 0x3F));
            } else {
                out += static_cast<char>(0xF0 | (c >> 18)), out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
                out += static_cast<char>(0x80 | ((c >> 6) & 0x3F)), out += static_cast<char>(0x80 | (c & 0x3F));
            }
        }
        return out;
#else
        return path.native();
#endif
    }
}

} // namespace qilin
