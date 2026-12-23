// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Gui.h"
#include <algorithm>
#include <cmath>

namespace cw {
inline constexpr float editorNavigationSize = 14.f;

// Keep the middle of the slider useful across several orders of magnitude.
inline void timeZoomSlider(gui::Gui &ui, std::string_view key, gui::Rect rect,
                           float &width, float lo, float hi, double reset) {
    double value = width;
    if (ui.slider(key, rect, value, lo, hi, "%.4g", true, true, {reset}))
        width = float(value);
}

struct ViewportRange {
    double start, size;
};

class ViewportScrollbar {
    enum class Drag { Move, FirstEdge, LastEdge };
    Drag drag_ = Drag::Move;
    bool active_ = false;
    float press_ = 0;
    double extent_ = 0, panPerPixel_ = 0;
    ViewportRange initial_{};

public:
    bool active() const { return active_; }

    std::optional<ViewportRange> draw(gui::Gui &g, std::string_view id, gui::Rect bar,
                                      ViewportRange view, double extent, double minSize, double maxSize,
                                      bool vertical, std::string_view tooltip) {
        const float length = vertical ? bar.h : bar.w;
        if (length < 24 || bar.empty()) { active_ = false; return {}; }
        extent = active_ ? extent_ : std::max(extent, view.size);
        const double available = std::max(0., extent - view.size);
        const float thumbSize = std::clamp(float(length * view.size / extent), std::min(30.f, length), length);
        const float travel = length - thumbSize;
        const float thumbOffset = available > 0 ? float(std::clamp(view.start / available, 0., 1.)) * travel : 0.f;
        const auto slice = [&](float offset, float size) {
            if (vertical) return gui::Rect{bar.x + 2, bar.y + offset, bar.w - 4, size};
            return gui::Rect{bar.x + offset, bar.y + 2, size, bar.h - 4};
        };
        const auto thumb = slice(thumbOffset, thumbSize);
        const float edge = std::min(8.f, thumbSize * .3f);
        const float origin = vertical ? bar.y : bar.x;
        const auto position = [&](gui::Vec2 point) { return (vertical ? point.y : point.x) - origin; };
        const auto partAt = [&](float at) {
            if (at >= thumbOffset && at <= thumbOffset + edge) return Drag::FirstEdge;
            if (at >= thumbOffset + thumbSize - edge && at <= thumbOffset + thumbSize) return Drag::LastEdge;
            return Drag::Move;
        };
        const auto state = g.behavior(g.id(id), bar);
        std::optional<ViewportRange> change;
        if (state.pressed) {
            active_ = true;
            extent_ = extent;
            press_ = position(g.leftPressPosition());
            drag_ = partAt(press_);
            initial_ = view;
            panPerPixel_ = travel > 0 ? available / travel : 0.;
            if (press_ < thumbOffset || press_ > thumbOffset + thumbSize) {
                initial_.start = std::clamp((press_ - thumbSize * .5f) * panPerPixel_, 0., available);
                change = initial_;
            }
        } else if (active_ && (state.held || g.released(0)) && !g.focusLost()) {
            const double delta = position(g.mouse()) - press_;
            auto next = initial_;
            if (drag_ == Drag::Move) {
                next.start = std::clamp(initial_.start + delta * panPerPixel_, 0., available);
            } else {
                const bool first = drag_ == Drag::FirstEdge;
                next.size = std::clamp(initial_.size * std::exp2((first ? -delta : delta) / 80.), minSize, maxSize);
                if (first) next.start = initial_.start + initial_.size - next.size;
            }
            if (std::abs(view.start - next.start) > 1e-8 || std::abs(view.size - next.size) > 1e-8)
                change = next;
        }
        if (!g.down(0) || g.focusLost()) active_ = false;

        const auto &theme = g.theme();
        auto &draw = g.dl();
        draw.fill(bar, theme.panelDark);
        draw.roundFill(thumb, 2, state.held ? theme.buttonDownTop : state.hovered ? theme.buttonHoverTop : theme.panelAlt);
        draw.roundStroke(thumb, 2, theme.border);
        draw.fill(slice(thumbOffset + 1, edge - 1).shrink(2, 2), gui::withAlpha(theme.textDim, .36f));
        draw.fill(slice(thumbOffset + thumbSize - edge, edge - 1).shrink(2, 2), gui::withAlpha(theme.textDim, .36f));
        if (state.hovered || state.held) {
            const auto part = active_ ? drag_ : partAt(position(g.mouse()));
            g.setCursor(part == Drag::Move ? gui::Cursor::Hand : vertical ? gui::Cursor::ResizeV : gui::Cursor::ResizeH);
            g.hint(tooltip);
        }
        if (change) g.requestRedraw();
        return change;
    }
};

class ViewportZoomCorner {
    enum class Axis { Pending, Horizontal, Vertical };
    Axis axis_ = Axis::Pending;
    bool active_ = false;
    gui::Vec2 press_{};
    ViewportRange horizontal_{}, vertical_{};

public:
    bool active() const { return active_; }

    struct Update {
        bool vertical;
        double factor;
        ViewportRange initial;

        ViewportRange zoom(double minSize, double maxSize) const {
            const double size = std::clamp(initial.size / factor, minSize, maxSize);
            return {initial.start + (initial.size - size) * .5, size};
        }
    };
    std::optional<Update> draw(gui::Gui &g, gui::Rect box, ViewportRange horizontal, ViewportRange vertical,
                               std::string_view tooltip) {
        const auto state = g.behavior(g.id("viewport-zoom-corner"), box);
        if (state.pressed) {
            press_ = g.leftPressPosition();
            axis_ = Axis::Pending;
            active_ = true;
            horizontal_ = horizontal;
            vertical_ = vertical;
        }
        std::optional<Update> result;
        if (active_ && (state.held || g.released(0)) && !g.focusLost()) {
            const float x = g.mouse().x - press_.x, y = g.mouse().y - press_.y;
            if (axis_ == Axis::Pending && std::max(std::abs(x), std::abs(y)) >= 3.f)
                axis_ = std::abs(x) >= std::abs(y) ? Axis::Horizontal : Axis::Vertical;
            if (axis_ != Axis::Pending) {
                const bool verticalAxis = axis_ == Axis::Vertical;
                result = Update{verticalAxis, std::exp2((verticalAxis ? y : x) / 100.),
                                 verticalAxis ? vertical_ : horizontal_};
                g.requestRedraw();
            }
        }
        if (!g.down(0) || g.focusLost()) active_ = false;
        const auto &theme = g.theme();
        g.dl().fill(box, state.held ? theme.buttonDownTop : state.hovered ? theme.buttonHoverTop : theme.panelAlt);
        g.dl().stroke(box, theme.border);
        g.dl().hline(box.x + 4, box.right() - 4, box.cy(), theme.textDim);
        g.dl().vline(box.cx(), box.y + 4, box.bottom() - 4, theme.textDim);
        if (state.hovered || state.held) {
            g.setCursor(axis_ == Axis::Horizontal ? gui::Cursor::ResizeH :
                        axis_ == Axis::Vertical ? gui::Cursor::ResizeV : gui::Cursor::Hand);
            g.hint(tooltip);
        }
        return result;
    }
};

struct EditorViewportNavigation {
    ViewportScrollbar horizontal, vertical;
    ViewportZoomCorner corner;

    bool horizontalActive() const { return horizontal.active() || corner.active(); }
};

inline double timelineScrollbarExtent(double end, ViewportRange view) {
    return std::min(1000000., std::max({end + 16., view.size * 2., view.start + view.size * 1.5}));
}
} // namespace cw

