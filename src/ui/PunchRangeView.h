// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <imgui.h>
#include <algorithm>
#include <cmath>
namespace cw {
inline void drawPunchRange(ImDrawList *draw,ImVec2 origin,float width,float height,float ruler,double firstBeat,float beatWidth,double inBeat,double outBeat){
    if(!std::isfinite(inBeat) || !std::isfinite(outBeat) || inBeat<0 || outBeat<=inBeat || width<=0 || height<=ruler)return;
    const auto x=[&](double beat){return origin.x+float(beat-firstBeat)*beatWidth;};
    const auto a=x(inBeat),b=x(outBeat),left=std::max(origin.x,a),right=std::min(origin.x+width,b);
    if(right<=left)return;
    draw->PushClipRect(origin,ImVec2(origin.x+width,origin.y+height),true);
    draw->AddRectFilled(ImVec2(left,origin.y+ruler),ImVec2(right,origin.y+height),IM_COL32(235,98,113,18));
    draw->AddRectFilled(ImVec2(left,origin.y+ruler-3),ImVec2(right,origin.y+ruler),IM_COL32(235,98,113,220));
    for(const auto px:{a,b})if(px>=origin.x && px<=origin.x+width){
        draw->AddLine(ImVec2(px,origin.y+ruler),ImVec2(px,origin.y+height),IM_COL32(235,98,113,180));
        draw->AddTriangleFilled(ImVec2(px-4,origin.y+ruler-9),ImVec2(px+4,origin.y+ruler-9),ImVec2(px,origin.y+ruler-3),IM_COL32(235,98,113,255));
    }
    draw->PopClipRect();
}
}
