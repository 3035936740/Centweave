// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/PedalAutomation.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace cw {
inline std::string_view audioClipChannelId(const Pattern &pattern) {
    if(pattern.audioClip && !pattern.audioClip->channelId.empty())return pattern.audioClip->channelId;
    return pattern.notes.empty()?std::string_view{}:std::string_view(pattern.notes.front().channelId);
}

inline bool isLegacyAudioPart(const Pattern &pattern,const Channel &channel) {
    if(pattern.notes.size()!=1)return false;
    const auto &note=pattern.notes.front();
    return note.channelId==channel.id && note.start==Beat{} && note.pitch==Pitch{} &&
        (channel.recordedTakes || (channel.sampler.attack==0 && channel.sampler.decay==0 &&
                                  channel.sampler.release==0 && channel.sampler.sustain==1));
}

inline void bindAudioClipChannel(Pattern &pattern,const std::string &channelId) {
    if(!pattern.audioClip)pattern.audioClip.emplace();
    pattern.audioClip->channelId=channelId;
}

inline bool patternHasEvents(const Pattern &pattern) {
    return !pattern.notes.empty() || !pattern.midiControls.empty() || !pattern.midiSysEx.empty() ||
        !pattern.masterPitch.empty() || !pattern.masterExpression.empty() || !pattern.pluginInputStates.empty();
}

inline double patternPlaybackLength(const Document &document, const Pattern &pattern) {
    const auto meter = meterAt(document, 0.);
    const double bar = meter.numerator * 4. / meter.denominator;
    double end = bar;
    for (const auto &note : pattern.notes)
        end = std::max(end, note.start.value() + note.duration.value());
    const auto extendPastEvents = [&](const auto &events) {
        for (const auto &event : events) end = std::max(end, event.at.value() + 1. / 480.);
    };
    extendPastEvents(pattern.midiControls);
    extendPastEvents(pattern.midiSysEx);
    extendPastEvents(pattern.masterPitch);
    extendPastEvents(pattern.masterExpression);
    return std::min(1000000., std::ceil(end / bar - 1e-9) * bar);
}

inline void isolatePatternPlaybackSettings(Document &document, std::string_view patternId,
                                           bool playRackPedals = false) {
    document.tempo.clear();
    std::erase_if(document.automation,[&](const AutomationLane &lane) {
        return !playRackPedals || !pedalAutomationTarget(lane.parameter);
    });
    document.automationClipOrder.clear();
    document.tempoAutomationRow.reset();
    document.arrangementTracks.clear();
    document.arrangementSoloRows.clear();
    std::erase_if(document.markers, [&](const Marker &marker) {
        return marker.type != "meter" ||
            (marker.patternId != patternId && !(marker.arrangementGlobal() && marker.at == Beat{}));
    });
}

inline bool patternHasLiveAudioOutput(const Document &document, const std::string &id) {
    if (std::ranges::any_of(document.channels, [&](const Channel &channel) {
        return channel.recordedTakes && channel.recordedTakes->patternId == id;
    })) return true;
    return std::ranges::any_of(document.audioComps, [&](const AudioComp &comp) {
        return comp.patternId == id && std::ranges::find(document.channels, comp.channelId, &Channel::id) != document.channels.end();
    });
}

inline bool isEmptyUnusedPattern(const Document &document, const Pattern &pattern) {
    if (patternHasEvents(pattern) || pattern.pitchGrid) return false;
    return std::ranges::find(document.clips, pattern.id, &Clip::patternId) == document.clips.end() &&
        std::ranges::find(document.markers, pattern.id, &Marker::patternId) == document.markers.end() &&
        !patternHasLiveAudioOutput(document, pattern.id);
}

inline void ensureEditablePattern(Document &document) {
    if (std::ranges::all_of(document.patterns, &Pattern::arrangementOnly)) {
        Pattern blank;
        blank.id = newId();
        document.patterns.push_back(std::move(blank));
    }
}

template <typename Matches>
std::size_t removeEmptyUnusedPatterns(Document &document, Matches matches) {
    const auto count = std::erase_if(document.patterns, [&](const Pattern &pattern) {
        return matches(pattern) && isEmptyUnusedPattern(document, pattern);
    });
    ensureEditablePattern(document);
    return count;
}

inline bool removePattern(Document &document, const std::string &id) {
    const auto pattern = std::ranges::find(document.patterns, id, &Pattern::id);
    if (pattern == document.patterns.end()) return false;
    std::erase_if(document.clips, [&](const Clip &clip) { return clip.patternId == id; });
    std::erase_if(document.markers, [&](const Marker &marker) { return marker.patternId == id; });
    document.patterns.erase(pattern);
    ensureEditablePattern(document);
    return true;
}

inline void removeUnusedArrangementSource(Document &document, const std::string &id) {
    const auto pattern = std::ranges::find(document.patterns, id, &Pattern::id);
    if (pattern == document.patterns.end() || !pattern->arrangementOnly ||
        (pattern->audioClip && !audioClipChannelId(*pattern).empty()) || patternHasLiveAudioOutput(document, id)) return;
    if (std::ranges::find(document.clips, id, &Clip::patternId) != document.clips.end()) return;
    removePattern(document, id);
}
} // namespace cw
