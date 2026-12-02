// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/SysExTimeline.h"
#include <memory>
namespace cw {
struct CompiledPluginSysEx {
    struct Binding {std::size_t channel=0;std::uint64_t context=0;bool operator==(const Binding &) const=default;};
    SysExTimeline timeline;
    std::vector<Binding> bindings; // One per timeline context; precomputed off-thread.
    std::shared_ptr<const Document> document; // Source content for private epoch preparation.
    bool wireExport=false; // Source MIDI compilation only; never publish to AudioEngine.
    double wireSampleRate=0;
    // Non-real-time identity of opaque playback commands. The source Document
    // also owns editable notes; a note-only edit must not invalidate this data.
    bool sameCommands(const CompiledPluginSysEx &other) const {
        return timeline==other.timeline && bindings==other.bindings &&
            wireExport==other.wireExport && wireSampleRate==other.wireSampleRate;
    }
};
} // namespace cw
