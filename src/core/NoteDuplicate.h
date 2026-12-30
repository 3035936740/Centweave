// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/BeatMath.h"
#include "core/NoteCopy.h"
#include "core/Fjs.h"
#include <unordered_set>
namespace cw {
// Append one exact selection span; leave source notes and other tracks untouched.
inline std::vector<std::string> duplicateNotes(Pattern &pattern,
        const std::unordered_set<std::string> &selection,const std::string &channel) {
    std::vector<Note> copies;
    std::optional<Beat> first,last;
    for(const auto &note:pattern.notes) {
        if(note.channelId!=channel || !selection.contains(note.id)) continue;
        if(note.start.value()<0 || note.duration.value()<=0)
            throw std::invalid_argument("Invalid note repeat range");
        auto end=combineBeat(note.start,note.duration,1);
        if(!first || combineBeat(note.start,*first,-1).numerator<0) first=note.start;
        if(!last || combineBeat(end,*last,-1).numerator>0) last=end;
        copies.push_back(note);
    }
    if(copies.empty()) return {};
    if(copies.size()>100000 || pattern.notes.size()>100000-copies.size())
        throw std::invalid_argument("Note repeat exceeds note limit");
    auto span=combineBeat(*last,*first,-1);
    std::vector<std::string> ids;ids.reserve(copies.size());
    const bool linked=std::ranges::any_of(copies,[](const Note &note){return note.pitchLinkAnchor || !note.pitchLinks.empty();});
    for(auto &note:copies) {
        note.start=combineBeat(note.start,span,1);
        auto end=combineBeat(note.start,note.duration,1);
        if(end.value()>1000000) throw std::invalid_argument("Invalid note repeat range");
    }
    reconcileFjsOrigins(copies,pattern);
    renewNoteIds(copies);
    for(const auto &note:copies)ids.push_back(note.id);
    auto candidate=pattern;
    candidate.notes.insert(candidate.notes.end(),copies.begin(),copies.end());
    if(linked)selectPitchLinkAnchors(candidate);
    pattern=std::move(candidate);return ids;
}
}
