// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <limits>
namespace cw::gui {
// DrawList's unbounded clip reaches +/-1e9 logical units. Above 214% DPI
// its device edges exceed a 32-bit long. Saturate *before* rounding so the
// cached clip works for any surface and parallel text uses the same edges.
inline int rasterClipEdge(float edge) noexcept {
    if(!(edge>0))return 0;
    constexpr int limit=std::numeric_limits<int>::max();
    if(edge>=static_cast<float>(limit))return limit;
    return static_cast<int>(std::lround(edge));
}

// Immutable device-pixel geometry for one submission; command indices stay
// aligned with the source DrawList and its separately prepared text runs.
struct PreparedGeometry {
    struct Command {DrawCmd draw;bool fuseNext=false;};
    float scale=1;
    std::vector<Command> commands;
    std::vector<Vec2> points;
};
}
