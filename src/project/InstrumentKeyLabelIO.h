// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <filesystem>

namespace cw {
std::map<int, InstrumentKeyLabel> loadInstrumentKeyLabels(const std::filesystem::path &);
void saveInstrumentKeyLabels(const std::map<int, InstrumentKeyLabel> &, const std::filesystem::path &);
}
