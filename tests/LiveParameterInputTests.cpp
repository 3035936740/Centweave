// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
int main(int argc,char **argv){try{
    check(argc==7,"Application, normal/reset CLAP, normal/opaque/pedal VST3 required");
    for(unsigned kind=0;kind<5;++kind)for(bool isolated:{false,true}){
        const bool clap=kind<2,pedal=kind==4;const unsigned id=clap?0:1002,program=clap?127:7;
        const auto path=std::filesystem::absolute(argv[kind+2]);const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto make=[&](const std::string &state){auto p=isolated?makeRemotePlugin(worker,path,48000,0,state):makePlugin(path,48000,0,state);p->setOfflineRender(true);return p;};
        auto editable=make({});const auto origin=capturePluginState(*editable);
        if(!clap)for(bool parameterLast:{false,true}){
            LivePluginProgramInput same({path,worker,48000,0,origin,512,0,true},make(origin));same.prime(0);auto reference=make(origin);probe::Allocations trace;
            probe::enter(&trace);const bool accepted=parameterLast ? same.controller(2,7,127,0) && same.parameter(id,.25,0) : same.parameter(id,.75,0) && same.controller(2,7,32,0);const bool note=same.noteOn(20,2,431,1,0);probe::leave();check(accepted && note,"Same-frame mixed controls rejected");
            const auto frames=same.latencyFrames()+256;std::vector<float> heard(frames*2),wanted(frames*2);std::exception_ptr failure;
            std::thread audio([&]{try{
                const MidiCCMessage cc{2,7,32};check(parameterLast?reference->setAutomationParameter(id,.25):reference->sendMidiCCBatch({&cc,1}),"Same-frame reference setup failed");check(reference->noteOnWithMidi(20,431,1,{0,2}),"Same-frame reference note failed");
                for(unsigned at=0;at<frames;){const auto count=std::min(64u,frames-at);{probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;same.process(at);check(same.render(heard.data()+at*2,count),"Same-frame source render failed");}reference->render(wanted.data()+at*2,count);at+=count;}
                same.stopProcessing();reference->stopProcessing();
            }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);
            double error=0;for(unsigned i=0;i<heard.size();++i)error=std::max(error,double(std::abs(heard[i]-wanted[i])));
            check(error<3e-6 && !trace.allocations && !trace.deallocations && !same.failed(),"Same-frame CC/parameter precedence or realtime safety changed");same.cancel();same.pump();
            std::cout<<"LIVE_PARAMETER_SAME_FRAME kind="<<kind<<" isolated="<<isolated<<" parameterLast="<<parameterLast<<" maxError="<<error<<" hotNewDelete=0\n";
        }
        LivePluginProgramInput session({path,worker,48000,0,origin,512,0,true},make(origin));session.prime(0);
        check(session.supportsParameter(id) && !session.supportsParameter(UINT32_MAX-1),"Initial parameter metadata was not cached accurately");
        std::uint64_t frame=0;std::vector<float> actual;actual.reserve(4000000);probe::Allocations allocations;
        auto input=[&](auto call){probe::enter(&allocations);const bool result=call();probe::leave();check(result,"Realtime input event was rejected");};
        auto advance=[&](std::uint64_t frames){std::exception_ptr failure;std::thread audio([&]{try{
            std::array<float,128> out{};while(frames){unsigned count=unsigned(std::min<std::uint64_t>(frames,64));
                {probe::enter(&allocations);struct Leave{~Leave(){probe::leave();}}leave;session.process(frame);if(auto next=session.nextFrame();next && *next>frame)count=unsigned(std::min<std::uint64_t>(count,*next-frame));check(session.render(out.data(),count),"Live parameter rendering failed");}
                actual.insert(actual.end(),out.begin(),out.begin()+count*2);frame+=count;frames-=count;
            }session.stopProcessing();
        }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);};
        std::uint64_t lastRequest=2;
        auto ready=[&](unsigned voices){const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);for(;;){session.pump();advance(64);const auto status=session.status();check(!status.failed,"Live parameter preparation failed");if(status.active>=voices && !status.preparing){check(status.readyRequestKey>lastRequest && status.readyFrame<frame,"Admission timestamp was missing or stale");lastRequest=status.readyRequestKey;return status.readyFrame;}check(std::chrono::steady_clock::now()<deadline,"Live parameter preparation timed out");}};
        check(!session.parameter(id,-.1,0) && !session.parameter(id,1.1,0) && !session.parameter(id,std::numeric_limits<double>::quiet_NaN(),0) && !session.parameter(UINT32_MAX-1,.5,0) && !session.failed(),"Invalid/unsupported parameter changed session state");
        input([&]{return session.controller(2,7,127,0) && session.controller(11,7,127,0) && session.noteOn(1,2,431,1,0);});advance(128);
        input([&]{return session.parameter(id,.5,128) && session.program(2,program,128) && session.noteOn(2,2,567,1,128) && session.noteOff(2,138) && session.parameter(id,.4,144) && session.noteOn(3,2,650,1,144) && session.noteOff(3,154);});advance(64);
        const auto first=ready(2);advance(512+session.latencyFrames());
        const auto secondRequest=frame;input([&]{return session.program(11,program,frame) && session.noteOn(4,11,761.25,1,frame) && session.noteOff(4,frame+10);});advance(64);
        const auto second=ready(3);advance(512+session.latencyFrames());
        check(first>=128 && second>=secondRequest && session.owns(1),"Preparing another channel lost old held ownership");
        const std::array<PluginPresetControl,4> firstHistory{MidiCCMessage{2,7,127},MidiCCMessage{11,7,127},PluginPresetParameter{id,.5},MidiProgramMessage{2,program}};
        auto secondHistory=std::vector<PluginPresetControl>(firstHistory.begin(),firstHistory.end());secondHistory.emplace_back(PluginPresetParameter{id,.4});secondHistory.emplace_back(MidiProgramMessage{11,program});
        auto old=make(origin);auto a=make(preparePluginProgramHistory(path,48000,0,origin,firstHistory,worker).state);auto b=make(preparePluginProgramHistory(path,48000,0,origin,secondHistory,worker).state);
        std::vector<float> expected(actual.size());std::exception_ptr failure;std::thread oracle([&]{try{
            std::array<float,128> sound{};
            for(std::uint64_t at=0;at<frame;){
                if(at==0){const std::array<MidiCCMessage,2> cc{MidiCCMessage{2,7,127},MidiCCMessage{11,7,127}};check(old->sendMidiCCBatch(cc) && old->noteOnWithMidi(1,431,1,{0,2}),"Reference old voice setup failed");}
                if(at==128)check(old->setAutomationParameter(id,.5),"Reference initial parameter failed");if(at==144)check(old->setAutomationParameter(id,.4),"Reference later parameter failed");
                if(at==first)check(a->noteOnWithMidi(2,567,1,{0,2}),"Reference first attack failed");if(at==first+10)a->noteOff(2);
                if(at==first+16)check(a->setAutomationParameter(id,.4) && a->noteOnWithMidi(3,650,1,{0,2}),"Reference delayed parameter/attack failed");if(at==first+26)a->noteOff(3);
                if(at==second)check(b->noteOnWithMidi(4,761.25,1,{0,11}),"Reference second program attack failed");if(at==second+10)b->noteOff(4);
                auto count=std::min<std::uint64_t>(64,frame-at);for(auto boundary:{std::uint64_t(128),std::uint64_t(144),first,first+10,first+16,first+26,second,second+10})if(boundary>at)count=std::min(count,boundary-at);
                old->render(expected.data()+at*2,int(count));
                if(at>=first){a->render(sound.data(),int(count));for(unsigned i=0;i<count*2;++i)expected[at*2+i]+=sound[i];}
                if(at>=second){b->render(sound.data(),int(count));for(unsigned i=0;i<count*2;++i)expected[at*2+i]+=sound[i];}at+=count;
            }old->stopProcessing();a->stopProcessing();b->stopProcessing();
        }catch(...){failure=std::current_exception();}});oracle.join();if(failure)std::rethrow_exception(failure);
        double maximum=0;unsigned firstMismatch=unsigned(actual.size());for(unsigned i=0;i<actual.size();++i){const auto error=double(std::abs(actual[i]-expected[i]));maximum=std::max(maximum,error);if(error>3e-6 && firstMismatch==actual.size())firstMismatch=i;}if(firstMismatch<actual.size())std::cerr<<"FIRST_MISMATCH frame="<<firstMismatch/2<<" actual="<<actual[firstMismatch]<<" expected="<<expected[firstMismatch]<<std::endl;
        if(maximum>3e-6)std::cerr<<"Parameter mismatch kind="<<kind<<" isolated="<<isolated<<" first="<<first<<" second="<<second<<" max="<<maximum<<'\n';
        check(maximum<3e-6,"Live parameter order, delayed attacks or subsequent Program history changed audio");
        if(pedal){
            input([&]{return session.parameter(id,.8,frame) && session.program(2,1,frame) && session.noteOn(5,2,800,1,frame) && session.noteOff(5,frame+10);});advance(64);ready(4);advance(256);
            const auto delay=session.status().delayFrames;check(delay>0,"Mapped parameter pedal gates were not inherited by the next Program");
            input([&]{return session.parameter(id,.2,frame);});advance(delay);check(session.status().delayFrames==delay,"Queued parameter pedal-up was overtaken");advance(1);check(session.status().delayFrames==0,"Mapped parameter pedal release did not allow idle catch-up");
        }
        input([&]{return session.program(2,0,frame);});advance(1);
        input([&]{return session.parameter(id,.3,frame);});ready(3);advance(512+session.latencyFrames());
        check(!session.failed() && session.owns(1),"Parameter update treated a sealed tail as a new input receiver");
        check(!allocations.allocations && !allocations.deallocations,"Live parameter submission/processing allocated or freed");check(capturePluginState(*editable)==origin,"Live parameters changed the editable preset");
        session.cancel();advance(64);session.pump();
        std::cout<<"LIVE_PARAMETER kind="<<kind<<" isolated="<<isolated<<" maxError="<<maximum<<" lateProgramHistory=1 waitingOrder=1 hotNewDelete=0 originalUnchanged=1 pedal="<<pedal<<'\n';
    }
    const auto path=std::filesystem::absolute(argv[2]);LivePluginProgramInput bounded({path,{},48000,0,{},512,0,true},makePlugin(path,48000,0,{}));probe::Allocations allocation;
    probe::enter(&allocation);unsigned accepted=0;for(;accepted<1024;++accepted)if(!bounded.parameter(0,.5,0))break;probe::leave();check(accepted==1023 && bounded.failed() && !allocation.allocations && !allocation.deallocations,"Parameter queue overflow was not bounded and explicit");bounded.pump();
    std::cout<<"PASS bounded live parameter input, 10 SDK audio comparisons, mapped pedal gates and mixed future histories\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
