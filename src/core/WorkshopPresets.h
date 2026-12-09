// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Model.h"
#include <string_view>
#include <vector>

namespace cw {
struct WorkshopPreset {
    std::string_view group, title, description;
    TuningScale scale; // Root offset is relative to 440 Hz.
    int baseMidiNote;
    double baseFrequency;
};

const std::vector<WorkshopPreset> &workshopPresets();
} // namespace cw
