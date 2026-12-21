#pragma once

#include <filesystem>

namespace qilin {

// Dolphin uses files/. Some extractors put the same disc assets in root/.
inline std::filesystem::path disc_assets(const std::filesystem::path& disc) {
    const auto files = disc / "files";
    std::error_code ec;
    if (std::filesystem::status(files, ec).type() == std::filesystem::file_type::not_found) {
        const auto root = disc / "root";
        if (std::filesystem::is_directory(root, ec)) return root;
    }
    return files;
}

} // namespace qilin
