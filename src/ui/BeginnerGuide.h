// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Localization.h"

namespace cw {
namespace gui { class Gui; class DrawList; struct Rect; }
void guidePopupArrow(gui::Gui &, gui::Rect);
void guideScrollArrow(gui::DrawList &, gui::Rect box, bool down, float phase);
void markerGuideArrow(gui::Gui &, gui::Rect);
}
