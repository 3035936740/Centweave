// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <stdexcept>

namespace cw {
struct PlaybackCursorEngineTestAccess {
    // Public bus queries hide the old slots once the active bus count is zero.
    static bool hasBusStorage(const AudioEngine &engine){
        for(const auto &bus:engine.busEffects_)
            if(bus.spatial_ || bus.delayBuffer_.capacity())return true;
        return false;
    }
    // Exercise callback defenses with work already queued. The public pause
    // operation resets the engine, discarding the very work under test.
    static void setInputOnlyWithoutReset(AudioEngine &engine,bool enabled=true){
        engine.inputOnly_.store(enabled,std::memory_order_relaxed);
    }
    static void dispatchOneController(AudioEngine &engine){
        if(!(engine.midiEvent_+1<engine.plan_.midiEvents.size() &&
            engine.plan_.midiEvents[engine.midiEvent_].frame==engine.position_ &&
            engine.plan_.midiEvents[engine.midiEvent_+1].frame==engine.position_ &&
            engine.event_<engine.plan_.events.size() && engine.plan_.events[engine.event_].frame==engine.position_))
            throw std::runtime_error("Split boundary fixture needs two controllers and a pending note");
        engine.dispatchMidiEvent(engine.plan_.midiEvents[engine.midiEvent_++]);
    }
};
}
