// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PluginProgramPreparation.h"
#include <string_view>
namespace cw {
struct PluginControlBoundary {
    Beat at;
    bool inclusive=true;
    std::string eventId; // Optional exact event at 'at'; include/exclude this event.
};
struct PluginSourceControlHistory {
    std::string clipId,patternId;
    unsigned cycle=0;
    std::vector<std::string> eventIds;
    struct ProgramPosition {Beat at;std::uint64_t order=0;};
    std::array<std::optional<ProgramPosition>,16> lastProgram{}; // Source coordinates and verified capture order.
    PluginProgramPreparation preset;
};
// Non-realtime immutable snapshot of every MIDI channel feeding one plugin Clip
// context. SysEx has instrument scope; do not filter history to a MIDI channel.
// Includes pre-trim source controls, but excludes future/other-track commands.
// Mixed same-beat CC/Program and SysEx require intact shared capture anchors;
// separate arrays cannot otherwise establish their original relative order.
// preset.key stays zero: this compiles content, not a runtime receiver binding.
// This is note-free preset preparation, not time-accurate DSP/held-voice replay.
PluginSourceControlHistory compilePluginControlHistory(const Document &,std::string_view clipId,
    unsigned cycle,std::string_view channelId,const PluginControlBoundary &,
    const std::filesystem::path &assetRoot,double rate,const std::filesystem::path &worker={},
    std::uint32_t bridgeFrames=512,const PlaybackCancellation &cancel={});
// Same ordered source data for SMF export; accepts builtin instrument targets.
// The returned preset is data only and must not be passed to SDK preparation.
PluginSourceControlHistory compileMidiSourceControlHistory(const Document &,std::string_view clipId,
    unsigned cycle,std::string_view channelId,const PluginControlBoundary &,
    const PlaybackCancellation &cancel={});
} // namespace cw
