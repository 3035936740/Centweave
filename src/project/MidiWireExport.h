// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <set>
#include <vector>
namespace cw {
// Offline source compilation: preserves MIDI channels, does not load SDKs or
// apply VST3 parameter-queue ordering restrictions. Never use as an audio plan.
RenderPlan compileMidiWirePlayback(const Document &,double,const PlaybackCancellation & = {});
struct MidiExportReport;
// Encoded MTrk contents, one isolated MIDI port per instrument/Clip/repetition.
// When collecting pre-roll, return no tracks if any Clip must be expanded.
std::vector<std::vector<unsigned char>> compileMidiWireTracks(const Document &,const RenderPlan &,
    MidiExportReport &,const std::atomic<bool> *cancel=nullptr,
    std::set<std::string> *requiredPreRoll=nullptr);
}
