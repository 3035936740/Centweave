// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <stdexcept>
#ifdef __APPLE__
#include "platform/macos/PluginBundle.h"
#endif
namespace cw {
// Shared by the loader and data-cache invalidation. Keep bundle selection equal.
inline std::filesystem::path vst3ModuleBinary(const std::filesystem::path &path){
    if(!std::filesystem::is_directory(path))return path;
#if defined(__APPLE__)
    return macPluginExecutable(path);
#else
#ifdef _WIN32
    const auto directory=path/"Contents"/"x86_64-win";const std::filesystem::path extension=".vst3";
#else
    const auto directory=path/"Contents"/"x86_64-linux";const std::filesystem::path extension=".so";
#endif
    for(const auto &entry:std::filesystem::directory_iterator(directory))if(entry.path().extension()==extension)return entry.path();
    throw std::runtime_error("VST3 x64 bundle binary missing");
#endif
}
} // namespace cw
