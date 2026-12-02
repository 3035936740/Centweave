// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/Sf2HistoryReplay.h"
namespace cw {
// Worker prepares and transfers exclusive ownership to a render owner. The
// caller reclaims this object on a non-audio thread after completion/cancel.
// Caller must dispatch recipient music events at their normal sample positions.
// Generation is a caller-owned render epoch, invalidated on edits, seeks,
// transport loops/restarts and source changes (not merely a document revision).
class Sf2VoiceHandoff {
public:
    enum class State {Prepared,Active,Complete,Cancelled,Failed};
    enum class Error {None,Generation,Frame,Receiver,Cache,Context,ExistingId,Import};
    static std::unique_ptr<Sf2VoiceHandoff> prepare(std::unique_ptr<Sf2HistoryReplay>,
        std::uint64_t replayFrame,std::uint64_t noteId,unsigned recipientCachedFrames,
        std::uint64_t generation,std::int64_t frameBias=0,bool consumeBoundary=true,
        const PlaybackCancellation & = {},std::uint64_t transportIteration=0);
    bool begin(Sf2Instrument &,std::uint64_t generation,std::uint64_t projectFrame) noexcept;
    bool render(Sf2Instrument &,std::span<float> interleaved,std::uint64_t generation,
        std::uint64_t projectFrame) noexcept;
    void cancel() noexcept {if(state_==State::Prepared || state_==State::Active)state_=State::Cancelled;}
    State state() const noexcept {return state_;}
    Error error() const noexcept {return error_;}
    std::uint64_t frame() const noexcept {return nextFrame_;}
private:
    Sf2VoiceHandoff()=default;
    bool finish(Sf2Instrument &) noexcept;
    bool fail(Error e) noexcept {error_=e;state_=State::Failed;return false;}
    std::unique_ptr<Sf2HistoryReplay> worker_;
    std::array<float,128> stem_{};
    std::vector<std::uint8_t> currentControls_;
    MidiControlAddress address_{};
    std::int64_t pressureReset_=INT64_MIN,brightnessReset_=INT64_MIN,bias_=0;
    std::uint64_t id_=0,instance_=0,generation_=0,nextFrame_=0;
    unsigned remaining_=0,stemOffset_=0;
    bool tailOnly_=false;
    Sf2Instrument *receiver_=nullptr;
    State state_=State::Prepared;Error error_=Error::None;
};
}
