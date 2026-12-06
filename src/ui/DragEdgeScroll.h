// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include "gui/Gui.h"

namespace cw {
// Use the middle of the line's passage through the note, including when it
// crosses an edge before reaching the note's pitch center.
inline std::optional<double> sliceIntersectionX(gui::Vec2 from, gui::Vec2 to, gui::Rect note) {
    if(note.empty())return {};
    double enter=0,exit=1;
    const auto clipAxis=[&](double start,double end,double low,double high) {
        if(start==end)return start>=low && start<=high;
        const auto [a,b]=std::minmax({(low-start)/(end-start),(high-start)/(end-start)});
        enter=std::max(enter,a);
        exit=std::min(exit,b);
        return enter<=exit;
    };
    if(!clipAxis(from.x,to.x,note.x,note.right()) || !clipAxis(from.y,to.y,note.y,note.bottom()))return {};
    return std::lerp(double(from.x),double(to.x),(enter+exit)*.5);
}

inline gui::Vec2 editorArrowPan(gui::Gui &ui, gui::Vec2 &speed, float dt, bool enabled) {
    if (!enabled || ui.mods() || ui.keyboardCaptured() || ui.anyActive() ||
        ui.focusLost() || ui.popupOpen() || ui.modalOpen() ||
        ui.down(0) || ui.down(1) || ui.down(2)) {
        speed = {};
        return {};
    }
    const auto axis = [&](gui::Key positive, gui::Key negative, float &velocity) {
        const int direction = int(ui.keyHeld(positive)) - int(ui.keyHeld(negative));
        const float target = 1360.f * direction;
        const float tau = direction ? .080f : .030f;
        // Start with one animation step even if the input frame arrives immediately.
        const float step = direction && velocity == 0.f ? 1.f / 60.f : std::min(dt, .025f);
        const float before = velocity;
        velocity = std::lerp(target, before, std::exp(-step / tau));
        if (!direction && std::abs(velocity) < 5.f) velocity = 0;
        return target * step + (before - velocity) * tau;
    };
    const gui::Vec2 delta{axis(gui::Key::Right, gui::Key::Left, speed.x),
                          axis(gui::Key::Down, gui::Key::Up, speed.y)};
    if (speed.x || speed.y) ui.requestRedraw(1. / 60);
    return delta;
}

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

inline bool scrollTimelineForCursor(float &firstBeat, float &velocity, float mouseX,
                                    float left, float right, float beatWidth, double endBeat, float dt) {
    velocity = dragEdgeScrollVelocity(mouseX, left, right, velocity, dt, true);
    if (velocity == 0.f) return false;
    const double mouseOffset = (std::clamp(mouseX, left, right) - left) / beatWidth;
    const double maxFirst = std::max(double(firstBeat), endBeat - mouseOffset);
    const double desired = double(firstBeat) + velocity * dt / beatWidth;
    const auto next = float(std::clamp(desired, 0., maxFirst));
    const bool scrolled = next != firstBeat;
    if (!scrolled) velocity = 0.f;
    firstBeat = next;
    return scrolled;
}
}
