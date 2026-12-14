// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginInputState.h"
#include "project/ProjectIO.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
static std::uint64_t now(){return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
int main(int argc,char **argv){try{
    check(argc==8,"Application, normal/reset CLAP, normal/reset/pedal/map-change VST3 required");
    for(unsigned kind=0;kind<5;++kind)for(bool isolated:{false,true}){
        const bool clap=kind<2,pedal=kind==4;const unsigned id=clap?0:1002,program=clap?127:7;
        const auto path=std::filesystem::absolute(argv[kind+2]),worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto make=[&](const std::string &state){auto source=isolated?makeRemotePlugin(worker,path,48000,0,state):makePlugin(path,48000,0,state);source->setOfflineRender(true);return source;};
        auto editable=make({});const auto origin=capturePluginState(*editable);
        const PluginInputContinuation snapshot{origin,{MidiCCMessage{2,7,127},MidiCCMessage{11,7,127},MidiCCMessage{3,7,127},PluginPresetParameter{id,.5},MidiProgramMessage{2,program},PluginPresetParameter{id,.4},MidiProgramMessage{11,program},MidiCCMessage{11,7,90}}};
        LivePluginProgramInput original({path,worker,48000,0,origin,512,0,true},make(origin));original.prime(0);
        check(original.controller(2,7,127,0) && original.controller(11,7,127,0) && original.controller(3,7,127,0) && original.parameter(id,.5,0) && original.program(2,program,0) && original.parameter(id,.4,0) && original.program(11,program,0) && original.controller(11,7,90,0),"Original mixed setup rejected");
        std::uint64_t frame=0;probe::Allocations trace;double maximum=0;LivePluginProgramInput *resumed=nullptr;
        auto advance=[&](unsigned count,bool compare){std::exception_ptr failure;std::thread audio([&]{try{
            std::array<float,128> a{},b{};while(count){auto n=std::min(64u,count);
                {probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;original.process(frame);if(resumed)resumed->process(frame);check(original.render(a.data(),n),"Original render failed");if(resumed)check(resumed->render(b.data(),n),"Resumed render failed");}
                if(compare)for(unsigned i=0;i<n*2;++i)maximum=std::max(maximum,double(std::abs(a[i]-b[i])));frame+=n;count-=n;
            }original.stopProcessing();if(resumed)resumed->stopProcessing();
        }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);};
        auto ready=[&](unsigned active){const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);for(;;){original.pump();if(resumed)resumed->pump();advance(64,false);const auto a=original.status();const auto b=resumed?resumed->status():a;check(!a.failed && !b.failed,"Input preparation failed");if(a.active>=active && b.active>=active && !a.preparing && !b.preparing)return;check(std::chrono::steady_clock::now()<deadline,"Input preparation timed out");}};
        advance(64,false);ready(3);advance(2048,false);
        // Actual process history crosses the archive boundary, rather than
        // priming the receiver with an in-memory copy of the expected input.
        auto takeDocument=demoDocument();auto &takeSource=takeDocument.channels[0];
        takeSource.kind=clap?"clap":"vst3";takeSource.asset=pathToUtf8(path);takeSource.preset=0;
        const auto capturedInput=original.captureContinuation();
        takeDocument.patterns[0].pluginInputStates.push_back(savePluginInputState(takeSource,capturedInput));
        const auto stateFile=path.parent_path()/("input-state-"+std::to_string(kind)+(isolated?"-isolated":"-native")+".cwv");
        saveProject(takeDocument,stateFile);const auto reopenedTake=loadProject(stateFile);
        check(reopenedTake==takeDocument,"Saved take changed plugin input source or ordered prefix");
        const auto reopened=loadPluginInputState(reopenedTake.channels[0],reopenedTake.patterns[0].pluginInputStates[0]);
        check(reopened.inputOrders.empty() && !reopened.deviceSession && !reopened.collapsedDevicePrefix,"Device receipts leaked into a saved composition");
        LivePluginProgramInput restored({path,worker,48000,0,origin,512,0,true},make(origin));
        auto wrongOrigin=snapshot;wrongOrigin.origin+="x";bool wrongOriginRejected=false;try{restored.prime(wrongOrigin,frame);}catch(const std::invalid_argument &){wrongOriginRejected=true;}check(wrongOriginRejected,"Mismatched continuation origin accepted");
        restored.prime(reopened,frame);resumed=&restored;
        check(restored.status().active==3 && !restored.status().preparing && restored.status().delayFrames==0,"Resumed selected groups were not ready before attachment");
        for(unsigned channel=0;channel<16;++channel)check(restored.selected(channel),"Restored source has no selected receiver");
        check(restored.captureContinuation().controls.size()==8 && restored.captureContinuation().origin==origin,"Restoration discarded or rebased its causal history");
        // Fill fresh SDK latency lines while idle; compare every sample from the first new note.
        advance(2048,false);
        for(auto channel:{2u,11u,3u}){const auto hz=channel==2?431.:channel==11?567.:761.25;check(original.noteOn(100+channel,channel,hz,1,frame) && restored.noteOn(100+channel,channel,hz,1,frame),"Resumed new phrase rejected");}
        advance(256,true);check(original.parameter(id,.2,frame) && restored.parameter(id,.2,frame),"Resumed parameter rejected");advance(256,true);
        check(original.program(2,program,frame) && restored.program(2,program,frame),"Subsequent Program rejected");ready(4);advance(2048,false);
        check(original.owns(102) && restored.owns(102),"Another Program stole an old held source key");
        check(original.noteOn(200,2,650,1,frame) && restored.noteOn(200,2,650,1,frame) && original.parameter(id,.7,frame) && restored.parameter(id,.7,frame),"New Program/parameter after resume failed");advance(1024,true);
        for(auto note:{102u,111u,103u,200u})check(original.noteOff(note,frame) && restored.noteOff(note,frame),"Resumed release rejected");
        check(original.parameter(id,.2,frame) && restored.parameter(id,.2,frame),"Resumed pedal release rejected");advance(1024,true);original.pump();restored.pump();
        if(maximum>=4e-6 || trace.allocations || trace.deallocations || original.failed() || restored.failed())std::cerr<<"RESUME_DETAIL kind="<<kind<<" isolated="<<isolated<<" error="<<maximum<<" alloc="<<trace.allocations<<" free="<<trace.deallocations<<" originalFailed="<<original.failed()<<" restoredFailed="<<restored.failed()<<std::endl;
        check(maximum<4e-6 && !trace.allocations && !trace.deallocations && !original.failed() && !restored.failed(),"Live resumption changed waveform, causal preparation or hot allocation");
        check(restored.captureContinuation().origin==origin && restored.captureContinuation().controls.size()==12,"Further edits failed to extend the original continuation");
        original.cancel();restored.cancel();original.pump();restored.pump();resumed=nullptr;
        if(pedal){
            auto down=snapshot;down.controls.emplace_back(PluginPresetParameter{id,.8});LivePluginProgramInput gated({path,worker,48000,0,origin,512,0,true},make(origin));gated.prime(down,0);
            std::uint64_t cursor=0;auto feed=[&](std::uint64_t count){std::thread audio([&]{std::array<float,128> out{};while(count){const auto n=unsigned(std::min<std::uint64_t>(64,count));gated.process(cursor);gated.render(out.data(),n);cursor+=n;count-=n;}gated.stopProcessing();});audio.join();};
            check(gated.program(2,program,0) && gated.noteOn(900,2,431,1,0) && gated.noteOff(900,10),"Restored inherited gate setup rejected");feed(64);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
            while(gated.status().preparing || gated.status().active<4){gated.pump();feed(64);check(!gated.failed() && std::chrono::steady_clock::now()<deadline,"Restored gate preparation failed");}
            const auto delay=gated.status().delayFrames;check(delay>0,"Restored parameter pedal gate was lost before subsequent Program");feed(delay+128);check(gated.status().delayFrames==delay,"Resumed held pedal caught up early");
            check(gated.parameter(id,.2,cursor),"Resumed mapped pedal-up rejected");feed(delay);check(gated.status().delayFrames==delay,"Resumed pedal-up was delivered early");feed(1);check(!gated.status().delayFrames,"Resumed mapped pedal-up failed to release catch-up");gated.cancel();gated.pump();
        }
        auto document=demoDocument();document.patterns[0].notes.clear();document.patterns[0].midiControls.clear();document.automation.clear();document.masterGain=1;document.mixer.assign(2,MixerStrip{});auto &channel=document.channels[0];channel.kind=clap?"clap":"vst3";channel.asset=pathToUtf8(path);channel.pluginState=origin;channel.mixer=0;
        AudioEngine engine,idle;engine.prepare(document,path.parent_path(),48000,true,worker);idle.prepare(document,path.parent_path(),48000,true,worker);engine.setAuditionOnly(true);idle.setAuditionOnly(true);
        check(!engine.primePluginInputHistory(0,snapshot.controls,true),"Exact history priming unexpectedly skipped valid controls");
        const auto primed=engine.capturePluginInputContinuation(0);check(primed.origin==origin && primed.controls.size()==snapshot.controls.size() && !primed.collapsedDevicePrefix,"Exact priming folded or rebased its history");
        check(engine.acceptedPluginInputHistory().size()==snapshot.controls.size(),"Exact priming lost the recording acceptance mask");
        std::array<double,128> keys{};keys[69]=431;engine.configureMidiInput(0,keys,MidiPerformance{},0);
        LivePluginProgramInput oracle({path,worker,48000,0,origin,512,0,true},make(origin));oracle.prime(snapshot,0);const auto stamp=now();std::uint64_t cursor=0;double engineError=0;
        auto feedEngine=[&](unsigned count,bool compare){std::exception_ptr failure;std::thread audio([&]{try{std::array<float,128> actual{},background{},sound{};
            while(count){const auto n=std::min(count,64u);const auto at=stamp+std::uint64_t(std::llround(cursor*1e9/48000.));
                {probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;engine.processInputAt(nullptr,0,actual.data(),n,at);}idle.processInputAt(nullptr,0,background.data(),n,at);oracle.process(cursor);oracle.render(sound.data(),n);
                if(compare)for(unsigned i=0;i<n*2;++i)engineError=std::max(engineError,std::abs(double(actual[i])-(background[i]+sound[i]*Note::velocityPlaybackGain)));cursor+=n;count-=n;
            }engine.stopProcessing();idle.stopProcessing();oracle.stopProcessing();}catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);};
        feedEngine(2048,false);for(auto source:{2u,11u,3u})check(engine.previewNote(300+source,0,source==2?431:source==11?567:761.25,1,true,source) && oracle.noteOn(300+source,source,source==2?431:source==11?567:761.25,1,cursor),"Engine continuation routing rejected a note");feedEngine(1024,true);
        const auto epoch=engine.pluginInputParameterEpoch(0);check(epoch,"Continued engine did not reopen parameter input");
        auto invalid=snapshot;invalid.controls.emplace_back(PluginPresetParameter{UINT32_MAX-1,.3});bool rejected=false;try{engine.primePluginInputContinuation(0,invalid);}catch(const std::exception &){rejected=true;}
        check(rejected && engine.pluginInputParameterEpoch(0)==epoch,"Failed candidate replaced the running input session");feedEngine(256,true);
        check(engine.previewPluginInputParameter(0,id,.6,epoch) && oracle.parameter(id,.6,cursor),"Engine continued GUI parameter input rejected");feedEngine(512,true);
        const auto captured=engine.capturePluginInputContinuation(0);check(captured.origin==origin && captured.controls.size()==9 && !captured.failed,"Engine snapshot lost original prefix or GUI parameter suffix");
        auto saved=document;engine.captureStates(saved);check(saved==document,"Continuation changed editable project state");check(engineError<4e-6 && !engine.takeMidiInputFailure() && !engine.takePluginProcessingError() && !trace.allocations && !trace.deallocations,"Engine resumption routing, transaction or realtime safety failed");
        check(capturePluginState(*editable)==origin,"Session resumption changed external editable source");engine.cancelMidiInput();oracle.cancel();oracle.pump();
        std::cout<<"INPUT_RESUME kind="<<kind<<" isolated="<<isolated<<" maxError="<<maximum<<" engineError="<<engineError<<" futureProgram=1 oldHeld=1 candidateFailurePreserved=1 rootHistory=1 hotNewDelete=0 pedal="<<pedal<<'\n';
    }
    for(bool isolated:{false,true}){
        const auto path=std::filesystem::absolute(argv[7]),worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto source=isolated?makeRemotePlugin(worker,path,48000,0,{}):makePlugin(path,48000,0,{});source->setOfflineRender(true);const auto origin=capturePluginState(*source);
        PluginInputContinuation snapshot{origin,{PluginPresetParameter{1002,.8},MidiProgramMessage{2,7},PluginPresetParameter{1002,.2}}};
        LivePluginProgramInput resumed({path,worker,48000,0,origin,512,0,true},std::move(source));resumed.prime(snapshot,0);
        std::uint64_t cursor=0;auto feed=[&](unsigned count){std::thread audio([&]{std::array<float,128> out{};while(count){const auto n=std::min(count,64u);resumed.process(cursor);resumed.render(out.data(),n);cursor+=n;count-=n;}resumed.stopProcessing();});audio.join();};
        check(resumed.program(2,7,0),"Map-boundary Program rejected");feed(64);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        while(resumed.status().preparing){resumed.pump();feed(64);check(!resumed.failed() && std::chrono::steady_clock::now()<deadline,"Map-boundary preparation failed");}
        feed(2048);resumed.pump();check(resumed.status().active==3 && !resumed.status().delayFrames,"Inherited pre-Program gate was reinterpreted using the new pedal mapping");
        check(resumed.parameter(1003,.2,cursor),"New-map pedal release rejected");feed(2048);resumed.pump();check(resumed.status().active==2,"Post-Program controls did not use the selected receiver mapping");
        resumed.cancel();resumed.pump();std::cout<<"INPUT_RESUME_PEDAL_MAP isolated="<<isolated<<" inheritedOldMap=1 subsequentNewMap=1 supersededScopeReleased=1\n";
    }
    std::cout<<"PASS ten live session/engine resumptions, future controls, pedal inheritance, mapping boundaries and transactional failure preservation\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
