// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/DeferredProgramInput.h"
#include <cmath>
#include <limits>
namespace cw {
bool DeferredProgramInput::begin(Ticket ticket,MidiControlAddress address,std::uint64_t frame)noexcept{
    if(phase_!=Phase::Idle || !ticket.id || !ticket.generation || address.channel>15)return false;
    ticket_=ticket;address_=address;first_=lastInput_=floor_=clock_=frame;phase_=Phase::Waiting;return true;
}
bool DeferredProgramInput::append(const Event &event)noexcept{
    if(phase_!=Phase::Waiting && phase_!=Phase::Playing)return false;
    if(event.originalFrame<lastInput_ || event.originalFrame>UINT64_MAX-delay_){fail(Error::InvalidTiming);return false;}
    bool valid=false;
    switch(event.kind){
    case Kind::NoteOn:valid=event.id && std::isfinite(event.hz) && event.hz>0 && std::isfinite(event.value) && event.value>=0 && event.value<=1;break;
    case Kind::NoteOff:valid=event.id!=0;break;
    case Kind::PhysicalRelease:valid=event.id!=0;break;
    case Kind::MasterPressure:case Kind::MasterBrightness:valid=!event.id && std::isfinite(event.value) && event.value>=0 && event.value<=1;break;
    case Kind::MasterPitch:valid=!event.id && std::isfinite(event.value) && event.value>=-12800 && event.value<=12800;break;
    case Kind::Pitch:valid=event.id && std::isfinite(event.hz) && event.hz>0;break;
    case Kind::Pressure:case Kind::Brightness:valid=event.id && std::isfinite(event.value) && event.value>=0 && event.value<=1;break;
    case Kind::Controller:valid=!event.id && event.controller<128 && event.midiValue<128 && event.midiChannel<=16;break;
    case Kind::Parameter:valid=!event.id && event.controller!=UINT32_MAX && std::isfinite(event.value) && event.value>=0 && event.value<=1;break;
    }
    if(!valid || !std::isfinite(event.memberValue) || (event.memberValue!=-1 && (event.memberValue<0 || event.memberValue>1)) || !std::isfinite(event.masterCents) || event.masterCents < -12800 || event.masterCents > 12800 || (event.translatedPedal && (event.kind!=Kind::Controller || (event.controller!=64 && event.controller!=66)))){fail(Error::InvalidEvent);return false;}
    if(count_==capacity){fail(Error::Overflow);return false;}
    events_[(read_+count_)%capacity]=event;++count_;lastInput_=event.originalFrame;return true;
}
bool DeferredProgramInput::ready(Ticket ticket,std::uint64_t frame)noexcept{
    if(ticket!=ticket_ || phase_!=Phase::Waiting)return false;
    if(frame<first_ || frame<clock_){fail(Error::InvalidTiming);return false;}
    const auto delay=frame-first_;
    if(lastInput_>UINT64_MAX-delay){fail(Error::InvalidTiming);return false;}
    delay_=delay;floor_=clock_=frame;phase_=Phase::Playing;return true;
}
bool DeferredProgramInput::waitForPreparation(Ticket ticket,std::uint64_t frame,bool released)noexcept{
    if(ticket!=ticket_ || phase_!=Phase::Playing || held_ || !released || !count_ || frame<clock_ || frame<delay_)return false;
    const auto next=nextFrame();if(!next || *next<frame)return false;
    // No dispatched note can be stretched here. Keep raw event positions and
    // accumulate only this new wait onto the future performance's old delay.
    first_=frame-delay_;floor_=clock_=frame;phase_=Phase::Waiting;return true;
}
std::optional<std::uint64_t> DeferredProgramInput::nextFrame()const noexcept{
    if(phase_!=Phase::Playing || !count_)return {};
    return std::max(events_[read_].originalFrame+delay_,floor_);
}
bool DeferredProgramInput::rejectPendingNoteOn(Ticket ticket,std::uint64_t id,std::uint64_t frame)noexcept{
    if(ticket!=ticket_ || phase_!=Phase::Playing || !id || !count_ || frame<clock_ ||
       events_[read_].kind!=Kind::NoteOn || events_[read_].id!=id ||
       std::find(keys_.begin(),keys_.end(),id)!=keys_.end())return false;
    const auto next=nextFrame();if(!next || *next>frame)return false;
    unsigned kept=0;bool removing=true;
    for(unsigned i=0;i<count_;++i){
        const auto event=events_[(read_+i)%capacity];
        if(removing && event.id==id){if(event.kind==Kind::NoteOff)removing=false;continue;}
        events_[(read_+kept)%capacity]=event;++kept;
    }
    count_=kept;clock_=frame;return true;
}
bool DeferredProgramInput::cancel(Ticket ticket)noexcept{
    if(ticket!=ticket_ || (phase_!=Phase::Waiting && phase_!=Phase::Playing))return false;
    phase_=Phase::Cancelled;return true;
}
bool DeferredProgramInput::catchUp(Ticket ticket,std::uint64_t frame,bool released)noexcept{
    if(ticket!=ticket_ || phase_!=Phase::Playing || count_ || held_ || !released || frame<clock_)return false;
    floor_=clock_=frame;delay_=0;return true;
}
bool DeferredProgramInput::discard()noexcept{
    if(held_ || (phase_==Phase::Playing && count_))return false;
    read_=count_=held_=0;keys_.fill(0);ticket_={};address_={};phase_=Phase::Idle;error_=Error::None;first_=lastInput_=delay_=floor_=clock_=0;return true;
}
}
