// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Font.h"
#include <cstddef>
#include <vector>
namespace cw::gui {
// Per-layer device-pixel layout. Font raster pins must outlive all readers;
// copied glyph offsets stay valid while the shared bitmap cache is pinned.
struct PreparedText {
    struct PositionedGlyph {Glyph glyph;int x=0,y=0;};
    struct Run {std::size_t first=0,count=0;};
    std::vector<Run> runs; // Indexed by DrawList command, including non-text commands.
    std::vector<PositionedGlyph> glyphs;
};
}
