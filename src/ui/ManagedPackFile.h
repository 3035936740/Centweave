// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <filesystem>
#include <fstream>

namespace cw {
inline void writeManagedPack(const std::filesystem::path &file, std::string_view bytes, const char *error) {
    std::filesystem::create_directories(file.parent_path());
    auto temporary = file;
    temporary += "." + newId() + ".tmp";
    try {
        std::ofstream out(temporary, std::ios::binary);
        out.write(bytes.data(), std::streamsize(bytes.size()));
        out.close();
        if (!out) throw std::runtime_error(error);
        std::filesystem::rename(temporary, file);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}
inline void installManagedPack(const std::filesystem::path &source, const std::filesystem::path &bundled,
                               const std::filesystem::path &destination, std::string_view bytes,
                               const char *error) {
    std::error_code ignored;
    if (std::filesystem::equivalent(source, bundled, ignored)) {
        std::filesystem::remove(destination);
        std::filesystem::remove(destination.parent_path() / (destination.stem().string() + ".disabled"));
    } else {
        writeManagedPack(destination, bytes, error);
    }
}

}
