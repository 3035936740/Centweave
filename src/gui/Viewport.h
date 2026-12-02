// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
namespace cw::gui {
// SDL event coordinates, logical controls, and physical framebuffer pixels
// are distinct on Windows and high-density macOS/Linux displays.
struct Viewport {
    int pixelsWide, pixelsHigh;
    float windowWide, windowHigh, scale;
    Viewport(int pw, int ph, float ww, float wh, float displayScale)
        : pixelsWide(pw), pixelsHigh(ph), windowWide(ww), windowHigh(wh),
          scale(std::isfinite(displayScale) && displayScale > 0 ? displayScale : 1) {}
    float width() const {return pixelsWide / scale;}
    float height() const {return pixelsHigh / scale;}
    Vec2 fromWindow(Vec2 p) const {
        return {windowWide > 0 ? p.x * width() / windowWide : 0,
                windowHigh > 0 ? p.y * height() / windowHigh : 0};
    }
    Rect toWindow(Rect r) const {
        const float x = width() > 0 ? windowWide / width() : 1;
        const float y = height() > 0 ? windowHigh / height() : 1;
        return {r.x*x,r.y*y,r.w*x,r.h*y};
    }
};
}
