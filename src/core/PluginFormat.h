// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string_view>

namespace cw {
inline bool isPluginKind(std::string_view kind) noexcept {
    return kind == "clap" || kind == "vst3" || kind == "vst2";
}

inline std::string_view pluginFileKind(const std::filesystem::path &path) {
    auto extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (extension == ".clap") return "clap";
    if (extension == ".vst3") return "vst3";
#ifdef _WIN32
    if (extension == ".dll" || extension == ".vst") return "vst2";
#elif defined(__linux__)
    if (extension == ".so" || extension == ".vst") return "vst2";
#endif
    return {};
}
}
