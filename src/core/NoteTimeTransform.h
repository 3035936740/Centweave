// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/BeatMath.h"
#include <unordered_set>
namespace cw {
inline std::optional<Beat> selectedNoteTimeOrigin(const Pattern &pattern,
        const std::unordered_set<std::string> &selection,const std::string &channel) {
    std::optional<Beat> origin;
    for(const auto &note:pattern.notes)
        if(note.channelId==channel && selection.contains(note.id)) {
            if(note.start.value()<0 || note.duration.value()<=0)
                throw std::invalid_argument("Invalid note time transform");
            if(!origin || combineBeat(note.start,*origin,-1).numerator<0) origin=note.start;
        }
    return origin;
}
inline std::size_t transformNoteTimes(Pattern &pattern,const std::unordered_set<std::string> &selection,
        const std::string &channel,const Beat &startAt,const Beat &factor,bool scaleGlide) {
    if(startAt.value()<0 || startAt.value()>1000000)
        throw std::invalid_argument("Invalid note time transform");
    scaleBeat(Beat(1),factor);
    const auto origin=selectedNoteTimeOrigin(pattern,selection,channel);
    if(!origin) return 0;
    auto candidate=pattern;std::size_t changes=0;
    for(auto &note:candidate.notes) {
        if(note.channelId!=channel || !selection.contains(note.id)) continue;
        auto before=note;
        note.start=combineBeat(startAt,scaleBeat(combineBeat(note.start,*origin,-1),factor),1);
        note.duration=scaleBeat(note.duration,factor);
        if(combineBeat(note.start,note.duration,1).value()>1000000)
            throw std::invalid_argument("Invalid note time transform");
        if(scaleGlide && note.glideCents!=0) {
            note.glideBeats*=factor.value();
            if(!std::isfinite(note.glideBeats) || note.glideBeats<=0 || note.glideBeats>100000)
                throw std::invalid_argument("Invalid note glide");
        }
        if(!(note==before)) ++changes;
    }
    pattern=std::move(candidate);return changes;
}
}
