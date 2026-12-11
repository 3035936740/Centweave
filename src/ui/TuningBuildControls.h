// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/Localization.h"
#include "ui/Form.h"

namespace cw {
struct ScaleBuildDraft {
    bool open=false;
    int method=0;
    std::size_t preset=0;
    bool usePresetRoot=false;
    std::vector<std::string> inputs;
    std::optional<PatternPitchGrid> preview;
    std::string error;
};

void fixedOctaveScaleNotice(gui::Gui &,gui::Rect anchor,Language);
std::optional<PatternPitchGrid> tuningBuildControls(Form &, ScaleBuildDraft &, Language,
                                                    double rootCents,double referenceHz,
                                                    std::optional<ScaleBuildSource> *source=nullptr);
void restoreScaleBuildControls(ScaleBuildDraft &,const PatternPitchGrid &,const std::optional<ScaleBuildSource> &);
}
