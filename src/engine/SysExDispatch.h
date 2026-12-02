// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/SysExTimeline.h"
#include "instruments/IInstrument.h"
namespace cw {
// Processing owner, before rendering the sample containing this event. One
// event at a time allows CC/Program/Note events to be interleaved by the caller.
// Binding is by full compiled Clip/track/cycle context, never MIDI channel alone.
bool dispatchSysExEvent(const SysExTimeline &,const SysExTimeline::Event &,
    std::size_t boundContext,IInstrument &);
// Forward-only helper for a SysEx-only schedule. Each context has an exclusive
// prepared receiver. The caller splits renders at event frames. No implicit
// seek/chase, prefix replay, or latency compensation occurs here.
// On rejection, accepted events stay consumed; the failing event is not consumed.
// The owner must stop/rebuild before retrying after a DSP/processing failure.
bool dispatchSysExFrame(const SysExTimeline &,std::span<IInstrument *const>,
    std::uint64_t frame,std::size_t &cursor);
} // namespace cw
