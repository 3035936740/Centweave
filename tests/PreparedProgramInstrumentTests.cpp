// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPreparation.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackNoteDispatch.h"
#include "engine/PluginProgramDispatch.h"
#include "plugins/PluginHost.h"
#include "plugins/PreparedProgramInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include "core/Paths.h"
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>
#include <utility>
using namespace cw;
static void check(bool b,const char *message){if(!b)throw std::runtime_error(message);}
struct Probe final:IInstrument {
    unsigned held=0,release=0,calls=0,transportCalls=0;bool restart=false,failProcessing=false;
    bool suspended=false,rejectRouting=false;
    std::optional<unsigned> suspendDuringRender;
    std::optional<unsigned> extendTailDuringRender, reportedTail;
    std::array<double,16> beats{},bpms{};std::array<float,512> audio{};int last=0;
    const float *input=nullptr;std::array<const float *,16> inputAt{};
    bool stablePorts=true,swapOutputs=false,swapInputs=false,ambiguousOutputs=false;
    std::array<const float *,3> physicalInputs{};
    bool takeProcessingError()override{return std::exchange(failProcessing,false);}
    const char *processingErrorReason()const override{return "Prepared receiver diagnostic test failure";}
    std::optional<std::uint32_t> tailFrames()const override{return 5;}
    bool takeAudioTailChange(std::optional<std::uint32_t> &tail)noexcept override{
        if(!reportedTail)return false;
        tail=std::exchange(reportedTail,std::nullopt);
        return true;
    }
    bool noteOn(std::uint64_t,double,double)override{++held;return true;}
    void noteOff(std::uint64_t)override{--held;release=5;}
    void releaseAllNotes(std::uint64_t)override{held=0;release=5;}
    void silence()override{held=release=0;}
    void render(float *out,int count)override{if(calls<inputAt.size())inputAt[calls]=input;++calls;last=count;
        if(suspendDuringRender)suspended=restart=true;
        if(extendTailDuringRender){
            reportedTail=std::exchange(extendTailDuringRender,std::nullopt);
            release=*reportedTail;
        }
        for(int f=0;f<count;++f){const float value=(held || release?1.f:0.f)+(input?input[2*f]:0.f);
        audio[2*f]=audio[2*f+1]=value;out[2*f]=out[2*f+1]=0;if(!held && release)--release;}}
    bool copyOutputBus(std::size_t b,float *out,int count)const override{
        if(b>=outputBusCount() || count!=last)return false;
        for(int i=0;i<count*2;++i)out[i]=stablePorts?(b?-1:1)*audio[i]:float(10+b)*audio[i];
        return true;
    }
    std::vector<PluginOutputBus> outputBusInfo()const override {
        if(stablePorts)return {{1,"Main",2,true,true},{2,"Aux",2,false,true}};
        return {{0,"Main",2,true,false},{1,swapOutputs?"Aux B":"Aux A",2,false,false},
                {2,ambiguousOutputs || swapOutputs?"Aux A":"Aux B",2,false,false}};
    }
    std::size_t outputBusCount()const override{return stablePorts?2:3;}
    std::size_t inputBusCount()const override{return stablePorts?1:3;}
    std::vector<PluginInputBus> inputBusInfo()const override {
        if(stablePorts)return {{7,"Input",2,true,true}};
        return {{0,"Main",2,true,false},{1,swapInputs?"Key B":"Key A",2,false,false},
                {2,swapInputs?"Key A":"Key B",2,false,false}};
    }
    bool setAudioInputBus(std::size_t b,const float *p)override{
        if(rejectRouting || b>=inputBusCount())return false;
        physicalInputs[b]=p;
        if(!b)input=p;
        return true;
    }
    std::size_t logicalVoices()const override{return held;}
    bool supportsLivePitch()const override{return true;}
    bool takeRestartRequest()override{const auto r=restart;restart=false;return r;}
    bool processingSuspendedForRestart()const noexcept override{return suspended;}
    unsigned restartRenderPrefix()const noexcept override{return suspendDuringRender.value_or(0);}
    void setTransport(double bpm,double beat,int,int,bool,bool,double,double)override{if(transportCalls<beats.size()){beats[transportCalls]=beat;bpms[transportCalls]=bpm;}++transportCalls;}
};
struct PedalProbe:IInstrument {
    unsigned keys=0,release=0,messages=0;bool damper=false,sostenuto=false,voice=false,reject=false,volumeSupported=true;
    double volume=1;
    MidiCCCapabilities midiCCCapabilities()const override{MidiCCCapabilities c;for(unsigned ch=0;ch<16;++ch){for(unsigned cc:{64u,66u,121u})c.enable(ch,cc);if(volumeSupported)c.enable(ch,7);}return c;}
    std::optional<std::uint32_t> tailFrames()const override{return 5;}
    bool sendMidiCCBatch(std::span<const MidiCCMessage> batch)override{
        if(reject)return false;
        for(auto m:batch){++messages;if(m.controller==7)volume=m.value/127.;
            if(m.controller==64)damper=m.value>=64;
            if(m.controller==66){if(m.value<64)sostenuto=false;else if(keys)sostenuto=true;}
            if(m.controller==121)damper=sostenuto=false;
            if(voice && !keys && !damper && !sostenuto && !release)release=5;
        }return true;
    }
    bool noteOn(std::uint64_t,double,double)override{++keys;voice=true;release=0;return true;}
    void noteOff(std::uint64_t)override{--keys;if(!keys && !damper && !sostenuto)release=5;}
    void releaseAllNotes(std::uint64_t)override{keys=0;if(!damper && !sostenuto)release=5;}
    void silence()override{keys=release=0;voice=damper=sostenuto=false;}
    void render(float *out,int count)override{for(int f=0;f<count;++f){out[2*f]=out[2*f+1]=voice?float(volume):0.f;if(release && !--release)voice=false;}}
    std::size_t logicalVoices()const override{return keys;}
};
struct AliasedPedalProbe final:PedalProbe {
    std::optional<MidiParameterMap> midiParameterMap()const override{
        MidiParameterMap map{};for(unsigned c=0;c<16;++c){map[c][7]={c*3+1,0};map[c][64]={c*3+1,0};map[c][66]={c*3+2,0};}return map;
    }
    bool sendMidiCCBatch(std::span<const MidiCCMessage> messages)override{
        if(!PedalProbe::sendMidiCCBatch(messages))return false;
        for(auto m:messages)if(m.controller==7){damper=m.value>=64;if(voice && !keys && !damper && !sostenuto && !release)release=5;}
        return true;
    }
};
struct MappedResetProbe final:PedalProbe {
    std::optional<MidiParameterMap> midiParameterMap()const override{
        MidiParameterMap map{};for(unsigned c=0;c<16;++c){map[c][7]={c*4+1,0};map[c][64]={c*4+2,0};map[c][66]={c*4+3,0};map[c][121]={c*4+4,0};}return map;
    }
    bool sendMidiCCBatch(std::span<const MidiCCMessage> batch)override{
        for(const auto &message:batch)if(message.controller!=121){if(!PedalProbe::sendMidiCCBatch({&message,1}))return false;}else ++messages;
        return true;
    }
};
struct AutomationProbe:PedalProbe {
    bool automatable=true,rejectAutomation=false;unsigned automationCalls=0;
    std::vector<PluginParameter> parameters()override{return {{0,"Value",1,false},{9,"Preset",0,true}};}
    bool supportsParameterAutomation(std::uint32_t id)const override{return id==9 || (id==0 && automatable);}
    bool setAutomationParameter(std::uint32_t id,double value)override{if(rejectAutomation || !supportsParameterAutomation(id))return false;++automationCalls;volume=value;return true;}
};
struct AutomationPedalProbe final:AutomationProbe {
    std::optional<MidiParameterMap> midiParameterMap()const override{MidiParameterMap m{};for(unsigned c=0;c<16;++c){m[c][64]={0,0};m[c][66]={2,0};}return m;}
    bool setAutomationParameter(std::uint32_t id,double value)override{if(id || rejectAutomation)return false;++automationCalls;damper=value>=.5;if(voice && !keys && !damper && !sostenuto && !release)release=5;return true;}
};
__declspec(noinline) int receiverFailureReasonTest(){try{
    {
        auto probe=std::make_unique<Probe>();probe->failProcessing=true;
        std::vector<PreparedProgramInstrument::Receiver> receivers;receivers.push_back({1,{9,2},std::nullopt,UINT64_MAX,std::move(probe)});
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;cw::probe::Allocations counts;std::exception_ptr failure;
        std::thread audio([&]{try{
            cw::probe::enter(&counts);struct Leave {~Leave(){cw::probe::leave();}} leave;
            check(source.restoreMidiProgramReceiverState({9,2},{},1) && source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}),"Diagnostic receiver did not activate");
            std::array<float,32> out{};source.setEventProjectFrame(0);source.render(out.data(),16);
            check(source.takeProcessingError(),"Diagnostic receiver did not report processing failure");
            check(std::string_view(source.processingErrorReason())=="Prepared receiver diagnostic test failure","Prepared instrument hid its receiver failure reason");
            for(float value:out)check(value==0,"Failed receiver output was not silent");source.stopProcessing();
        }catch(...){failure=std::current_exception();source.stopProcessing();}});audio.join();if(failure)std::rethrow_exception(failure);
        check(std::string_view(source.processingErrorReason())=="Prepared receiver diagnostic test failure" && !counts.allocations && !counts.deallocations,"Latched receiver reason expired or allocated on processing owner");
        std::cout<<"PASS prepared receiver reason: native cause retained after error consumption, silent failure, audio new/delete=0\n";return 0;
    }

}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
static void retiredReceiverRestartTest(){
    for(bool interruptedTail:{false,true}){
        auto first=std::make_unique<Probe>();
        auto second=std::make_unique<Probe>();
        auto future=std::make_unique<Probe>();
        auto *retired=first.get();
        auto *current=second.get();
        auto *next=future.get();
        constexpr MidiControlAddress lane{9,2};
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,lane,std::nullopt,4,std::move(first)});
        receivers.push_back({2,lane,std::nullopt,UINT64_MAX,std::move(second)});
        receivers.push_back({3,lane,std::nullopt,UINT64_MAX,std::move(future)});
        auto host=std::make_unique<PreparedProgramInstrument>(std::move(receivers));
        check(host->startMidiNoteInProgramReceiver(1,1,440,1,{},lane) &&
              host->startMidiNoteInProgramReceiver(2,2,450,1,{},lane),
              "Could not activate old and current program receivers");
        std::array<float,16> out{},main{},aux{};
        host->setTransport(120,0,4,4,true,false,0,0);
        host->setEventProjectFrame(0);
        host->render(out.data(),4);
        host->noteOff(1);
        if(interruptedTail)retired->suspendDuringRender=2;
        host->setEventProjectFrame(4);
        host->render(out.data(),5);
        check(!host->takeProcessingError(),"Retiring receiver failed to render its tail");
        if(interruptedTail){
            check(host->restartRenderPrefix()==2 && host->processingSuspendedForRestart() &&
                  host->takeRestartRequest(),"A restart that truncated an audible tail was hidden");
        }else{
            check(retired->release==0 && host->restartRenderPrefix()==5 &&
                  host->copyOutputBus(0,main.data(),5) &&
                  std::all_of(main.begin(),main.begin()+10,[](float x){return x==2.f;}),
                  "Fixture did not finish the old receiver's audible release");
            retired->suspended=retired->restart=retired->rejectRouting=true;
            check(!host->processingSuspendedForRestart() && !host->takeRestartRequest(),
                  "Obsolete program receiver forced a whole-track restart");
            const auto retiredCalls=retired->calls;
            const auto retiredTransportCalls=retired->transportCalls;
            const auto activeTransportCalls=current->transportCalls;
            cw::probe::Allocations heap;
            {
                cw::probe::enter(&heap);
                struct Leave {~Leave(){cw::probe::leave();}} leave;
                host->setEventProjectFrame(9);
                host->render(out.data(),8);
            }
            check(!host->takeProcessingError(),
                  "Completed receiver's stale input layout failed active playback");
            check(retired->calls==retiredCalls && retired->transportCalls==retiredTransportCalls &&
                  current->transportCalls==activeTransportCalls+1 &&
                  !heap.allocations && !heap.deallocations && host->restartRenderPrefix()==8 &&
                  host->copyOutputBus(0,main.data(),8) && host->copyOutputBus(1,aux.data(),8) &&
                  std::all_of(main.begin(),main.end(),[](float x){return x==1.f;}) &&
                  std::all_of(aux.begin(),aux.end(),[](float x){return x==-1.f;}),
                  "Current program's stereo buses lost audio after an obsolete restart");
            next->suspended=next->restart=true;
            check(host->processingSuspendedForRestart() && host->takeRestartRequest(),
                  "Restart of a future program receiver was hidden");
        }
        host->stopProcessing();
    }
    {
        auto unused=std::make_unique<Probe>();
        auto active=std::make_unique<Probe>();
        auto *retired=unused.get();
        auto *current=active.get();
        retired->rejectRouting=true;
        constexpr MidiControlAddress lane{9,2};
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,lane,std::nullopt,0,std::move(unused)});
        receivers.push_back({2,lane,std::nullopt,UINT64_MAX,std::move(active)});
        auto host=std::make_unique<PreparedProgramInstrument>(std::move(receivers));
        check(host->startMidiNoteInProgramReceiver(2,2,450,1,{},lane),"Could not activate the current receiver");
        std::array<float,16> audio{},bus{};
        host->setEventProjectFrame(0);
        host->render(audio.data(),8);
        check(!host->takeProcessingError() && retired->calls==0 && host->copyOutputBus(0,bus.data(),8) &&
              std::all_of(bus.begin(),bus.end(),[](float x){return x==1.f;}),
              "Unused receiver was routed at its retirement boundary");
        current->rejectRouting=true;
        host->setEventProjectFrame(8);
        host->render(audio.data(),8);
        check(host->takeProcessingError(),"A rejected active receiver input was hidden");
        host->stopProcessing();
    }
    struct TailCase { unsigned valid; bool extends; bool complete; };
    for(const auto scenario:{TailCase{5,false,true},TailCase{4,false,false},TailCase{5,true,false}}){
        auto releasing=std::make_unique<Probe>();
        auto active=std::make_unique<Probe>();
        auto *old=releasing.get();
        auto *current=active.get();
        constexpr MidiControlAddress lane{9,2};
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,lane,std::nullopt,4,std::move(releasing)});
        receivers.push_back({2,lane,std::nullopt,UINT64_MAX,std::move(active)});
        auto host=std::make_unique<PreparedProgramInstrument>(std::move(receivers),48000,true);
        check(host->startMidiNoteInProgramReceiver(1,1,440,1,{},lane) &&
              host->startMidiNoteInProgramReceiver(2,2,450,1,{},lane),"Dynamic tail fixture did not activate");
        std::array<float,16> audio{},main{},aux{};
        host->setEventProjectFrame(0);
        host->render(audio.data(),4);
        host->noteOff(1);
        old->suspendDuringRender=scenario.valid;
        if(scenario.extends)old->extendTailDuringRender=7;
        cw::probe::Allocations counts;
        {
            cw::probe::enter(&counts);
            struct Leave {~Leave(){cw::probe::leave();}} leave;
            host->setEventProjectFrame(4);
            host->render(audio.data(),8);
        }
        const auto valid=scenario.complete?8u:scenario.valid;
        check(!host->takeProcessingError() && !counts.allocations && !counts.deallocations &&
              host->restartRenderPrefix()==valid &&
              host->processingSuspendedForRestart()!=scenario.complete && host->takeRestartRequest()!=scenario.complete,
              "Restart handling did not use the audible tail extent after processing");
        check(host->copyOutputBus(0,main.data(),8) && host->copyOutputBus(1,aux.data(),8),
              "Dynamic tail restart lost a routed bus");
        for(unsigned frame=0;frame<8;++frame){
            const float expected=frame<scenario.valid?2.f:frame<valid?1.f:0.f;
            check(main[2*frame]==expected && main[2*frame+1]==expected &&
                  aux[2*frame]==-expected && aux[2*frame+1]==-expected,
                  "Retiring receiver restart changed the main or auxiliary audio boundary");
        }
        if(scenario.complete){
            old->rejectRouting=true;
            host->setEventProjectFrame(12);
            host->render(audio.data(),8);
            check(current->calls==3 && old->calls==2 && host->copyOutputBus(0,main.data(),8) &&
                  std::all_of(main.begin(),main.end(),[](float value){return value==1.f;}),
                  "Surviving receiver did not advance after the old tail finished");
        }
        host->stopProcessing();
    }
    std::cout<<"PASS retired dynamic tail: exact final boundary retains surviving audio, truncation and extension still restart\n";
}

