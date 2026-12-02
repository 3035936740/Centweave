// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/Sf2HistoryReplay.h"
#include <atomic>
namespace cw {
// Worker owns construction. Queue publication transfers exclusive processing
// ownership; the enclosing retired plan retains all donors until GUI reclaim.
class Sf2PreparedRestore {
    friend class AudioEngine;
public:
    static constexpr std::uint64_t fadeFrames=64;
    enum class State {Prepared,Queued,Staged,Complete,Rejected};
    enum class Error {None,Clock,Receiver,Donor,Import};
    struct Note {
        std::uint64_t id=0,instance=0;
        std::int64_t frameBias=0;
        bool exhausted=false,replaceExisting=false,releasedSilence=false;
        std::uint64_t targetTailInstance=0;
    };
    struct View {std::span<const MidiControlEdit> controls;std::span<const MidiVoiceEdit> gates;std::span<const PlaybackTailEdit> tails;};
    Sf2PreparedRestore(PlaybackCursorSnapshot,std::uint64_t frame,bool consumeBoundary,std::uint32_t currentOnlyMask=0);
    void includeChannel(std::size_t); // Worker only; also supports controls-only channels.
    void addDonor(std::size_t,std::unique_ptr<Sf2HistoryReplay>,std::span<const Note>);
    void prepareBoundaryMix(const RenderPlan &old,const RenderPlan &next,const PlaybackCancellation &);
    void markScoreReplay(std::size_t channel) noexcept {scoreReplayMask_|=std::uint32_t(1)<<channel;}
    std::size_t historicalTailCount() const noexcept;
    std::uint32_t mask() const noexcept {return mask_;}
    std::uint32_t currentOnlyMask() const noexcept {return currentOnlyMask_;}
    bool replayAvailable(std::uint32_t full,std::uint32_t notes) const noexcept {return ((full|(notes&currentOnlyMask_))&mask_)==mask_;}
    bool replayAvailable(const PlaybackCursorSnapshot &s) const noexcept {return replayAvailable(s.replayMask,s.noteReplayMask);}
    bool matches(const PlaybackPlanUpdate::AdoptionTime &) const noexcept;
    bool compatible(const PlaybackPlanUpdate &) const noexcept; // GUI publication check.
    bool markQueued() noexcept;
    void unqueue() noexcept;
    bool stage(std::span<IInstrument *const>,std::span<const View>,std::uint64_t epoch,std::uint64_t frame,bool consumed) noexcept;
    static bool replayLoopAdoption(Sf2Instrument &,Sf2Instrument &,const Sf2LoopDirectEdits &,
        std::size_t channel,std::span<const PlaybackTailEdit>) noexcept;
    void commit() noexcept;
    void rollback() noexcept;
    State state() const noexcept {return state_.load(std::memory_order_acquire);}
    Error error() const noexcept {return error_.load(std::memory_order_acquire);}
private:
    struct Channel {
        struct ReleasedSilence {Sf2HistoryReplay *source=nullptr;std::uint64_t id=0;};
        std::vector<std::unique_ptr<Sf2HistoryReplay>> donors;
        std::vector<Sf2Instrument::RestoreRequest> notes,filtered,exhausted;
        std::vector<ReleasedSilence> released;
        std::vector<std::uint64_t> exhaustedIds;
        std::vector<Sf2Instrument::BoundaryMix> oldMix,newMix;
        std::size_t applied=0,ended=0;
        bool alignedIdle=false;
    };
    std::array<Channel,32> channels_;
    std::array<Sf2Instrument *,32> receivers_{};
    PlaybackCursorSnapshot anchor_;
    std::uint64_t frame_=0;
    std::uint32_t mask_=0,currentOnlyMask_=0,scoreReplayMask_=0,appliedHistoricalTails_=0;
    bool consumed_=false;
    std::atomic<State> state_{State::Prepared};
    std::atomic<Error> error_{Error::None};
    void clearReceivers() noexcept;
    bool reject(Error) noexcept;
    bool captureLoopAdoption(std::size_t,const PlaybackCursorSnapshot &,Sf2LoopDirectEdits &) const noexcept;
};
}
