// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "gui/Canvas.h"
#include <cmath>

namespace cw {
inline void visitAutomationSegment(gui::Vec2 start, gui::Vec2 end, AutomationShape shape, const auto &visit) {
    const bool continuous = continuousAutomationShape(shape);
    const int divisions = shape == AutomationShape::Hold || shape == AutomationShape::Linear ? 1 : 48;
    auto previous = start;
    for (int i = 1; i <= divisions; ++i) {
        const double fraction = double(i) / divisions;
        const auto level = i == divisions ? 1. : automationShapeFraction(shape, fraction);
        const gui::Vec2 next{std::lerp(start.x, end.x, float(fraction)), std::lerp(start.y, end.y, float(level))};
        if (!continuous) {
            const gui::Vec2 corner{next.x, previous.y};
            visit(previous, corner);
            visit(corner, next);
        } else visit(previous, next);
        previous = next;
    }
}
inline void drawAutomationSegment(gui::DrawList &draw, gui::Rect plot, gui::Vec2 start, gui::Vec2 end,
                                  AutomationShape shape, gui::Rgba color) {
    if (end.x < plot.x || start.x > plot.right()) return;
    visitAutomationSegment(start, end, shape, [&](gui::Vec2 a, gui::Vec2 b) { draw.line(a, b, color, 2); });
}
} // namespace cw
