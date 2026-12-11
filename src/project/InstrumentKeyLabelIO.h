// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <filesystem>

namespace cw {
struct InstrumentKeyLabels {
    std::map<int, InstrumentKeyLabel> midi;
    TunedKeyLabels tuned;
};
InstrumentKeyLabels loadInstrumentKeyLabels(const std::filesystem::path &);
void saveInstrumentKeyLabels(const InstrumentKeyLabels &, const std::filesystem::path &);
}
