// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <filesystem>
#include <span>
namespace cw {
struct AssetEntry {
    std::filesystem::path path;
    bool directory = false;
};
std::vector<AssetEntry> listAssets(const std::filesystem::path &);
bool isMidiFile(const std::filesystem::path &);
std::string assetKind(const std::filesystem::path &);
std::string instrumentAssetName(const std::filesystem::path &);
std::size_t assignAsset(Document &, const std::filesystem::path &,
                        std::optional<std::size_t> replace = {});
std::size_t appendAssets(Document &, std::span<const std::filesystem::path>);
} // namespace cw
