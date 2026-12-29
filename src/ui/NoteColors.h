// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "gui/Canvas.h"
#include <array>

namespace cw {
// The project stores a one-based piano roll swatch, independent of the
// smaller preset palettes used by the visualizer.
inline constexpr std::array<gui::Rgba, Note::colorCount> rollNoteSwatches{
    gui::rgba(241, 129, 126), gui::rgba(245, 165, 108), gui::rgba(241, 197, 101), gui::rgba(231, 221, 119),
    gui::rgba(198, 218, 121), gui::rgba(143, 210, 121), gui::rgba(110, 210, 168), gui::rgba(110, 210, 201),
    gui::rgba(110, 197, 230), gui::rgba(124, 165, 239), gui::rgba(147, 149, 237), gui::rgba(178, 146, 230),
    gui::rgba(209, 143, 226), gui::rgba(233, 140, 199), gui::rgba(237, 168, 187), gui::rgba(189, 199, 214)
};
constexpr gui::Rgba rollNoteColor(unsigned index,gui::Rgba fallback) noexcept {
    return index && index<=rollNoteSwatches.size() ? rollNoteSwatches[index-1] : fallback;
}
}
