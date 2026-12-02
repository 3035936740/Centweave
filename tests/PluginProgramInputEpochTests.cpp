// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramInputEpoch.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
using namespace cw;
using Epoch=PluginProgramInputEpoch;using Event=DeferredProgramInput::Event;using Kind=DeferredProgramInput::Kind;
static void check(bool value,const char *why){if(!value)throw std::runtime_error(why);}
int main(int argc,char **argv){try{
    check(argc==4,"Application, CLAP and VST3 required");
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
        const std::filesystem::path path=argv[kind+2],worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        auto create=[&](const std::string &state){auto p=isolated?makeRemotePlugin(worker,path,48000,0,state):makePlugin(path,48000,0,state);p->setOfflineRender(true);return p;};
        const unsigned program=kind?7:127;
        const std::array<PluginPresetControl,2> history{MidiCCMessage{2,7,91},MidiProgramMessage{2,program}};
        auto prepared=preparePluginProgramHistory(path,48000,0,{},history,worker);
        auto reference=create(prepared.state),oldReference=create({});
        std::vector<PluginProgramVoices::Receiver> sources;sources.push_back({11,create({})});
        auto bank=std::make_unique<PluginProgramVoices>(std::move(sources));
        Epoch epoch(*bank,{path,worker,48000,0,{},512,22,true},{{1,3},{9,2},program,0});
        check(epoch.append({Kind::Controller,0,0,0,0,7,63}) && epoch.append({Kind::NoteOn,0,2,567,1}) && epoch.append({Kind::NoteOff,10,2}),"Waiting CC/short note rejected");
        std::atomic<unsigned> blocks=0;std::atomic<bool> done=false,failed=false,activated=false;
        std::uint64_t readyFrame=0,onFrame=0,offFrame=0;unsigned events=0;cw::probe::Allocations allocations;
        std::exception_ptr audioFailure;
        std::jthread audio([&](std::stop_token stop){try{
            check(bank->activate(11) && bank->noteOn(11,1,431,1,{9,2}) && oldReference->noteOnWithMidi(1,431,1,{9,2}),"Old source setup failed");
            std::array<float,512> out{},old{},next{};std::uint64_t frame=0;bool referenceStarted=false;
            auto retire=[](std::uint64_t)noexcept{};
            auto init=[&](const Epoch::ReceiverView &view,std::uint64_t key)noexcept{readyFrame=frame;referenceStarted=true;activated=true;return view.instrument && key==22;};
            auto sink=[&](const Event &event,std::uint64_t at,const Epoch::ReceiverView &view,std::uint64_t key)noexcept{
                try{++events;if(event.kind==Kind::NoteOn){onFrame=at;return bank->noteOn(key,event.id,event.hz,event.value,{9,2}) && reference->noteOnWithMidi(event.id,event.hz,event.value,{9,2});}
                    if(event.kind==Kind::Controller){const MidiCCMessage cc{2,event.controller,event.midiValue};return view.instrument->sendMidiCCBatch({&cc,1}) && reference->sendMidiCCBatch({&cc,1});}
                    if(event.kind==Kind::NoteOff){offFrame=at;reference->noteOff(event.id);return bank->noteOff(event.id);}return false;
                }catch(...){return false;}
            };
            while(!stop.stop_requested()){
                {cw::probe::enter(&allocations);struct Leave{~Leave(){cw::probe::leave();}}leave;epoch.process(frame,retire,init,sink);}
                unsigned count=64;if(auto at=epoch.nextFrame();at && *at>frame)count=unsigned(std::min<std::uint64_t>(count,*at-frame));
                check(bank->render(out.data(),count),"Epoch bank failed");oldReference->render(old.data(),count);
                if(referenceStarted)reference->render(next.data(),count);else next.fill(0);
                for(unsigned i=0;i<count*2;++i)check(std::abs(out[i]-old[i]-next[i])<5e-7,"Epoch handoff changed old audio or prepared short-note output");
                frame+=count;++blocks;
                if(referenceStarted && frame>readyFrame+bank->latencyFrames()+512){
                    check(events==3 && onFrame==readyFrame && offFrame==readyFrame+10,"Preparation collapsed or shifted short-note duration");
                    check(!epoch.finish(frame-count-1,true) && !epoch.finish(frame,false) && epoch.finish(frame,true),"Epoch finish accepted past clock or pedal state");
                    epoch.cancel();epoch.process(frame,retire,init,sink);
                    check(!epoch.view() && bank->isNoteHeld(1) && !bank->isNoteHeld(2),"Cancellation touched another source or retained routing");
                    std::array<float,512> after{},expected{};check(bank->render(after.data(),64),"Cancelled bank failed");oldReference->render(expected.data(),64);
                    for(unsigned i=0;i<128;++i)check(std::abs(after[i]-expected[i])<5e-7,"Cancelled receiver leaked sound or interrupted old source");
                    done=true;break;
                }
                std::this_thread::yield();
            }
            bank->stopProcessing();oldReference->stopProcessing();reference->stopProcessing();
        }catch(...){audioFailure=std::current_exception();failed=true;}});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        while(blocks.load()<2 && !failed.load()){check(std::chrono::steady_clock::now()<deadline,"Old audio did not start");std::this_thread::yield();}
        check(epoch.start(history),"Epoch preparation failed to start");
        while(!done.load() && !failed.load()){epoch.pump();check(std::chrono::steady_clock::now()<deadline,"Epoch lifecycle timed out");std::this_thread::yield();}
        audio.request_stop();audio.join();if(audioFailure)std::rethrow_exception(audioFailure);epoch.pump();
        check(done && activated && !allocations.allocations && !allocations.deallocations,"Epoch processing allocated/freed or did not complete");
        check(epoch.status().playback==Epoch::Playback::Cancelled,"Cancelled epoch status missing");
        Epoch invalid(*bank,{path,worker,48000,0,{},512,33,true},{{2,3},{9,2},program,0});
        const PluginPresetControl wrong=MidiProgramMessage{3,program};check(!invalid.start({&wrong,1}) && invalid.status().preparation==Epoch::Preparation::Failed,"Cross-channel history was accepted");
        Epoch cancelled(*bank,{path,worker,48000,0,{},512,44,true},{{3,3},{9,2},program,0});cancelled.cancel();cancelled.pump();check(!cancelled.start(history) && cancelled.status().preparation==Epoch::Preparation::Cancelled,"Pre-cancelled epoch loaded a plugin");
        for(unsigned mode=0;mode<4;++mode){
            Epoch rejected(*bank,{path,worker,48000,0,{},512,50+mode,true},{{4+mode,3},{9,2},program,0});
            check(rejected.append({Kind::NoteOn,0,100+mode,567,1}) && rejected.start(history),"Failure epoch start failed");
            if(mode==0)rejected.cancel();
            while(rejected.status().preparation==Epoch::Preparation::Loading){rejected.pump();check(std::chrono::steady_clock::now()<deadline,"Failure epoch preparation timed out");std::this_thread::yield();}
            if(mode==1){rejected.cancel();rejected.pump();}
            std::exception_ptr failure;
            std::thread processing([&]{try{
                auto retire=[](std::uint64_t)noexcept{};
                auto initialize=[&](const Epoch::ReceiverView &,std::uint64_t)noexcept{return mode!=2;};
                auto refuse=[](const Event &,std::uint64_t,const Epoch::ReceiverView &,std::uint64_t)noexcept{return false;};
                {cw::probe::enter(&allocations);struct Leave{~Leave(){cw::probe::leave();}}leave;rejected.process(0,retire,initialize,refuse);}
                check(!rejected.view() && bank->isNoteHeld(1) && !bank->isNoteHeld(100+mode),"Failed epoch retained routing or disturbed old voice");
                std::array<float,128> actual{},expected{};check(bank->render(actual.data(),64),"Recovery bank failed");oldReference->render(expected.data(),64);
                for(unsigned i=0;i<128;++i)check(std::abs(actual[i]-expected[i])<5e-7,"Failed epoch leaked audio or stopped old voice");
                bank->stopProcessing();oldReference->stopProcessing();
            }catch(...){failure=std::current_exception();}});processing.join();if(failure)std::rethrow_exception(failure);rejected.pump();
            const auto state=rejected.status();check(state.playback==(mode<2?Epoch::Playback::Cancelled:Epoch::Playback::Failed),"Failure status was not published");
            if(mode==2)check(state.error==Epoch::Error::InitializationFailed,"Initialization error was overwritten");
            if(mode==3)check(state.error==Epoch::Error::InputFailed,"Sink refusal error missing");
        }
        check(!allocations.allocations && !allocations.deallocations,"Failed epoch allocated/freed on processing path");
        std::cout<<"EPOCH_CHAIN kind="<<kind<<" isolated="<<isolated<<" blocks="<<blocks<<" shortNoteFrames=10 oldSoundPreserved=1 cancellationScoped=1 hotNewDelete=0\n";
    }
    std::cout<<"PASS actual SDK preparation -> admission/ack -> deferred input -> render lifecycle\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
