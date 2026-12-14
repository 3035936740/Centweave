// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/PluginWorker.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "project/ProjectIO.h"
#include <array>
#include <algorithm>
#include <vector>
#include <cmath>
#include <iostream>
#include <thread>
#include <semaphore>
#include <chrono>
#include <string_view>
#include "../tools/RealtimeAllocationTrace.h"
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static void staleWorkerPacket(const char *host,const char *path){
    PluginWorkerAudioClient worker(host,path);
    worker.setParameter(2002,1);
    check(worker.takeRestartRequest() && !worker.midiMetadataValid(),"Worker CC metadata was not invalidated");
    auto packet=std::make_unique<worker::RenderRequest>();
    packet->frames=256;
    packet->eventCount=1;
    packet->events[0]={MidiCCMessage{2,7,127}.packed(),9,0,0,0,1};
    std::array<float,512> audio{};
    std::uint32_t voices=0;
    const auto render=[&]{
        check(worker.submit(*packet),"Worker could not submit the queued render");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;){
            const auto status=worker.wait(audio.data(),voices,5);
            if(status==PluginWorkerAudioClient::Result::Ready)return;
            check(status==PluginWorkerAudioClient::Result::Pending && std::chrono::steady_clock::now()<deadline,
                  "Queued worker packet became a processing failure");
        }
    };
    audio.fill(1.f);
    render();
    check(!voices && std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),
          "Pending worker restart processed stale MIDI");
    check(worker.refreshStoppedMetadata(),"Worker could not refresh metadata after a stale packet");
    render();
    for(unsigned block=0;block<4;++block){packet->eventCount=0;render();}
    check(std::all_of(audio.begin(),audio.end(),[](float value){return std::abs(value-.2f)<2e-7;}),
          "Worker did not perform MIDI on the refreshed assignment");
}
static void stoppedWorkerRefreshPublication(const char *host,const char *path){
    PluginWorkerAudioClient client(host,path);
    client.setParameter(2002,1);
    check(client.takeRestartRequest() && !client.midiMetadataValid(),"Fixture did not invalidate the assignment");
    client.setParameter(2016,1);
    bool rejected=false;
    try{client.refreshStoppedMetadata();}catch(const std::exception &){rejected=true;}
    check(rejected,"Worker accepted invalid parameter metadata after scanning the MIDI map");
    check(!client.midiMetadataValid() && !client.midiParameterMap() &&
          client.midiCCCapabilities()==MidiCCCapabilities{},
          "Failed parameter publication exposed the new CC assignment");

    auto packet=std::make_unique<worker::RenderRequest>();
    packet->frames=256;
    packet->eventCount=1;
    packet->events[0]={MidiCCMessage{2,7,127}.packed(),9,0,0,0,1};
    std::array<float,512> audio{};
    std::uint32_t voices=0;
    const auto render=[&]{
        check(client.submit(*packet),"Could not submit worker packet");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        for(;;){
            const auto result=client.wait(audio.data(),voices,5);
            if(result==PluginWorkerAudioClient::Result::Ready)return;
            check(result==PluginWorkerAudioClient::Result::Pending &&
                  std::chrono::steady_clock::now()<deadline,"Worker packet failed or timed out");
        }
    };
    audio.fill(1.f);
    render();
    check(std::all_of(audio.begin(),audio.end(),[](float sample){return sample==0.f;}),
          "Worker processed a packet after failed parameter publication");
    client.setParameter(2016,0);
    check(client.refreshStoppedMetadata(),"Corrected parameter publication could not recover");
    const auto map=client.midiParameterMap();
    check(map && (*map)[2][7].id==1011 && client.midiCCCapabilities().supports(2,7),
          "Recovered publication did not commit the new assignment");
    render();packet->eventCount=0;
    for(unsigned block=0;block<4;++block)render();
    check(std::all_of(audio.begin(),audio.end(),[](float sample){return std::abs(sample-.2f)<2e-7;}),
          "Recovered worker sent the CC to the wrong parameter");
    std::cout<<"PASS stopped worker refresh publishes parameter metadata and MIDI mapping together\n";
}
static void dynamicCcMapping(const char *host,const char *path){
    for(bool isolated:{false,true})for(bool drain:{false,true}){
        auto plugin=isolated?makeRemotePlugin(host,path,48000,0):makePlugin(path,48000,0,{});
        if(isolated)plugin->setOfflineRender(true);
        std::array<float,512> audio{};plugin->render(audio.data(),256);
        const MidiControlAddress address{42,2};
        check(plugin->beginMidiControls(address),"Initial dynamic CC context unavailable");
        const auto snapshot=plugin->midiControlState(address);
        const auto map=plugin->midiParameterMap();check(map && (*map)[2][7].id==1002,"Initial dynamic CC assignment incorrect");
        if(!isolated){
            check(plugin->sendMidiCC({2,7,127}),"Queued pre-invalidation raw CC rejected");
            const MidiParameterValue parameter{1011,1};check(plugin->sendMidiParameterBatch({&parameter,1}),"Queued mapped CC rejected");
            check(plugin->setAutomationParameter(1002,1),"Queued mapped parameter automation rejected");
            plugin->setParameter(1011,1);
        }
        plugin->setParameter(2004,1); // Valid non-MIDI GUI edit must survive the queue handoff.
        plugin->setParameter(2002,.5);
        check(plugin->midiCCCapabilities()==MidiCCCapabilities{} && !plugin->midiParameterMap() && !plugin->supportsMidiController(7) && !plugin->supportsMidiParameter(1002),"Stale CC mapping advertised after assignment notification");
        check(plugin->takeRestartRequest() && !plugin->takeRestartRequest(),"CC mapping restart not reported exactly once");
        const MidiParameterValue stale{1002,1};
        check(!plugin->sendMidiCC({2,7,127}) && !plugin->sendMidiParameterBatch({&stale,1}),"Invalidated raw/mapped CC accepted");
        check(!plugin->setAutomationParameter(1002,1),"Invalidated mapped automation accepted");
        auto mappedValue=[&]{for(const auto &parameter:plugin->parameters())if(parameter.id==1002)return parameter.value;throw std::runtime_error("Mapped GUI parameter disappeared");};
        const auto beforeGui=mappedValue();try{plugin->setParameter(1002,1);}catch(const std::exception &){}check(mappedValue()==beforeGui,"Invalidated mapped GUI parameter changed controller state");
        bool captureRejected=false;try{plugin->midiControlState(address);}catch(const std::exception &){captureRejected=true;}check(captureRejected,"Invalidated CC context captured");
        bool preparationRejected=false;try{plugin->setMidiControlPreparation(true);}catch(const std::exception &){preparationRejected=true;}check(preparationRejected,"Preparation bypassed stopped mapping refresh");
        check(!plugin->restoreMidiControlState(address,snapshot),"Old CC context restored while mapping invalid");
        // A suspended worker rejects stale controls without escalating the
        // pending restart to a separate processing failure.
        check(plugin->takeProcessingError()==!isolated,"Rejected context did not follow the restart error policy");
        if(drain)for(unsigned block=0;block<4;++block){plugin->render(audio.data(),256);for(float value:audio)check(std::isfinite(value) && value>=0 && value<=.0100002f,"Stale queued CC reached DSP after mapping invalidation");}
        check(!plugin->takeProcessingError(),"CC invalidation broke processing");
        check(plugin->midiCCCapabilities()==MidiCCCapabilities{} && !plugin->midiParameterMap(),"Taking restart re-enabled stale CC mapping");
        plugin->stopProcessing();check(plugin->refreshStoppedMetadata(),"Stopped CC mapping rescan failed");
        for(unsigned block=0;block<4;++block){plugin->render(audio.data(),256);for(float value:audio)check(std::isfinite(value) && value>=0 && value<=.0100002f,"Stopped rescan replayed obsolete queued CC");}
        for(float value:audio)check(std::abs(value-.01f)<2e-7,"Stopped rescan discarded valid unrelated GUI edit");
        const auto refreshed=plugin->midiParameterMap();check(refreshed && (*refreshed)[2][7].id==1011,"Stopped rescan retained old CC assignment");
        check(!plugin->restoreMidiControlState(address,snapshot),"Old mapping signature accepted after rescan");
        check(plugin->takeProcessingError(),"Old signature rejection not reported");
        check(plugin->sendMidiCC({2,7,127}),"Refreshed CC rejected");
        for(unsigned block=0;block<4;++block)plugin->render(audio.data(),256);
        for(float value:audio)check(std::abs(value-.21f)<2e-7,"Refreshed CC used old DSP parameter");
        check(!plugin->takeProcessingError() && !plugin->takeRestartRequest(),"Successful CC rescan retained fault/restart");
        plugin->setParameter(2003,1);plugin->render(audio.data(),256);plugin->stopProcessing();
        check(!plugin->refreshStoppedMetadata(),"Mid-scan assignment change incorrectly published partial mapping");
        check(plugin->midiCCCapabilities()==MidiCCCapabilities{} && !plugin->midiParameterMap(),"Partial rescan re-enabled CC metadata");
        check(plugin->takeRestartRequest(),"Mid-scan mapping notification lost");
        check(plugin->refreshStoppedMetadata(),"Stable retry after mid-scan change failed");
        const auto retried=plugin->midiParameterMap();check(retried && (*retried)[2][7].id==1002 && (*retried)[11][7].id==1011,"Stable rescan mixed two mapping revisions");
        check(plugin->sendMidiCC({2,7,127}),"CC rejected after stable retry");
        for(unsigned block=0;block<4;++block)plugin->render(audio.data(),256);
        for(float value:audio)check(std::abs(value-.31f)<2e-7,"Retried mapping did not reach correct DSP parameter");
        check(!plugin->takeProcessingError() && !plugin->takeRestartRequest(),"Retried CC mapping retained fault");
        plugin->setParameter(2005,1);plugin->render(audio.data(),256);plugin->stopProcessing();
        bool malformedRejected=false;try{plugin->refreshStoppedMetadata();}catch(const std::exception &){malformedRejected=true;}
        check(malformedRejected && plugin->midiCCCapabilities()==MidiCCCapabilities{} && !plugin->midiParameterMap(),"Failed baseline scan advertised partially replaced mapping");
        plugin->setParameter(2005,0);plugin->render(audio.data(),256);plugin->stopProcessing();
        check(plugin->refreshStoppedMetadata() && plugin->midiCCCapabilities().supports(2,7),"Corrected baseline did not recover stopped mapping");
        if(isolated){
            const unsigned bridge=plugin->latencyFrames()-64;
            check(bridge>0 && bridge%256==0,"Recovery fixture needs complete bridge blocks");
            for(unsigned at=0;at<bridge;at+=256){
                plugin->render(audio.data(),256);
                check(std::all_of(audio.begin(),audio.end(),[](float sample){return sample==0.f;}),
                      "Recovered worker replayed undrained PCM from before the metadata reset");
                std::array<float,512> bus{};
                check(plugin->copyOutputBus(0,bus.data(),256) &&
                      std::all_of(bus.begin(),bus.end(),[](float sample){return sample==0.f;}),
                      "Recovered worker replayed undrained bus PCM");
            }
        }
        check(plugin->sendMidiCC({2,7,127}),"Recovered baseline rejected CC");
        for(unsigned block=0;block<4;++block)plugin->render(audio.data(),256);
        for(float value:audio)check(std::abs(value-.31f)<2e-7,"Recovered baseline changed valid DSP controls");
        check(!plugin->takeProcessingError(),"Recovered baseline retained processing error");
        std::cout<<"PASS dynamic CC mapping isolated="<<isolated<<" drainBeforeRefresh="<<drain<<": stale queues/context rejection, valid GUI edit retained, stopped rescan, mid-scan revision and failed baseline retry, audible new assignment\n";
    }
}
static void presentationUpdates(const char *host,const char *path){
    for(bool isolated:{false,true}){
        auto source=isolated?makeRemotePlugin(host,path,48000,0):makePlugin(path,48000,0,{});source->setOfflineRender(true);
        const auto programs=source->midiProgramCapabilities();const auto controls=source->midiCCCapabilities();
        const auto latency=source->latencyFrames();std::vector<float> reference(latency);unsigned cursor=0;
        probe::Allocations trace;std::binary_semaphore work(0),done(0);unsigned count=0,action=0;double level=0,maximum=0;std::exception_ptr failed;
        std::thread audio([&]{for(;;){work.acquire();if(!count){source->stopProcessing();done.release();return;}
            try{std::array<float,512> output{};probe::enter(&trace);
                if(action==1){check(source->sendMidiCC({2,7,51}) && source->sendMidiCC({11,7,60}) && source->noteOnMidiChannel(901,431,1,2),"Title continuity setup rejected");level=.11*51/127.+.2*60/127.;}
                if(action==2 || action==4)check(source->setAutomationParameter(2006,action==2?.75:.25),"Title feedback trigger rejected");
                if(action==3){source->noteOff(901);level=.1*51/127.+.2*60/127.;}
                if(action==5){const MidiProgramMessage program{2,7};check(source->sendMidiProgramBatch({&program,1}) && source->sendMidiCC({2,7,80}),"Display update invalidated MIDI mapping");level=.1*80/127.+.2*60/127.+.003;}
                for(unsigned at=0;at<count;at+=256){source->render(output.data(),256);
                    for(unsigned i=0;i<256;++i){const auto expected=reference[cursor];reference[cursor]=float(level);cursor=unsigned((cursor+1)%reference.size());
                        maximum=std::max(maximum,std::max(std::abs(double(output[2*i])-expected),std::abs(double(output[2*i+1])-expected)));}}
                probe::leave();check(!source->takeProcessingError(),"Title update broke DSP");
            }catch(...){probe::leave();failed=std::current_exception();}done.release();
        }});
        struct Join{std::thread &audio;std::binary_semaphore &work,&done;unsigned &count;~Join(){count=0;work.release();done.acquire();audio.join();}} join{audio,work,done,count};
        auto advance=[&](unsigned frames,unsigned command){count=frames;action=command;work.release();done.acquire();if(failed)std::rethrow_exception(failed);};
        advance(4096,1);
        for(bool hidden:{true,false}){
            advance(512,hidden?2:4);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            for(;;){source->mainThreadTick();advance(256,0);check(!source->takeRestartRequest(),"Display-only titles interrupted the graph");
                const auto snapshot=source->parameterSnapshot();const auto item=std::find_if(snapshot.begin(),snapshot.end(),[](const auto &p){return p.id==1000;});
                if(item!=snapshot.end() && item->name==(hidden?"Presented volume":"Restored volume") && item->hidden==hidden)break;
                check(std::chrono::steady_clock::now()<deadline,"VST3 live parameter presentation did not arrive");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            check(source->logicalVoices()==1 && source->supportsParameterAutomation(1000) && source->midiProgramCapabilities()==programs && source->midiCCCapabilities()==controls && source->midiParameterMap().has_value(),"Title update lost held voice or MIDI/automation capability");
        }
        advance(1024,3);advance(1024,5);check(maximum<1e-7 && !trace.allocations && !trace.deallocations,"Title update reset DSP/state or allocated on audio");
        std::cout<<"VST3_LIVE_PRESENTATION isolated="<<isolated<<" maxError="<<maximum<<" heldVoice=1 liveSnapshot=1 programsAndCCRetained=1 hotNewDelete=0\n";
    }
    for(bool isolated:{false,true}){
        auto source=isolated?makeRemotePlugin(host,path,48000,0):makePlugin(path,48000,0,{});
        source->stopProcessing();
        const auto programs=source->midiProgramCapabilities();
        const auto controls=source->midiCCCapabilities();
        const auto latency=source->latencyFrames();
        source->setParameter(2014,.75);
        check(source->takeRestartRequest(),"Combined title and latency notification did not request a restart");
        check(!captureRestartingPluginState(*source,true).empty() && source->announcedRestartLatency()==latency,
              "Presentation-only titles blocked the pure VST3 latency restart");
        check(source->refreshStoppedMetadata(true) && source->midiProgramCapabilities()==programs &&
              source->midiCCCapabilities()==controls && source->midiParameterMap().has_value(),
              "Combined presentation and latency restart could not preserve MIDI or port layout");
        const auto parameters=source->parameterSnapshot();
        check(std::ranges::any_of(parameters,[](const auto &p){
            return p.id==1000 && p.name=="Presented volume" && p.hidden;
        }),"Combined update did not refresh the visible parameter metadata");
    }
    // step count, read-only, unit, ID, count, default, nested mapping,
    // structural title changes with latency, and failed parameter queries.
    for(bool isolated:{false,true})for(unsigned trigger=2007;trigger<=2015;++trigger){
        auto source=isolated?makeRemotePlugin(host,path,48000,0):makePlugin(path,48000,0,{});source->setOfflineRender(true);
        check(source->sendMidiCC({2,7,127}) && source->noteOnMidiChannel(902,440,1,2),"Critical title guard voice setup rejected");
        std::array<float,512> sounding{};for(unsigned block=0;block<8;++block)source->render(sounding.data(),256);
        check(!source->takeProcessingError() && std::any_of(sounding.begin(),sounding.end(),[](float value){return std::abs(value)>.1f;}),"Critical title guard did not start audible DSP");
        source->setParameter(trigger,trigger==2014?.25:.75);
        const bool restart=source->takeRestartRequest(),programsInvalid=source->midiProgramCapabilities()==MidiProgramCapabilities{},controlsInvalid=source->midiCCCapabilities()==MidiCCCapabilities{},mapInvalid=!source->midiParameterMap();
        if(trigger==2012){
            // A default change affects the reset UI, not existing automation.
            const auto parameters=source->parameters();
            check(!restart && !programsInvalid && !controlsInvalid && !mapInvalid &&
                  std::ranges::any_of(parameters,[](const auto &p){return p.id==1000 && p.defaultValue==.5;}),
                  "Parameter default change did not preserve live metadata");
            continue;
        }
        if(!restart || !programsInvalid || !controlsInvalid || !mapInvalid)std::cerr<<"TITLE_GUARD isolated="<<isolated<<" trigger="<<trigger<<" restart="<<restart<<" programsInvalid="<<programsInvalid<<" controlsInvalid="<<controlsInvalid<<" mapInvalid="<<mapInvalid<<'\n';
        check(restart && programsInvalid && controlsInvalid && mapInvalid,"Critical/reentrant title change bypassed metadata barrier");
        // Offline isolation retains already rendered PCM in its configured
        // bridge delay. That old PCM must drain once, then remain silent; it
        // does not mean the worker processed the invalid parameter layout.
        const unsigned buffered=isolated?source->latencyFrames()-64:0;
        std::array<float,512> silent{};for(unsigned block=0;block<3;++block){source->render(silent.data(),256);check(!source->takeProcessingError(),"Critical title guard caused a processing failure");
            for(unsigned i=0;i<256;++i){const double expected=block*256+i<buffered?.11:0;
                check(std::abs(double(silent[2*i])-expected)<1e-7 && std::abs(double(silent[2*i+1])-expected)<1e-7,"Critical title metadata resumed stale DSP after the retained bridge PCM");}}
    }
    {
        auto source=makePlugin(path,48000,0,{});
        check(source->applyProjectParameter(2017,.75).has_value(),"Could not reorder fixture parameter indices");
        check(source->applyProjectParameter(1002,.5)==.5,"Project edit did not find its relocated SDK parameter");
        std::array<float,512> audio{};
        source->render(audio.data(),256);
        check(!source->takeProcessingError() && std::abs(audio[256]-.05f)<1e-7f,
              "Project edit addressed the wrong parameter after an index reorder");
        source->stopProcessing();
    }
    std::cout<<"PASS VST3 presentation classifier: live titles, structural guards and relocated parameter indices\n";
}
static void monkSynthMappingRestore(const char *host,const char *path,const std::filesystem::path &output){
    auto seed=makePlugin(path,48000,0,{});
    std::filesystem::create_directories(output);
    const auto parameter=[](IInstrument &plugin,std::string_view name){
        const auto values=plugin.parameters();
        const auto found=std::find_if(values.begin(),values.end(),[&](const auto &entry){return entry.name==name;});
        if(found==values.end())throw std::runtime_error("Missing MonkSynth parameter: "+std::string(name));
        return *found;
    };
    const auto routing=parameter(*seed,"PB Routing").id;
    const auto original=capturePluginState(*seed);
    for(const bool isolated:{false,true}){
        const auto load=[&](const std::string &state){
            return isolated?makeRemotePlugin(host,path,48000,0,state):makePlugin(path,48000,0,state);
        };
        auto plugin=load(original);
        check(!plugin->takeRestartRequest() && plugin->midiCCCapabilities().supports(0,7),
              "MonkSynth state restore published a stale MIDI mapping restart");
        check(parameter(*plugin,"PB Routing").value==0,"MonkSynth initial routing mode changed");
        plugin->setParameter(routing,1);
        check(plugin->takeRestartRequest() && !plugin->midiParameterMap(),
              "Live MonkSynth routing edit did not invalidate the mapping");
        plugin->stopProcessing();
        check(plugin->refreshStoppedMetadata(),"MonkSynth could not refresh its edited mapping");
        if(isolated)plugin->setOfflineRender(true);
        std::array<float,512> audio{};
        plugin->render(audio.data(),256);
        plugin->mainThreadTick();
        plugin->stopProcessing();
        if(plugin->takeRestartRequest())
            check(plugin->refreshStoppedMetadata(),"MonkSynth feedback could not refresh its mapping");
        const auto saved=capturePluginState(*plugin);
        plugin=load(saved);
        check(!plugin->takeRestartRequest() && parameter(*plugin,"PB Routing").value==1 &&
              plugin->midiCCCapabilities().supports(0,7),
              "MonkSynth edited routing mode or CC mapping did not survive reload");
        if(isolated)plugin->setOfflineRender(true);
        check(plugin->sendMidiCC({0,7,110}) && plugin->noteOn(1,440,.8),"MonkSynth did not accept CC7 and note");
        double energy=0;
        for(unsigned n=0;n<40;++n){
            plugin->render(audio.data(),256);
            for(float sample:audio){check(std::isfinite(sample),"MonkSynth produced nonfinite audio");energy+=double(sample)*sample;}
        }
        check(energy>1e-5 && !plugin->takeProcessingError(),"MonkSynth restored state did not produce audio");
        Document document;
        auto &channel=document.channels.front();
        channel.kind="vst3";
        channel.asset=pathToUtf8(std::filesystem::absolute(pathFromUtf8(path)));
        channel.pluginState=saved;
        const auto project=output/(isolated?"monk-isolated.cwv":"monk-native.cwv");
        auto &pattern=document.patterns.front();
        Note note;
        note.id=newId();note.channelId=channel.id;note.start=Beat(1,8);note.duration=Beat(1);
        note.velocity=.8;note.pitch={PitchBinding::AbsoluteHz,440};
        pattern.notes={note};
        pattern.midiControls={{newId(),Beat(1,16),channel.id,0,7,110,false}};
        saveProject(document,project);
        const auto reopened=loadProject(project);
        check(reopened==document,"MonkSynth project or its timed CC changed on disk");
        auto engine=std::make_unique<AudioEngine>();
        const auto worker=isolated?std::filesystem::absolute(pathFromUtf8(host)):std::filesystem::path{};
        engine->setLoop(false);
        engine->prepare(reopened,output,48000,true,worker);
        double projectEnergy=0;
        for(unsigned n=0;n<40;++n){
            engine->process(audio.data(),256);
            for(float sample:audio){check(std::isfinite(sample),"MonkSynth project produced nonfinite audio");projectEnergy+=double(sample)*sample;}
        }
        check(projectEnergy>1e-5 && !engine->takePluginProcessingError() && !engine->takePluginRestartRequests(),
              "Reopened MonkSynth project failed to play its CC and note");
        std::cout<<"PASS MonkSynth VST3 state, live MIDI mapping notification and audible project reload. isolated="<<isolated
                 <<" receiverEnergy="<<energy<<" projectEnergy="<<projectEnergy<<'\n';
    }
}
int main(int argc,char **argv){try{
    if(argc==5 && std::string_view(argv[3])=="--monksynth"){
        monkSynthMappingRestore(argv[1],argv[2],pathFromUtf8(argv[4]));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="--refresh-publication"){
        stoppedWorkerRefreshPublication(argv[1],argv[2]);
        return 0;
    }
    check(argc==3,"Application and VST3 fixture required");
    stoppedWorkerRefreshPublication(argv[1],argv[2]);
    staleWorkerPacket(argv[1],argv[2]);
    dynamicCcMapping(argv[1],argv[2]);
    presentationUpdates(argv[1],argv[2]);
    {
        auto seed=makePlugin(argv[2],48000,0,{});
        seed->setParameter(1015,1);
        auto restored=makePlugin(argv[2],48000,0,{});
        restored->loadState(seed->saveState());
        const MidiProgramMessage program{0,3};
        check(restored->takeRestartRequest() && !restored->midiParameterMap() &&
              !restored->midiProgramCapabilities().supports(0,3) && !restored->sendMidiProgramBatch({&program,1}),
              "Notification during state metadata scan exposed a stale Program table");
        restored->stopProcessing();
        check(restored->refreshStoppedMetadata() && restored->midiProgramCapabilities().supports(0,3),
              "State metadata scan did not recover the Program table on retry");
    }
    for(unsigned trigger:{2000u,2001u}){
        auto plugin=makePlugin(argv[2],48000,0,{});
        check(!plugin->takeRestartRequest(),"Initialization metadata notification caused rebuild loop");
        const auto original=plugin->saveState();
        for(unsigned c=0;c<16;++c)check(plugin->midiProgramCapabilities().counts[c]==8,"Initial program list incorrect");
        const MidiProgramMessage old{0,7};
        check(plugin->sendMidiProgramBatch({&old,1}),"Initial queued program rejected");
        check(plugin->setAutomationParameter(3001,1),"Initial automation rejected");
        plugin->setParameter(3002,1); // GUI queue must also discard old program mappings.
        plugin->setParameter(trigger,.5);
        check(plugin->midiProgramCapabilities()==MidiProgramCapabilities{},"Stale program capabilities still advertised");
        check(plugin->takeRestartRequest() && !plugin->takeRestartRequest(),"Program metadata restart not reported once");
        check(!plugin->sendMidiProgramBatch({&old,1}) && !plugin->setAutomationParameter(3000,1),"Pending metadata accepted program");
        std::array<float,512> audio{};
        plugin->render(audio.data(),256);
        for(float sample:audio)check(std::abs(sample)<1e-8,"Obsolete queued program reached DSP");
        check(!plugin->takeProcessingError(),"Metadata invalidation broke audio processing");
        check(plugin->midiProgramCapabilities()==MidiProgramCapabilities{},"Taking restart re-enabled stale mapping");
        plugin->stopProcessing();
        bool failed=false;try{plugin->loadState({});}catch(const std::exception &){failed=true;}
        check(failed && plugin->midiProgramCapabilities()==MidiProgramCapabilities{} && !plugin->refreshStoppedMetadata(),"Failed restore advertised stale programs through state or stopped metadata refresh");
        check(plugin->midiCCCapabilities()==MidiCCCapabilities{} && !plugin->midiParameterMap(),"Failed restore advertised stale CC metadata");
        plugin->loadState(original); // Exclusive control owner refreshes SDK metadata.
        check(!plugin->takeRestartRequest(),"State metadata notification caused rebuild loop");
        const unsigned count=trigger==2000?4:8;
        for(unsigned c=0;c<16;++c)check(plugin->midiProgramCapabilities().counts[c]==count,"Restored program metadata not rescanned");
        const MidiProgramMessage last{0,count-1};
        check(plugin->sendMidiProgramBatch({&last,1}),"Refreshed program rejected");
        plugin->render(audio.data(),256);
        for(unsigned f=64;f<256;++f)check(std::abs(audio[f*2]-.001f)<2e-7,"Refreshed program normalization wrong");
        check(!plugin->supportsMidiProgramChange(),"Raw metadata refresh falsely enabled project preset chase");
        auto remote=makeRemotePlugin(argv[1],argv[2],48000,0);remote->setOfflineRender(true);
        check(remote->midiProgramCapabilities().counts[0]==8,"Isolated initial metadata missing");
        remote->setParameter(trigger,.5);
        check(remote->midiProgramCapabilities()==MidiProgramCapabilities{},"Isolated restart retained stale program metadata");
        check(remote->takeRestartRequest() && !remote->takeRestartRequest(),"Isolated metadata restart not consumed once");
        check(!remote->sendMidiProgramBatch({&old,1}) && remote->midiProgramCapabilities()==MidiProgramCapabilities{},"Consuming isolated restart re-enabled old programs");
        remote->render(audio.data(),256);
        check(!remote->takeProcessingError(),"Isolated metadata restart became processing error");
        for(float sample:audio)check(sample==0,"Pending isolated metadata rebuild resumed old DSP");
    }
    std::cout<<"PASS VST3 dynamic program metadata: native/isolated list and parameter notifications, three queues, persistent invalidation, state rescan and audio\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
