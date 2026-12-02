// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
namespace cw {
// Zero is an invalid/silent authored onset, not MIDI's lowest sounding level.
// Playback and layer-preserving edits must use the same sounding velocity.
inline int sf2OnsetVelocity(double value) noexcept {
    if(!std::isfinite(value) || value<=0 || value>1)return 0;
    return std::clamp(int(std::round(value*127)),1,127);
}
}
