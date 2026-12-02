// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/DeferredProgramInput.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <iostream>
#include <memory>
#include <limits>
using namespace cw;
using Input=DeferredProgramInput;using Kind=Input::Kind;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
struct Log {
    std::array<Input::Event,4096> events{};std::array<std::uint64_t,4096> frames{};unsigned count=0;
    bool send(const Input::Event &event,std::uint64_t frame)noexcept{if(count==events.size())return false;events[count]=event;frames[count++]=frame;return true;}
};
int main(){try{
    const Input::Ticket ticket{1,3};auto input=std::make_unique<Input>();auto log=std::make_unique<Log>();
    auto sink=[&](const Input::Event &event,std::uint64_t frame)noexcept{return log->send(event,frame);};
    cw::probe::Allocations allocations;
    {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;
        check(input->begin(ticket,{9,2},100),"Deferred request rejected");
        check(input->append({Kind::NoteOn,103,1,431,.75}),"Deferred Note On rejected");
        check(input->append({Kind::Controller,103,0,0,0,7,91}),"Deferred same-frame CC rejected");
        check(input->append({Kind::Pitch,105,1,445}),"Deferred pitch rejected");
        check(input->append({Kind::NoteOff,107,1}),"Short note release during preparation rejected");
        check(!input->nextFrame() && !input->dispatchDue(200,sink) && !input->ready({99,3},200) && input->phase()==Input::Phase::Waiting,"Unprepared/stale input was dispatched");
        check(input->ready(ticket,200) && input->delayFrames()==100 && input->nextFrame()==203,"Prepared epoch delay wrong");
        check(!input->dispatchDue(202,sink) && input->dispatchDue(203,sink)==2 && input->held()==1,"Same-frame deferred ordering lost");
        check(input->dispatchDue(207,sink)==2 && !input->held(),"Short note was lost or collapsed at readiness");
        check(log->events[0].kind==Kind::NoteOn && log->events[1].kind==Kind::Controller && log->frames[0]==203 && log->frames[1]==203 && log->frames[2]==205 && log->frames[3]==207 && log->events[0].originalFrame==103 && log->events[3].originalFrame==107,"Deferred replay changed raw positions or intervals");
        check(input->append({Kind::NoteOn,110,2,567,1}) && input->append({Kind::NoteOff,112,2}),"Live input could not join the deferred phrase");
        check(input->dispatchDue(212,sink)==2 && !input->catchUp(ticket,212,false) && input->catchUp(ticket,212,true) && !input->delayFrames(),"Idle/pedal catch-up contract wrong");
        check(input->append({Kind::NoteOn,213,3,442,1}) && input->dispatchDue(213,sink)==1 && !input->catchUp(ticket,214,true),"Held note permitted time compression");
        check(!input->cancel({1,4}) && input->cancel(ticket) && !input->discard(),"Cancellation changed another generation or discarded held IDs");
        const auto before=log->count;check(input->releaseStarted(214,sink) && log->count==before+1 && log->events[before].id==3 && log->events[before].kind==Kind::NoteOff && input->discard(),"Cancellation did not release only started IDs");
    }
    check(!allocations.allocations && !allocations.deallocations,"Deferred input allocated/freed on processing owner");
    {
        input=std::make_unique<Input>();log=std::make_unique<Log>();check(input->begin(ticket,{9,2},0) && input->append({Kind::NoteOn,0,1,431,1}) && input->ready(ticket,0) && input->dispatchDue(0,sink)==1,"Overflow baseline failed");
        for(unsigned i=0;i<Input::capacity;++i)check(input->append({Kind::Controller,i+1,0,0,0,7,i%128}),"Valid backlog capacity rejected");
        check(!input->append({Kind::NoteOff,Input::capacity+1,1}) && input->error()==Input::Error::Overflow && input->held()==1 && !input->dispatchDue(2000,sink),"Overflow silently dropped a release or continued partial playback");
        check(input->releaseStarted(2000,sink) && !input->held() && log->count==2 && input->discard(),"Overflow recovery lost a started note");
    }
    {
        check(input->begin(ticket,{9,2},0),"Voice limit baseline failed");
        for(unsigned id=1;id<=Input::keyCapacity+1;++id)check(input->append({Kind::NoteOn,0,id,431,1}),"Voice-boundary event rejected before dispatch");
        check(input->ready(ticket,0) && input->dispatchDue(0,sink)==Input::keyCapacity && input->error()==Input::Error::VoiceLimit && input->held()==Input::keyCapacity,"Voice capacity did not fail before touching extra voice");
        check(input->releaseStarted(1,sink) && input->discard(),"Voice-limit cleanup left held IDs");
    }
    {
        log=std::make_unique<Log>();check(input->begin(ticket,{9,2},0) && input->ready(ticket,10),"Ring-wrap baseline failed");
        for(unsigned i=0;i<2000;++i){const auto frame=std::uint64_t(2)*i;check(input->append({Kind::NoteOn,frame,i+1,431,1}) && input->append({Kind::NoteOff,frame+1,i+1}) && input->dispatchDue(frame+11,sink)==2,"Deferred ring wrap changed timing or lost an event");}
        check(log->count==4000 && !input->queued() && !input->held() && input->discard(),"Ring wrap left pending ownership");
    }
    {
        check(input->begin(ticket,{9,2},10) && !input->append({Kind::NoteOn,9,1,431,1}) && input->error()==Input::Error::InvalidTiming && input->discard(),"Out-of-order input accepted");
        check(input->begin(ticket,{9,2},0) && !input->append({Kind::NoteOn,0,1,std::numeric_limits<double>::quiet_NaN(),1}) && input->error()==Input::Error::InvalidEvent && input->discard(),"Invalid frequency accepted");
        check(input->begin(ticket,{9,2},0) && input->append({Kind::NoteOn,UINT64_MAX,1,431,1}) && !input->ready(ticket,1) && input->error()==Input::Error::InvalidTiming && input->discard(),"Deferred frame overflow accepted");
        check(input->begin(ticket,{9,2},0) && input->append({Kind::NoteOn,0,1,431,1}) && input->ready(ticket,1),"Sink failure baseline failed");
        auto refuse=[](const Input::Event &,std::uint64_t)noexcept{return false;};check(!input->dispatchDue(1,refuse) && input->error()==Input::Error::SinkRejected && !input->held() && input->queued()==1 && input->discard(),"Sink refusal created phantom ownership");
    }
    {
        input=std::make_unique<Input>();log=std::make_unique<Log>();
        cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}}leave;
        check(input->begin(ticket,{9,2},0) && input->append({Kind::NoteOn,1,1,431,1}) && input->append({Kind::NoteOff,3,1}) && input->ready(ticket,10),"Repeated-wait baseline failed");
        check(!input->waitForPreparation({1,4},10,true) && !input->waitForPreparation(ticket,9,true) && !input->waitForPreparation(ticket,10,false) && input->phase()==Input::Phase::Playing && input->delayFrames()==10 && input->nextFrame()==11,"Rejected wait changed an epoch");
        check(input->dispatchDue(11,sink)==1 && !input->waitForPreparation(ticket,12,true),"Held note permitted another preparation wait");
        check(input->dispatchDue(13,sink)==1 && !input->waitForPreparation(ticket,13,true),"Empty input permitted an unneeded preparation wait");
        check(input->append({Kind::NoteOn,20,2,567,1}) && input->append({Kind::Controller,20,0,0,0,7,91}) && input->append({Kind::Pressure,21,2,0,.75}) && input->append({Kind::NoteOff,22,2}),"Next short phrase rejected");
        check(!input->waitForPreparation(ticket,25,false) && input->waitForPreparation(ticket,25,true) && !input->nextFrame() && !input->dispatchDue(49,sink),"Waiting phase leaked pending performance");
        check(!input->ready({1,4},50) && input->phase()==Input::Phase::Waiting && input->ready(ticket,50) && input->delayFrames()==35 && input->nextFrame()==55,"Second wait did not accumulate delay");
        check(input->dispatchDue(54,sink)==0 && input->dispatchDue(55,sink)==2 && input->dispatchDue(56,sink)==1 && input->dispatchDue(57,sink)==1 && !input->held(),"Second-wait short note lost duration or control order");
        check(log->frames[0]==11 && log->frames[1]==13 && log->frames[2]==55 && log->frames[3]==55 && log->frames[4]==56 && log->frames[5]==57 && log->events[2].originalFrame==20 && log->events[5].originalFrame==22,"Second wait changed raw timing or the first performance");
        check(input->append({Kind::NoteOn,65,3,442,1}) && input->waitForPreparation(ticket,70,true) && !input->ready(ticket,69) && input->error()==Input::Error::InvalidTiming && input->discard(),"Repeated preparation allowed its ready clock to move backwards");
        check(input->begin(ticket,{9,2},0) && input->ready(ticket,1) && input->append({Kind::NoteOn,UINT64_MAX-1,4,442,1}) && input->waitForPreparation(ticket,UINT64_MAX-2,true) && !input->ready(ticket,UINT64_MAX) && input->error()==Input::Error::InvalidTiming && input->discard(),"Accumulated wait overflow was accepted");
        check(input->begin(ticket,{9,2},0) && input->append({Kind::NoteOn,1,5,442,1}) && input->ready(ticket,0) && !input->waitForPreparation(ticket,2,true) && input->phase()==Input::Phase::Playing && input->dispatchDue(2,sink)==1,"Overdue work was deferred or lost");
        check(input->cancel(ticket) && input->releaseStarted(3,sink) && input->discard(),"Repeated-wait cleanup left keys");
    }
    {
        input=std::make_unique<Input>();log=std::make_unique<Log>();
        cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}}leave;
        check(input->begin(ticket,{9,2},0) && input->append({Kind::NoteOn,0,1,431,1}) && input->ready(ticket,0) && input->dispatchDue(0,sink)==1,"Scoped refusal baseline failed");
        for(unsigned i=1;i<=1020;++i)check(input->append({Kind::Controller,i,0,0,0,7,i%128}),"Scoped refusal wrap setup failed");
        check(input->dispatchDue(1020,sink)==1020,"Scoped refusal read head not advanced");
        const Input::Event queued[]={{Kind::NoteOn,2000,2,442,1},{Kind::Controller,2000,0,0,0,7,80},{Kind::NoteOn,2000,3,567,.5},{Kind::Pitch,2001,2,444},{Kind::Pressure,2002,2,0,.5},{Kind::Controller,2003,0,0,0,11,90},{Kind::NoteOff,2004,2},{Kind::NoteOn,2005,2,445,.5},{Kind::NoteOff,2006,3},{Kind::NoteOff,2007,2},{Kind::NoteOff,2008,1}};
        for(const auto &event:queued)check(input->append(event),"Scoped refusal backlog rejected");
        check(!input->rejectPendingNoteOn({1,4},2,2000) && !input->rejectPendingNoteOn(ticket,1,2000) && !input->rejectPendingNoteOn(ticket,2,1999) && input->queued()==11 && input->held()==1,"Invalid note refusal mutated the queue");
        check(input->rejectPendingNoteOn(ticket,2,2000) && input->queued()==7 && input->held()==1 && input->phase()==Input::Phase::Playing,"Refused note changed existing ownership");
        check(input->dispatchDue(2000,sink)==2 && input->held()==2 && input->dispatchDue(2008,sink)==5 && !input->held(),"Refused note lost another key, CC or a subsequent same-ID retrigger");
        check(log->count==1028 && log->events[1021].kind==Kind::Controller && log->events[1022].id==3 && log->frames[1023]==2003 && log->events[1024].kind==Kind::NoteOn && log->events[1024].id==2 && log->frames[1027]==2008,"Ring compaction changed unaffected event order or timing");
        check(input->cancel(ticket) && input->discard(),"Scoped refusal did not clean up");
    }
    check(!allocations.allocations && !allocations.deallocations,"Repeated preparation waits allocated on the processing owner");
    std::cout<<"PASS deferred Program input: original frames, short-note duration, same-frame CC, live continuation, scoped cancellation, overflow cleanup, 128-key bound, 4000-event ring wrap, stale tickets and hot new/delete=0\n";return 0;
}catch(const std::exception &error){std::cerr<<error.what()<<'\n';return 1;}}
