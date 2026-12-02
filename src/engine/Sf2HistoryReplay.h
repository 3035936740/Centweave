// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "engine/Sf2ClipHistory.h"
namespace cw {
enum class Sf2ReplayMode {OriginalHistory,EngineTimeline};
// Single worker owner. Does not touch the currently playing receiver. The caller
// must own a matching asset/preset and discard this object after cancellation.
// Replays one linear compiled source channel from its real onset, not a seek or
// a substitute for reconstructing the missing pre-trim source history.
class BuiltinHistoryReplay {
    friend class Sf2HistoryReplay;
    RenderPlan plan_;
    std::vector<std::unique_ptr<IInstrument>> sources_;
    double rate_;
    std::uint64_t iteration_=0;
    std::uint64_t position_=0;
    bool phasePrepared_=false;
    bool engineTimeline_=false;
    std::size_t note_=0,midi_=0;
    std::vector<Sf2HistoryAction> boundaryOrder_;
    std::size_t boundary_=0;
    std::array<float,512> scratch_{};
    void dispatchNote(const PlaybackEvent &);
    void dispatchBoundary(const PlaybackCancellation &);
    bool dispatchRecordedPrefix(Sf2LoopHistory::EventCut,const PlaybackCancellation &);
    IInstrument &receiver() noexcept {return *sources_[0];}
public:
    BuiltinHistoryReplay(const RenderPlan &,std::size_t,std::unique_ptr<IInstrument>,double,
        const PlaybackCancellation &,Sf2ReplayMode,std::uint64_t iteration);
    virtual ~BuiltinHistoryReplay()=default;
    void advanceTo(std::uint64_t,const PlaybackCancellation & = {},bool consumeBoundary=false);
    void startAt(std::uint64_t,bool inclusive,const PlaybackCancellation & = {});
    void prepareStreamingHandoff(std::uint64_t lookahead,bool looping,bool realtime,const PlaybackCancellation &);
    std::uint64_t position() const noexcept {return position_;}
    std::unique_ptr<IInstrument> takeInstrument();
};
class Sf2HistoryReplay final : public BuiltinHistoryReplay {
public:
    Sf2HistoryReplay(const RenderPlan &,std::size_t,std::unique_ptr<Sf2Instrument>,double,const PlaybackCancellation & = {},Sf2ReplayMode = Sf2ReplayMode::OriginalHistory,std::uint64_t iteration=0);
    // Clip reconstruction must retain the original pre-trim gate ordering.
    // Passing only history.plan discards that metadata and is not equivalent.
    Sf2HistoryReplay(const Sf2ClipHistory &,std::size_t,std::unique_ptr<Sf2Instrument>,double,const PlaybackCancellation & = {});
    // Silent native pre-roll changes DSP block phase, never project event times.
    // Call once before advancing or consuming any event.
    void prepareNativePhase(unsigned,const PlaybackCancellation & = {});
    // Worker-side donor for an earlier completed pass. At the seam, score
    // events stop and only detached release voices are rendered.
    static std::unique_ptr<Sf2HistoryReplay> prepareRetiredLoopTail(const PlaybackCompileContext &,
        const PlaybackCursorSnapshot &current,std::uint64_t iteration,std::size_t channel,
        std::uint64_t adoptionFrame,const PlaybackCancellation & = {},const RenderPlan *currentPlan=nullptr,
        const std::vector<Channel> *currentSources=nullptr);
    bool uniqueNoteOnset(std::uint64_t) const noexcept;
    bool releasedNoteSilent(std::uint64_t) noexcept; // Worker only: consumed history + bounded physical silence proof.
    Sf2Instrument &instrument() noexcept {return static_cast<Sf2Instrument &>(receiver());}
};
}
