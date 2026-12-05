// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>

namespace cw {
inline float dragEdgeScrollVelocity(float cursor, float first, float last, float previous,
                                    float dt, bool moved) {
    const float edge = std::min(32.f, (last - first) * .25f);
    const float leading = std::clamp((first + edge - cursor) / (edge + 48.f), 0.f, 1.f);
    const float trailing = std::clamp((cursor - last + edge) / (edge + 48.f), 0.f, 1.f);
    const float target = moved ? 560.f * (trailing * trailing - leading * leading) : 0.f;
    const float ease = 1.f - std::exp(-dt / (target == 0.f ? .045f : .085f));
    const float velocity = previous + (target - previous) * ease;
    return std::abs(velocity) < .5f ? 0.f : velocity;
}
}
