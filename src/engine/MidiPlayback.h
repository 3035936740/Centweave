// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <set>
namespace cw {
std::uint64_t midiClipContext(const std::string &,unsigned);
bool midiNoteEndAnchorMatches(const Note &,const Beat &);
bool anchoredPhysicalMidiRelease(const Note &);
struct MidiClipNote : ClipNote {bool midiReleased=false,midiSostenuto=false;};
// Reconstruct held keys/pedals at a source trim without changing the written notes.
std::vector<MidiClipNote> midiClipNotes(const Clip &,const Pattern &,const PlaybackCancellation & = {},
    std::vector<ClipNote> *killed=nullptr,bool physicalPrefix=false);
std::uint64_t midiRuntimeId(const Clip &,const ClipNote &);
void compileMidiPlayback(const Document &,RenderPlan &,double,const PlaybackCancellation &,const std::set<std::string> &independent={});
void applyPedalPlaybackFallback(RenderPlan &,const std::array<std::uint32_t,3> &unsupported,
                                const PlaybackCancellation &cancel={});
void checkPedalPlaybackCapabilities(std::array<std::uint32_t,3> &,const IInstrument &,std::size_t rack);
struct MidiChase {
    std::vector<PlaybackEvent> notes;
    std::vector<RenderPlan::MidiSnapshot> contexts;
};
MidiChase chaseMidiPlayback(const RenderPlan &,std::uint64_t,bool inclusive);
// Non-real-time initialization: no historical controller replay on the audio thread.
void prepareMidiPlayback(RenderPlan &,const std::vector<std::unique_ptr<IInstrument>> &,std::span<IInstrument *const> independentPrograms={});
// Range-only preparation may reuse validated native initial states. Null
// receivers in the mask are finalized by the control owner before publication.
void prepareMidiPlaybackWithDeferredSources(RenderPlan &,const std::vector<std::unique_ptr<IInstrument>> &,
    std::uint32_t deferred);
bool dispatchMidiPlayback(IInstrument &,const RenderPlan &,const RenderPlan::MidiEvent &);
}
