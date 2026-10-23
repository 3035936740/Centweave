// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <unordered_set>
namespace cw {
inline std::size_t transposeNotes(Pattern &pattern,const std::unordered_set<std::string> &selected,
                                 const std::string &channel,double cents,double referenceHz) {
    if(!std::isfinite(cents) || std::abs(cents)>12000 || !std::isfinite(referenceHz) || referenceHz<=0)
        throw std::invalid_argument("Invalid transpose offset");
    if(selected.empty() || channel.empty() || cents==0) return 0;
    auto candidate=pattern;std::size_t changes=0;
    for(auto &note:candidate.notes) {
        if(note.channelId!=channel || !selected.contains(note.id)) continue;
        note.pitch.hz(referenceHz);
        if(note.pitch.binding==PitchBinding::AbsoluteHz) note.pitch.value*=std::exp2(cents/1200);
        else note.pitch.value+=cents/1200;
        note.pitch.exactRatio.reset();note.pitch.hz(referenceHz);++changes;
    }
    pattern=std::move(candidate);return changes;
}
}
