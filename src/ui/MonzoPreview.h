// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/PitchLinkSnap.h"
#include "gui/Gui.h"
#include <cstdio>

namespace cw {
inline void monzoPreview(gui::Gui &ui,gui::Rect row,const std::optional<TuningRatio> &ratio,
                         std::string_view invalid) {
    const auto &theme=ui.theme();
    if(!ratio){
        ui.label(row,invalid,theme.red,theme.smallFont);
        return;
    }
    const PitchLinkInterval interval{{*ratio}};
    char cents[48];
    std::snprintf(cents,sizeof(cents),"%+.5f ¢",pitchLinkCents(interval));
    ui.label(row.takeLeft(91),"2, 3, 5, 7, …",theme.textDim,theme.smallFont);
    ui.label(row.cutLeft(93).cutRight(104),linkInput(interval),theme.accent,theme.smallFont,gui::Align::Center);
    ui.label(row.takeRight(102),cents,theme.textDim,theme.smallFont,gui::Align::Right);
}
}
