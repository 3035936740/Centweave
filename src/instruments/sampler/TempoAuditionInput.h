// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/DeferredProgramInput.h"
#include "instruments/sampler/SamplerTempo.h"
#include <atomic>
namespace cw {
class SamplerInstrument;
// Control owner constructs/destroys; a single audio owner appends/processes.
// Holds no owning source pointer. Rebind before replacing the sampler; the old source must remain alive through bind().
class TempoAuditionInput {
    using Input=DeferredProgramInput;
    struct Claim {
        TempoOnset key{};
        std::uint64_t frame=0;
        unsigned channel=0;
        bool preparing=false,released=false,firstPitchSeen=false;
        std::optional<TempoOnset> pitch;
        bool late=false,suppressed=false,offDispatched=false;
        std::uint64_t lateDue=0,lateStart=0;
        double velocity=0;
        unsigned first=0,last=0;
    };
    struct LateEvent {
        std::uint64_t originalFrame=0,due=0;
        double value=0;
        unsigned next=0;
        Input::Kind kind=Input::Kind::NoteOff;
    };
    SamplerInstrument *source_;double rate_;std::uint64_t scope_,serial_=0,waitingAt_=0,clock_=0;
    Input input_;std::array<Claim,32> claims_{};unsigned rejected_=0;
    // One fixed arena for all late notes. Slot zero terminates a list.
    std::array<LateEvent,Input::capacity+1> lateEvents_{};
    unsigned nextLateSlot_=1,freeLateSlot_=0,lateCount_=0;
    std::array<bool,16> sustain_{},sostenuto_{},leased_{};
    bool reboundWaiting_=false;
    std::atomic<std::uint64_t> delay_{0};std::atomic<bool> waiting_{false},active_{false},failed_{false},enabled_{false};
    Claim *find(std::uint64_t) noexcept;
    void requestPitch(Claim &,double hz,std::uint64_t frame) noexcept;
    void releaseClaim(Claim &) noexcept;
    bool begin(std::uint64_t) noexcept;
    bool append(const Input::Event &) noexcept;
    bool controlsReleased()const noexcept;
    bool deliver(const Input::Event &,Claim *) noexcept;
    bool dispatch(const Input::Event &,std::uint64_t due) noexcept;
    LateEvent popLateEvent(Claim &) noexcept;
    void clearLate(Claim &) noexcept;
    void rejectLate(Claim &) noexcept;
    bool processLate(std::uint64_t frame) noexcept;
    std::uint64_t lateDeadline(const Claim &) const noexcept;
    void publish() noexcept;
    void fail(std::uint64_t) noexcept;
public:
    TempoAuditionInput(SamplerInstrument *,double,std::uint64_t scope);
    void bind(SamplerInstrument *,std::uint64_t frame) noexcept;
    enum class Rebind { Rejected, Prepared, CarryVoices };
    // Audio owner. Both sources retain the same controller scope until adoption succeeds or rolls back.
    Rebind prepareRebind(SamplerInstrument &,const SamplerInstrument *outgoingWorkspaces) const noexcept;
    void bindPrepared(SamplerInstrument &source) noexcept {source_=&source;}
    void commitPreparedRebind(SamplerInstrument &previous,bool carry,SamplerInstrument *outgoingWorkspaces) noexcept;
    std::uint64_t scope() const noexcept {return scope_;}
    bool enabled()const noexcept{return enabled_.load(std::memory_order_acquire);}
    bool retainsLoopState() const noexcept; // Audio owner.
    bool noteOn(std::uint64_t,unsigned,double,double,std::uint64_t,std::int64_t) noexcept;
    bool noteOff(std::uint64_t,std::uint64_t) noexcept;
    bool expression(std::uint64_t,unsigned,double,std::uint64_t) noexcept;
    bool controller(unsigned,unsigned,unsigned,std::uint64_t) noexcept;
    void process(std::uint64_t) noexcept;
    void cancel(std::uint64_t) noexcept;
    unsigned takeRejectedNotes() noexcept {const auto count=rejected_;rejected_=0;return count;} // Audio owner.
    std::optional<std::uint64_t> nextFrame() const noexcept;
    bool active()const noexcept{return active_.load(std::memory_order_acquire);}
    bool failed()const noexcept{return failed_.load(std::memory_order_acquire);}
    bool waiting()const noexcept{return waiting_.load(std::memory_order_acquire);}
    std::uint64_t delayFrames()const noexcept{return delay_.load(std::memory_order_acquire);}
};
}
