// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <unordered_map>
namespace cw {
using MidiGateTimelines=std::unordered_map<std::uint64_t,std::vector<MidiGatePoint>>;
// Worker-only. Tracks requested IDs, keeping controller order and pedal capture.
// No receiver access; point and cancellation budgets bound adversarial histories.
MidiGateTimelines compileMidiGateTimelines(const RenderPlan &,std::span<const std::uint64_t>,const PlaybackCancellation & = {});
MidiGateState midiGateAt(std::span<const MidiGatePoint>,std::uint64_t,bool inclusive) noexcept;
}
