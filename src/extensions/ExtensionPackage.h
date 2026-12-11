// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <memory>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace cw::extensions {
struct Manifest {
    std::string id, name, version, entry;
    std::vector<std::string> dependencies;
    std::map<std::string, std::map<std::string, std::string, std::less<>>, std::less<>> translations;
};
bool validId(std::string_view id);
Manifest readManifest(const std::filesystem::path &directory);
std::string readAsset(const std::filesystem::path &directory, std::string_view relative, std::size_t limit);
struct StagedPackage {
    Manifest manifest;
    std::filesystem::path temporary, root;
    ~StagedPackage();
    void publish(const std::filesystem::path &extensions);
};
std::unique_ptr<StagedPackage> stagePackage(const std::filesystem::path &archive, const std::filesystem::path &extensions);
} // namespace cw::extensions
