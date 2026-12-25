// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <span>

namespace cw {
// Keep the two-pixel columns on the *sample's* grid. Clipping to a moving
// viewport may hide a column but must never change which peaks it represents.
// Distances are in pixels, including the trimmed portion of the source.
template<class Emit>
void waveformColumns(std::span<const float> peaks,double left,double visibleWidth,
                     double skipped,double fullWidth,double viewLeft,double viewRight,
                     bool reverse,Emit emit) {
    if(peaks.empty() || !(fullWidth>0) || !(visibleWidth>0) ||
       left>=viewRight || left+visibleWidth<=viewLeft)return;
    constexpr double step=2.;
    const double origin=left-skipped;
    const double first=std::max(skipped,viewLeft-origin);
    const double last=std::min({fullWidth,skipped+visibleWidth,viewRight-origin});
    const double scale=double(peaks.size())/fullWidth;
    for(double x=std::floor(first/step)*step;x<last;x+=step){
        // Take the local maximum rather than skipping sharp transients at
        // low zoom. The viewport never enters the bin or amplitude math.
        const double a=std::max(x,skipped);
        const double b=std::min({x+step,skipped+visibleWidth,fullWidth});
        const auto lo=std::min(peaks.size()-1,std::size_t(a*scale));
        const auto hi=std::clamp(std::size_t(std::ceil(b*scale)),lo+1,peaks.size());
        const auto block=peaks.subspan(reverse?peaks.size()-hi:lo,hi-lo);
        const float peak=std::clamp(*std::max_element(block.begin(),block.end()),0.f,1.f);
        emit(origin+a,std::min(1.5,b-a),peak);
    }
}
} // namespace cw
