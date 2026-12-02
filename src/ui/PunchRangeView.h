// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <algorithm>
#include <cmath>
namespace cw {
// Punch-in/out band over an editor: tinted range below the ruler and flagged edges.
inline void drawPunchRange(gui::DrawList &draw, gui::Vec2 origin, float width, float height, float ruler, double firstBeat, float beatWidth, double inBeat, double outBeat) {
    if(!std::isfinite(inBeat) || !std::isfinite(outBeat) || inBeat < 0 || outBeat <= inBeat || width <= 0 || height <= ruler)return;
    const auto x = [&](double beat) {return origin.x + float(beat - firstBeat) * beatWidth;};
    const float a = x(inBeat), b = x(outBeat), left = std::max(origin.x, a), right = std::min(origin.x + width, b);
    if(right <= left)return;
    const gui::Rgba color = gui::rgba(235, 98, 113);
    draw.pushClip({origin.x, origin.y, width, height});
    draw.fill({left, origin.y + ruler, right - left, height - ruler}, gui::withAlpha(color, .07f));
    draw.fill({left, origin.y + ruler - 3, right - left, 3}, gui::withAlpha(color, .86f));
    for(const float px : {a, b})
        if(px >= origin.x && px <= origin.x + width) {
            draw.vline(px, origin.y + ruler, origin.y + height, gui::withAlpha(color, .7f));
            draw.triangle({px - 4, origin.y + ruler - 9}, {px + 4, origin.y + ruler - 9}, {px, origin.y + ruler - 3}, color);
        }
    draw.popClip();
}
} // namespace cw
