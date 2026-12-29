// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "gui/Gui.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <type_traits>

namespace cw {
// Ruler ticks and grid lines occupy [floor(x), floor(x) + 1). Use the
// center of that column for a stationary pointer. Preserve subpixel motion.
inline float timelinePlayheadX(float x, bool moving = false) {
    return moving ? x : std::floor(x) + .5f;
}

inline void drawPlayheadLine(gui::DrawList &draw, gui::Rect grid, float center, gui::Rgba ink, float width = 1.f) {
    draw.vline(center - width * .5f, grid.y, grid.bottom(), ink, width);
}

// Keep major lines on the same bars when panning. This only affects drawing,
// never the snap interval, editing positions or playback.
inline int timelineStride(double pixels, float minimum) {
    int stride = 1;
    while (pixels * stride < minimum && stride <= std::numeric_limits<int>::max() / 2) stride *= 2;
    return stride;
}

// Keep the full label in the draw list while its origin is off-screen.
// Use the widest digit so a proportional UI font cannot shorten the margin.
inline float rulerNumberSpan(gui::Font &font, int size, int maximum) {
    float digit = 0;
    for (char c = '0'; c <= '9'; ++c) digit = std::max(digit, font.advance(c, size));
    int digits = 1;
    for (; maximum >= 10; maximum /= 10) ++digits;
    return 4 + digits * digit + 4; // inset and separation
}

inline double firstRulerBeat(gui::Gui &ui, double first, float width) {
    const float margin = rulerNumberSpan(ui.font(), ui.theme().smallFont, std::numeric_limits<int>::max());
    return std::max(0., first - margin / width);
}

// Visit the visible part of each meter segment. At overview scales a single
// screen can contain tens of thousands of short bars. Query the meter only
// at changes and skip bars that would fall on top of one another.
template<class Timeline, class DrawBar>
void forEachTimelineBar(const Timeline &timeline, double first, double end, float width, DrawBar drawBar) {
    constexpr bool arrangement = std::is_same_v<Timeline, Document>;
    const std::span<const Marker> markers = [&] {
        if constexpr (arrangement) return std::span<const Marker>{timeline.markers};
        else return timeline;
    }();
    for (double position = first; position <= end;) {
        auto meter = meterAt(timeline, position);
        double change = std::numeric_limits<double>::infinity();
        for (const auto &m : markers)
            if (m.type == "meter" && (!arrangement || m.arrangementGlobal()) && m.at.value() > position)
                change = std::min(change, m.at.value());
        const double length = 4. * meter.numerator / meter.denominator;
        if (!(length > 0 && width > 0)) return;
        const bool changeHere = position != first;
        const int stride = timelineStride(length * width, 4);
        const int skip = (stride - (meter.bar - 1) % stride) % stride;
        if (changeHere && skip) drawBar(meter, std::min(change, meter.barStart + length), true);
        meter.bar += skip;
        meter.barStart += skip * length;
        while (meter.barStart <= end && meter.barStart < change - 1e-8) {
            drawBar(meter, std::min(change, meter.barStart + length), changeHere && meter.barStart == position);
            meter.barStart += stride * length;
            meter.bar += stride;
        }
        position = change;
    }
}

struct TimelineBarLabel {
    float x;
    int bar;
    double pixelsPerBar;
    bool meterChange;
};

inline void drawTimelineRuler(gui::Gui &ui, gui::Rect ruler, std::span<const TimelineBarLabel> bars, float top) {
    if (bars.empty()) return;
    auto &draw = ui.dl();
    const auto &theme = ui.theme();
    const float gap = ui.font().measure(std::to_string(bars.back().bar), theme.smallFont) + 9;
    float nextLabel = -std::numeric_limits<float>::infinity();
    // Give the first bar of a new meter priority over a nearby regular label.
    auto change = std::ranges::find(bars, true, &TimelineBarLabel::meterChange);
    for (const auto &bar : bars) {
        const bool regular = (bar.bar - 1) % timelineStride(bar.pixelsPerBar, gap) == 0;
        const bool numbered = bar.x >= nextLabel && (bar.bar == 1 || bar.meterChange ||
            (regular && (change == bars.end() || bar.x + gap <= change->x)));
        if (bar.meterChange)
            change = std::ranges::find(change + 1, bars.end(), true, &TimelineBarLabel::meterChange);
        draw.vline(std::floor(bar.x), numbered ? ruler.y + 12 : ruler.bottom() - 6,
                   ruler.bottom(), theme.rulerText);
        if (numbered) {
            draw.text(ui.font(), bar.x + 4, ruler.y + top, std::to_string(bar.bar), theme.rulerText, theme.smallFont);
            nextLabel = bar.x + gap;
        }
    }
}
} // namespace cw
