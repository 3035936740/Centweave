// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "gui/Canvas.h"
#include <cmath>

namespace cw {
// The endpoints are explicit knots, including the return at the end of a Pulse.
inline void visitAutomationInterior(AutomationShape shape, const AutomationSection *section, const auto &visit) {
    if (shape == AutomationShape::Hold || shape == AutomationShape::Linear || shape == AutomationShape::Inherit) return;
    const double begin = section ? section->begin : 0.;
    const double end = section ? section->end : 1.;
    if (shape == AutomationShape::Stairs || shape == AutomationShape::Pulse) {
        // A cut moves the original quarter boundaries off the local sampling grid.
        for (int i = 1; i < 4; ++i) {
            if (shape == AutomationShape::Pulse && i == 2) continue;
            const double phase = i * .25;
            if (phase > begin && phase < end)
                visit((phase - begin) / (end - begin), automationShapeFraction(shape, phase));
        }
        return;
    }
    constexpr int divisions = 48;
    for (int i = 1; i < divisions; ++i) {
        const double fraction = double(i) / divisions;
        visit(fraction, automationShapeFraction(shape, std::lerp(begin, end, fraction)));
    }
}
inline void visitAutomationPath(gui::Vec2 start, gui::Vec2 end, AutomationShape shape,
                                const AutomationSection *section, const auto &levelY, const auto &visit) {
    const bool continuous = continuousAutomationShape(shape);
    auto previous = start;
    const auto connect = [&](gui::Vec2 next) {
        if (!continuous) {
            const gui::Vec2 corner{next.x, previous.y};
            visit(previous, corner);
            if (corner.y != next.y) visit(corner, next);
        } else visit(previous, next);
        previous = next;
    };
    visitAutomationInterior(shape, section, [&](double fraction, double level) {
        connect({std::lerp(start.x, end.x, float(fraction)), float(levelY(level))});
    });
    connect(end);
}
inline void visitAutomationSegment(gui::Vec2 start, gui::Vec2 end, AutomationShape shape, const auto &visit,
                                   const AutomationSection *section = nullptr, float fromY = 0, float toY = 0) {
    visitAutomationPath(start, end, shape, section, [&](double level) {
        return std::lerp(section ? fromY : start.y, section ? toY : end.y, float(level));
    }, visit);
}
inline void visitAutomationPointSegment(gui::Vec2 start, gui::Vec2 end, const AutomationPoint &a,
                                        const AutomationPoint &b, AutomationShape shape,
                                        const auto &valueY, const auto &visit) {
    const auto *section = a.sectionTo(b);
    if (!section) return visitAutomationSegment(start, end, shape, visit);
    // The source endpoints of a short slice can be far outside the thumbnail.
    // Interpolate in parameter space before converting to float screen pixels.
    visitAutomationPath(start, end, shape, section, [&](double level) {
        return valueY(std::lerp(section->from, section->to, level));
    }, visit);
}
inline void drawAutomationSegment(gui::DrawList &draw, gui::Rect plot, gui::Vec2 start, gui::Vec2 end,
                                  AutomationShape shape, gui::Rgba color) {
    if (end.x < plot.x || start.x > plot.right()) return;
    visitAutomationSegment(start, end, shape, [&](gui::Vec2 a, gui::Vec2 b) { draw.line(a, b, color, 2); });
}
} // namespace cw
