// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <iostream>
#include <thread>
#include <array>
#include <algorithm>
#include <cmath>
#include <semaphore>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static double render(IInstrument &source,unsigned count,probe::Allocations &trace){
    double peak=0;std::exception_ptr error;
    std::thread audio([&]{try{std::array<float,512> data{};for(unsigned at=0;at<count;at+=256){
        probe::enter(&trace);source.render(data.data(),256);probe::leave();
        if(at>=count-1024)for(auto value:data)peak=std::max(peak,std::abs(double(value)));
    }source.stopProcessing();}catch(...){probe::leave();error=std::current_exception();}});audio.join();if(error)std::rethrow_exception(error);return peak;
}
int main(int argc,char **argv){try{
    check(argc==5,"Application, INFO CLAP, program-rescan VST3 and reactivation CLAP required");
    {
        // Deliberately leave valid processor feedback undrained until the
        // stopped refresh. GUI scheduling must not select the normalization.
        auto source=makePlugin(std::filesystem::absolute(argv[3]),48000,0,{});
        source->setOfflineRender(true);probe::Allocations trace;
        const MidiProgramMessage initial{2,7},followup{2,3};
        check(source->sendMidiCC({2,7,51}) && source->sendMidiProgramBatch({&initial,1}),"Stopped-boundary seed rejected");
        (void)render(*source,2048,trace);
        check(source->refreshStoppedMetadata() && source->midiProgramCapabilities().counts[2]==4,
              "Stopped refresh discarded valid Program feedback before discovering the new list");
        check(source->sendMidiCC({11,7,60}) && source->sendMidiProgramBatch({&followup,1}),"Refreshed follow-up controls rejected");
        (void)render(*source,2048,trace);check(source->refreshStoppedMetadata(),"Follow-up stopped refresh failed");
        const double expected=.1*51/127.+.2*60/127.+.003;
        check(std::abs(render(*source,2048,trace)-expected)<4e-6 && !source->takeProcessingError(),
              "Stopped refresh used stale Program normalization after delayed feedback");
        check(!trace.allocations && !trace.deallocations,"Delayed-feedback render allocated or freed");
        std::cout<<"STOPPED_DELAYED_FEEDBACK listCount=4 independentAudio=1 hotNewDelete=0\n";
    }
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
        const bool clap=kind==0;const auto path=std::filesystem::absolute(argv[kind+2]),worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        const std::vector<PluginPresetControl> history=clap?std::vector<PluginPresetControl>{MidiCCMessage{2,7,127},MidiCCMessage{2,64,127},PluginPresetParameter{0,.4},MidiCCMessage{11,7,80}}:
            std::vector<PluginPresetControl>{MidiCCMessage{2,7,51},MidiProgramMessage{2,7},MidiCCMessage{11,7,60},MidiProgramMessage{2,3}};
        PluginPresetPreparationJob job(path,48000,0,{},history,17,worker,512,{},PluginPresetPreparationJob::UnavailablePolicy::Fail,PluginPresetPreparationJob::ReceiverMode::PreserveControls);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(25);std::optional<PreparedPluginPresetReceiver> receiver;
        for(;;){job.pump();const auto status=job.status();if(status.phase==PluginPresetPreparationJob::Phase::Failed)throw std::runtime_error(status.error);
            if(status.phase==PluginPresetPreparationJob::Phase::Ready){check(status.metadataRefreshes>=1,"Supported metadata notification bypassed the stopped refresh");receiver=job.takeReceiver(17);check(bool(receiver),"Refreshed receiver was not transferred");break;}
            check(std::chrono::steady_clock::now()<deadline,"Stopped metadata refresh timed out");std::this_thread::yield();}
        auto &source=*receiver->instrument;source.setOfflineRender(true);
        if(clap){const auto params=source.parameters();check(params.size()==1 && params[0].name=="Refreshed gain","INFO metadata was not rescanned on the retained CLAP instance");}
        else{check(source.midiProgramCapabilities().counts[2]==4,"VST3 program list stayed at obsolete eight-step mapping");
            const auto map=source.midiParameterMap();check(map && std::abs((*map)[11][7].value-60./127)<1e-12,"Stopped handoff retained mapped values from before the last history commands");}
        probe::Allocations trace;check(source.noteOnMidiChannel(1,431,1,2),"Refreshed source rejected an explicit-channel note");const auto peak=render(source,4096,trace);
        check(!source.refreshStoppedMetadata(),"Stopped refresh accepted a source with a held host note");
        source.noteOff(1);const auto releasedPeak=render(source,4096,trace);
        const double expected=clap?.008:(.1*51/127.+.2*60/127.+.003+.01*51/127.);
        if(std::abs(peak-expected)>=2e-5)std::cerr<<"STOPPED_VALUE kind="<<kind<<" isolated="<<isolated<<" peak="<<peak<<" expected="<<expected<<" released="<<releasedPeak<<'\n';
        check(std::abs(peak-expected)<2e-5,"Stopped refresh changed the independent CC/Program/gain audio formula");
        if(clap)check(std::abs(releasedPeak-.008)<2e-5,"Metadata refresh reloaded state and lost nonserialized sustain");
        check(!source.takeProcessingError() && !trace.allocations && !trace.deallocations,"Refreshed source failed or allocated in the tested host render path");
        std::cout<<"STOPPED_METADATA kind="<<kind<<" isolated="<<isolated<<" sameInstance=1 peak="<<peak<<" expected="<<expected<<" heldPeak="<<releasedPeak<<" hotNewDelete=0\n";
    }
    for(bool isolated:{false,true}){
        const auto path=std::filesystem::absolute(argv[4]);
        auto source=isolated?makeRemotePlugin(argv[1],path,48000,0):makePlugin(path,48000,0,{});
        if(isolated){
            allowDeferredIsolatedClapRestart(*source);
            source->setPlaybackPreparation(true);
        }else allowDeferredClapRestart(*source);
        probe::Allocations trace;
        const auto canContinue=[&]{
            return isolated?canRenderDeferredIsolatedClapRestart(*source):canRenderDeferredClapRestart(*source);
        };
        const auto awaitRestart=[&]{
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(4);
            do{
                source->mainThreadTick();
                if(source->takeRestartRequest())return true;
                render(*source,256,trace);
                if(source->takeRestartRequest())return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }while(std::chrono::steady_clock::now()<deadline);
            return false;
        };
        check(source->sendMidiCC({2,7,127}) && source->noteOnMidiChannel(90,431,1,2) &&
              source->setAutomationParameter(0,.4),"Deferred restart fixture setup failed");
        check(render(*source,2048,trace)>1e-5,"Deferred restart fixture was silent");
        check(awaitRestart() && canContinue() &&
              !source->processingSuspendedForRestart(),"Ordinary CLAP restart closed the enabled old activation");
        check(render(*source,2048,trace)>1e-5 && !source->takeProcessingError(),
              "Pending CLAP restart interrupted the held voice");
        check(source->sendMidiCC({2,1,104}),"Pending restart values-rescan trigger rejected");
        render(*source,256,trace);
        check(awaitRestart() && !canContinue(),
              "Opaque parameter values crossed the deferred-restart boundary");
        if(isolated)check(source->processingSuspendedForRestart() && !source->takeProcessingError(),
                          "Escalated metadata restart did not suspend the isolated bridge cleanly");
    }
    // Tail notifications must survive isolated feedback independently of the
    // coalesced parameter restart. No notes are needed to check the refresh barrier.
    for(bool isolated:{false,true}){
        const auto path=std::filesystem::absolute(argv[2]);auto source=isolated?makeRemotePlugin(argv[1],path,48000,0):makePlugin(path,48000,0,{});source->setOfflineRender(true);
        check(source->setAutomationParameter(0,.4),"Direct metadata trigger rejected");probe::Allocations trace;(void)render(*source,1024,trace);source->mainThreadTick();if(isolated)(void)source->parameters();
        check(!source->takeRestartRequest() && source->takeTailChange() && source->tailFrames()==128,"INFO incorrectly restarted DSP or tail feedback was lost across the worker boundary");
        check(source->refreshStoppedMetadata() && !source->takeRestartRequest() && !source->takeTailChange(),"Stopped refresh did not acknowledge stable metadata");
        std::cout<<"STOPPED_TAIL isolated="<<isolated<<" coalesced=1 acknowledged=1\n";
        bool failed=false;try{source->loadState({1,2,3});}catch(const std::exception &){failed=true;}
        bool refreshed=false;try{refreshed=source->refreshStoppedMetadata();}catch(const std::exception &){}
        check(failed && !refreshed,"Stopped refresh republished metadata after a failed native restore");
    }
    for(bool isolated:{false,true}){
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};const PluginPresetControl parameter=PluginPresetParameter{0,.4};
        PluginPresetPreparationJob job(std::filesystem::absolute(argv[4]),48000,0,{},std::span(&parameter,1),19,worker,512,{},PluginPresetPreparationJob::UnavailablePolicy::Fail,PluginPresetPreparationJob::ReceiverMode::PreserveControls);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(25);
        for(;;){job.pump();const auto status=job.status();if(status.phase==PluginPresetPreparationJob::Phase::Failed){check(!job.takeReceiver(19),"Reactivation request escaped the preservation guard");break;}
            check(status.phase!=PluginPresetPreparationJob::Phase::Ready && std::chrono::steady_clock::now()<deadline,"Required reactivation was silently treated as an in-place refresh");std::this_thread::yield();}
        std::cout<<"STOPPED_REACTIVATION isolated="<<isolated<<" rejected=1 historyRetained=1\n";
    }
    // Presentation rescans run while a held voice and then a pedal tail keep
    // sounding. Only the GUI snapshot is queried; no full parameter/control query
    // is allowed to mask an unrefreshed isolated display cache.
    for(bool isolated:{false,true})for(unsigned notification:{101u,102u,103u}){
        const auto path=std::filesystem::absolute(argv[2]);auto source=isolated?makeRemotePlugin(argv[1],path,48000,0):makePlugin(path,48000,0,{});source->setOfflineRender(true);
        const auto latency=source->latencyFrames();probe::Allocations trace;std::binary_semaphore work(0),done(0);
        unsigned count=0,action=0,cc=notification;std::uint64_t frame=0,releaseFrame=UINT64_MAX;double error=0;std::exception_ptr failed;
        std::thread audio([&]{for(;;){work.acquire();if(!count){source->stopProcessing();done.release();return;}
            try{std::array<float,512> samples{};
                probe::enter(&trace);
                if(action==1)check(source->sendMidiCC({2,7,127}) && source->sendMidiCC({2,64,127}) && source->noteOnMidiChannel(701,431,.7,2),"Presentation voice setup rejected");
                if(action==2)check(source->sendMidiCC({2,1,cc}),"Presentation trigger rejected");
                if(action==3)source->noteOff(701);
                if(action==4){check(source->sendMidiCC({2,64,0}),"Presentation pedal release rejected");releaseFrame=frame;}
                for(unsigned at=0;at<count;at+=256){source->render(samples.data(),256);
                    for(unsigned i=0;i<256;++i){double expected=0;const auto absolute=frame+i;
                        if(absolute>=latency){const auto age=absolute-latency;double envelope=1;
                            if(age>=releaseFrame)envelope=age-releaseFrame<64?double(64-(age-releaseFrame))/64:0;
                            expected=.014*std::sin(double(age)*2*3.14159265358979323846*431/48000)*envelope;}
                        error=std::max(error,std::max(std::abs(double(samples[2*i])-expected),std::abs(double(samples[2*i+1])-expected)));}
                    frame+=256;
                }
                probe::leave();check(!source->takeProcessingError(),"Presentation rescan broke plugin processing");
            }catch(...){probe::leave();failed=std::current_exception();}done.release();
        }});
        struct Join {std::thread &audio;std::binary_semaphore &work,&done;unsigned &count;~Join(){count=0;work.release();done.acquire();audio.join();}} join{audio,work,done,count};
        auto advance=[&](unsigned frames,unsigned command){count=frames;action=command;work.release();done.acquire();if(failed)std::rethrow_exception(failed);};
        advance(4096,1);(void)source->takeStateDirty();advance(512,2);
        auto acknowledge=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);for(;;){source->mainThreadTick();advance(256,0);if(source->takeStateDirty())break;check(std::chrono::steady_clock::now()<deadline,"Presentation callback acknowledgement timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
        acknowledge();check(!source->takeRestartRequest() && !source->takeTailChange(),"Presentation-only notification requested graph or tail rebuild");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;){const auto parameters=source->parameterSnapshot();check(parameters.size()==1 && source->supportsParameterAutomation(0),"Presentation changed parameter identity/capability");
            if(notification==102){check(parameters[0].name=="Gain" && !parameters[0].hidden,"TEXT changed name or visibility");break;}
            if(parameters[0].name=="Presented gain" && parameters[0].hidden)break;
            check(std::chrono::steady_clock::now()<deadline,"Isolated presentation snapshot did not refresh during held audio");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        advance(4096,3); // Physical key release; the nonserialized damper still holds it.
        if(isolated && notification==101){
            // Fill the presentation ring without consuming snapshots. Latest
            // updates must survive backpressure and an explicit full-list epoch.
            for(unsigned i=0;i<130;++i){advance(256,2);acknowledge();}
            cc=106;advance(256,2);acknowledge();
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            for(;;){const auto display=source->parameterSnapshot();if(display[0].name=="Restored gain" && !display[0].hidden)break;check(std::chrono::steady_clock::now()<until,"Backpressure dropped latest parameter presentation");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            cc=101;advance(256,2);acknowledge(); // Queue older display, leave it unconsumed.
            cc=106;advance(256,2);acknowledge();
        }
        advance(2048,4);check(error<4e-6 && !trace.allocations && !trace.deallocations,"Presentation update reset DSP, lost held state or allocated on audio");
        if(isolated && notification==101){
            const auto full=source->parameters();check(full[0].name=="Restored gain" && !full[0].hidden,"Full-list presentation refresh failed");
            const auto snapshot=source->parameterSnapshot();check(snapshot[0].name=="Restored gain" && !snapshot[0].hidden,"Old presentation epoch overwrote the current full list");
        }
        PluginEditEvent event;check(!source->popPluginEdit(event) && !source->takePluginEditOverflow(),"Presentation generated fake automation or overflow");
        check(!source->takeRestartRequest(),"Presentation later produced a graph restart");
        std::cout<<"LIVE_PRESENTATION isolated="<<isolated<<" notification="<<notification<<" maxError="<<error<<" frame="<<frame<<" heldAndPedal=1 snapshotLive=1 hotNewDelete=0\n";
    }
    // VALUES can mean a different opaque preset. A display flag must not mask
    // its existing input-history/restart barrier.
    for(bool isolated:{false,true})for(unsigned notification:{104u,105u}){
        const auto path=std::filesystem::absolute(argv[2]);auto source=isolated?makeRemotePlugin(argv[1],path,48000,0):makePlugin(path,48000,0,{});source->setOfflineRender(true);
        check(source->sendMidiCC({2,1,notification}),"Values notification trigger rejected");probe::Allocations trace;(void)render(*source,512,trace);
        source->mainThreadTick();(void)source->parameters();check(source->takeRestartRequest(),"VALUES/history change lost restart protection");
    }
    std::cout<<"PASS stopped same-instance metadata, updated normalization, nonserialized sustain, worker tail feedback and reactivation guard\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
