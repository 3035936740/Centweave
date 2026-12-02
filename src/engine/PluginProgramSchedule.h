// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <string_view>
#include <set>
namespace cw {
// These controls have ordered side effects; their last normalized parameter
// value cannot represent the result of a history (e.g. two increments of 0).
constexpr bool pluginControllerNeedsHistory(unsigned cc){return cc==66 || cc==96 || cc==97 || (cc>=120 && cc<=127);}
// Channels requiring independent receivers: Program histories, CLAP raw CC,
// ordered VST3 controls, captured plugin inputs or trimmed plugin Clips.
std::set<std::string> pluginProgramChannels(const Document &,const PlaybackCancellation &);
std::uint64_t pluginProgramReceiverKey(std::string_view channel,MidiControlAddress,std::string_view event);
void compilePluginProgramSchedule(const Document &,RenderPlan &,const PlaybackCancellation &,const std::set<std::string> &independent={});
// Retain the ordinary one-instance instrument semantics for note-only sources
// entering independent automation replay. Explicit controls still need history.
void attachGlobalAutomationReceivers(const Document &,RenderPlan &,std::uint32_t,const PlaybackCancellation & = {});
// Source-only compiler: retain chosen receivers after expanding sourceOffset to zero.
RenderPlan compilePluginReplay(const Document &,double,const std::set<std::string> &,const PlaybackCancellation & = {});
// Plugin-only SysEx compilation with owned history. Default playback delegates
// here; MIDI file writing remains separately gated until its byte route exists.
RenderPlan compilePluginSysExPlayback(const Document &,double,const std::set<std::string> &independent={},const PlaybackCancellation & = {});
}
