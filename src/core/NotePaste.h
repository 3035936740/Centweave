// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/BeatMath.h"
#include <algorithm>
#include <unordered_map>
namespace cw {
inline std::vector<std::string> pasteNotes(Pattern &pattern,const std::vector<Note> &source,
        const std::string &channel,const Beat &at) {
    if(source.empty()) return {};
    if(channel.empty() || at.value()<0 || at.value()>1000000)
        throw std::invalid_argument("Invalid note paste position");
    if(source.size()>100000 || pattern.notes.size()>100000-source.size())
        throw std::invalid_argument("Note repeat exceeds note limit");
    Beat first=source.front().start;
    for(const auto &note:source) {
        if(note.start.value()<0 || note.duration.value()<=0) throw std::invalid_argument("Invalid note paste position");
        if(combineBeat(note.start,first,-1).numerator<0) first=note.start;
    }
    auto copies=source;std::vector<std::string> ids;
    const bool hasSlides = std::ranges::any_of(source, [](const Note &note) {return note.slide.has_value();});
    std::unordered_map<std::string_view, std::size_t> slideIds;
    if (hasSlides) slideIds.reserve(source.size());
    for(auto &note:copies) {
        note.start=combineBeat(at,combineBeat(note.start,first,-1),1);
        if(combineBeat(note.start,note.duration,1).value()>1000000) throw std::invalid_argument("Invalid note paste position");
        if (hasSlides) slideIds.emplace(source[ids.size()].id, ids.size());
        note.id=newId();note.channelId=channel;ids.push_back(note.id);
    }
    for (auto &note : copies) if (note.slide) {
        const auto target = slideIds.find(note.slide->target);
        note.slide->target = target == slideIds.end() ? std::string{} : ids[target->second];
    }
    auto candidate=pattern;candidate.notes.insert(candidate.notes.end(),copies.begin(),copies.end());
    pattern=std::move(candidate);return ids;
}
}
