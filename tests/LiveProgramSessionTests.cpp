// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginInputContinuation.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
int main(int argc,char **argv){try{
    check(argc==2,"CLAP fixture required");const auto path=std::filesystem::absolute(argv[1]);
    {
        LivePluginProgramInput idle({path,{},48000,0,{},512,0,true},makePlugin(path,48000,0,{}));
        PluginInputContinuation initial;
        initial.deviceSession=123;
        idle.prime(initial,0);
        check(idle.canAuditionOnOrigin(),"Unused MIDI input prevented a roll audition");
        std::array<float,512> pcm{};
        for(unsigned pass=0;pass<5;++pass){
            idle.process(48000);
            check(idle.render(pcm.data(),256),"Idle MIDI receiver stopped rendering");
            idle.stopProcessing();
            check(!idle.rewindUnused(1,{}) && !idle.rewindUnused(123,"changed"),"Reused another input session or preset");
            check(idle.rewindUnused(123,{}),"An unused MIDI receiver was lost on transport reset");
        }
        check(idle.noteOn(101,0,440,.8,0),"First key at the new transport origin was rejected");
        check(!idle.canAuditionOnOrigin(),"Roll audition bypassed an active MIDI performance");
        idle.process(0);
        check(idle.render(pcm.data(),256) && !idle.failed(),"Rewind retained the old MIDI clock");
        idle.stopProcessing();
        check(!idle.rewindUnused(123,{}),"A held key was recycled");
        check(idle.noteOff(101,256),"Rewind lost the held key route");
        idle.process(256);
        check(!idle.rewindUnused(123,{}),"A release tail was recycled");
        idle.cancel();
    }
    {
        LivePluginProgramInput full({path,{},48000,0,{},512,0,true},makePlugin(path,48000,0,{}));
        check(full.program(11,0,0) && full.noteOn(501,11,445,1,0),"Healthy pending release setup failed");
        check(full.program(2,127,0) && full.noteOn(500,2,431,1,0),"Full pending release setup failed");
        probe::Allocations trace;probe::enter(&trace);
        bool filled=true;for(unsigned i=1;i<DeferredProgramInput::capacity;++i)filled=full.expression(500,0,431,0)&&filled;
        const bool rejected=!full.noteOff(500,0),retained=full.owns(500);
        const bool healthy=full.noteOff(501,0) && !full.owns(501);
        const bool retry=!full.noteOff(500,0) && full.owns(500);probe::leave();
        check(filled && rejected && retained && retry,"Rejected Note Off discarded its pending receiver ownership");
        check(healthy && full.failed(),"Overflow blocked a healthy receiver's existing release or hid the failure");
        check(!trace.allocations && !trace.deallocations,"Rejected pending release allocated or reclaimed C++ objects");
        full.cancel();full.pump();full.process(0);full.pump();
        check(!full.owns(500) && !full.owns(501),"Cancelled overflow retained a stale route");
    }
    {
        LivePluginProgramInput pending({path,{},48000,0,{},512,0,true},makePlugin(path,48000,0,{}));
        std::uint64_t frame=0;
        std::array<float,512> output{};
        const auto advance=[&](unsigned blocks){
            while(blocks--){pending.process(frame);check(pending.render(output.data(),256),"Replacement fixture stopped rendering");frame+=256;}
            pending.stopProcessing();
        };
        const auto admit=[&]{
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
            do{pending.pump();advance(1);check(!pending.failed() && std::chrono::steady_clock::now()<deadline,"Replacement did not prepare");}
            while(pending.status().preparing);
        };
        check(pending.program(2,0,frame),"Initial Program rejected");
        admit();
        check(pending.status().active==1 && pending.program(2,7,frame),"Replacement Program rejected");
        // Deliberately withhold the control pump until after the old idle
        // receiver would have exhausted its 64-frame tail.
        advance(4);
        check(pending.status().active==1 && pending.status().preparing==1,"Pending replacement retired the last admitted receiver");
        admit();advance(4);pending.pump();
        check(pending.status().active==1 && !pending.status().preparing,"Admitted replacement failed to retire the idle predecessor");
        pending.cancel();pending.pump();
        std::cout<<"PASS previous idle receiver retained until replacement admission\n";
    }
    LivePluginProgramInput session({path,{},48000,0,{},512,0,true},makePlugin(path,48000,0,{}));
    std::uint64_t frame=0;probe::Allocations allocations;unsigned observedSamples=0;
    // Sequential, externally quiescent owner handoffs let the control owner
    // prepare the next preset while every processing slice stays off its thread.
    auto advance=[&](unsigned frames){std::exception_ptr failure;std::thread audio([&]{try{
        std::array<float,512> out{};while(frames){
            probe::enter(&allocations);struct Leave{~Leave(){probe::leave();}}leave;
            session.process(frame);auto count=std::min(64u,frames);if(auto next=session.nextFrame();next && *next>frame)count=unsigned(std::min<std::uint64_t>(count,*next-frame));
            check(session.render(out.data(),count),"Session render failed");for(unsigned i=0;i<count*2;++i){check(std::isfinite(out[i]),"Session nonfinite output");observedSamples+=std::abs(out[i])>1e-8;}
            frame+=count;frames-=count;
        }session.stopProcessing();
    }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);};
    check(session.controller(2,7,127,frame) && session.controller(11,7,91,frame),"Initial source CC journal failed");
    for(unsigned n=0;n<70;++n){
        const auto channel=n%2?11u:2u;check(session.program(channel,n%2?0:127,frame),"Repeated Program exhausted unreclaimed slots");
        check(session.selected(channel) && session.noteOn(n+1,channel,431+n,1,frame) && session.owns(n+1),"Selected source did not claim input ID");
        if(n==0)check(session.noteOn(999,2,442,.5,frame),"Held old epoch failed");
        check(session.noteOff(n+1,frame+10) && !session.owns(n+1),"Waiting short release did not retain its source identity");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        do{session.pump();check(!session.status().failed,"Session control failed");advance(64);check(std::chrono::steady_clock::now()<deadline,"Repeated Program did not prepare");}while(session.status().preparing);
        advance(256);session.pump();
        if(n==3){check(session.owns(999) && session.noteOff(999,frame),"Switching MIDI sources lost the old held-key route");advance(512);session.pump();}
    }
    session.cancel();advance(64);session.pump();
    check(!session.status().preparing && !session.status().active && observedSamples>100 && !session.failed(),"Cancelled session retained live routes or produced no sound");
    check(!allocations.allocations && !allocations.deallocations,"Session processing allocated or freed");
    std::cout<<"PASS live input session: 70 requests on two MIDI sources, cross-channel CC history, waiting short releases, old held-key ownership, finished-slot recycling, cancellation and hot new/delete=0\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
