// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/ScaleBuilder.h"
#include "core/Localization.h"
#include "ui/Form.h"

namespace cw {
struct ScaleBuildDraft {
    bool open=false, advanced=false, octaveLabelsOpen=false, initialize=false, useCurrent=false;
    float degreeScroll=0;
    std::string fixedPeriod; // Only for editing a preset/import with no generator field
    ScaleAppearance appearance;
    std::vector<int> disabledDegrees;
    std::optional<PatternPitchGrid> appearanceGrid;
    int method=0;
    std::size_t preset=0;
    bool usePresetRoot=false;
    std::vector<std::string> inputs;
    std::optional<PatternPitchGrid> preview;
    std::string error;
    std::string intervalProbe; // Analysis only, never written into a scale recipe.
    ScaleAnalysis analysis;
};

void fixedOctaveScaleNotice(gui::Gui &,gui::Rect anchor,Language);
void restoreScaleBuildControls(ScaleBuildDraft &,const PatternPitchGrid &,const std::optional<ScaleBuildSource> &);
}
