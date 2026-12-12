// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPosition.h"
#include "engine/EngineProgramSources.h"
#include "engine/PlaybackCompiler.h"
#include "engine/Sf2PreparedRestore.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "engine/ProgramClipReplayPlan.h"
#include "engine/PluginProgramSchedule.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/OutputRouting.h"
#include <chrono>
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <sndfile.h>
#include <thread>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static void enginePresetReplacement(const Document &before,const Document &after,const std::filesystem::path &root,
                                    const std::filesystem::path &worker,bool looping=true,bool cancel=false,std::uint32_t controlMask=0,
                                    bool rejectControls=false,std::uint32_t noteMask=0,const char *clipEdit="none",
                                    bool rejectDeadline=false){
    auto actual=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),incoming=std::make_unique<AudioEngine>();
    for(auto *engine:{actual.get(),old.get()})engine->prepare(before,root,48000,true,worker,1024);
    incoming->prepare(after,root,48000,true,worker,1024);
    for(auto *engine:{actual.get(),old.get(),incoming.get()})engine->setLoop(looping);
    auto *owner=actual->instrument(0);
    const auto *partner=before.channels.size()>1?actual->instrument(1):nullptr;
    const bool nativePartner=partner && (before.channels[1].kind=="sf2" || before.channels[1].kind=="sampler");
    const bool samplerHistory=std::string_view(clipEdit).starts_with("sampler-history");
    const bool sf2History=std::string_view(clipEdit)=="sf2-history";
    const bool tempoPartner=nativePartner && before.channels[1].sampler.tempoSync;
    const bool tempoMixHistory=std::string_view(clipEdit)=="tempo-history-mix";
    const bool tempoNoteHistory=std::string_view(clipEdit)=="tempo-history-note";
    const bool tempoReplay=tempoNoteHistory || std::string_view(clipEdit)=="tempo-history-gate";
    const bool editedHistory=samplerHistory || sf2History || tempoMixHistory;
    const bool rejectOrdinalRoutes=std::string_view(clipEdit)=="reordered-ordinal";
    const bool independentRead=std::string_view(clipEdit)=="independent-read";
    const auto generation=actual->playbackGeneration();
    const auto latency=actual->latencyFrames();
    const bool rerouted=before.channels[0].pluginOutputRoutes!=after.channels[0].pluginOutputRoutes;
    const auto outputGain=[](const Document &document){
        const auto &routes=document.channels[0].pluginOutputRoutes;
        const auto audible=std::find_if(routes.begin(),routes.end(),[](int bus){return bus>=0;});
        check(audible!=routes.end(),"Routed replacement fixture has no audible output");
        return document.mixer[*audible].gain;
    };
    const auto oldRouteGain=rerouted?outputGain(before):1.;
    const auto newRouteGain=rerouted?outputGain(after):1.;
    std::array<float,512> heard{},expected{},outgoing{};
    actual->process(heard.data(),256);old->process(expected.data(),256);
    if(nativePartner)incoming->process(outgoing.data(),256);
    check(heard==expected,"Replacement fixture disagrees with the initial project");
    NativeSourceStaging staging;
    PlaybackCompiler compiler;
    auto context=actual->playbackCompileContext();
    context.allowNative=true;
    context.nativeSources[0]=staging.request(after.channels[0],root,48000,true,worker,1024);
    const auto ticket=compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),context);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    std::unique_ptr<PlaybackCompiler::Result> compiled;
    while(!(compiled=compiler.take())){
        staging.pump();
        check(std::chrono::steady_clock::now()<deadline,"Project replacement did not compile");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if(tempoNoteHistory && rejectDeadline){
        check(compiled->error=="The tempo sampler update cannot be prepared before the plugin handoff deadline" &&
            compiled->update && !compiled->update->adoptionTime,"Tempo history replay bypassed a changed future note deadline");
        actual->process(heard.data(),256);old->process(expected.data(),256);
        check(heard==expected && actual->instrument(0)==owner && actual->instrument(1)==partner &&
            !actual->playbackUpdatePending() && !actual->takePluginProcessingError(),
            "A missed future note deadline changed original playback");
        std::cout<<"PASS rejected tempo history handoff before near-future note\n";
        return;
    }
    if(!compiled->error.empty())std::cerr<<compiled->error<<'\n';
    check(compiled->ticket==ticket && compiled->sourceChange && compiled->error.empty() && compiled->update &&
        compiled->update->programSourceReplacementMask==1 && compiled->update->linearProgramReplacement!=looping,
        "Project replacement did not select the requested handoff");
    if(rerouted)check(compiled->update->outputRoutes.size()==1 && compiled->update->outputRoutes[0].channel==0 &&
        compiled->update->outputRoutes[0].resolved==after.channels[0].pluginOutputRoutes,
        "Source change lost the same track's output routing");
    if(controlMask || noteMask || nativePartner)check(compiled->update->futureMidiMask==controlMask &&
        compiled->update->rebuiltLoopProgramMask==(1u|controlMask|noteMask) && compiled->update->replacementMidi,
        "Project replacement did not stage the revised tracks");
    if(editedHistory)check(compiled->update->midiControlMask==2 && compiled->update->hasMidiGateEdits!=tempoMixHistory,
        "Past controller did not stage a live reconciliation");
    const auto sf2Restore=compiled->update->sf2Restore;
    if(sf2History)check(sf2Restore && sf2Restore->mask()==2 && compiled->update->adoptionTime,
        "SF2 did not prepare a packet for the plugin handoff");
    std::uint64_t replayTempoMisses=0;
    if(tempoReplay){
        check(compiled->update->adoptionTime && compiled->update->replaySourceMask==2 &&
            compiled->update->midiControlMask==0,"Past tempo history did not stage a detached replay");
        const auto donor=std::find_if(compiled->update->sources.begin(),compiled->update->sources.end(),
            [](const auto &source){return source.channel==1;});
        check(donor!=compiled->update->sources.end(),"Prepared tempo sampler was missing");
        replayTempoMisses=dynamic_cast<const SamplerInstrument &>(*donor->instrument).tempoPreparationMisses();
    }
    if(std::string_view(clipEdit)=="tempo-future-notes")
        check(compiled->update->adoptionTime && compiled->update->tempoLoopOnsets.size()==1 &&
            compiled->update->tempoLoopOnsets.front().channel==1 && compiled->update->tempoLoopOnsets.front().batch,
            "Tempo notes did not stage prepared onsets for the plugin handoff");
    const auto eventDeadline=compiled->update->safeUntil;
    auto receipt=std::make_shared<LoopPlaybackPublication>();
    compiled->update->loopPublication=receipt;
    std::uint64_t target=compiled->update->adoptionTime?compiled->update->adoptionTime->frame:6000;
    bool checkedPreparingRead=false;
    const auto automationParam=before.channels[0].kind=="clap"?0u:1002u;
    const auto checkReadIsolation=[&]{
        check(!actual->setParameterAutomationRead(0,automationParam,false),
            "The source being replaced changed its captured Read policy");
        check(actual->setParameterAutomationRead(1,automationParam,false) &&
            actual->setParameterAutomationRead(1,automationParam,true),
            "The unaffected source could not toggle Automation Read");
    };
    for(;;){
        actual->mainThreadTick();staging.pump();
        PlaybackQueueResult queued;
        try{queued=actual->queueCompiledPlayback(compiled->update,generation);}
        catch(const std::runtime_error &e){
            if(rejectOrdinalRoutes && std::string_view(e.what())=="Reordered plugin outputs require routes saved by port identity"){
                actual->process(heard.data(),256);
                old->process(expected.data(),256);
                check(heard==expected && actual->instrument(0)==owner && actual->playbackGeneration()==generation &&
                    !actual->playbackUpdatePending() && !actual->takePluginProcessingError(),
                    "Rejected output order changed the old receiver or its routing");
                std::cout<<"PASS ambiguous ordinal output routes preserve playback on refusal\n";
                return;
            }
            if(!rejectControls || std::string_view(e.what())!="Replacement plugin does not support the planned MIDI controllers")throw;
            actual->process(heard.data(),256);old->process(expected.data(),256);
            check(heard==expected && actual->instrument(0)==owner && actual->sourceMatches(0,before.channels[0]) &&
                (!partner || (actual->instrument(1)==partner && actual->sourceMatches(1,before.channels[1]))) &&
                !actual->playbackUpdatePending() && !actual->takePluginProcessingError(),
                "Unsupported future controller changed the original playback");
            std::cout<<"PASS rejected future controller preserves playback isolated="<<!worker.empty()
                <<" controlMask="<<controlMask<<'\n';
            return;
        }
        check(!rejectControls || queued!=PlaybackQueueResult::Queued,"Unsupported future controller was queued");
        check(!rejectOrdinalRoutes || queued!=PlaybackQueueResult::Queued,"Reordered ordinal routes were queued");
        if(rejectDeadline){
            check(queued==PlaybackQueueResult::Unsafe && !compiled->update->adoptionTime,
                "A handoff after the first revised event was not rejected");
            actual->process(heard.data(),256);old->process(expected.data(),256);
            check(heard==expected && actual->instrument(0)==owner && actual->instrument(1)==partner &&
                !actual->playbackUpdatePending() && !actual->takePluginProcessingError(),
                "Expired handoff changed a receiver or its output");
            std::cout<<"PASS rejected controller deadline preserves both tracks isolated="<<!worker.empty()<<'\n';
            return;
        }
        if(queued==PlaybackQueueResult::Queued){
            if(independentRead){
                check(checkedPreparingRead,"Read fixture did not exercise pending preparation");
                checkReadIsolation();
            }
            break;
        }
        if(!looping && compiled->update->adoptionTime)target=compiled->update->adoptionTime->frame;
        check(queued==PlaybackQueueResult::Busy && std::chrono::steady_clock::now()<deadline,
            "Project replacement was rejected or did not finish preparing");
        check(actual->instrument(0)==owner && actual->sourceMatches(0,before.channels[0]),
            "Preparing a project replacement changed the current receiver");
        if(independentRead && !checkedPreparingRead && compiled->update->programLoop){
            checkReadIsolation();
            checkedPreparingRead=true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if(nativePartner && before.channels[1].kind=="sampler" && !worker.empty() && !editedHistory && !tempoReplay)
        check(target<eventDeadline && eventDeadline-target<latency,
            "Sampler fixture did not place the first event inside the plugin drain period");
    if(cancel)check(receipt->cancel(),"Queued replacement could not cancel");
    const auto oldEnd=target+(cancel?512:0);
    for(std::uint64_t at=256;at<oldEnd;){
        const auto count=unsigned(std::min<std::uint64_t>(127,oldEnd-at));
        actual->process(heard.data(),count);old->process(expected.data(),count);
        if(nativePartner)incoming->process(outgoing.data(),count);
        for(unsigned i=0;i<count*2;++i)check(std::abs(heard[i]-expected[i])<3e-6,"Project replacement changed the outgoing loop");
        at+=count;
    }
    if(cancel){
        actual->mainThreadTick();staging.pump();
        check(receipt->phase()==LoopPlaybackPublication::Phase::Cancelled && actual->instrument(0)==owner &&
            actual->sourceMatches(0,before.channels[0]) && actual->playbackGeneration()==generation &&
            (!partner || actual->instrument(1)==partner) &&
            !actual->playbackUpdatePending() && !actual->takePluginProcessingError() && !actual->takePlanRejection(),
            "Cancelling the source change altered or stopped playback");
        if(sf2History)check(sf2Restore->state()==Sf2PreparedRestore::State::Rejected,
            "Cancelled joint update retained an SF2 restore packet");
        std::cout<<"PASS cancelled project preset replacement keeps the original receiver and routing"
                 <<" looping="<<looping<<'\n';
        return;
    }
    if(!nativePartner)incoming->seek(looping?1500:target);
    if(rerouted && looping)old->setLoop(false);
    probe::Allocations trace;
    double nativeDifference=0,routeFadeEnergy=0,drainedEnergy=0,routedMaximum=0;
    for(unsigned at=0;at<4500;){
        const auto count=std::min(127u,4500-at);
        probe::enter(&trace);actual->process(heard.data(),count);probe::leave();
        incoming->process(expected.data(),count);
        if((!looping || rerouted) && (at<latency || editedHistory || tempoReplay))old->process(outgoing.data(),count);
        for(unsigned i=0;i<count;++i){
            if(looping && at+i<latency && !rerouted)continue;
            const auto &reference=at+i<latency?outgoing:expected;
            if((editedHistory || tempoReplay) && at+i>=latency && at+i<latency+512)
                nativeDifference=std::max(nativeDifference,std::abs(double(heard[i*2+1])-outgoing[i*2+1]));
            for(unsigned c=0;c<2;++c){
                double expectedSample=reference[i*2+c];
                if(rerouted){
                    if(at+i<latency)drainedEnergy+=expectedSample*expectedSample;
                    else if(at+i<latency+64){
                        const double blend=double(at+i-latency+1)/64;
                        routeFadeEnergy+=expectedSample*expectedSample;
                        expectedSample*=(oldRouteGain/newRouteGain)*(1-blend)+blend;
                    }
                    routedMaximum=std::max(routedMaximum,std::abs(double(heard[i*2+c])-expectedSample));
                }
                const auto fade=tempoReplay?256u:sf2History?64u:0u;
                if(c==1 && at+i>=latency && at+i<latency+fade){
                    const auto weight=double(at+i-latency+1)/fade;
                    expectedSample=outgoing[i*2+c]*(1-weight)+expectedSample*weight;
                }
                if(std::abs(heard[i*2+c]-expectedSample)<3e-6)continue;
                std::cerr<<"HANDOFF_PCM frame="<<target+at+i<<" channel="<<c
                    <<" actual="<<heard[i*2+c]<<" expected="<<expectedSample
                    <<" latency="<<latency<<" receipt="<<int(receipt->phase());
                if(sf2Restore)std::cerr<<" restore="<<int(sf2Restore->state())<<" error="<<int(sf2Restore->error());
                std::cerr<<'\n';
                throw std::runtime_error("Project replacement did not retain the outgoing latency or play the new history");
            }
        }
        at+=count;
    }
    actual->mainThreadTick();staging.pump();
    if(rerouted)check(drainedEnergy>1e-9 && routeFadeEnergy>1e-9,
        "Same-track routing fixture did not exercise audible drain and fade");
    if(editedHistory || tempoReplay)check(nativeDifference>1e-4,"Past edit did not change the audible track");
    if(sf2History)check(sf2Restore->state()==Sf2PreparedRestore::State::Complete,
        "SF2 restore packet was not committed with the plugin");
    if(tempoPartner){
        const auto *sampler=dynamic_cast<const SamplerInstrument *>(actual->instrument(1));
        check(sampler && sampler->preparedTempoStarts()>=(tempoReplay?1u:2u) && sampler->tempoPreparationMisses()==replayTempoMisses,
            "Joint update invalidated a prepared tempo onset");
    }
    check(receipt->phase()==LoopPlaybackPublication::Phase::Adopted &&
        actual->instrument(0)!=owner && actual->sourceMatches(0,after.channels[0]) &&
        (!partner || ((actual->instrument(1)!=partner)==tempoReplay && actual->sourceMatches(1,before.channels[1]))) &&
        actual->playbackGeneration()==generation && actual->latencyFrames()==latency &&
        !actual->takePluginProcessingError() && !actual->takePlanRejection() &&
        !trace.allocations && !trace.deallocations,"Project replacement reset, rejected or allocated on audio");
    std::cout<<"PASS project plugin preset replacement "<<after.channels[0].kind
             <<" isolated="<<!worker.empty()<<" looping="<<looping<<" controlMask="<<controlMask
             <<" noteMask="<<noteMask<<" clipEdit="<<clipEdit<<" rerouted="<<rerouted
             <<" routedMaximum="<<routedMaximum<<" hotNewDelete=0\n";
}
static void editHeldAndFutureNote(Pattern &pattern){
    auto &held=pattern.notes.front();
    held.velocity=.35;
    auto future=held;
    future.id+="-during-handoff";
    future.start=Beat(37500,24000);
    future.duration=Beat(500,24000);
    future.pitch.value=512;
    pattern.notes.push_back(std::move(future));
}
static std::filesystem::path samplerFixture(const std::filesystem::path &root){
    const auto path=root/"linear-native-sampler.wav";
    SF_INFO info{};
    info.samplerate=48000;
    info.channels=1;
    info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *file=sf_open(path.string().c_str(),SFM_WRITE,&info);
    check(file,"Cannot open linear sampler fixture");
    std::array<float,4800> samples{};
    for(std::size_t i=0;i<samples.size();++i)
        samples[i]=float(.2*std::sin(2*std::numbers::pi*440*i/info.samplerate));
    const auto written=sf_writef_float(file,samples.data(),samples.size());
    const auto closed=sf_close(file);
    check(written==samples.size() && !closed,"Cannot write linear sampler fixture");
    return path;
}
static Document song(const std::filesystem::path &path,bool clap,bool program){
    auto seed=makePlugin(path,48000,0,{});check(seed->sendMidiCC({2,7,127}),"Plan seed CC failed");
    std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.automation.clear();d.tempo.clear();d.bpm=120;d.loopRange=false;
    auto &c=d.channels[0];c.kind=clap?"clap":"vst3";c.asset=pathToUtf8(path);c.pluginState=capturePluginState(*seed);c.preset=0;
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
    for(unsigned i=0;i<3;++i){Note n;n.id="history-plan-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.start=Beat(i==0?0:i==1?1500:3000,24000);n.duration=Beat(i==0?2000:i==1?2500:500,24000);n.velocity=i==2?.25:1;n.pitch.value=i==0?440:i==1?431:600;p.notes.push_back(n);}
    if(program){MidiControlEvent e;e.id="history-plan-program";e.channelId=c.id;e.midiChannel=2;e.at=Beat(1000,24000);e.kind=MidiControlKind::ProgramChange;e.controller=clap?127:7;p.midiControls.push_back(e);}
    if(clap){MidiControlEvent e;e.id="history-plan-pedal-on";e.channelId=c.id;e.midiChannel=2;e.at=Beat(500,24000);e.controller=64;e.value=127;p.midiControls.insert(p.midiControls.begin(),e);e.id="history-plan-pedal-off";e.at=Beat(2600,24000);e.value=0;p.midiControls.push_back(e);}
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(6000,24000);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
    AutomationLane a;a.id="history-plan-gain";a.channelId=c.id;a.parameter=clap?"plugin:0":"plugin:1002";a.step=true;a.points={{"start",Beat{},.5},{"later",Beat(4100,24000),.75}};d.automation.push_back(a);return d;
}
static void routedPresetReplacements(const std::filesystem::path &host,const std::filesystem::path &clap,
                                    const std::filesystem::path &vst3,const std::filesystem::path &root){
    for(const auto &plugin:{clap,vst3})for(bool isolated:{false,true})for(bool looping:{false,true}){
        auto before=song(plugin,plugin==clap,true);
        before.automation.clear();
        before.loopRange=looping;
        before.loopStart=Beat(1500,24000);
        before.loopEnd=Beat(6000,24000);
        before.clips[0].length=looping?Beat(6000,24000):Beat(6);
        before.patterns[0].notes[0].duration=looping?Beat(6000,24000):Beat(4);
        before.mixer.assign(3,MixerStrip{});
        before.mixer[2].gain=.375;
        before.channels[0].pluginOutputRoutes={1,-1};
        auto after=before;
        auto seed=makePlugin(plugin,48000,0,before.channels[0].pluginState);
        check(seed->sendMidiCC({2,7,47}),"Replacement preset CC failed");
        std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
        after.channels[0].pluginState=capturePluginState(*seed);
        after.channels[0].pluginOutputRoutes={2,-1};
        after.patterns[0].midiControls.insert(after.patterns[0].midiControls.begin(),
            {"routed-preset-volume",Beat{},after.channels[0].id,2,7,69,false});
        const auto worker=isolated?host:std::filesystem::path{};
        enginePresetReplacement(before,after,root,worker,looping);
        enginePresetReplacement(before,after,root,worker,looping,true);
    }
}
static void reorderedPresetReplacements(const std::filesystem::path &host,const std::filesystem::path &plugin,
                                       const std::filesystem::path &root){
    auto seedState=[&](const std::string &previous,bool reverse){
        auto source=makePlugin(plugin,48000,0,previous);
        check(source->setAutomationParameter(1006,.875) && source->setAutomationParameter(1005,reverse?.5:0.),
            "Could not prepare the VST3 layout state");
        std::thread audio([&]{std::array<float,2> out{};source->render(out.data(),1);source->stopProcessing();});
        audio.join();
        check(!source->takeProcessingError(),"Could not capture the altered VST3 layout state");
        return capturePluginState(*source);
    };
    for(bool isolated:{false,true})for(bool looping:{false,true}){
        auto before=song(plugin,false,true);
        before.automation.clear();
        before.loopRange=looping;
        before.loopStart=Beat(1500,24000);
        before.loopEnd=Beat(6000,24000);
        before.clips[0].length=looping?Beat(6000,24000):Beat(6);
        before.patterns[0].notes[0].duration=looping?Beat(6000,24000):Beat(4);
        before.mixer.assign(3,MixerStrip{});
        before.mixer[2].gain=.375;
        auto &channel=before.channels[0];
        channel.pluginState=seedState(channel.pluginState,false);
        const auto oldPorts=makePlugin(plugin,48000,0,channel.pluginState)->outputBusInfo();
        check(oldPorts.size()==3,"VST3 fixture did not load its three-output preset");
        for(const auto &port:oldPorts)channel.vst3OutputIdentities.push_back(vst3OutputIdentity(port));
        channel.pluginOutputRoutes={-1,1,-1};
        auto after=before;
        auto &candidate=after.channels[0];
        candidate.pluginState=seedState(channel.pluginState,true);
        const auto newPorts=makePlugin(plugin,48000,0,candidate.pluginState)->outputBusInfo();
        check(newPorts.size()==3 && vst3OutputIdentity(newPorts[0])==channel.vst3OutputIdentities[0] &&
            vst3OutputIdentity(newPorts[1])==channel.vst3OutputIdentities[2] &&
            vst3OutputIdentity(newPorts[2])==channel.vst3OutputIdentities[1],
            "VST3 fixture did not physically exchange its two auxiliary outputs");
        candidate.pluginOutputRoutes={-1,2,-1};
        after.patterns[0].midiControls.insert(after.patterns[0].midiControls.begin(),
            {"layout-cc",Beat{},candidate.id,2,7,69,false});
        const auto worker=isolated?host:std::filesystem::path{};
        enginePresetReplacement(before,after,root,worker,looping);
        enginePresetReplacement(before,after,root,worker,looping,true);
        auto ordinalBefore=before,ordinalAfter=after;
        ordinalBefore.channels[0].vst3OutputIdentities.clear();
        ordinalAfter.channels[0].vst3OutputIdentities.clear();
        enginePresetReplacement(ordinalBefore,ordinalAfter,root,worker,looping,false,0,false,0,"reordered-ordinal");
    }
    std::cout<<"PASS reordered VST3 preset outputs: 8 adoption/cancellation and 4 ordinal rejection cases\n";
}

static void disabledHistory(const std::filesystem::path &app,const std::filesystem::path &plugin,const std::filesystem::path &root,bool clap,bool isolated){
    auto before=song(plugin,clap,true);before.loopRange=true;before.loopStart=Beat(1500,24000);before.loopEnd=Beat(6000,24000);
    auto after=before;for(auto &c:after.patterns[0].midiControls)if(c.kind==MidiControlKind::ProgramChange)c.controller=3;
    MidiControlEvent volume;volume.id="disabled-history-volume";volume.channelId=after.channels[0].id;volume.midiChannel=2;volume.controller=7;volume.value=51;after.patterns[0].midiControls.insert(after.patterns[0].midiControls.begin(),volume);
    auto flatBefore=before,flatAfter=after;for(auto *d:{&flatBefore,&flatAfter})for(auto &lane:d->automation)lane.points.clear();
    const auto worker=isolated?app:std::filesystem::path{};const auto id=clap?0u:1002u;
    const auto old=compilePlayback(before,48000),next=compilePlayback(after,48000),oldFlat=compilePlayback(flatBefore,48000),nextFlat=compilePlayback(flatAfter,48000);const auto replay=compileProgramClipReplayPlan(after,next,48000);
    auto origins=[&]{std::vector<std::unique_ptr<IInstrument>> result;auto p=isolated?makeRemotePlugin(worker,plugin,48000,0,before.channels[0].pluginState,1024):makePlugin(plugin,48000,0,before.channels[0].pluginState);p->setOfflineRender(true);result.push_back(std::move(p));return result;};
    auto actualOrigins=origins(),oldOrigins=origins(),newOrigins=origins();
    std::atomic<std::uint64_t> loopMode{1};
    EngineProgramSources source(before,old,actualOrigins,root,48000,true,loopMode,worker,1024),oldReference(flatBefore,oldFlat,oldOrigins,root,48000,true,loopMode,worker,1024),newReference(flatAfter,nextFlat,newOrigins,root,48000,true,loopMode,worker,1024);
    check(source.setAutomationRead(0,id,false),"Cannot disable project automation");source.seek(1500);oldReference.seek(1500);newReference.seek(1500);
    auto *identity=source.source(0);auto update=source.prepareLoopUpdate(replay.plan,replay.prefixFrames);check(bool(update),"Disabled read blocked the complete loop history");
    check(!source.setAutomationRead(0,id,true),"Read policy changed while preparing a captured history");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(45);
    while(!source.pumpLoopUpdate(*update)){source.mainThreadTick();check(std::chrono::steady_clock::now()<deadline,"Disabled history pool timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    const std::array<std::pair<std::uint32_t,bool>,2> duplicate{{{id,false},{id,true}}};bool duplicateRejected=false;
    try{PluginProgramPositionJob bad(replay.plan,0,after.channels[0],root,48000,replay.plan->loopStart,0,worker,1024,{},true,true,nullptr,duplicate);}catch(const std::invalid_argument &){duplicateRejected=true;}
    check(duplicateRejected,"Ambiguous duplicate read policy was accepted");
    auto outgoing=preparePluginProgramPosition(std::make_shared<const RenderPlan>(oldFlat),0,before.channels[0],root,48000,6000,worker,1024,{},nullptr,true,true);
    const auto pending=identity->latencyFrames();
    probe::Allocations trace;std::exception_ptr failure;std::uint64_t compared=0;
    auto run=[&](EngineProgramSources &reference,unsigned cycles,bool adopt){
        std::atomic<bool> admitted=!adopt,done=false;
        std::thread audio([&]{try{
            if(adopt){outgoing->endTimeline();probe::enter(&trace);const bool accepted=source.tryAdoptLoopUpdate(*update);probe::leave();check(accepted,"Disabled history was not adopted at its loop boundary");admitted=true;}
            for(unsigned cycle=0;cycle<cycles;++cycle){
                if(cycle){check(source.loop() && reference.loop(),"Disabled history spare refill missed a later loop");}
                for(unsigned at=0;at<4500;){const auto count=int(std::min(127u,4500-at));std::array<float,254> actual{},wanted{},aBus{},bBus{};
                    source.source(0)->setEventProjectFrame(1500+at);reference.source(0)->setEventProjectFrame(1500+at);
                    probe::enter(&trace);source.source(0)->render(actual.data(),count);probe::leave();reference.source(0)->render(wanted.data(),count);
                    check(!source.takeProcessingError() && !reference.takeProcessingError(),"Disabled history processing failed");
                    const auto prefix=adopt && !cycle && at<pending?std::min(unsigned(count),pending-at):0u;
                    std::array<float,254> queued{},queuedBus{};
                    if(prefix)check(outgoing->render(queued.data(),int(prefix)),"Disabled-read outgoing replay failed");
                    for(int i=0;i<count*2;++i){const auto oracle=unsigned(i)<prefix*2?queued[i]:wanted[i];check(std::abs(actual[i]-oracle)<=3e-6,"Disabled automation leaked into replayed DSP history");++compared;}
                    for(std::size_t bus=0;bus<identity->outputBusCount();++bus){check(identity->copyOutputBus(bus,aBus.data(),count) && reference.source(0)->copyOutputBus(bus,bBus.data(),count),"Disabled history bus is missing");if(prefix)check(outgoing->copyOutputBus(bus,queuedBus.data(),int(prefix)),"Disabled-read outgoing bus missing");for(int i=0;i<count*2;++i){const auto oracle=unsigned(i)<prefix*2?queuedBus[i]:bBus[i];check(std::abs(aBus[i]-oracle)<=3e-6,"Disabled history changed an output bus");}}
                    at+=count;std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
            }
        }catch(...){probe::leave();failure=std::current_exception();}source.stopProcessing();reference.stopProcessing();outgoing->stopProcessing();done=true;});
        while(!admitted.load() && !done.load())std::this_thread::sleep_for(std::chrono::milliseconds(1));
        while(!done.load()){source.mainThreadTick();reference.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}audio.join();if(failure)std::rethrow_exception(failure);
    };
    run(oldReference,1,false);run(newReference,6,true); // More than the three initially prepared positions.
    check(source.source(0)==identity && !trace.allocations && !trace.deallocations,"Disabled history allocated/freed audio storage or replaced its wrapper");
    check(source.setAutomationRead(0,id,true),"Read policy did not unlock after adoption");
    source.seek(1500);auto enabledOrigins=origins();EngineProgramSources enabled(after,next,enabledOrigins,root,48000,true,loopMode,worker,1024);enabled.seek(1500);run(enabled,1,false);
    std::cout<<"PASS disabled history "<<(clap?"CLAP":"VST3")<<(isolated?" isolated":" direct")<<": "<<compared<<" samples, flat-lane oracle, seek/initial and six-loop refill/read re-enable, buses, hotNewDelete=0\n";
}

static void independentLinearRead(const std::filesystem::path &plugin,const std::filesystem::path &root,bool clap){
    auto before=song(plugin,clap,true);
    auto &first=before.channels[0];
    first.pan=-1;
    before.clips[0].length=Beat(6);
    before.patterns[0].notes[0].duration=Beat(4);
    MidiControlEvent volume;
    volume.id="read-scope-volume";
    volume.channelId=first.id;
    volume.midiChannel=2;
    volume.controller=7;
    volume.value=78;
    volume.at=Beat(2);
    before.patterns[0].midiControls.push_back(volume);

    auto partner=first;
    partner.id="read-scope-partner";
    partner.pan=1;
    auto pattern=before.patterns[0];
    pattern.id="read-scope-partner-pattern";
    for(auto &note:pattern.notes){note.id+="-partner";note.channelId=partner.id;}
    for(auto &event:pattern.midiControls){event.id+="-partner";event.channelId=partner.id;}
    auto clip=before.clips[0];
    clip.id="read-scope-partner-clip";
    clip.patternId=pattern.id;
    before.automation[0].channelId=partner.id;
    before.channels.push_back(std::move(partner));
    before.patterns.push_back(std::move(pattern));
    before.clips.push_back(std::move(clip));

    auto after=before;
    auto seed=makePlugin(plugin,48000,0,before.channels[0].pluginState);
    check(seed->sendMidiCC({2,7,47}),"Read isolation fixture could not seed a new preset");
    std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});
    init.join();
    after.channels[0].pluginState=capturePluginState(*seed);
    enginePresetReplacement(before,after,root,{},false,false,0,false,0,"independent-read");
}

int main(int argc,char **argv){try{
    check(argc==5 || argc==6,"Application, multibus CLAP/VST3, output root required");const auto root=std::filesystem::absolute(argv[4]);std::filesystem::create_directories(root);
    if(argc==6 && std::string_view(argv[5])=="routes"){
        routedPresetReplacements(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),
            std::filesystem::absolute(argv[3]),root);
        return 0;
    }
    if(argc==6 && std::string_view(argv[5])=="reordered-routes"){
        reorderedPresetReplacements(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[3]),root);
        return 0;
    }
    const auto sample=samplerFixture(root);
    if(argc==6){
        check(std::string_view(argv[5])=="reads","Unknown history test mode");
        for(unsigned kind=0;kind<2;++kind){
            const auto plugin=std::filesystem::absolute(argv[2+kind]);
            independentLinearRead(plugin,root,kind==0);
            for(bool isolated:{false,true})disabledHistory(std::filesystem::absolute(argv[1]),plugin,root,kind==0,isolated);
        }
        return 0;
    }
    unsigned cases=0,samples=0;std::uint64_t maxAllocated=0,maxFreed=0;
    for(unsigned kind=0;kind<2;++kind)for(bool program:{false,true})for(bool isolated:{false,true}){
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};auto before=song(std::filesystem::absolute(argv[2+kind]),kind==0,program);auto after=before;
        after.patterns[0].notes[2].pitch.value=564.707394928;after.patterns[0].notes[2].velocity=.8;
        auto old=std::make_shared<RenderPlan>(compilePluginReplay(before,48000,{before.channels[0].id}));
        auto next=std::make_shared<RenderPlan>(compilePluginReplay(after,48000,{after.channels[0].id}));
        auto patch=preparePluginProgramPlanPatch(*old,next,0);check(patch && patch->safeUntil==3000,"Future prefix deadline incorrect");
        auto changed=preparePluginProgramPosition(old,0,before.channels[0],root,48000,1800,worker,1024,{},nullptr,true);
        auto reference=preparePluginProgramPosition(next,0,after.channels[0],root,48000,1800,worker,1024,{},nullptr,true);
        auto *identity=&changed->instrument();check(identity->logicalVoices()==2,"History test has no held overlapping voices");
        std::exception_ptr error;cw::probe::Allocations trace;
        auto compare=[&](unsigned frames,bool adopt){std::thread audio([&]{try{
            std::array<float,512> actual{},expected{},aBus{},bBus{};
            if(adopt){cw::probe::enter(&trace);const bool ready=changed->canAdoptNotePlan(*patch);if(ready)changed->adoptNotePlan(*patch);cw::probe::leave();
                check(ready && &changed->instrument()==identity && identity->logicalVoices()==2,"Plan adoption replaced DSP or held voices");check(!changed->canAdoptNotePlan(*patch),"Consumed plan patch accepted twice");}
            for(unsigned at=0;at<frames;){const auto count=int(std::min(127u,frames-at));cw::probe::enter(&trace);const bool ok=changed->render(actual.data(),count);cw::probe::leave();
                check(ok && reference->render(expected.data(),count),"Plan continuation render failed");
                for(int i=0;i<count*2;++i){check(std::isfinite(actual[i]) && std::abs(actual[i]-expected[i])<=3e-6,"Note-plan adoption changed phase, envelope, CC or automation");++samples;}
                for(std::size_t bus=0;bus<identity->outputBusCount();++bus){check(changed->copyOutputBus(bus,aBus.data(),count) && reference->copyOutputBus(bus,bBus.data(),count),"Adopted bus unavailable");for(int i=0;i<count*2;++i)check(std::abs(aBus[i]-bBus[i])<=3e-6,"Adopted auxiliary bus changed");}
                at+=count;
            }changed->stopProcessing();reference->stopProcessing();
        }catch(...){cw::probe::leave();error=std::current_exception();changed->stopProcessing();reference->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);};
        compare(1000,true);
        auto past=after;past.patterns[0].notes[0].pitch.value=220;auto pastPlan=std::make_shared<RenderPlan>(compilePluginReplay(past,48000,{past.channels[0].id}));
        auto late=preparePluginProgramPlanPatch(*next,pastPlan,0);check(late && late->safeUntil==0 && !changed->canAdoptNotePlan(*late),"Past DSP history was silently rewritten");
        auto sameValueCopy=std::make_shared<RenderPlan>(*next);auto stale=preparePluginProgramPlanPatch(*sameValueCopy,next,0);check(stale && !changed->canAdoptNotePlan(*stale),"Stale source plan identity accepted");
        auto lifetime=std::make_shared<RenderPlan>(*next);--lifetime->pluginProgramReceivers[0].retireAt;check(!preparePluginProgramPlanPatch(*next,lifetime,0),"Changed receiver lifetime accepted without preparation");
        auto malformed=std::make_shared<RenderPlan>(*next);malformed->pluginDispatch.back().index=SIZE_MAX;check(!preparePluginProgramPlanPatch(*next,malformed,0),"Malformed source dispatch accepted");
        compare(2200,false); // Includes the edited future onset and later automation.
        auto ready=preparePluginProgramPosition(old,0,before.channels[0],root,48000,3200,worker,1024,{},nullptr,true);
        auto readyPatch=preparePluginProgramPlanPatch(*old,next,0);check(readyPatch && !ready->canAdoptNotePlan(*readyPatch),"Already replayed loop-ready history accepted a future patch");
        check(!trace.allocations.load() && !trace.deallocations.load(),"Plan swap or continuation allocated/destroyed host C++ storage");
        maxAllocated=std::max(maxAllocated,trace.allocations.load());maxFreed=std::max(maxFreed,trace.deallocations.load());++cases;
    }
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool replace:{false,true}){
        const auto plugin=std::filesystem::absolute(argv[2+kind]);const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto before=song(plugin,kind==0,true);before.loopRange=true;before.loopStart=Beat(1500,24000);before.loopEnd=Beat(6000,24000);
        if(replace)before.automation.clear();
        auto after=before;
        if(replace){
            auto seed=makePlugin(plugin,48000,0,before.channels[0].pluginState);
            check(seed->sendMidiCC({2,7,47}),"Replacement preset CC failed");
            std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
            after.channels[0].pluginState=capturePluginState(*seed);
            check(after.channels[0].pluginState!=before.channels[0].pluginState,"Replacement preset did not change");
        }else{
            for(auto &e:after.patterns[0].midiControls)if(e.kind==MidiControlKind::ProgramChange)e.controller=3;
            MidiControlEvent changed;changed.id="boundary-cc";changed.channelId=after.channels[0].id;changed.midiChannel=2;changed.controller=7;changed.value=51;after.patterns[0].midiControls.insert(after.patterns[0].midiControls.begin(),changed);
        }
        const auto old=compilePlayback(before,48000),next=compilePlayback(after,48000);const auto replay=compileProgramClipReplayPlan(after,next,48000);
        std::vector<std::unique_ptr<IInstrument>> origins,oldOrigins,newOrigins;
        auto origin=[&](const auto &state){auto p=isolated?makeRemotePlugin(worker,plugin,48000,0,state,1024):makePlugin(plugin,48000,0,state);p->setOfflineRender(true);return p;};
        origins.push_back(origin(before.channels[0].pluginState));
        oldOrigins.push_back(origin(before.channels[0].pluginState));
        newOrigins.push_back(origin(after.channels[0].pluginState));
        auto replacement=replace?origin(after.channels[0].pluginState):nullptr;
        std::atomic<std::uint64_t> loopMode{1};
        EngineProgramSources source(before,old,origins,root,48000,true,loopMode,worker,1024),oldReference(before,old,oldOrigins,root,48000,true,loopMode,worker,1024),reference(after,next,newOrigins,root,48000,true,loopMode,worker,1024);
        auto *identity=source.source(0);
        check(identity && (replace || !source.prepareNoteUpdate(replay.plan,replay.prefixFrames)),"Changed full history was incorrectly accepted as a note-only patch");
        const auto automation=kind==0?0u:1002u;
        auto prepare=[&]{
            if(!replace)return source.prepareLoopUpdate(replay.plan,replay.prefixFrames);
            const std::array<IInstrument *,1> editable{replacement.get()};
            return source.prepareLoopUpdate(replay.plan,replay.prefixFrames,after.channels,editable,{},1);
        };
        if(!replace){
            check(source.setAutomationRead(0,automation,false),"Cannot establish disabled-read guard");
            auto disabled=prepare();check(bool(disabled),"Disabled history policy was not captured");disabled->reject();
            check(source.setAutomationRead(0,automation,true),"Cancelled disabled history did not release its read policy");
        }else{
            const std::array<IInstrument *,1> sameOrigin{origins[0].get()};
            bool rejected=false;
            try{(void)source.prepareLoopUpdate(replay.plan,replay.prefixFrames,after.channels,sameOrigin,{},1);}
            catch(const std::invalid_argument &){rejected=true;}
            check(rejected,"Replacement pool accepted the old editable instance");
        }
        auto cancelled=prepare();check(bool(cancelled),"Loop candidate not created");
        (void)source.pumpLoopUpdate(*cancelled);cancelled->reject();check(!source.tryAdoptLoopUpdate(*cancelled),"Cancelled loop candidate was adopted");
        auto update=prepare();check(bool(update) && !source.tryAdoptLoopUpdate(*update),"Incomplete loop pool was adopted");
        check(!source.setAutomationRead(0,automation,false),"Read policy changed under a pending loop replay");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(40);
        while(!source.pumpLoopUpdate(*update)){source.mainThreadTick();check(std::chrono::steady_clock::now()<deadline,"Full loop pool preparation timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        check(source.source(0)==identity,"Preparation replaced the live timeline wrapper");
        check(!source.tryAdoptLoopUpdate(*update),"Ready loop pool was adopted before the boundary");
        check(!oldReference.tryAdoptLoopUpdate(*update),"Foreign engine accepted a loop pool");
        // A pool handoff preserves audio already queued at the old loop end.
        // Independently replay that outgoing position instead of comparing its
        // latency prefix against a newly sought incoming loop position.
        auto outgoing=preparePluginProgramPosition(std::make_shared<const RenderPlan>(old),0,before.channels[0],root,48000,6000,worker,1024,{},nullptr,true,true);
        const auto pending=identity->latencyFrames();
        probe::Allocations trace;std::exception_ptr failure;unsigned compared=0;double changedAudio=0;
        auto compare=[&](EngineProgramSources &expected,unsigned from,unsigned frames,bool adopt,bool wrap){
            std::thread audio([&]{try{
                if(adopt){outgoing->endTimeline();probe::enter(&trace);const bool accepted=source.tryAdoptLoopUpdate(*update);probe::leave();check(accepted && !source.tryAdoptLoopUpdate(*update),"Ready loop pool adoption failed or repeated");}
                if(wrap){check(source.loop() && expected.loop(),"New loop pool spare was unavailable");}
                for(unsigned at=0;at<frames;){const auto count=int(std::min(127u,frames-at));std::array<float,254> actual{},wanted{},aBus{},bBus{};
                    source.source(0)->setEventProjectFrame(from+at);expected.source(0)->setEventProjectFrame(from+at);
                    probe::enter(&trace);source.source(0)->render(actual.data(),count);probe::leave();expected.source(0)->render(wanted.data(),count);
                    if(adopt){oldReference.source(0)->setEventProjectFrame(from+at);oldReference.source(0)->render(aBus.data(),count);check(!oldReference.takeProcessingError(),"Old-history audible contrast failed rendering");for(int i=0;i<count*2;++i)changedAudio=std::max(changedAudio,std::abs(double(aBus[i])-actual[i]));}
                    check(!source.takeProcessingError() && !expected.takeProcessingError(),"Boundary history render failed");
                    const auto prefix=adopt && at<pending?std::min(unsigned(count),pending-at):0u;std::array<float,254> queued{},queuedBus{};
                    if(prefix)check(outgoing->render(queued.data(),int(prefix)),"Independent outgoing latency replay failed");
                    for(int i=0;i<count*2;++i){const auto oracle=unsigned(i)<prefix*2?queued[i]:wanted[i];check(std::abs(actual[i]-oracle)<3e-6,"Boundary CC/Program replay differs from independent reference");++compared;}
                    for(std::size_t bus=0;bus<identity->outputBusCount();++bus){check(identity->copyOutputBus(bus,aBus.data(),count) && expected.source(0)->copyOutputBus(bus,bBus.data(),count),"Boundary output bus missing");if(prefix)check(outgoing->copyOutputBus(bus,queuedBus.data(),int(prefix)),"Outgoing latency bus missing");for(int i=0;i<count*2;++i){const auto oracle=unsigned(i)<prefix*2?queuedBus[i]:bBus[i];check(std::abs(aBus[i]-oracle)<3e-6,"Boundary output bus differs");}}
                    at+=count;
                }
                source.stopProcessing();expected.stopProcessing();outgoing->stopProcessing();if(adopt)oldReference.stopProcessing();
            }catch(...){probe::leave();failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);
        };
        compare(oldReference,0,6000,false,false);
        reference.seek(1500);oldReference.seek(1500);compare(reference,1500,4500,true,false);check(changedAudio>1e-4,"Full control history change was not audible");source.mainThreadTick();
        for(unsigned cycle=0;cycle<2;++cycle){compare(reference,1500,4500,false,true);source.mainThreadTick();reference.mainThreadTick();}
        if(replace){source.seek(1500);reference.seek(1500);compare(reference,1500,4500,false,false);}
        check(source.source(0)==identity && !trace.allocations && !trace.deallocations,"Boundary swap changed wrapper or allocated/freed in host callback");
        std::cout<<"PASS full loop pool kind="<<kind<<" isolated="<<isolated<<" replacement="<<replace<<" oldHistoryPreserved=1 ccProgramRebuilt=1 threeLoops=1 outputBuses=1 samples="<<compared<<" changedAudio="<<changedAudio<<" hotNewDelete=0\n";
        if(replace){
            enginePresetReplacement(before,after,root,worker);
            auto linearBefore=before,linearAfter=after;
            for(auto *song:{&linearBefore,&linearAfter}){
                song->clips[0].length=Beat(6);
                song->patterns[0].notes[0].duration=Beat(4);
            }
            enginePresetReplacement(linearBefore,linearAfter,root,worker,false);
            if(kind==0 && !isolated)enginePresetReplacement(linearBefore,linearAfter,root,worker,false,true);
            auto edited=linearAfter;
            auto addVolume=[&](const char *id,unsigned frame,unsigned value){
                MidiControlEvent e;e.id=id;e.channelId=edited.channels[0].id;e.midiChannel=2;
                e.at=Beat(frame,24000);e.controller=7;e.value=value;
                edited.patterns[0].midiControls.push_back(e);
            };
            addVolume("linear-replacement-volume-before",2200,33);
            addVolume("linear-replacement-volume-after",37500,84);
            editHeldAndFutureNote(edited.patterns[0]);
            auto &controls=edited.patterns[0].midiControls;
            std::stable_sort(controls.begin(),controls.end(),[](const auto &a,const auto &b){
                return a.at.value()<b.at.value();
            });
            enginePresetReplacement(linearBefore,edited,root,worker,false,false,1,false,1);
            if(kind==1){
                controls.back().controller=64;
                enginePresetReplacement(linearBefore,edited,root,worker,false,false,1,true,1);
            }
            const auto otherPlugin=std::filesystem::absolute(argv[3-kind]);
            auto partner=song(otherPlugin,kind!=0,true);
            auto &channel=partner.channels[0];
            auto &pattern=partner.patterns[0];
            auto &clip=partner.clips[0];
            channel.id="partner-channel";channel.pan=1;
            pattern.id="partner-pattern";clip.id="partner-clip";clip.patternId=pattern.id;clip.length=Beat(6);
            for(auto &note:pattern.notes){note.id+="-partner";note.channelId=channel.id;}
            for(auto &event:pattern.midiControls){event.id+="-partner";event.channelId=channel.id;}
            pattern.notes[0].duration=Beat(4);
            auto mixedBefore=linearBefore,mixedAfter=linearAfter;
            for(auto *project:{&mixedBefore,&mixedAfter}){
                project->channels[0].pan=-1;
                project->channels.push_back(channel);
                project->patterns.push_back(pattern);
                project->clips.push_back(clip);
            }
            auto mixedNotes=mixedAfter;
            editHeldAndFutureNote(mixedNotes.patterns[1]);
            enginePresetReplacement(mixedBefore,mixedNotes,root,worker,false,false,0,false,2);
            auto moveBefore=linearBefore,moved=linearAfter;
            moveBefore.loopRange=moved.loopRange=false;
            moved.clips[0].start=Beat(1,8);
            enginePresetReplacement(moveBefore,moved,root,worker,false,false,1,false,1,"move");
            auto trimmed=mixedAfter;
            trimmed.clips[1].sourceOffset=Beat(1,4);
            trimmed.clips[1].length=Beat(23,4);
            enginePresetReplacement(mixedBefore,trimmed,root,worker,false,false,2,false,2,"trim");
            MidiControlEvent partnerVolume;
            partnerVolume.id="linear-partner-volume";partnerVolume.channelId=channel.id;
            partnerVolume.midiChannel=2;partnerVolume.at=Beat(37500,24000);
            partnerVolume.controller=7;partnerVolume.value=42;
            mixedAfter.patterns[1].midiControls.push_back(partnerVolume);
            enginePresetReplacement(mixedBefore,mixedAfter,root,worker,false,false,2);
            if(kind==0){
                mixedAfter.patterns[1].midiControls.back().controller=64;
                enginePresetReplacement(mixedBefore,mixedAfter,root,worker,false,false,2,true);
            }
            auto nativeBefore=mixedBefore;
            auto &piano=nativeBefore.channels[1];
            piano.kind="sf2";piano.pluginState.clear();
            piano.asset=pathToUtf8(std::filesystem::absolute(argv[1]).parent_path()/
                "resources/soundfonts/UprightPianoKW-small.sf2");
            auto &nativePattern=nativeBefore.patterns[1];
            auto initialVolume=partnerVolume;
            initialVolume.id="native-initial-volume";initialVolume.at=Beat{};initialVolume.value=96;
            nativePattern.midiControls={initialVolume};
            auto nativeAfter=nativeBefore;
            nativeAfter.channels[0]=mixedAfter.channels[0];
            auto &futurePattern=nativeAfter.patterns[1];
            partnerVolume.controller=7;
            futurePattern.midiControls.push_back(partnerVolume);
            auto future=futurePattern.notes.front();
            future.id="native-future-note";future.start=Beat(38000,24000);future.duration=Beat(600,24000);
            futurePattern.notes.push_back(std::move(future));
            enginePresetReplacement(nativeBefore,nativeAfter,root,worker,false,false,0,false,0,"native-future");
            futurePattern.midiControls.front().value=43;
            enginePresetReplacement(nativeBefore,nativeAfter,root,worker,false,false,0,false,0,"sf2-history");
            if(kind==0 && !isolated)
                enginePresetReplacement(nativeBefore,nativeAfter,root,worker,false,true,0,false,0,"sf2-history");
            futurePattern.midiControls.front().value=96;
            for(auto *project:{&nativeBefore,&nativeAfter}){
                auto &sampler=project->channels[1];
                sampler.kind="sampler";
                sampler.asset=pathToUtf8(sample);
                sampler.sampler.rootHz=440;
                sampler.sampler.loop=true;
            }
            futurePattern.midiControls.back().at=Beat(36300,24000);
            enginePresetReplacement(nativeBefore,nativeAfter,root,worker,false,false,0,false,0,"sampler-close-cc");
            auto tempoBefore=nativeBefore,tempoAfter=nativeAfter;
            tempoBefore.patterns[1].notes=tempoAfter.patterns[1].notes;
            for(auto *project:{&tempoBefore,&tempoAfter}){
                auto &tempo=project->channels[1].sampler;
                tempo.tempoSync=true;
                tempo.sourceBpm=94;
                tempo.tempoVoices=8;
            }
            enginePresetReplacement(tempoBefore,tempoAfter,root,worker,false,false,0,false,0,"tempo-future-cc");
            auto &movedTempoNote=tempoAfter.patterns[1].notes.back();
            movedTempoNote.start=Beat(36900,24000);
            movedTempoNote.pitch.value=450;
            auto addedTempoNote=movedTempoNote;
            addedTempoNote.id="tempo-handoff-added-note";
            addedTempoNote.start=Beat(37850,24000);
            addedTempoNote.pitch.value=512;
            tempoAfter.patterns[1].notes.push_back(std::move(addedTempoNote));
            enginePresetReplacement(tempoBefore,tempoAfter,root,worker,false,false,0,false,0,"tempo-future-notes");
            auto &mix=tempoAfter.patterns[1].midiControls;
            mix.front().value=43;
            auto pan=mix.front(),expression=mix.front();
            pan.id="tempo-history-pan";pan.controller=10;pan.value=90;
            expression.id="tempo-history-expression";expression.controller=11;expression.value=84;
            mix.insert(mix.begin()+1,{pan,expression});
            enginePresetReplacement(tempoBefore,tempoAfter,root,worker,false,false,0,false,0,"tempo-history-mix");
            {
                auto gateBefore=tempoBefore,gateAfter=tempoBefore;
                gateAfter.channels[0]=tempoAfter.channels[0];
                for(auto *project:{&gateBefore,&gateAfter}){
                    auto &pattern=project->patterns[1];
                    auto shortNote=pattern.notes.front();shortNote.id="tempo-pedal-short-note";
                    shortNote.start=Beat(24,24000);shortNote.duration=Beat(192,24000);
                    shortNote.pitch.value=492;
                    pattern.notes.insert(pattern.notes.begin()+1,std::move(shortNote));
                }
                auto pedal=gateAfter.patterns[1].midiControls.front();
                pedal.id="tempo-history-pedal";pedal.controller=64;pedal.value=127;
                pedal.at=Beat(128,24000);
                gateAfter.patterns[1].midiControls.push_back(pedal);
                pedal.id="tempo-history-pedal-release";pedal.value=0;pedal.at=Beat(38100,24000);
                gateAfter.patterns[1].midiControls.push_back(pedal);
                enginePresetReplacement(gateBefore,gateAfter,root,worker,false,false,0,false,0,"tempo-history-gate");
                if(kind==0 && !isolated)
                    enginePresetReplacement(gateBefore,gateAfter,root,worker,false,true,0,false,0,"tempo-history-gate");
            }
            {
                auto notesAfter=tempoBefore;
                notesAfter.channels[0]=tempoAfter.channels[0];
                auto &notes=notesAfter.patterns[1].notes;
                notes.front().start=Beat(48,24000);
                notes.front().pitch.value=470;
                notes.front().velocity=.4;
                notes.back().start=Beat(37600,24000);
                enginePresetReplacement(tempoBefore,notesAfter,root,worker,false,false,0,false,0,"tempo-history-note");
                if(kind==0 && !isolated){
                    notes.back().start=Beat(35000,24000);
                    enginePresetReplacement(tempoBefore,notesAfter,root,worker,false,false,0,false,0,"tempo-history-note",true);
                }
            }
            if(kind==0){
                futurePattern.midiControls.back().at=Beat(36000,24000);
                enginePresetReplacement(nativeBefore,nativeAfter,root,worker,false,false,0,false,0,"sampler-early-cc",true);
            }
            futurePattern.midiControls.front().value=43;
            futurePattern.midiControls.back().at=Beat(37500,24000);
            enginePresetReplacement(nativeBefore,nativeAfter,root,worker,false,false,0,false,0,"sampler-history");
            if(kind==0){
                auto third=nativeBefore.channels[1];
                third.id="mixed-history-piano";third.kind="sf2";
                third.asset=pathToUtf8(std::filesystem::absolute(argv[1]).parent_path()/
                    "resources/soundfonts/UprightPianoKW-small.sf2");
                auto thirdPattern=nativeBefore.patterns[1];
                thirdPattern.id="mixed-history-piano-pattern";
                for(auto &n:thirdPattern.notes){n.id+="-piano";n.channelId=third.id;}
                for(auto &e:thirdPattern.midiControls){e.id+="-piano";e.channelId=third.id;}
                auto thirdClip=nativeBefore.clips[1];
                thirdClip.id="mixed-history-piano-clip";thirdClip.patternId=thirdPattern.id;
                for(auto *project:{&nativeBefore,&nativeAfter}){
                    project->channels.push_back(third);
                    project->patterns.push_back(thirdPattern);
                    project->clips.push_back(thirdClip);
                }
                auto futureVolume=partnerVolume;
                futureVolume.id="mixed-history-piano-future-volume";
                futureVolume.channelId=third.id;
                nativeAfter.patterns.back().midiControls.push_back(futureVolume);
                enginePresetReplacement(nativeBefore,nativeAfter,root,worker,false,false,0,false,0,"sampler-history-mixed");
            }
        }
    }
    std::cout<<"PASS history note plans: "<<cases<<" CLAP/VST3 plain/Program native/isolated cases, "<<samples<<" interleaved sample comparisons, per-bus continuation, held/pedal/tail preservation, stale/past/lifetime/ready rejection; host new="<<maxAllocated<<" delete="<<maxFreed<<'\n';return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
