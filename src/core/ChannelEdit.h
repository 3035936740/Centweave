// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/PatternEdit.h"
#include <unordered_set>
namespace cw {
// Remove the instrument and its owned content without removing Mixer strips.
inline bool removeInstrumentChannel(Document &document,std::string id){
    const auto channel = std::ranges::find(document.channels, id, &Channel::id);
    if (channel == document.channels.end()) return false;
    std::unordered_set<std::string> affectedPatterns;
    document.channels.erase(channel);
    const auto owned = [&](const auto &entry) { return entry.channelId == id; };
    for (auto &pattern : document.patterns) {
        if(pattern.audioClip && audioClipChannelId(pattern)==id) {
            pattern.audioClip.reset();
            affectedPatterns.insert(pattern.id);
        }
        const auto removed = std::erase_if(pattern.notes, owned) + std::erase_if(pattern.masterExpression, owned) +
            std::erase_if(pattern.masterPitch, owned) + std::erase_if(pattern.midiControls, owned) +
            std::erase_if(pattern.midiSysEx, owned) + std::erase_if(pattern.pluginInputStates, owned);
        if (removed) affectedPatterns.insert(pattern.id);
    }
    std::erase_if(document.markers, [&](const Marker &marker) {
        if (!owned(marker)) return false;
        if (!marker.patternId.empty()) affectedPatterns.insert(marker.patternId);
        return true;
    });
    std::erase_if(document.clips, [&](const auto &clip) {
        if(owned(clip)) {
            affectedPatterns.insert(clip.patternId);
            return true;
        }
        if(!clip.channelId.empty() || !affectedPatterns.contains(clip.patternId))return false;
        const auto pattern = std::ranges::find(document.patterns, clip.patternId, &Pattern::id);
        return pattern != document.patterns.end() && pattern->arrangementOnly && !patternHasEvents(*pattern) &&
            std::ranges::find(document.markers, clip.patternId, &Marker::patternId) == document.markers.end();
    });
    std::erase_if(document.automation, owned);
    for (const auto &patternId : affectedPatterns) removeUnusedArrangementSource(document, patternId);
    return true;
}
}