__declspec(noinline) int runPreparedTests(int argc,char **argv){try{
    retiredReceiverRestartTest();
    {
        auto first=std::make_unique<Probe>(),second=std::make_unique<Probe>();
        auto *physical=second.get();
        first->stablePorts=second->stablePorts=false;
        second->swapInputs=second->swapOutputs=true;
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,UINT64_MAX,std::move(first)});
        receivers.push_back({2,{9,2},std::nullopt,UINT64_MAX,std::move(second)});
        auto source=std::make_unique<PreparedProgramInstrument>(std::move(receivers));
        std::array<float,8> keyA{},keyB{},out{},auxA{},auxB{};
        check(source->startMidiNoteInProgramReceiver(2,1,440,1,{}, {9,2}),"Reordered receiver note failed");
        source->setEventProjectFrame(0);
        check(source->setAudioInputBus(1,keyA.data()) && source->setAudioInputBus(2,keyB.data()),"Logical sidechain input failed");
        source->render(out.data(),4);
        check(!source->takeProcessingError() && physical->physicalInputs[1]==keyB.data() && physical->physicalInputs[2]==keyA.data(),
              "Reordered VST3 sidechain received the wrong logical input");
        check(source->copyOutputBus(1,auxA.data(),4) && source->copyOutputBus(2,auxB.data(),4) &&
              std::all_of(auxA.begin(),auxA.end(),[](float x){return x==12;}) &&
              std::all_of(auxB.begin(),auxB.end(),[](float x){return x==11;}),
              "Reordered VST3 outputs crossed logical mixer buses");
        source->stopProcessing();
    }
    {
        auto first=std::make_unique<Probe>(),second=std::make_unique<Probe>();
        first->stablePorts=second->stablePorts=false;
        second->ambiguousOutputs=true;
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,UINT64_MAX,std::move(first)});
        receivers.push_back({2,{9,2},std::nullopt,UINT64_MAX,std::move(second)});
        bool rejected=false;
        try{auto incompatible=std::make_unique<PreparedProgramInstrument>(std::move(receivers));}
        catch(const std::runtime_error &e){
            rejected=std::string_view(e.what())=="Program receiver output identities differ";
        }
        check(rejected,"Ambiguous VST3 auxiliary ports were treated as compatible");
    }
    check(argc==4,"Application, voice CLAP and MIDI VST3 fixtures required");
    const double hz=440*std::exp2(32./1200);unsigned comparisons=0;
    for(bool isolated:{false,true}){
        auto seed=makePlugin(argv[2],48000,0,{});const MidiCCMessage cc{2,7,127};check(seed->sendMidiCC(cc),"Seed volume rejected");
        std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
        auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.loopRange=false;
        auto &c=d.channels[0];c.kind="clap";c.asset=pathToUtf8(argv[2]);c.preset=0;c.pluginState=capturePluginState(*seed);
        auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId="voice-history";
        for(unsigned i=0;i<3;++i){Note n;n.id="voice-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;
            n.start=Beat(i?100:0,24000);n.duration=Beat(i==2?924:i?100:200,24000);n.pitch.value=i==2?hz:440;
            n.midiOrder=i==2?4:i+1;n.midiOrderAt=n.start;n.midiCaptureId=p.midiCaptureId;p.notes.push_back(n);}
        MidiControlEvent program;program.id="next-preset";program.at=Beat(100,24000);program.orderAt=program.at;program.order=3;
        program.channelId=c.id;program.midiChannel=2;program.kind=MidiControlKind::ProgramChange;program.controller=127;p.midiControls.push_back(program);
        auto volume=program;volume.id="volume-after-program";volume.at=Beat(150,24000);volume.orderAt=volume.at;volume.order=5;
        volume.kind=MidiControlKind::Controller;volume.controller=7;volume.value=64;p.midiControls.push_back(volume);
        auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(1100,24000);clip.sourceOffset=Beat{};clip.repeat=false;clip.channelId.clear();
        const auto original=d;const auto plan=compilePlayback(d,48000);
        auto instrument=prepareForwardPluginProgramInstrument(plan,0,c,{},48000,isolated?std::filesystem::path(argv[1]):std::filesystem::path{},512,true);
        check(d==original && instrument->usesPreparedProgramReceivers(),"Prepared instrument changed source or lost explicit dispatch");
        check(!instrument->supportsMidiProgramChange(),"Single-pass adapter falsely advertised full chase");
        const auto latency=instrument->latencyFrames();check(latency==(isolated?544:32),"Prepared source latency incorrect");
        std::uint64_t newId=0;for(const auto &e:plan.events)if(e.on && !e.pitch && !e.expression && std::abs(e.hz-hz)<1e-8)newId=e.id;
        check(newId!=0,"New preset note missing");
        std::exception_ptr error;std::thread audio([&]{try{
            unsigned at=0,chunk=0;std::size_t midi=0,note=0;std::array<float,512> output{};
            const std::array<unsigned,5> sizes{1,7,63,128,251};
            while(at<2816){
                while(midi<plan.midiEvents.size() && plan.midiEvents[midi].frame==at)
                    check(dispatchMidiPlayback(*instrument,plan,plan.midiEvents[midi++]),"Prepared Program/context dispatch failed");
                while(note<plan.events.size() && plan.events[note].frame==at){const auto &e=plan.events[note++];
                    if(e.on)check(restorePlaybackNote(*instrument,e,e.frame,48000,0),"Bound note did not reach prepared source");else instrument->noteOff(e.id);
                }
                if(at==250)instrument->setPitch(newId,442);
                unsigned count=std::min(sizes[chunk++%sizes.size()],2816-at);
                for(const auto boundary:{midi<plan.midiEvents.size()?plan.midiEvents[midi].frame:UINT64_MAX,note<plan.events.size()?plan.events[note].frame:UINT64_MAX,std::uint64_t(at<250?250:2816)})
                    if(boundary>at)count=unsigned(std::min<std::uint64_t>(count,boundary-at));
                instrument->setEventProjectFrame(at);instrument->setTransport(120,at/24000.,4,4,true,false,0,0);instrument->setTempoIncrement(0);
                instrument->render(output.data(),int(count));check(!instrument->takeProcessingError(),"Prepared instrument processing failed");
                for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double expected=0;
                    if(t>=0 && t<264){const double envelope=t<200?1:(264-t)/64.;expected+=.02*envelope*std::sin(2*std::numbers::pi*440*t/48000.);}
                    if(t>=100 && t<264){const double envelope=t<200?1:(264-t)/64.;expected+=.02*envelope*std::sin(2*std::numbers::pi*440*(t-100)/48000.);}
                    if(t>=100 && t<1088){const int n=t-100;const double integral=hz*std::min(n,150)+442.*std::max(n-150,0);const double envelope=t<1024?1:(1088-t)/64.;expected+=.06*envelope*std::sin(2*std::numbers::pi*integral/48000.);}
                    if(t>=150)expected*=64./127;
                    check(std::abs(output[2*f]-expected)<2e-6 && output[2*f]==output[2*f+1],"Compiled adapter changed original preset, same-frame old note, CC, pitch phase, release or latency");++comparisons;
                }at+=count;
            }
            check(!instrument->logicalVoices() && !instrument->isNoteHeld(newId),"Bound voice did not release");
            instrument->silence();instrument->stopProcessing();
            for(const auto &e:plan.events)if(e.on){check(!restorePlaybackNote(*instrument,e,e.frame,48000,1),"Consumed source silently reused after Stop");break;}
        }catch(...){error=std::current_exception();instrument->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    }
    unsigned orderedFrames=0;
    for(bool isolated:{false,true}){
        auto seed=makePlugin(argv[2],48000,0,{});const MidiCCMessage volume{2,7,127};check(seed->sendMidiCC(volume),"Ordered SDK seed failed");
        std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
        auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.loopRange=false;
        auto &c=d.channels[0];c.kind="clap";c.asset=pathToUtf8(argv[2]);c.preset=0;c.pluginState=capturePluginState(*seed);
        auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId="attack-capture";
        for(unsigned i=0;i<3;++i){Note n;n.id="ordered-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;n.pitch.value=i==2?hz:440;
            n.start=Beat(100,24000);n.duration=Beat(300,24000);n.midiOrder=2*i+1;n.midiOrderAt=n.start;n.midiCaptureId=p.midiCaptureId;p.notes.push_back(n);}
        MidiControlEvent cc;cc.id="attack-cc";cc.at=Beat(100,24000);cc.orderAt=cc.at;cc.order=2;cc.channelId=c.id;cc.midiChannel=2;cc.controller=7;cc.value=64;
        auto program=cc;program.id="attack-program";program.order=4;program.kind=MidiControlKind::ProgramChange;program.controller=127;program.value=0;p.midiControls={cc,program};
        auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(500,24000);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
        const auto plan=compilePlayback(d,48000);auto source=prepareForwardPluginProgramInstrument(plan,0,c,{},48000,isolated?std::filesystem::path(argv[1]):std::filesystem::path{},512,true);
        const auto latency=source->latencyFrames();std::exception_ptr error;
        std::thread audio([&]{try{
            std::array<IInstrument *,1> sources{source.get()};std::size_t cursor=0;unsigned at=0;std::array<float,512> out{};
            while(at<1100){
                check(dispatchPreparedProgramFrame(sources,plan,at,48000,cursor),"Unified SDK capture dispatch failed");
                unsigned count=std::min(127u,1100-at);if(cursor<plan.pluginDispatch.size())count=unsigned(std::min<std::uint64_t>(count,plan.pluginDispatch[cursor].frame-at));
                check(count>0,"Unified dispatch did not consume current frame");source->setEventProjectFrame(at);source->render(out.data(),int(count));check(!source->takeProcessingError(),"Unified SDK capture processing failed");
                for(unsigned f=0;f<count;++f){const int n=int(at+f)-int(latency)-100;double expected=0;
                    if(n>=0 && n<364){const double envelope=n<300?1:(364-n)/64.,gain=64./127,phase=2*std::numbers::pi*(1-gain);
                        expected=envelope*gain*(.02*std::sin(2*std::numbers::pi*440*n/48000.)+.02*std::sin(2*std::numbers::pi*440*n/48000.+phase)+.06*std::sin(2*std::numbers::pi*hz*n/48000.+phase));}
                    check(std::abs(out[2*f]-expected)<2e-6 && out[2*f]==out[2*f+1],"Same-frame CC changed attack-time source phase or Program order");++orderedFrames;
                }at+=count;
            }source->silence();source->stopProcessing();
        }catch(...){error=std::current_exception();source->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    }
    unsigned pedalFrames=0;
    for(unsigned mode=0;mode<5;++mode)for(bool isolated:{false,true}){
        auto seed=makePlugin(argv[2],48000,0,{});const MidiCCMessage cc{2,7,127};check(seed->sendMidiCC(cc),"Pedal SDK seed failed");
        std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
        auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.loopRange=false;
        auto &c=d.channels[0];c.kind="clap";c.asset=pathToUtf8(argv[2]);c.preset=0;c.pluginState=capturePluginState(*seed);
        auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
        for(unsigned i=0;i<2;++i){Note n;n.id="pedal-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;n.pitch.value=i?hz:440;
            n.start=Beat(i?100:0,24000);n.duration=Beat((mode?400:200)-(i?100:0),24000);p.notes.push_back(n);}
        if(mode==4){auto future=p.notes.back();future.id="after-all-notes-off";future.start=Beat(300,24000);future.duration=Beat(150,24000);p.notes.push_back(future);}
        const unsigned frames[5][5]{{100,150,160,400,500},{100,150,160,200,500},{100,200,0,0,0},{100,150,160,200,0},{100,200,0,0,0}};
        const unsigned controllers[5][5]{{127,64,66,64,66},{127,64,66,123,121},{127,123,0,0,0},{127,64,66,121,0},{127,123,0,0,0}};
        const unsigned eventCounts[]{5,5,2,4,2};
        for(unsigned i=0;i<eventCounts[mode];++i){MidiControlEvent e;e.id="pedal-event-"+std::to_string(i);e.channelId=c.id;e.midiChannel=2;
            e.at=Beat(frames[mode][i],24000);e.kind=i?MidiControlKind::Controller:MidiControlKind::ProgramChange;
            e.controller=controllers[mode][i];e.value=i && (e.controller==64 || e.controller==66) && i<3?127:0;p.midiControls.push_back(e);}
        auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(600,24000);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
        const auto plan=compilePlayback(d,48000);auto source=prepareForwardPluginProgramInstrument(plan,0,c,{},48000,isolated?std::filesystem::path(argv[1]):std::filesystem::path{},512,true);
        const auto latency=source->latencyFrames();std::exception_ptr error;
        std::thread audio([&]{try{
            unsigned at=0;std::size_t midi=0,note=0;std::array<float,512> out{};
            while(at<1408){
                while(midi<plan.midiEvents.size() && plan.midiEvents[midi].frame==at)check(dispatchMidiPlayback(*source,plan,plan.midiEvents[midi++]),"Real SDK pedal dispatch failed");
                while(note<plan.events.size() && plan.events[note].frame==at){const auto &e=plan.events[note++];if(e.on)check(restorePlaybackNote(*source,e,e.frame,48000,0),"Real SDK pedal note failed");else source->noteOff(e.id);}
                unsigned count=std::min(113u,1408-at);
                for(const auto boundary:{midi<plan.midiEvents.size()?plan.midiEvents[midi].frame:UINT64_MAX,note<plan.events.size()?plan.events[note].frame:UINT64_MAX})
                    if(boundary>at)count=unsigned(std::min<std::uint64_t>(count,boundary-at));
                source->setEventProjectFrame(at);source->render(out.data(),int(count));check(!source->takeProcessingError(),"Real SDK pedal processing failed");
                for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double expected=0;
                    const int releaseAt=mode==2 || mode==4?200:mode==3?400:500,end=releaseAt+64;
                    if(t>=0 && t<end){const double envelope=t<releaseAt?1:(end-t)/64.;expected+=.02*envelope*std::sin(2*std::numbers::pi*440*t/48000.);
                        if(t>=100)expected+=.06*envelope*std::sin(2*std::numbers::pi*hz*(t-100)/48000.);}
                    if(mode==4 && t>=300 && t<514){const double envelope=t<450?1:(514-t)/64.;expected+=.06*envelope*std::sin(2*std::numbers::pi*hz*(t-300)/48000.);}
                    check(std::abs(out[2*f]-expected)<2e-6 && out[2*f]==out[2*f+1],"Real SDK old/new pedal retention, independent release or tail phase mismatch");++pedalFrames;
                }at+=count;
            }source->silence();source->stopProcessing();
        }catch(...){error=std::current_exception();source->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    }
    unsigned vstFrames=0;
    for(bool isolated:{false,true}){
        auto seed=makePlugin(argv[3],48000,0,{});const MidiCCMessage cc{2,7,127};check(seed->sendMidiCC(cc),"VST3 seed volume rejected");
        std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
        auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.loopRange=false;
        auto &c=d.channels[0];c.kind="vst3";c.asset=pathToUtf8(argv[3]);c.preset=0;c.pluginState=capturePluginState(*seed);
        auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
        for(unsigned i=0;i<2;++i){Note n;n.id="vst-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;n.pitch.value=440;
            n.start=Beat(i?100:0,24000);n.duration=Beat(i?924:200,24000);p.notes.push_back(n);}
        MidiControlEvent program;program.id="vst-preset";program.at=Beat(100,24000);program.channelId=c.id;program.midiChannel=2;program.kind=MidiControlKind::ProgramChange;program.controller=7;p.midiControls.push_back(program);
        auto volume=program;volume.id="vst-volume";volume.at=Beat(150,24000);volume.kind=MidiControlKind::Controller;volume.controller=7;volume.value=64;p.midiControls.push_back(volume);
        auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(1100,24000);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
        const auto plan=compilePlayback(d,48000);
        auto source=prepareForwardPluginProgramInstrument(plan,0,c,{},48000,isolated?std::filesystem::path(argv[1]):std::filesystem::path{},512,true);
        check(source->inputBusCount()==2,"Prepared VST3 input buses missing");
        const auto latency=source->latencyFrames();check(latency==(isolated?576:64),"Prepared VST3 latency incorrect");
        std::exception_ptr error;std::thread audio([&]{try{
            unsigned at=0;std::size_t midi=0,note=0;std::array<float,512> out{},main{},side{};main.fill(.02f);side.fill(.03f);
            while(at<900){
                while(midi<plan.midiEvents.size() && plan.midiEvents[midi].frame==at)check(dispatchMidiPlayback(*source,plan,plan.midiEvents[midi++]),"VST3 Program dispatch failed");
                while(note<plan.events.size() && plan.events[note].frame==at){const auto &e=plan.events[note++];if(e.on)check(restorePlaybackNote(*source,e,e.frame,48000,0),"VST3 bound note failed");else source->noteOff(e.id);}
                unsigned count=std::min(127u,900-at);
                for(const auto boundary:{midi<plan.midiEvents.size()?plan.midiEvents[midi].frame:UINT64_MAX,note<plan.events.size()?plan.events[note].frame:UINT64_MAX})
                    if(boundary>at)count=unsigned(std::min<std::uint64_t>(count,boundary-at));
                source->setEventProjectFrame(at);source->setTransport(120,at/24000.,4,4,true,false,0,0);
                check(source->setAudioInputBus(0,main.data()) && source->setAudioInputBus(1,side.data()),"VST3 prepared input rejected");
                source->render(out.data(),int(count));check(!source->takeProcessingError(),"VST3 prepared source processing failed");
                for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double expected=0;
                    const double volume=t<150?1:64./127;
                    if(t>=0 && t<264)expected+=(t<200?.11:.1)*volume+.04;
                    if(t>=100)expected+=.11*volume+.043;
                    check(std::abs(out[2*f]-expected)<5e-7 && out[2*f]==out[2*f+1],"VST3 old voice, input buses, preset identity, PDC or tail mismatch");++vstFrames;
                }at+=count;
            }source->silence();source->stopProcessing();
        }catch(...){error=std::current_exception();source->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    }
    {
        auto a=std::make_unique<Probe>(),b=std::make_unique<Probe>(),c=std::make_unique<Probe>();
        auto *raw=a.get(),*unused=b.get(),*upcoming=c.get();
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,3,std::move(a)});receivers.push_back({2,{9,2},7,5,std::move(b)});
        receivers.push_back({3,{9,2},12,UINT64_MAX,std::move(c)});
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;
        cw::probe::Allocations counts;
        {cw::probe::enter(&counts);struct Leave {~Leave(){cw::probe::leave();}} leave;
            check(source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}),"Probe source note failed");
            check(!source.startMidiNoteInProgramReceiver(2,2,440,1,{1,440,0},{9,2}),"Unprepared seek history was silently restarted");
            source.setEventProjectFrame(0);source.setTransport(120,0,4,4,true,false,0,0);source.setTempoIncrement(.01);
            std::array<float,16> out{},main{},aux{},input{};
            check(source.inputBusCount()==1 && source.setAudioInputBus(0,input.data()) && !source.setAudioInputBus(1,input.data()),"Prepared input bus validation failed");
            source.render(out.data(),8);
            check(!source.takeProcessingError() && source.copyOutputBus(0,main.data(),8) && source.copyOutputBus(1,aux.data(),8),"Segmented program output failed");
            for(unsigned i=0;i<out.size();++i)check(out[i]==0 && main[i]==1 && aux[i]==-1,"Segmented multi-bus output changed");
            check(raw->calls==3 && !unused->calls,"Retiring unused preset started its DSP");
            check(raw->inputAt[0]==input.data() && raw->inputAt[1]==input.data()+6 && raw->inputAt[2]==input.data()+10,"Input pointer did not advance across retirement boundaries");
            check(raw->transportCalls==3 && std::abs(raw->beats[1]-(120*3+.5*.01*9)/(60*48000))<1e-15 && std::abs(raw->bpms[2]-120.05)<1e-12,"Retirement split repeated old transport position");
            source.releaseAllNotes(0);check(source.isNoteHeld(1),"Bounded release stopped later ID");source.releaseAllNotes(1);check(!source.isNoteHeld(1),"Bounded release lost bound voice");
            source.setEventProjectFrame(8);source.render(out.data(),8);check(!source.takeProcessingError(),"Retired release-tail render failed");
            check(raw->input==nullptr,"Input pointer survived its render lifetime");
            check(source.copyOutputBus(0,main.data(),8),"Retired main output unavailable");
            for(unsigned i=0;i<out.size();++i)check(out[i]==0 && main[i]==(i<10?1.f:0.f),"Retired tail was cut or extended");
            upcoming->restart=true;check(source.takeRestartRequest(),"Upcoming receiver metadata request lost");source.setEventProjectFrame(16);source.render(out.data(),8);
            check(source.takeProcessingError() && !source.takeProcessingError() && !source.copyOutputBus(1,aux.data(),8),"Invalidated source published stale bus data");
            for(float f:out)check(f==0,"Invalidated source leaked audio");
            source.silence();source.stopProcessing();
        }
        check(!counts.allocations && !counts.deallocations,"Prepared instrument allocated or freed on audio path");
        std::cout<<"PREPARED_PROGRAM_INSTRUMENT hotNewDelete=0\n";
    }
    {
        std::vector<PreparedProgramInstrument::Receiver> receivers;std::array<PedalProbe *,4> raw{};
        for(unsigned i=0;i<4;++i){auto p=std::make_unique<PedalProbe>();raw[i]=p.get();
            const MidiControlAddress address{i==2?10u:9u,i==3?11u:2u};
            receivers.push_back({i+1,address,i==1?std::optional<unsigned>(7):std::nullopt,i<2?i?20u:4u:UINT64_MAX,std::move(p)});
        }
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;check(!source.tailFrames(),"Unknown initial pedal state was guessed finite");
        cw::probe::Allocations counts;
        {cw::probe::enter(&counts);struct Leave {~Leave(){cw::probe::leave();}} leave;
            for(unsigned i:{0u,2u,3u})check(source.restoreMidiProgramReceiverState({i==2?10u:9u,i==3?11u:2u},{},i+1),"Pedal context activation failed");
            check(source.controlChange({9,2},64,0) && source.controlChange({9,2},66,0) && source.controlChange({9,2},7,64),"Initial pedal state/volume failed");
            for(unsigned i:{0u,2u,3u})check(source.startMidiNoteInProgramReceiver(i+1,i+1,440,1,{}, {i==2?10u:9u,i==3?11u:2u}),"Pedal note start failed");
            check(source.controlChange({9,2},64,127) && source.controlChange({9,2},66,127),"Initial pedals failed");
            std::array<float,256> out{};source.setEventProjectFrame(0);source.render(out.data(),4);
            check(source.selectMidiProgramReceiver({9,2},2,7) && source.startMidiNoteInProgramReceiver(2,2,440,1,{}, {9,2}),"Next pedal preset failed");
            check(source.controlChange({9,2},64,127) && source.controlChange({9,2},66,127) && source.controlChange({9,2},7,32),"CC did not reach old/new receivers");
            check(raw[0]->volume==32./127 && raw[1]->volume==32./127 && raw[2]->volume==1 && raw[3]->volume==1,"CC escaped original Clip/channel scope");
            source.noteOff(1);source.noteOff(2);source.setEventProjectFrame(4);source.render(out.data(),100);
            for(unsigned i=0;i<200;++i)check(std::abs(out[i]-(2+64./127))<3e-7,"Pedal-held retired receiver was truncated");
            check(source.controlChange({9,2},64,0),"Damper release failed");source.setEventProjectFrame(104);source.render(out.data(),8);
            for(unsigned i=0;i<16;++i)check(std::abs(out[i]-(2+64./127))<3e-7,"Damper release incorrectly released sostenuto voice");
            check(source.controlChange({9,2},66,0),"Sostenuto release failed");source.setEventProjectFrame(112);source.render(out.data(),8);
            for(unsigned i=0;i<16;++i)check(std::abs(out[i]-(i<10?2+64./127:2))<3e-7,"Pedal release tail boundary changed");
            const auto calls=raw[0]->messages;
            check(!source.controlChange({9,2},7,10) && !source.controlChange({9,16},7,10) && !source.controlChange({10,2},7,128) && !source.supportsMidiController(120) && raw[0]->messages==calls,"Invalid/finished CC target mutated receiver");
            source.endMidiControls({10,2});check(source.logicalVoices()==1 && raw[3]->keys==1,"Ending one Clip released another source channel");
            check(!source.controlChange({10,2},7,32) && !source.restoreMidiProgramReceiverState({10,2},{},3),"Ended Clip accepted new controls or reopened its receiver");
            source.silence();source.stopProcessing();check(!source.takeProcessingError(),"Valid pedal fanout reported processing failure");
        }
        check(!counts.allocations && !counts.deallocations,"CC fanout/pedal retention allocated on audio path");
    }
    {
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,0,std::make_unique<AliasedPedalProbe>()});
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;
        check(source.restoreMidiProgramReceiverState({9,2},{},1) && source.controlChange({9,2},64,0) && source.controlChange({9,2},66,0),"Aliased pedal initialization failed");
        check(source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}) && source.controlChange({9,2},7,127),"Aliased pedal activation failed");source.noteOff(1);
        std::array<float,200> out{};source.setEventProjectFrame(0);source.render(out.data(),100);
        for(float f:out)check(f==1,"Controller alias changed native pedal without retaining its receiver");
        check(source.controlChange({9,2},7,32),"Aliased pedal release failed");source.setEventProjectFrame(100);source.render(out.data(),8);
        for(unsigned i=0;i<16;++i)check(std::abs(out[i]-(i<10?32./127:0))<1e-7,"Aliased pedal release tail incorrect");
        check(!source.takeProcessingError(),"Valid aliased pedal stream failed");source.silence();source.stopProcessing();
    }
    {
        auto a=std::make_unique<PedalProbe>(),b=std::make_unique<PedalProbe>();auto *target=a.get(),*other=b.get();
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,0,std::move(a)});receivers.push_back({2,{10,2},std::nullopt,UINT64_MAX,std::move(b)});
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;cw::probe::Allocations counts;
        {cw::probe::enter(&counts);struct Leave {~Leave(){cw::probe::leave();}} leave;
            check(source.restoreMidiProgramReceiverState({9,2},{},1) && source.restoreMidiProgramReceiverState({10,2},{},2),"Channel-mode scope initialization failed");
            check(source.controlChange({9,2},64,0) && source.controlChange({9,2},66,0),"Channel-mode initial gates failed");
            check(source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}) && source.startMidiNoteInProgramReceiver(2,2,431,1,{}, {10,2}),"Channel-mode notes failed");
            check(source.controlChange({9,2},64,127),"Channel-mode pedal setup failed");const auto sent=target->messages;
            check(!source.controlChange({9,2},123,1) && source.logicalVoices()==2 && target->messages==sent,"Malformed All Notes Off changed gates");
            check(source.supportsMidiController(123) && source.controlChange({9,2},123,0) && source.logicalVoices()==1 && target->messages==sent && !target->keys && other->keys==1,"All Notes Off duplicated raw CC or crossed Clip scope");
            source.noteOff(1);check(!target->keys,"Scheduled Note Off after All Notes Off reached native ID twice");
            std::array<float,200> out{};source.setEventProjectFrame(0);source.render(out.data(),100);for(float f:out)check(f==2,"All Notes Off ignored sustain or stopped another Clip");
            check(!source.controlChange({9,2},121,1) && source.controlChange({9,2},121,0),"Reset All Controllers validation failed");
            source.setEventProjectFrame(100);source.render(out.data(),8);
            for(unsigned i=0;i<16;++i)check(out[i]==(i<10?2.f:1.f),"Reset All Controllers lost release tail or other scope");
            check(other->keys==1 && other->volume==1 && !source.takeProcessingError(),"Controller reset changed another source or failed");source.silence();source.stopProcessing();
        }
        check(!counts.allocations && !counts.deallocations,"Channel-mode routing allocated on audio path");
    }
    {
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,0,std::make_unique<MappedResetProbe>()});
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;
        check(source.restoreMidiProgramReceiverState({9,2},{},1) && source.controlChange({9,2},64,127) && source.controlChange({9,2},66,0) && source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}),"Mapped reset setup failed");
        source.noteOff(1);check(source.controlChange({9,2},121,0),"Mapped reset delivery failed");
        std::array<float,200> out{};source.setEventProjectFrame(0);source.render(out.data(),100);
        for(float f:out)check(f==1,"Mapped CC121 was falsely treated as native pedal reset");
        check(source.controlChange({9,2},64,0) && source.controlChange({9,2},66,0),"Explicit release after mapped reset failed");
        source.setEventProjectFrame(100);source.render(out.data(),8);for(unsigned i=0;i<16;++i)check(out[i]==(i<10?1.f:0.f),"Mapped reset recovery release tail failed");
        check(!source.takeProcessingError(),"Mapped reset stream failed");source.silence();source.stopProcessing();
    }
    {
        auto a=std::make_unique<AutomationProbe>(),b=std::make_unique<AutomationProbe>();auto *old=a.get(),*next=b.get();
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,0,std::move(a)});receivers.push_back({2,{9,2},7,UINT64_MAX,std::move(b)});auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;
        cw::probe::Allocations counts;
        {cw::probe::enter(&counts);struct Leave {~Leave(){cw::probe::leave();}} leave;
            check(source.supportsParameterAutomation(0) && !source.supportsParameterAutomation(9) && source.setAutomationParameter(0,.25) && !old->automationCalls && !next->automationCalls,"Inactive epoch was mutated or selector accepted");
            check(source.restoreMidiProgramReceiverState({9,2},{},1) && old->volume==.25 && source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}),"Initial epoch did not inherit current automation");
            check(source.setAutomationParameter(0,.75) && old->volume==.75 && !next->automationCalls,"Inactive epoch received premature automation");
            check(source.selectMidiProgramReceiver({9,2},2,7) && next->volume==.75 && source.startMidiNoteInProgramReceiver(2,2,440,1,{}, {9,2}),"New epoch missed held automation before note start");
            std::array<float,16> out{};source.setEventProjectFrame(0);source.render(out.data(),8);
            check(source.setAutomationParameter(0,.5) && old->volume==.5 && next->volume==.5 && old->keys==1 && next->keys==1,"Automation reset old voice or missed its receiver");
            const auto calls=old->automationCalls;check(!source.setAutomationParameter(9,0) && !source.setAutomationParameter(0,2) && old->automationCalls==calls,"Invalid automation changed receiver");
            next->rejectAutomation=true;check(!source.setAutomationParameter(0,.25) && source.takeProcessingError(),"Partial automation rejection was not latched");
            source.setEventProjectFrame(8);source.render(out.data(),8);for(float f:out)check(f==0,"Partially delivered automation reached audio");source.silence();source.stopProcessing();
        }check(!counts.allocations && !counts.deallocations,"Prepared automation allocated on audio path");
    }
    {
        auto a=std::make_unique<AutomationProbe>(),b=std::make_unique<AutomationProbe>();b->automatable=false;auto *raw=a.get();
        std::vector<PreparedProgramInstrument::Receiver> receivers;receivers.push_back({1,{9,2},std::nullopt,0,std::move(a)});receivers.push_back({2,{9,2},7,UINT64_MAX,std::move(b)});
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;check(!source.supportsParameterAutomation(0) && !source.setAutomationParameter(0,.5) && !raw->automationCalls,"Epoch capability intersection ignored unsupported parameter");
    }
    {
        std::vector<PreparedProgramInstrument::Receiver> receivers;receivers.push_back({1,{9,2},std::nullopt,0,std::make_unique<AutomationPedalProbe>()});auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;
        check(source.restoreMidiProgramReceiverState({9,2},{},1) && source.controlChange({9,2},64,0) && source.controlChange({9,2},66,0) && source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}) && source.setAutomationParameter(0,.5),"Automated pedal setup failed");source.noteOff(1);
        std::array<float,200> out{};source.setEventProjectFrame(0);source.render(out.data(),100);for(float f:out)check(f==1,"Fractional pedal automation was guessed released");
        check(source.setAutomationParameter(0,0),"Automated pedal endpoint release failed");source.setEventProjectFrame(100);source.render(out.data(),8);for(unsigned i=0;i<16;++i)check(out[i]==(i<10?1.f:0.f),"Automated pedal endpoint lost release tail");source.silence();source.stopProcessing();
    }
    for(bool unsupported:{false,true}){
        auto a=std::make_unique<PedalProbe>(),b=std::make_unique<PedalProbe>();auto *first=a.get(),*second=b.get();
        if(unsupported)b->volumeSupported=false;else b->reject=true;
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        receivers.push_back({1,{9,2},std::nullopt,UINT64_MAX,std::move(a)});receivers.push_back({2,{9,2},7,UINT64_MAX,std::move(b)});
        auto owned=std::make_unique<PreparedProgramInstrument>(std::move(receivers));auto &source=*owned;check(source.restoreMidiProgramReceiverState({9,2},{},1) && source.selectMidiProgramReceiver({9,2},2,7),"Failure test context failed");
        check(!source.controlChange({9,2},7,32) && !second->messages,"Rejected fanout accepted or changed rejecting receiver");
        if(unsupported)check(!first->messages && !source.takeProcessingError(),"Capability preflight partly delivered a rejected CC");
        else{
            check(first->messages==1 && source.takeProcessingError(),"Partial SDK delivery was not reported");
            std::array<float,16> out;out.fill(1);source.setEventProjectFrame(0);source.render(out.data(),8);
            for(float f:out)check(f==0,"Partially delivered CC transaction reached audio output");
            check(!source.startMidiNoteInProgramReceiver(1,1,440,1,{}, {9,2}),"Diverged CC group resumed");
        }
        source.silence();source.stopProcessing();
    }
    std::cout<<"PASS compiled prepared IInstrument: native/isolated CLAP "<<comparisons<<", ordered CLAP "<<orderedFrames<<", pedal CLAP "<<pedalFrames<<" and VST3 "<<vstFrames<<" stereo frames; source-bound same-frame notes, attack CC ordering, old phase, CC fanout, pedals, scoped context end, independent glide, Note Off, release tails, input buses, latency and terminal Stop\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}

int main(int argc,char **argv){if(argc==5 && std::string_view(argv[4])=="failure-reason")return receiverFailureReasonTest();return runPreparedTests(argc,argv);}
