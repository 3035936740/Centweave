// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
namespace cw::gui {
// Immutable device-pixel geometry for one submission; command indices stay
// aligned with the source DrawList and its separately prepared text runs.
struct PreparedGeometry {
    struct Command {DrawCmd draw;bool fuseNext=false;};
    float scale=1;
    std::vector<Command> commands;
    std::vector<Vec2> points;
};
}
