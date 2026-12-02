// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
int main(int argc,char **argv){try{
    check(argc==4,"Application, CLAP and VST3 fixtures required");
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
        const auto path=std::filesystem::absolute(argv[kind+2]);const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto make=[&](const std::string &state){auto p=isolated?makeRemotePlugin(worker,path,48000,0,state):makePlugin(path,48000,0,state);p->setOfflineRender(true);return p;};
        auto source=make({});const auto origin=capturePluginState(*source);
        LivePluginProgramInput session({path,worker,48000,0,origin,512,0,true},std::move(source));session.prime(0);
        std::uint64_t frame=0;probe::Allocations allocations;std::vector<float> samples;samples.reserve(4000000);
        auto advance=[&](std::uint64_t frames){std::exception_ptr failure;std::thread audio([&]{try{
            std::array<float,128> out{};while(frames){unsigned count=unsigned(std::min<std::uint64_t>(frames,64));
                {probe::enter(&allocations);struct Leave{~Leave(){probe::leave();}}leave;
                 session.process(frame);if(auto next=session.nextFrame();next && *next>frame)count=unsigned(std::min<std::uint64_t>(count,*next-frame));
                 check(session.render(out.data(),count),"Catch-up audio render failed");}
                samples.insert(samples.end(),out.begin(),out.begin()+count*2);frame+=count;frames-=count;
            }session.stopProcessing();
        }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);};
        const unsigned program=kind?7:127;
        check(session.controller(2,7,127,frame) && session.program(2,program,frame),"Catch-up setup failed");
        if(!kind)check(session.controller(2,64,127,frame) && session.controller(2,66,127,frame),"Pedal setup failed");
        check(session.noteOn(100,2,431,1,frame),"Waiting note was rejected");
        advance(64);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        do{session.pump();advance(64);check(!session.status().failed,"Catch-up preparation failed");check(std::chrono::steady_clock::now()<deadline,"Catch-up preparation timeout");}while(session.status().preparing);
        const auto delay=session.status().preparationDelayFrames;check(delay>0 && session.status().delayFrames==delay,"Held phrase lost its preparation delay");
        advance(256);check(session.status().delayFrames==delay,"Held note was caught up early");
        const auto release=frame+10;check(session.noteOff(100,release),"Waiting release rejected");
        advance(delay+10);check(session.status().delayFrames==delay,"Queued release was overtaken");advance(1);
        if(!kind){
            check(session.status().delayFrames==delay,"Pedal-held phrase caught up early");
            check(session.controller(2,64,0,frame),"Damper release rejected");advance(delay+64);
            check(session.status().delayFrames==delay,"Sostenuto did not keep the phrase delayed");
            check(session.controller(2,66,0,frame),"Sostenuto release rejected");advance(delay);
            check(session.status().delayFrames==delay,"Delayed pedal-up was overtaken");advance(1);
        }
        check(session.status().delayFrames==0 && session.status().preparationDelayFrames==delay,"Idle phrase did not catch up or lost preparation diagnostics");
        advance(1024+session.latencyFrames());
        const std::array<PluginPresetControl,2> history{MidiCCMessage{2,7,127},MidiProgramMessage{2,program}};
        const auto prepared=preparePluginProgramHistory(path,48000,0,origin,history,worker);auto reference=make(prepared.state);
        // The shared baseline remains selected on the other MIDI sources. The
        // calibrated VST3 emits controller-dependent DC even without keys, so
        // include that independently prepared receiver rather than treating it
        // as silence. Real instruments may likewise have persistent output.
        auto baseline=make(origin);const MidiCCMessage volume{2,7,127};
        check(baseline->sendMidiCCBatch({&volume,1}),"Reference baseline CC rejected");
        const auto start=samples.size();check(session.noteOn(200,2,567,1,frame+3) && session.noteOff(200,frame+13),"Next phrase rejected");
        advance(512+session.latencyFrames());check(session.status().delayFrames==0 && !session.status().failed,"Next phrase restored stale delay");
        std::vector<float> expected(samples.size()-start);std::exception_ptr failure;
        std::thread oracle([&]{try{
            std::array<float,128> base{},warm{};for(unsigned count=0;count<1024+session.latencyFrames();count+=64){baseline->render(warm.data(),64);reference->render(warm.data(),64);}
            unsigned at=0;while(at<expected.size()/2){if(at==3)check(reference->noteOnWithMidi(200,567,1,{0,2}),"Reference note rejected");if(at==13)reference->noteOff(200);
                unsigned count=unsigned(std::min<std::size_t>(64,expected.size()/2-at));if(at<3)count=std::min(count,3-at);else if(at<13)count=std::min(count,13-at);
                reference->render(expected.data()+at*2,count);baseline->render(base.data(),count);for(unsigned i=0;i<count*2;++i)expected[at*2+i]+=base[i];at+=count;
            }reference->stopProcessing();baseline->stopProcessing();
        }catch(...){failure=std::current_exception();}});oracle.join();if(failure)std::rethrow_exception(failure);
        double maximum=0;for(unsigned i=0;i<expected.size();++i)maximum=std::max(maximum,double(std::abs(samples[start+i]-expected[i])));
        if(maximum>=4e-6)std::cerr<<"Catch-up oracle kind="<<kind<<" isolated="<<isolated<<" maxError="<<maximum<<'\n';
        check(maximum<4e-6,"Next phrase retained preparation delay or changed sound/duration");
        check(!allocations.allocations && !allocations.deallocations,"Catch-up allocated or freed on processing owner");
        if(!kind){
            // Reset All Controllers must update the host snapshot inherited by
            // a later Program, not just gates on the currently playing source.
            check(session.controller(2,64,127,frame) && session.controller(2,66,127,frame),"Reset pedal setup failed");advance(64);
            check(session.controller(2,121,0,frame) && session.program(2,program,frame) && session.noteOn(300,2,449,1,frame) && session.noteOff(300,frame+10),"Reset/Program phrase rejected");advance(64);
            const auto resetDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
            do{session.pump();advance(64);check(!session.status().failed,"Reset/Program preparation failed");check(std::chrono::steady_clock::now()<resetDeadline,"Reset/Program preparation timeout");}while(session.status().preparing);
            advance(session.status().preparationDelayFrames+1024);
            check(session.status().delayFrames==0,"Reset All Controllers left stale pedals on the next Program");
            check(!allocations.allocations && !allocations.deallocations,"Reset/Program catch-up allocated or freed");
        }
        session.cancel();advance(64);session.pump();
        std::cout<<"LIVE_PROGRAM_CATCH_UP kind="<<kind<<" isolated="<<isolated<<" preparation="<<delay<<" current=0 nextPhraseMaxError="<<maximum<<" hotNewDelete=0\n";
    }return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
