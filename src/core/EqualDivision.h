// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <span>

namespace cw {
// Recognition is for notation only. Keep the original intervals for playback and export.
enum class DivisionKind { Unequal, Octave, Tritave, Other };
DivisionKind divisionKind(const TuningScale &scale, std::span<const double> positions);
std::string tuningDisplayName(const TuningScale &scale, int edo);
PatternPitchGrid importedScaleGrid(TuningScale scale, int fallbackEdo);
}
