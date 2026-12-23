// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <algorithm>
#include <cmath>

namespace cw::gui {
inline constexpr float faderCapHeight=18;
inline Rect faderCap(Rect track,double value,double lo,double hi) {
    const float n=hi>lo?float((value-lo)/(hi-lo)):0;
    const float y=track.y+(track.h-faderCapHeight)*(1-std::clamp(n,0.f,1.f));
    return {std::round(track.cx()-track.w*.34f),std::round(y),std::round(track.w*.68f),faderCapHeight};
}
}
