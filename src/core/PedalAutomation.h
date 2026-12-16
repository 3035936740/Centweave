// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <cmath>
#include <algorithm>
#include <array>
#include <string_view>

namespace cw {
struct PedalAutomationTarget {
    std::string_view key;
    const char *label;
    unsigned controller;
};

inline constexpr std::array pianoPedals{
    PedalAutomationTarget{"pedal:sustain","Sustain pedal (CC64)",64},
    PedalAutomationTarget{"pedal:sostenuto","Sostenuto pedal (CC66)",66},
    PedalAutomationTarget{"pedal:soft","Soft pedal (CC67)",67},
};

// Keep offline analysis and the transport on the same bounded pedal curve.
// The caller maps beats to its timeline and coalesces changes.
template<class Append,class Check>
void visitPedalCurve(const AutomationLane &lane,Append append,Check check) {
    for(std::size_t i=0;i<lane.points.size();++i) {
        check();
        const auto &point=lane.points[i];
        const double start=point.at.value();
        append(start,point.value);
        if(i+1==lane.points.size())break;
        const auto &next=lane.points[i+1];
        const auto shape=point.shape==AutomationShape::Inherit?
            (lane.step?AutomationShape::Hold:AutomationShape::Linear):point.shape;
        if(shape==AutomationShape::Hold || point.value==next.value)continue;
        constexpr int subdivisions=256;
        for(int step=1;step<subdivisions;++step) {
            const double fraction=double(step)/subdivisions;
            append(std::lerp(start,next.at.value(),fraction),
                std::lerp(point.value,next.value,automationShapeFraction(shape,fraction)));
        }
    }
}

inline const PedalAutomationTarget *pedalAutomationTarget(std::string_view key) {
    const auto found=std::ranges::find(pianoPedals,key,&PedalAutomationTarget::key);
    return found==pianoPedals.end()?nullptr:&*found;
}

}
