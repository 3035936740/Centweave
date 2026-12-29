// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <array>
#include <algorithm>
#include <type_traits>
namespace cw {
// One processing owner only (or externally stopped readers). This is an epoch's
// performance backlog, not a driver queue, recorder, loader or preset selector.
class DeferredProgramInput {
public:
    static constexpr unsigned capacity=1024,keyCapacity=128;
    struct Ticket {std::uint64_t id=0,generation=0;bool operator==(const Ticket &)const=default;};
    enum class Phase {Idle,Waiting,Playing,Failed,Cancelled};
    enum class Error {None,InvalidEvent,InvalidTiming,Overflow,VoiceLimit,SinkRejected};
    enum class Kind {NoteOn,NoteOff,Pitch,Pressure,Brightness,Controller,Parameter,MasterPitch,PhysicalRelease,MasterPressure,MasterBrightness};
    struct Event {
        Kind kind=Kind::NoteOn;std::uint64_t originalFrame=0,id=0;
        double hz=0,value=0;unsigned controller=0,midiValue=0;
        unsigned midiChannel=16; // Controller source, or 16 for the epoch's channel.
        double masterCents=0; // Captured input manager component of total note Hz.
        bool translatedPedal=false; // Interpreter-owned performance state; not a raw device receipt.
        double memberValue=-1; // -1: combined-only input; otherwise raw member expression [0,1].
        bool mpeMember=false;
        // Identifies this press even if the client reuses an ID after a queued Note Off.
        unsigned press=0;
    };
private:
    std::array<Event,capacity> events_{};
    std::array<std::uint64_t,keyCapacity> keys_{};
    unsigned read_=0,count_=0,held_=0;
    Ticket ticket_;MidiControlAddress address_;
    Phase phase_=Phase::Idle;Error error_=Error::None;
    std::uint64_t first_=0,lastInput_=0,delay_=0,floor_=0,clock_=0;
    void fail(Error error)noexcept{if(phase_!=Phase::Failed){phase_=Phase::Failed;error_=error;}}
public:
    bool begin(Ticket,MidiControlAddress,std::uint64_t requestFrame)noexcept;
    bool append(const Event &)noexcept;
    // A matching prepared receiver is ready at this real processing frame.
    // Preserve performance intervals by a uniform delay, never change original
    // driver/recording positions. Wrong/stale tickets leave this epoch intact.
    bool ready(Ticket,std::uint64_t frame)noexcept;
    // Await another preparation only between performances. Already-due work,
    // held keys or active pedals cannot be delayed after partial delivery.
    // ready() subsequently adds the wait to this epoch's existing delay.
    bool waitForPreparation(Ticket,std::uint64_t frame,bool controlsReleased)noexcept;
    std::optional<std::uint64_t> nextFrame()const noexcept;
    const Event *front()const noexcept{return count_?&events_[read_]:nullptr;} // Owner only; do not retain across dispatch.
    template<class Sink,class Reject=std::nullptr_t>
    unsigned dispatchDue(std::uint64_t frame,Sink &&sink,unsigned limit=capacity,Reject reject=nullptr)noexcept{
        static_assert(std::is_nothrow_invocable_r_v<bool,Sink &,const Event &,std::uint64_t>);
        if(phase_!=Phase::Playing)return 0;
        if(frame<clock_){fail(Error::InvalidTiming);return 0;}clock_=frame;unsigned delivered=0;
        while(count_ && delivered<limit){
            const auto at=*nextFrame();if(at>frame)break;const auto &event=events_[read_];
            auto key=std::find(keys_.begin(),keys_.end(),event.id);
            if(event.kind==Kind::NoteOn){
                if(key!=keys_.end()){fail(Error::InvalidEvent);break;}
                if constexpr(!std::is_same_v<Reject,std::nullptr_t>){
                    static_assert(std::is_nothrow_invocable_r_v<bool,Reject &,const Event &>);
                    if(reject(event)){
                        if(!rejectPendingNoteOn(ticket_,event.id,frame)){fail(Error::InvalidEvent);break;}
                        continue;
                    }
                }
                key=std::find(keys_.begin(),keys_.end(),0);if(key==keys_.end()){fail(Error::VoiceLimit);break;}
            }else if((event.kind==Kind::NoteOff || event.kind==Kind::PhysicalRelease) && key==keys_.end()){fail(Error::InvalidEvent);break;}
            if(!sink(event,at)){fail(Error::SinkRejected);break;}
            if(event.kind==Kind::NoteOn){*key=event.id;++held_;}
            else if(event.kind==Kind::NoteOff){*key=0;--held_;}
            read_=(read_+1)%capacity;--count_;++delivered;
        }return delivered;
    }
    // Refuse only the due, unstarted front note. Remove its queued expression/
    // release through the first Note Off; leave other IDs and all channel CCs.
    // The owner must ignore later input for that refused note until its release.
    bool rejectPendingNoteOn(Ticket,std::uint64_t id,std::uint64_t frame) noexcept;
    bool cancel(Ticket)noexcept;
    // Failed/cancelled epochs release only IDs they actually started. The sink
    // must target this private receiver; old presets and other scopes are not
    // global-panicked. Native pedal/opaque state cleanup remains host-owned.
    template<class Sink> bool releaseStarted(std::uint64_t frame,Sink &&sink)noexcept{
        static_assert(std::is_nothrow_invocable_r_v<bool,Sink &,const Event &,std::uint64_t>);
        if((phase_!=Phase::Cancelled && phase_!=Phase::Failed) || frame<clock_)return false;
        clock_=frame;bool accepted=true;
        for(auto &id:keys_)if(id){Event off{Kind::NoteOff,frame,id};if(sink(off,frame)){id=0;--held_;}else accepted=false;}
        return accepted;
    }
    // Catch up only between performances, after the host confirms pedals/gates
    // are released. An ongoing phrase keeps its uniform delay; shortening it
    // would reorder controls or truncate notes. Late driver frames keep a floor.
    bool catchUp(Ticket,std::uint64_t frame,bool controlsReleased)noexcept;
    bool discard()noexcept; // No held IDs; preserve raw takes in the recorder.
    Phase phase()const noexcept{return phase_;}
    Error error()const noexcept{return error_;}
    unsigned queued()const noexcept{return count_;}
    unsigned held()const noexcept{return held_;}
    std::uint64_t delayFrames()const noexcept{return delay_;}
    Ticket ticket()const noexcept{return ticket_;}
    MidiControlAddress address()const noexcept{return address_;}
};
}
