// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>

namespace cw {
inline float editorCoast(float &speed, float dt) {
    const float before = speed;
    speed *= std::exp(-dt / .095f);
    if (std::abs(speed) < 12.f) speed = 0;
    return (before - speed) * .095f;
}

inline float editorPanSpeed(float speed, float delta, float dt, bool releasing) {
    if (dt <= 0) return speed;
    if (delta == 0) return releasing ? speed : speed * std::exp(-dt / .055f);
    return std::lerp(speed, std::clamp(delta / dt, -1500.f, 1500.f), .55f);
}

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
