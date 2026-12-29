// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "ui/ScorePreview.h"

namespace cw {
struct TonnetzHit {
    std::string detail;
    double cents; // relative to the automated reference at the playhead
};
std::optional<TonnetzHit> inspectTonnetz(const ScorePreviewScene &,const ScorePreviewLayers &,
                                         const ScorePreviewSettings &,double seconds,gui::Rect,gui::Vec2);
}
