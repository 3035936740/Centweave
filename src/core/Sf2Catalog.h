// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace cw {
struct Sf2CatalogEntry {int bank, program; std::string name;};
std::vector<Sf2CatalogEntry> readSf2Catalog(const std::filesystem::path &path);
} // namespace cw
