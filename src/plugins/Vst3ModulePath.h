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
    const auto directory=path/"Contents"/"x86_64-win";
    // Prefer the matching module over auxiliary binaries in the same bundle.
    const auto named=directory/path.filename();
    if(std::filesystem::is_regular_file(named))return named;
#else
    const auto directory=path/"Contents"/"x86_64-linux";const std::filesystem::path extension=".so";
#endif
    for(const auto &entry:std::filesystem::directory_iterator(directory)){
#ifdef _WIN32
        auto suffix=entry.path().extension().native();
        for(auto &c:suffix)if(c>=L'A' && c<=L'Z')c+=L'a'-L'A';
        if(suffix!=L".vst3")continue;
#else
        if(entry.path().extension()!=extension)continue;
#endif
        if(entry.is_regular_file())return entry.path();
    }
    throw std::runtime_error("VST3 x64 bundle binary missing");
#endif
}
} // namespace cw
