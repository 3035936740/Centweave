// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/BeatMath.h"
#include "core/PitchLinks.h"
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
    const bool hasLinks = std::ranges::any_of(source, [](const Note &note) {
        return note.slide.has_value() || !note.diagramParent.empty() || !note.pitchLinks.empty() || note.pitchLinkAnchor;
    });
    std::unordered_map<std::string_view, std::size_t> linkedIds;
    if (hasLinks) linkedIds.reserve(source.size());
    for(auto &note:copies) {
        note.start=combineBeat(at,combineBeat(note.start,first,-1),1);
        if(combineBeat(note.start,note.duration,1).value()>1000000) throw std::invalid_argument("Invalid note paste position");
        if (hasLinks) linkedIds.emplace(source[ids.size()].id, ids.size());
        note.id=newId();note.channelId=channel;ids.push_back(note.id);
    }
    for (auto &note : copies) {
        if(!note.pitchLinks.empty())remapPitchLinks(note,[&](std::string_view sourceId) {
            const auto from=linkedIds.find(sourceId);
            return from==linkedIds.end()?std::string{}:ids[from->second];
        });
        if (note.slide) {
            const auto target=linkedIds.find(note.slide->target);
            note.slide->target=target==linkedIds.end()?std::string{}:ids[target->second];
        }
        if(!note.diagramParent.empty()) {
            const auto parent=linkedIds.find(note.diagramParent);
            note.diagramParent=parent==linkedIds.end()?std::string{}:ids[parent->second];
            if(note.diagramParent.empty()){note.diagramInterval.reset();note.diagramRatio.clear();}
        }
    }
    auto candidate=pattern;candidate.notes.insert(candidate.notes.end(),copies.begin(),copies.end());
    if(hasPitchLinks(candidate))selectPitchLinkAnchors(candidate);
    pattern=std::move(candidate);return ids;
}
}
