// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cw {
// Link identity is directional. Several sources may share a target or even a grip.
struct RollLinkSelection {
    using Edges = std::unordered_map<std::string,std::unordered_set<std::string>>;
    std::string pattern,channel;
    bool slides=false,append=false,toggle=false;
    Edges selected,initial;

    void begin(const std::string &patternId,const std::string &channelId,bool slideMode,bool shift,bool ctrl) {
        pattern=patternId;
        channel=channelId;
        slides=slideMode;
        append=shift;
        toggle=ctrl;
        initial=std::move(selected);
        selected.clear();
    }
    void updateBox() {
        // Recompute from the press snapshot so a shrinking box deselects lines.
        if(append)selected=initial;
        else selected.clear();
    }
    bool contains(const std::string &from,const std::string &to) const {
        const auto it=selected.find(to);
        return it!=selected.end() && it->second.contains(from);
    }
    void click(const std::string &from,const std::string &to) {
        if(toggle || append)selected=std::move(initial);
        if(toggle && contains(from,to)) {
            auto it=selected.find(to);
            it->second.erase(from);
            if(it->second.empty())selected.erase(it);
        } else selected[to].insert(from);
    }
};

// For a segment and an axis-aligned box the only separating axes are X, Y
// and the normal of the segment. This also handles vertical and zero-length lines.
inline bool rollLinkCrosses(gui::Rect box,gui::Vec2 a,gui::Vec2 b) {
    if(std::max(a.x,b.x)<box.x || std::min(a.x,b.x)>box.right() ||
       std::max(a.y,b.y)<box.y || std::min(a.y,b.y)>box.bottom())return false;
    const double dx=double(b.x)-a.x,dy=double(b.y)-a.y;
    return std::abs(dx*(box.cy()-a.y)-dy*(box.cx()-a.x))<=
           .5*(std::abs(dx)*box.h+std::abs(dy)*box.w);
}
}
