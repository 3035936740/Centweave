// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <span>

namespace cw {
// Rack channels and mixer inserts share the same gestures. Pass only peers,
// never the master bus, so that solo cannot cut its own output.
template<class Strip>
void clickMixLight(std::span<Strip> peers,Strip &selected,bool exclusive) {
    const auto solos=std::ranges::count(peers,true,&Strip::solo);
    if(!solos && selected.muted && std::ranges::all_of(peers,&Strip::muted)) {
        for(auto &s:peers)s.muted=false;
        selected.solo=true;
    } else if(exclusive) {
        const bool restore=selected.solo && solos==1;
        for(auto &s:peers)s.solo=!restore && &s==&selected;
    } else if(solos) {
        selected.solo=!selected.solo;
        if(!selected.solo && solos==1)
            for(auto &s:peers)s.muted=true;
    } else selected.muted=!selected.muted;
}
} // namespace cw
