// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <map>
#include <string>

namespace cw {
std::map<int, std::string> loadInstrumentKeyLabels(const std::filesystem::path &);
void saveInstrumentKeyLabels(const std::map<int, std::string> &, const std::filesystem::path &);
}
