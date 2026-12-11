// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/PitchLinks.h"
#include <algorithm>
#include <unordered_map>
namespace cw {
// A copied part owns new editing identities; capture order/provenance stays intact.
inline void renewPatternIds(Pattern &p){
    p.id=newId();
    std::unordered_map<std::string, std::string> ids;
    const bool remap = hasPitchLinks(p) ||
        std::ranges::any_of(p.notes, [](const Note &note) {return note.slide.has_value();});
    if (remap) ids.reserve(p.notes.size());
    for (auto &note : p.notes) {
        auto id = newId();
        if (remap) ids.emplace(note.id, id);
        note.id = std::move(id);
    }
    for (auto &note : p.notes) if (note.slide) {
        const auto target = ids.find(note.slide->target);
        note.slide->target = target == ids.end() ? std::string{} : target->second;
    }
    for(auto &note:p.notes)if(!note.pitchLinks.empty())remapPitchLinks(note,[&](std::string_view source) {
        const auto found=ids.find(std::string(source));
        return found==ids.end()?std::string{}:found->second;
    });
    for(auto &e:p.masterPitch)e.id=newId();
    for(auto &e:p.masterExpression)e.id=newId();
    for(auto &e:p.midiControls)e.id=newId();
    for(auto &e:p.midiSysEx)e.id=newId();
}
inline void keepPatternChannel(Pattern &pattern, const std::string &channel) {
    const auto otherChannel = [&](const auto &entry) { return entry.channelId != channel; };
    std::erase_if(pattern.notes, otherChannel);
    if(hasPitchLinks(pattern)) {
        std::unordered_map<std::string_view,const Note *> surviving;
        for(const auto &note:pattern.notes)surviving.emplace(note.id,&note);
        for(auto &note:pattern.notes)
            std::erase_if(note.pitchLinks,[&](const PitchLink &link){return !surviving.contains(link.source);});
        selectPitchLinkAnchors(pattern);
    }
    std::erase_if(pattern.midiControls, otherChannel);
    std::erase_if(pattern.midiSysEx, otherChannel);
    std::erase_if(pattern.masterPitch, otherChannel);
    std::erase_if(pattern.masterExpression, otherChannel);
    std::erase_if(pattern.pluginInputStates, otherChannel);
}
inline void clonePatternMarkers(Document &document, const std::string &source, const std::string &destination) {
    const auto count = document.markers.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (document.markers[i].patternId != source) continue;
        auto marker = document.markers[i];
        marker.id = newId();
        marker.patternId = destination;
        document.markers.push_back(std::move(marker));
    }
}
inline void retargetPatternMarkers(Document &document, const std::string &pattern,
                                  const std::string &sourceChannel, const std::string &targetChannel) {
    for (auto &marker : document.markers)
        if (marker.patternId == pattern && marker.channelId == sourceChannel)
            marker.channelId = targetChannel;
}
inline void retargetPattern(Pattern &p,const std::string &channel){
    if(p.pluginInputStates.size()>1)throw std::runtime_error("Cannot merge independent plugin input origins into one track");
    for(auto &n:p.notes)n.channelId=channel;
    for(auto &e:p.masterPitch)e.channelId=channel;
    for(auto &e:p.masterExpression)e.channelId=channel;
    for(auto &e:p.midiControls)e.channelId=channel;
    for(auto &e:p.midiSysEx)e.channelId=channel;
    for(auto &s:p.pluginInputStates)s.channelId=channel;
}
inline void retargetPattern(Pattern &p,const Channel &channel){
    if(std::count_if(p.pluginInputStates.begin(),p.pluginInputStates.end(),[&](const auto &s){return s.sourceKind==channel.kind && s.sourceAsset==channel.asset && s.sourceIndex==channel.preset;})>1)
        throw std::runtime_error("Cannot merge independent plugin input origins into one track");
    std::erase_if(p.pluginInputStates,[&](const auto &s){return s.sourceKind!=channel.kind || s.sourceAsset!=channel.asset || s.sourceIndex!=channel.preset;});
    retargetPattern(p,channel.id);
}
// Explicit source replacements discard source-specific take presets. The
// command's before-document retains them for Undo; note data stays untouched.
inline void forgetReplacedPluginInputs(const Document &before,Document &after){
    std::vector<std::string> replaced;
    for(const auto &c:after.channels){const auto old=std::find_if(before.channels.begin(),before.channels.end(),[&](const auto &v){return v.id==c.id;});
        if(old!=before.channels.end() && (old->kind!=c.kind || old->asset!=c.asset || old->preset!=c.preset))replaced.push_back(c.id);}
    if(replaced.empty())return;
    for(auto &p:after.patterns)std::erase_if(p.pluginInputStates,[&](const auto &s){return std::find(replaced.begin(),replaced.end(),s.channelId)!=replaced.end();});
}
} // namespace cw
