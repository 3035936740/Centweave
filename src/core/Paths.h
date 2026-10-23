// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <string_view>
namespace cw {
inline std::filesystem::path pathFromUtf8(std::string_view text) {
    std::u8string encoded;
    encoded.reserve(text.size());
    for (unsigned char ch : text)
        encoded.push_back(static_cast<char8_t>(ch));
    return std::filesystem::path(encoded);
}
inline std::string pathToUtf8(const std::filesystem::path &path) {
    auto text = path.u8string();
    return std::string(reinterpret_cast<const char *>(text.data()), text.size());
}
} // namespace cw
