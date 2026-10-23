// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <unordered_set>
namespace cw {
inline std::size_t adjustNoteVelocities(Pattern &pattern,const std::unordered_set<std::string> &selected,
                                      const std::string &channel,bool scale,double percent) {
    if(!std::isfinite(percent) || percent<0 || percent>(scale ? 200 : 100))
        throw std::invalid_argument("Invalid velocity adjustment");
    auto candidate=pattern;std::size_t changes=0;
    for(auto &note:candidate.notes) {
        if(note.channelId!=channel || !selected.contains(note.id)) continue;
        if(!std::isfinite(note.velocity) || note.velocity<0 || note.velocity>1)
            throw std::invalid_argument("Invalid note velocity");
        auto value=scale ? std::clamp(note.velocity*percent/100,0.,1.) : percent/100;
        if(value!=note.velocity) {note.velocity=value;++changes;}
    }
    pattern=std::move(candidate);return changes;
}
}
