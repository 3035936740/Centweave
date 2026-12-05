// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <stdexcept>

namespace cw {
inline std::filesystem::path existingDialogDirectory(const std::filesystem::path &directory) {
    if (directory.empty() || directory.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos)
        return {};
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error)) return {};
    auto absolute = std::filesystem::absolute(directory, error);
    if (error) return {};
    return absolute;
}

inline std::filesystem::path localFileOperationPath(const std::filesystem::path &path) {
    if (path.empty() || path.native().find(std::filesystem::path::value_type{}) != std::filesystem::path::string_type::npos)
        throw std::runtime_error("File or folder is unavailable");
    const auto absolute = std::filesystem::absolute(path);
    const auto status = std::filesystem::symlink_status(absolute);
    if (!std::filesystem::is_regular_file(status) && !std::filesystem::is_directory(status) && !std::filesystem::is_symlink(status))
        throw std::runtime_error("File or folder is unavailable");
    return absolute;
}

inline std::filesystem::path recyclableLocalPath(const std::filesystem::path &path) {
    const auto absolute = localFileOperationPath(path);
    if (absolute.filename().empty() || absolute.filename() == "." || absolute.filename() == ".." ||
        std::filesystem::is_symlink(std::filesystem::symlink_status(absolute)))
        throw std::runtime_error("This item cannot be moved to the Recycle Bin");
    return absolute;
}
} // namespace cw
