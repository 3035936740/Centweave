// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "platform/MiniaudioBackend.h"
#include "engine/EngineProgramSources.h"
#include "engine/PlaybackCompiler.h"
#include <condition_variable>
#include <mutex>
#include <future>
#include "engine/ProgramHandoffGate.h"
#include "plugins/PluginHost.h"
#include "plugins/NativeSourceStaging.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include "core/PatternClone.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
using namespace cw;
static void check(bool b,const char *m){if(!b)throw std::runtime_error(m);}
static void close(float value,double expected,const char *m){if(!std::isfinite(value) || std::abs(value-expected)>3e-6){std::cerr<<m<<" actual="<<value<<" expected="<<expected<<'\n';throw std::runtime_error(m);}}
enum class TailFixture { None, TestPlugin, Steinberg, Dexed };
static void extendDexedRelease(IInstrument &source){
    const auto parameters=source.parameters();
    for(unsigned op=1;op<=6;++op){
        const auto name="OP"+std::to_string(op)+" EG RATE 4";
        const auto parameter=std::ranges::find_if(parameters,[&](const auto &p){return p.name==name;});
        check(parameter!=parameters.end(),"Dexed release parameter unavailable");
        source.setParameter(parameter->id,.35);
    }
}
static Document document(const std::filesystem::path &path,bool clap,TailFixture tailFixture=TailFixture::None){
    const bool steinberg=tailFixture==TailFixture::Steinberg;
    const bool dexed=tailFixture==TailFixture::Dexed;
    const auto midiChannel=(steinberg || dexed)?0u:tailFixture==TailFixture::TestPlugin && !clap?11u:2u;
    auto seed=makePlugin(path,48000,0,{});
    if(steinberg){
        check(seed->supportsLivePitch() && seed->supportsPressure() && seed->supportsBrightness() &&
              seed->midiCCCapabilities().supports(0,7),"Real VST3 lacks a required expression or volume control");
        const auto parameters=seed->parameters();
        const std::pair<std::string_view,double> settings[]{
            {"Noise Volume",0},{"Triangle Volume",0},{"Square Volume",0},{"Sinus Volume",.6},
            {"Master Volume",.32},{"Filter Frequency",.5},{"Frequency Mod Depth",.9},{"Filter Q",0},
            {"Release Time",.05}
        };
        for(const auto &[name,value]:settings){
            const auto item=std::ranges::find_if(parameters,[&](const auto &p){return p.name==name;});
            check(item!=parameters.end(),"Unexpected parameter list for Steinberg Note Expression Synth");
            seed->setParameter(item->id,value);
        }
    }else if(dexed){
        check(seed->midiProgramCapabilities().supports(0,31) && seed->midiCCCapabilities().supports(0,7),
              "Dexed fixture lacks channel 1 Program Change or CC7");
        extendDexedRelease(*seed);
    }else if(tailFixture==TailFixture::TestPlugin && !clap){
        seed->setParameter(1002,.75); // Keep the runtime fixture at its initial latency.
        seed->setParameter(1013,.3125); // Activate the native tuning expression.
    }
    check(seed->sendMidiCC({midiChannel,7,127}),"Engine seed CC failed");std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.automation.clear();d.loopRange=false;d.masterGain=1;d.mixer.assign(3,MixerStrip{});
    auto &c=d.channels[0];c.kind=clap?"clap":"vst3";c.asset=pathToUtf8(path);c.preset=0;c.pluginState=capturePluginState(*seed);c.mixer=0;c.gain=1;c.pan=0;c.pluginOutputRoutes={1,2};
    if(steinberg || dexed)c.pluginOutputRoutes={1};
    else if(tailFixture==TailFixture::TestPlugin && !clap)c.pluginOutputRoutes={1,-1,-1};
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
    for(unsigned i=0;i<2;++i){Note n;n.id="engine-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=midiChannel;n.velocity=1;n.pitch.value=i?440*std::exp2(32./1200):440;n.start=Beat(i?100:0,24000);n.duration=Beat(i?300:200,24000);p.notes.push_back(n);}
    if(steinberg || dexed)p.pluginInputStates.push_back({c.id,c.kind,c.asset,c.preset,c.pluginState,{}});
    else{
        MidiControlEvent e;e.id="engine-program";e.channelId=c.id;e.midiChannel=midiChannel;e.kind=MidiControlKind::ProgramChange;e.controller=clap?127:7;e.at=Beat(100,24000);p.midiControls.push_back(e);
    }
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(8000,24000);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
    AutomationLane a;a.id="engine-gain";a.channelId=c.id;a.parameter=clap?"plugin:0":"plugin:1002";a.step=true;a.points={{"start",Beat{},.5},{"tail",Beat(300,24000),.75}};d.automation.push_back(a);return d;
}
static double wave(int t,bool clap,bool mixed=false){
    const double g=t<300?.5:.75;if(t<0)return 0;double value=0;
    if(clap){
        auto note=[&](int start,int end,double hz,double amp){if(t<start || t>=end+64)return 0.;return amp*g*(t<end?1:(end+64-t)/64.)*std::sin(2*std::numbers::pi*hz*(t-start)/48000.+std::numbers::pi);};
        value=note(0,200,440,.02)+note(100,400,440*std::exp2(32./1200),.06);
    // The additional ordinary Clip owns a baseline receiver. The controlled
    // Clip also has its own initially selected receiver until frame 100;
    // the VST3 fixture emits DC even without held notes. Its declared tail
    // plus PDC ends at musical frame 228. Include that independent source.
    }else{if(mixed && t<228)value+=.1*g;if(t<328)value+=(.1+(t<200?.01:0))*g;if(t>=100)value+=(.1+(t<400?.01:0))*g+.003;}
    return value;
}

static void boundaryHistory(const std::filesystem::path &app,const std::filesystem::path &plugin,const std::filesystem::path &root,bool clap,bool isolated,bool permitted,bool first=false,bool disabled=false,unsigned manual=0,bool curves=false,unsigned topology=0,bool stopDuringDrain=false,unsigned structural=0,bool undoReroute=false,bool pedalDrain=false,bool naturalDrain=false,bool longRelease=false,unsigned dynamicRelease=0,TailFixture tailFixture=TailFixture::None){
    const bool steinberg=tailFixture==TailFixture::Steinberg;
    const bool dexed=tailFixture==TailFixture::Dexed;
    const bool realTail=steinberg || dexed;
    const bool combinedTail=tailFixture!=TailFixture::None;
    const bool recordingDrain=pedalDrain || naturalDrain;
    constexpr unsigned dexedWraps=8,dexedLoopStart=128,dexedLoopEnd=8192;
    const bool crossTrack=structural==2 || structural==3, repeatTopology=structural==4;
    const bool firstDrain=first && structural==5;
    const bool longLoop=crossTrack || repeatTopology;
    const unsigned loopStartFrame=dexed?dexedLoopStart:100,loopEndFrame=dexed?dexedLoopEnd:longLoop?24000:8000;
    const unsigned renderFrames=dexed?dexedLoopEnd+dexedWraps*(dexedLoopEnd-dexedLoopStart):undoReroute?150000:longLoop?73000:40000,publicationAnchor=dexed?128:127;
    const unsigned releaseAfterSeam=dexed?renderFrames:realTail?40000:dynamicRelease?dynamicRelease:longRelease?9976:naturalDrain?40:64;
    auto before=document(plugin,clap,tailFixture);before.loopRange=true;before.loopStart=Beat(loopStartFrame,24000);before.loopEnd=Beat(loopEndFrame,24000);
    if(dexed)before.clips.front().length=Beat(renderFrames+256,24000);
    if(manual || curves){before.patterns[0].notes.resize(1);before.patterns[0].notes[0].duration=Beat(7000,24000);}
    if(firstDrain)before.patterns[0].notes[0].duration=Beat(8000,24000);
    if(recordingDrain){
        auto &pattern=before.patterns[0];
        pattern.notes.resize(1);
        pattern.notes.front().start=Beat(loopEndFrame-(dexed?4096:500),24000);
        pattern.notes.front().duration=Beat(dexed?3968:naturalDrain?476:300,24000);
        if(!realTail)
            pattern.midiControls.push_back({"boundary-damper",Beat(loopEndFrame-650,24000),
                before.channels[0].id,pattern.notes.front().midiChannel,64,naturalDrain?0u:127u,false});
        before.automation.clear();
    }
    const auto assignTailControls=[clap,steinberg,dexed](Document &project,bool next){
        auto &pattern=project.patterns[0];
        auto &note=pattern.notes.front();
        if(!dexed){
            note.pitchCurve={{Beat{},steinberg?0.:next?-34.:18.},{Beat(137,24000),next?-86.:73.}};
            note.pressureCurve={{Beat{},next?.77:.21},{Beat(103,24000),next?.87:.37}};
            note.brightnessCurve={{Beat{},next?.69:.29},{Beat(131,24000),next?.91:.42}};
        }
        for(auto &event:pattern.midiControls)
            if(event.kind==MidiControlKind::ProgramChange)event.controller=clap?(next?23:127):(next?3:7);
        if(dexed && next){
            MidiControlEvent program;
            program.id="dexed-program-change";
            program.at=Beat(64,24000);
            program.channelId=note.channelId;
            program.midiChannel=note.midiChannel;
            program.kind=MidiControlKind::ProgramChange;
            program.controller=31;
            pattern.midiControls.push_back(program);
        }
        pattern.midiControls.insert(pattern.midiControls.begin(),
            {"tail-combined-volume",Beat{},note.channelId,note.midiChannel,7,next?56u:96u,false});
    };
    if(combinedTail)assignTailControls(before,false);
    if(topology==4){
        before.loopStart=Beat{};before.patterns[0].midiControls.clear();before.patterns[0].notes[0].duration=Beat(20000,24000);
        auto note=before.patterns[0].notes[0];note.id="global-second-channel";note.midiChannel=3;note.start=Beat(700,24000);before.patterns[0].notes.push_back(note);
        auto clip=before.clips[0];clip.id="global-overlapping-clip";clip.start=Beat(500,24000);clip.length=Beat(7500,24000);before.clips.push_back(clip);
    }
    if(topology==1 || topology==4)before.automation.clear();
    if(topology==3){auto second=before.automation[0];second.id="extra-binding";second.parameter=clap?"plugin:1":"plugin:1001";second.points={{"extra-value",Beat{},.2}};before.automation.push_back(second);}
    if(crossTrack){
        before.clips[0].length=Beat(1600,24000);
        auto second=before.channels[0];second.id="second-plugin-track";second.gain=.65;second.pluginOutputRoutes={2,1};
        before.channels.push_back(second);
        auto anchor=before.patterns[0];renewPatternIds(anchor);retargetPattern(anchor,second);
        auto anchorClip=before.clips[0];anchorClip.id="second-plugin-anchor";anchorClip.patternId=anchor.id;
        anchorClip.channelId=second.id;anchorClip.start=Beat(4500,24000);
        if(structural==2){before.patterns.push_back(std::move(anchor));before.clips.push_back(anchorClip);}
        auto shared=before.clips[0];shared.id="unmoved-shared-plugin-clip";shared.start=Beat(6700,24000);
        before.clips.push_back(shared);
    }
    if(repeatTopology){
        before.clips[0].repeat=true;before.clips[0].loopLength=Beat(1400,24000);
        before.clips[0].length=Beat(5200,24000);
    }
    auto after=before;
    if(repeatTopology)after.clips[0].loopLength=Beat(950,24000);
    if(topology==1 || topology==4){auto lane=document(plugin,clap).automation[0];after.automation.push_back(lane);}
    if(curves){after.automation[0].step=false;after.automation[0].points={{"curve-initial",Beat{},.18},{"curve-ramp",Beat(2500,24000),.62},{"curve-end",Beat(7000,24000),.31}};}
    else if(structural && !repeatTopology && !firstDrain){
        after.clips[0].start=Beat(1200,24000);
        if(crossTrack){
            auto clone=after.patterns[0];renewPatternIds(clone);retargetPattern(clone,after.channels[1]);
            after.clips[0].patternId=clone.id;after.clips[0].channelId=after.channels[1].id;
            after.patterns.push_back(std::move(clone));
        }
    }else if(!repeatTopology && !recordingDrain){if(first)before.patterns[0].midiControls.clear();after.patterns[0].midiControls[0].controller=clap?23:3;
        MidiControlEvent cc;cc.id="boundary-volume";cc.channelId=after.channels[0].id;cc.midiChannel=2;cc.kind=MidiControlKind::Controller;cc.controller=7;cc.value=51;cc.at=Beat{};after.patterns[0].midiControls.insert(after.patterns[0].midiControls.begin(),cc);}
    if(topology==2)after.automation.clear();
    if(topology==3)std::swap(after.automation[0],after.automation[1]);
    if(recordingDrain){
        after=before;
        if(combinedTail){
            auto &pattern=after.patterns[0];
            pattern.notes.front().start=Beat(dexed?640:300,24000);
            pattern.notes.front().duration=Beat(dexed?768:320,24000);
            std::erase_if(pattern.midiControls,[](const auto &event){return event.id=="tail-combined-volume";});
            assignTailControls(after,true);
        }else{
            after.patterns[0].notes.clear();
            after.patterns[0].midiControls.back().value=0;
        }
    }
    const unsigned cycleFrames=topology==4?loopEndFrame:loopEndFrame-loopStartFrame;
    const auto worker=isolated?app:std::filesystem::path{};
    auto referenceBefore=before;if(manual && !first){referenceBefore.automation[0].points.back().at=Beat(100,24000);referenceBefore.automation[0].points.back().value=.23;}
    if(realTail){
        // Keep the old MIDI scope open so the reference renders the native
        // release even when the plugin reports zero tail frames.
        referenceBefore.clips.front().length=Beat(renderFrames+256,24000);
    }
    auto engineStorage=std::make_unique<AudioEngine>();
    auto oldStorage=std::make_unique<AudioEngine>();
    auto newStorage=std::make_unique<AudioEngine>();
    auto &engine=*engineStorage,&oldReference=*oldStorage,&newReference=*newStorage;
    for(auto *e:{&engine,&oldReference,&newReference})e->setLoop(true);
    if(recordingDrain)oldReference.setLoop(false);
    if(!dexed)engine.prepare(before,root,48000,false,worker,1024);
    oldReference.prepare(referenceBefore,root,48000,false,worker,1024);auto referenceAfter=after;if(manual){referenceAfter.automation[0].points.back().at=Beat(100,24000);referenceAfter.automation[0].points.back().value=.23;}if(disabled)for(auto &lane:referenceAfter.automation)lane.points.clear();newReference.prepare(referenceAfter,root,48000,false,worker,1024);
    if(steinberg){
        check(!engine.instrument(0)->tailFrames(),"Steinberg release must be handled as unknown");
        std::cout<<"STEINBERG recording release, isolated="<<isolated<<" hostTailFrames=unknown"<<std::endl;
    }
    std::unique_ptr<AudioEngine> oldProgramReference;
    if(dexed){
        auto withoutProgramChange=referenceAfter;
        std::erase_if(withoutProgramChange.patterns.front().midiControls,
            [](const auto &event){return event.kind==MidiControlKind::ProgramChange;});
        oldProgramReference=std::make_unique<AudioEngine>();
        oldProgramReference->setLoop(true);
        oldProgramReference->prepare(withoutProgramChange,root,48000,false,worker,1024);
        oldProgramReference->setMidiLoopRecording(true);
        oldProgramReference->seek(loopStartFrame);
    }
    if(combinedTail){
        newReference.setMidiLoopRecording(true);
        newReference.seek(loopEndFrame-cycleFrames);
    }
    std::array<std::vector<float>,3> dexedReferencePcm;
    if(dexed){
        // Render the three independent references in advance so only the
        // live DUT competes with its own control-owner refill deadlines.
        const auto capture=[&](AudioEngine &source,unsigned begin,std::vector<float> &pcm){
            pcm.resize(2*renderFrames);
            for(unsigned at=begin;at<renderFrames;at+=128){
                source.mainThreadTick();
                const auto count=std::min(128u,renderFrames-at);
                source.process(pcm.data()+2*at,count);
                if(source.takePluginProcessingError())throw std::runtime_error(
                    "Dexed independent reference at "+std::to_string(at)+": "+source.processingErrorReason());
                if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }
            source.stopProcessing();
            source.releasePrepared();
        };
        capture(oldReference,0,dexedReferencePcm[0]);
        capture(newReference,loopEndFrame,dexedReferencePcm[1]);
        capture(*oldProgramReference,loopEndFrame,dexedReferencePcm[2]);
        oldProgramReference.reset();
        engine.prepare(before,root,48000,false,worker,1024);
        check(!engine.instrument(0)->tailFrames(),"Dexed release must have an unknown length");
    }
    if(disabled){check(engine.setParameterAutomationRead(0,clap?0:1002,false) && oldReference.setParameterAutomationRead(0,clap?0:1002,false),"Cannot disable initial source automation");}
    // Before first adoption the ordinary recording source releases (rather
    // than kills) loop-end keys. Its independent old reference must use the
    // same tail policy. The fresh replay pool is compared to a fresh-loop
    // reference after the explicitly bounded first-handoff release tails.
    if(first || topology==4 || firstDrain)oldReference.setMidiLoopRecording(true);
    // The ordinary reference has no program changes to trigger a pool.
    // Capture its first cycle including the latency drain. Each prepared
    // global receiver starts fresh, without the ordinary synth's old tails.
    std::vector<float> globalCycle;
    if(first && topology==4){
        newReference.setMidiLoopRecording(true);
        globalCycle.resize(2*cycleFrames);
    }
    engine.setMidiLoopRecording(!structural);check(engine.supportsPluginLoopPublication(0),"Existing plugin pool not available for boundary publication");
    const auto identity=engine.renderInstrument(0);const auto latency=engine.latencyFrames();
    const auto *secondIdentity=crossTrack?engine.renderInstrument(1):nullptr;
    std::shared_ptr<EngineProgramLoopUpdate> observedLoop;std::atomic<bool> dropObserved=false,ownerDropped=false;bool checkedDrainOwnership=false;
    std::atomic<bool> paused=false,resume=false,done=false;
    struct RerouteEdit {
        std::atomic<bool> paused=false,resume=false;
        std::shared_ptr<EngineProgramLoopUpdate> publication;
        unsigned anchor=UINT_MAX,appliedAt=UINT_MAX;
        std::uint64_t deferrals=0;
    };
    std::array<RerouteEdit,2> rerouteEdits;
    constexpr unsigned editLead=6000;
    std::exception_ptr failure;cw::probe::Allocations allocations;unsigned compared=0;std::uint64_t handoffDeferrals=0;
    std::thread audio([&]{try{
        std::array<float,256> actual{},oldPcm{},newPcm{},oldProgramPcm{};bool adopted=false;unsigned selected=1,settleUntil=0,adoptedAt=UINT_MAX;std::size_t nextEdit=0;
        double outgoingTailPeak=0,outgoingAfterSecondWrap=0,maximumError=0;
        unsigned overlap=0,seamSamples=0,secondWrapSamples=0;
        double seamError=0,secondWrapError=0,preSeamError=0,preSeamLivePeak=0,preSeamReferencePeak=0;
        std::array<double,dexedWraps> programDifferences{};
        const auto pendingFrames=latency;
        for(unsigned total=0;total<renderFrames;){
            if(total>=loopEndFrame && (total-loopEndFrame)%cycleFrames==0 && !adopted)selected=permitted?0:1;
            const auto boundary=total<loopEndFrame?loopEndFrame:loopEndFrame+((total-loopEndFrame)/cycleFrames+1)*cycleFrames;
            auto *edit=undoReroute && nextEdit<rerouteEdits.size()?&rerouteEdits[nextEdit]:nullptr;
            // The SDK synth smooths expression once per process block. Align
            // reference and live blocks relative to each musical loop.
            const auto quantum=dexed?128u:steinberg?20u:127u;
            const auto count=std::min({quantum-(realTail?total%quantum:0u),renderFrames-total,boundary-total,total<publicationAnchor?publicationAnchor-total:renderFrames-total,
                edit && total<edit->anchor?edit->anchor-total:renderFrames-total});
            cw::probe::enter(&allocations);engine.process(actual.data(),count);cw::probe::leave();
            if(dexed){
                std::copy_n(dexedReferencePcm[0].data()+2*total,2*count,oldPcm.data());
                std::copy_n(dexedReferencePcm[1].data()+2*total,2*count,newPcm.data());
                std::copy_n(dexedReferencePcm[2].data()+2*total,2*count,oldProgramPcm.data());
            }else{
                oldReference.process(oldPcm.data(),count);
                if(!combinedTail || total>=loopEndFrame)newReference.process(newPcm.data(),count);
                if(!globalCycle.empty())for(unsigned i=0;i<count*2;++i){
                    const auto frame=total+i/2;
                    if(frame<pendingFrames)continue;
                    const auto local=frame-pendingFrames;
                    auto &sample=globalCycle[2*(local%cycleFrames)+i%2];
                    if(local<cycleFrames)sample=newPcm[i];
                    else newPcm[i]=sample;
                }
            }
            for(auto *source:{&engine,&oldReference,&newReference})
                if((!dexed || source==&engine) && source->takePluginProcessingError())throw std::runtime_error(
                    std::string(source==&engine?"Live":source==&oldReference?"Old reference":"New reference")+
                    " boundary processing at "+std::to_string(total)+": "+source->processingErrorReason());
            if(!adopted && observedLoop && observedLoop->adopted()){
                check(permitted && total>=loopEndFrame && (total-loopEndFrame)%cycleFrames==0,"History adopted away from a permitted boundary");
                adopted=true;adoptedAt=total;if(edit)edit->anchor=total+editLead;selected=2;settleUntil=total+4096;
                if(recordingDrain)check(adoptedAt==loopEndFrame,"Recording handoff missed the first reference seam");
                handoffDeferrals=observedLoop->handoffDeferrals();dropObserved.store(true,std::memory_order_release);
                if(!first && pendingFrames>count){
                    // Pause before draining, let the owner release its outside
                    // handle/reclaim the plan, then resume queued audio intact.
                    engine.stopProcessing();if(!dexed){oldReference.stopProcessing();newReference.stopProcessing();}
                    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    while(!ownerDropped.load(std::memory_order_acquire)){check(std::chrono::steady_clock::now()<until,"Control owner did not release the external handoff handle");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
                }
            }
            if(edit && total>=edit->anchor && edit->publication && edit->publication->adopted()){
                edit->deferrals=edit->publication->handoffDeferrals();
                const auto previous=nextEdit?rerouteEdits[nextEdit-1].appliedAt:adoptedAt;
                const auto expected=previous+cycleFrames;
                check(total==expected || (total==expected+cycleFrames && edit->deferrals),
                    "Reroute history missed the next boundary without a control-owner deferral");
                edit->appliedAt=total;
                if(++nextEdit<rerouteEdits.size())rerouteEdits[nextEdit].anchor=total+editLead;
            }
            // First construction carries editable-source release tails. Full
            // replacement instead preserves every already-queued old sample,
            // then switches to the independently replayed new plan.
            if(firstDrain && adopted && total<adoptedAt+pendingFrames)
                for(unsigned i=0;i<std::min(count,adoptedAt+pendingFrames-total)*2;++i)
                    close(actual[i],oldPcm[i],"First pool erased queued ordinary source audio");
            if((!first || !adopted || total>=settleUntil) && (!manual || total<127 || total>=127+latency+128))for(unsigned i=0;i<count*2;++i){
                const auto frame=total+i/2;
                bool newPlan=adopted && (first || frame>=adoptedAt+pendingFrames);
                for(std::size_t j=0;j<nextEdit;++j)if(frame>=rerouteEdits[j].appliedAt+pendingFrames)newPlan=j==1;
                // The multibus fixture scales its auxiliary port by loop
                // transport. Combined with its main port this is 7/6 of the
                // linear reference on either side, including queued audio.
                const double outgoing=recordingDrain && clap && !dexed?oldPcm[i]*(7./6):oldPcm[i];
                double expected=newPlan?newPcm[i]:outgoing;
                if(recordingDrain && newPlan && frame<adoptedAt+pendingFrames+releaseAfterSeam){
                    outgoingTailPeak=std::max(outgoingTailPeak,std::abs(outgoing));
                    if(combinedTail && std::abs(outgoing)>1e-4 && std::abs(newPcm[i])>1e-4)++overlap;
                    if(frame>=adoptedAt+cycleFrames+pendingFrames)
                        outgoingAfterSecondWrap=std::max(outgoingAfterSecondWrap,std::abs(outgoing));
                    expected+=outgoing;
                }
                if(dexed){
                    if(newPlan){
                        auto &difference=programDifferences[(frame-adoptedAt-pendingFrames)/cycleFrames];
                        difference=std::max(difference,std::abs(double(newPcm[i])-oldProgramPcm[i]));
                    }
                    else if(frame>=4096){
                        preSeamError=std::max(preSeamError,std::abs(actual[i]-expected));
                        preSeamLivePeak=std::max(preSeamLivePeak,std::abs(double(actual[i])));
                        preSeamReferencePeak=std::max(preSeamReferencePeak,std::abs(outgoing));
                    }
                }
                if(realTail)check(std::isfinite(actual[i]) && std::isfinite(expected),"Non-finite Steinberg PCM");
                if(realTail && newPlan){
                    const auto local=frame-(adoptedAt+pendingFrames);
                    if(local<200){
                        if(std::abs(outgoing)>1e-4)++seamSamples;
                        seamError=std::max(seamError,std::abs(actual[i]-expected));
                    }
                    if(local>=cycleFrames && local<cycleFrames+200 && std::abs(outgoing)>1e-4){
                        ++secondWrapSamples;
                        secondWrapError=std::max(secondWrapError,std::abs(actual[i]-expected));
                    }
                }
                if(!realTail && std::abs(actual[i]-expected)>3e-6)
                    std::cerr<<"History mismatch at "<<frame<<" latency="<<latency<<" adopted="<<adoptedAt
                             <<" permitted="<<permitted<<" first="<<first<<" manual="<<manual<<" actual="<<actual[i]<<" expected="<<expected<<" old="<<oldPcm[i]<<" new="<<newPcm[i]<<"\n";
                if(combinedTail)maximumError=std::max(maximumError,std::abs(actual[i]-expected));
                if(!realTail)close(actual[i],expected,"History transition differs from independent old/new engines");
                ++compared;
            }
            total+=count;
            if(stopDuringDrain && adopted && ownerDropped.load(std::memory_order_acquire))break;
            if(total==publicationAnchor){paused=true;while(!resume.load())std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            if(undoReroute && nextEdit<rerouteEdits.size() && total==rerouteEdits[nextEdit].anchor){
                auto &next=rerouteEdits[nextEdit];next.paused=true;
                while(!next.resume.load())std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(longLoop && isolated?5:3));
        }
        if(undoReroute)check(nextEdit==rerouteEdits.size() && renderFrames-rerouteEdits.back().appliedAt>pendingFrames,
            "Undo and redo did not both adopt and drain");
        if(adopted!=permitted)std::cerr<<"HISTORY_ADOPTION manual="<<manual<<" clap="<<clap<<" isolated="<<isolated<<" pending="<<engine.playbackUpdatePending()<<" rejected="<<engine.takePlanRejection()<<" selected="<<selected<<std::endl;
        check(adopted==permitted,"Ready history was not adopted at an eligible boundary, or revoked history played");
        if(recordingDrain){
            if(dexed)std::cout<<"DEXED wraps="<<1+(renderFrames-1-loopEndFrame)/cycleFrames
                              <<" program PCM difference="<<*std::ranges::min_element(programDifferences)
                              <<" seamError="<<seamError<<" secondWrapError="<<secondWrapError
                              <<" maxPcmError="<<maximumError<<" oldPeak="<<outgoingTailPeak
                              <<" preSeamError="<<preSeamError<<" preSeamLivePeak="<<preSeamLivePeak
                              <<" preSeamReferencePeak="<<preSeamReferencePeak<<std::endl;
            check(outgoingTailPeak>1e-4,"Outgoing recording tail was silent in the independent reference");
            if(longRelease)check(outgoingAfterSecondWrap>1e-4,"Expected an audible tail beyond the second wrap");
            if(combinedTail)check(overlap>1000,"Original release and replacement audio never overlapped");
            if(steinberg){
                std::cout<<"STEINBERG tail windows firstSamples="<<seamSamples<<" firstError="<<seamError
                         <<" secondSamples="<<secondWrapSamples<<" secondError="<<secondWrapError<<std::endl;
                check(seamSamples>=300 && secondWrapSamples>=300 && seamError<=3e-6 && secondWrapError<=3e-6,
                      "Steinberg release must match the old reference across both wraps");
                // Expression smoothing inside the third-party synth depends on the process boundaries.
                check(maximumError<=1e-5,"Mixed Steinberg PCM differs from the independent reference");
            }
            if(dexed){
                constexpr double sampleStep=1./32768;
                check(preSeamLivePeak>.01 && preSeamReferencePeak>.01 && preSeamError<=sampleStep+1e-6,
                      "Dexed outgoing note did not match its independent reference before publication");
                check(std::ranges::all_of(programDifferences,[](double difference){return difference>1e-4 && difference<2.;}),
                      "Dexed Program Change did not produce a valid new timbre on every wrap");
                check(seamSamples>=300 && secondWrapSamples>=300 &&
                      seamError<=sampleStep+1e-6 && secondWrapError<=sampleStep+1e-6 && maximumError<=4*sampleStep,
                      "Dexed release and Program Change must match both references across the two wraps");
            }
            std::cout<<"RECORDING_TAIL peak="<<outgoingTailPeak<<" isolated="<<isolated
                     <<" naturalRelease="<<naturalDrain<<" afterSecondWrap="<<outgoingAfterSecondWrap
                     <<" overlapSamples="<<overlap<<" maxPcmError="<<maximumError<<"\n";
        }
    }catch(...){failure=std::current_exception();}engine.stopProcessing();if(!dexed){oldReference.stopProcessing();newReference.stopProcessing();}done=true;});
    try{
        while(!paused.load() && !done.load())std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(paused.load(),"Audio did not reach publication anchor");
        if(first && manual)check(oldReference.setParameterAutomationRead(0,clap?0:1002,false),"Old reference did not hold parameter Read");
        if(manual==2){const std::array<std::pair<std::uint32_t,double>,1> values{{{clap?0u:1002u,.23}}};check(engine.previewTimelineParameters(0,values),"Cannot queue ordinary Write batch before first pool");}
        else if(manual)check(engine.previewTimelineRead(0,clap?0:1002,false) && engine.previewTimelineParameter(0,clap?0:1002,.23,true),"Cannot queue held manual value before pool preparation");
        const auto context=engine.playbackCompileContext();
        if(curves){
            check(!compilePlaybackChange(before,after,context,false),"Curve replay entered unsafe mid-loop note patch");
            auto invalid=after;
            if(!invalid.automation.empty()){invalid.automation[0].parameter="plugin:4294967295";check(!compilePlaybackChange(before,invalid,context,true),"Invalid parameter bypassed native binding validation");}
        }
        auto update=compilePlaybackChange(before,after,context,true);
        if(structural && update)update->loopPublication=std::make_shared<LoopPlaybackPublication>();
        if(topology==4)check(update && update->programReplay && update->programReplay->pluginProgramReceivers.size()==1 && update->programReplay->pluginProgramReceivers[0].globalNotes,"Plain instrument clips/channels were split into multiple DSP receivers");
        check(update && update->rebuiltLoopProgramMask==(crossTrack?3u:1u) &&
            update->createdLoopProgramMask==(first?1u:structural==3?2u:0u),"Changed control history did not compile as a full loop pool");
        if(!dexed){
            check(engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Busy,"Initial staged pool unexpectedly published");
            if(first)check(!engine.setParameterAutomationRead(0,clap?0:1002,false),"New pool allowed its read policy to change while replaying");
            update.reset();engine.mainThreadTick();
            if(first)check(engine.setParameterAutomationRead(0,clap?0:1002,!disabled),"Cancelled initial pool retained the read-policy barrier");
            update=compilePlaybackChange(before,after,context,true);check(bool(update),"Cancelled pool prevented a fresh compile");
            if(structural)update->loopPublication=std::make_shared<LoopPlaybackPublication>();
        }
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
        for(;;){observedLoop=update->programLoop;const auto result=engine.queueCompiledPlayback(update,context.generation);if(result==PlaybackQueueResult::Queued)break;
            check(result==PlaybackQueueResult::Busy,"Boundary publication rejected a prepared source");check(std::chrono::steady_clock::now()<deadline,"Boundary pool preparation timed out");engine.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        check(engine.renderInstrument(0)==identity && engine.position()==publicationAnchor,"Preparing loop history disturbed the active source or position");
        if(topology)check(!engine.setParameterAutomationRead(0,clap?0:1002,false),"Binding publication allowed concurrent read-index mutation");
        if(!permitted)engine.deferMidiLoopPublication();
        resume=true;
        while(!done.load()){
            const bool dropped=dropObserved.exchange(false,std::memory_order_acq_rel);if(dropped)observedLoop.reset();
            // These references deliberately splice at the first seam. Avoid
            // racing the gate with a GUI visit before that measured seam.
            if(!recordingDrain || !observedLoop)engine.mainThreadTick();
            if(!dexed){oldReference.mainThreadTick();newReference.mainThreadTick();}
            if(undoReroute)for(std::size_t i=0;i<rerouteEdits.size();++i){
                auto &edit=rerouteEdits[i];
                if(!edit.paused.load() || edit.resume.load())continue;
                const auto now=engine.playbackCompileContext();
                auto change=compilePlaybackChange(i==0?after:before,i==0?before:after,now,true);
                check(change && change->rebuiltLoopProgramMask==3 && change->createdLoopProgramMask==0,
                    "Reroute history did not compile for both retained pools");
                change->loopPublication=std::make_shared<LoopPlaybackPublication>();
                const auto editDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
                for(;;){
                    edit.publication=change->programLoop;
                    const auto result=engine.queueCompiledPlayback(change,now.generation);
                    if(result==PlaybackQueueResult::Queued)break;
                    check(result==PlaybackQueueResult::Busy && std::chrono::steady_clock::now()<editDeadline,
                        "Reroute history pool could not be queued");
                    engine.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                edit.resume=true;
            }
            if(dropped){
                if(!first && (latency)>127){
                    const auto now=engine.playbackCompileContext();auto next=compilePlaybackChange(after,after,now,true);
                    if(structural && next)next->loopPublication=std::make_shared<LoopPlaybackPublication>();
                    check(next && engine.queueCompiledPlayback(next,now.generation)==PlaybackQueueResult::Busy,"Another update entered before outgoing audio ownership was released");checkedDrainOwnership=true;
                }
                ownerDropped.store(true,std::memory_order_release);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        audio.join();if(observedLoop)handoffDeferrals=observedLoop->handoffDeferrals();if(failure)std::rethrow_exception(failure);
    }catch(...){ownerDropped=true;resume=true;for(auto &edit:rerouteEdits)edit.resume=true;if(audio.joinable())audio.join();throw;}
    if(permitted && !first && (latency)>127)check(checkedDrainOwnership,"Outgoing storage lifetime was not exercised after external release");
    engine.mainThreadTick();check(!engine.playbackUpdatePending(),"Adopted history was not reclaimed by owner");
    if(topology){
        const auto current=engine.playbackCompileContext();const auto expected=permitted?after.automation.size():before.automation.size();
        check(current.bindings->plugins.size()==expected,"Compiler bindings did not follow adopted/revoked topology");
        check(engine.setParameterAutomationRead(0,clap?0:1002,true),"Binding retirement did not restore control-owner read access");
        engine.seek(0); // Removed read policies must not poison reconstruction.
    }
    check((first?((engine.renderInstrument(0)!=identity)==permitted):engine.renderInstrument(0)==identity) && engine.latencyFrames()==latency,"Boundary publication replaced the wrong wrapper or PDC");
    if(secondIdentity)check((engine.renderInstrument(1)!=secondIdentity)==(structural==3 && permitted),
        "Reroute did not retain or create the expected second playback wrapper");
    check(!allocations.allocations && !allocations.deallocations,"Actual loop boundary allocated or destroyed C++ objects on audio thread");
    if(undoReroute)std::cout<<"UNDO_REDO_REROUTE control deferrals="<<rerouteEdits[0].deferrals<<","<<rerouteEdits[1].deferrals<<" ";
    std::cout<<"MANUAL_MODE="<<manual<<" PAUSED_DESTRUCTION="<<stopDuringDrain<<" TOPOLOGY="<<topology<<" "<<(curves?"CURVE ":"")<<(manual?"HELD ":"")<<(disabled?"READ-OFF ":"")<<(first?"PASS first pool boundary ":"PASS actual boundary history ")<<(clap?"CLAP":"VST3")<<(isolated?" isolated":" direct")<<(permitted?" adopted":" permission revoked")<<": "<<compared<<" samples; source/PDC stable, audio new/delete=0, handoff deferrals="<<handoffDeferrals<<", drain ownership="<<checkedDrainOwnership<<"\n";
}


static void verifyDexedRelease(const std::filesystem::path &plugin){
    auto source=makePlugin(plugin,48000,0,{});
    const auto tail=source->tailFrames();
    std::array<float,256> block{};
    double heldPeak=0,releasedPeak=0;
    extendDexedRelease(*source);
    check(!capturePluginState(*source).empty(),"Dexed pending envelope parameters did not save");
    source->render(block.data(),128);
    check(std::ranges::all_of(block,[](float sample){return std::isfinite(sample) && std::abs(sample)<1e-6f;}),
          "Dexed state-save parameter flush contaminated the following silent block");
    check(source->noteOn(1,440,.9),"Dexed could not start the direct release reference");
    for(unsigned at=0;at<16384;at+=128){
        if(at==4096)source->noteOff(1);
        source->render(block.data(),128);
        check(!source->takeProcessingError(),"Dexed direct release reference could not render");
        for(const auto sample:block){
            check(std::isfinite(sample) && std::abs(sample)<2.f,"Invalid Dexed direct reference PCM");
            if(at<4096)heldPeak=std::max(heldPeak,std::abs(double(sample)));
            if(at>=8192)releasedPeak=std::max(releasedPeak,std::abs(double(sample)));
        }
    }
    source->stopProcessing();
    std::cout<<"DEXED native heldPeak="<<heldPeak<<" releasedPeak="<<releasedPeak
             <<" hostTailFrames="<<tail.value_or(UINT32_MAX)<<std::endl;
    check(heldPeak>1e-4 && releasedPeak>1e-4 && !tail,"Dexed audible release must have an unknown length");
}

// A persistent processing owner; command plumbing stays outside the RT probe.
struct PreviewAudioOwner {
    std::mutex mutex;std::condition_variable wake;std::function<void()> task;bool quit=false;std::thread worker;
    PreviewAudioOwner():worker([&]{std::unique_lock lock(mutex);for(;;){wake.wait(lock,[&]{return quit || bool(task);});if(quit)return;auto fn=std::move(task);lock.unlock();fn();lock.lock();}}){}
    void run(std::function<void()> fn){auto done=std::make_shared<std::promise<void>>();auto future=done->get_future();{std::lock_guard lock(mutex);task=[fn=std::move(fn),done]{try{fn();done->set_value();}catch(...){done->set_exception(std::current_exception());}};}wake.notify_one();future.get();}
    ~PreviewAudioOwner(){{std::lock_guard lock(mutex);quit=true;}wake.notify_one();worker.join();}
};
static void shortLoopDrainGuard(const std::filesystem::path &plugin,const std::filesystem::path &root){
    auto after=document(plugin,false);
    after.loopRange=true;after.loopStart=Beat(256,24000);after.loopEnd=Beat(320,24000);
    auto before=after;before.patterns[0].midiControls.clear();
    AudioEngine engine,reference;
    for(auto *e:{&engine,&reference}){
        e->setLoop(true);e->prepare(before,root,48000);
    }
    const auto *source=engine.renderInstrument(0);
    check(source && source->latencyFrames()>64,"Fixture must have more latency than the loop span");
    PreviewAudioOwner audio;
    std::array<float,128> actual{},expected{};
    cw::probe::Allocations allocations;
    auto compareBlock=[&]{
        audio.run([&]{
            cw::probe::enter(&allocations);engine.process(actual.data(),64);cw::probe::leave();
            reference.process(expected.data(),64);
        });
        check(!engine.takePluginProcessingError() && !reference.takePluginProcessingError(),"Original short loop could not keep playing");
        for(std::size_t i=0;i<actual.size();++i)close(actual[i],expected[i],"Rejected update changed the original short-loop audio");
    };
    try{
        compareBlock();
        const auto context=engine.playbackCompileContext();
        auto update=compilePlaybackChange(before,after,context,true);
        check(update && update->createdLoopProgramMask==1,"Fixture did not request first plugin pool creation");
        update->loopPublication=std::make_shared<LoopPlaybackPublication>();
        check(engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Unsafe &&
            update && !update->programLoop && !engine.playbackUpdatePending(),"Short loop did not reject before preparing replacement DSP");
        for(unsigned i=0;i<31;++i){compareBlock();engine.mainThreadTick();reference.mainThreadTick();}
        check(engine.renderInstrument(0)==source && engine.position()==reference.position(),"Rejected update changed source or position");
        check(!allocations.allocations && !allocations.deallocations,"Rejected update allocated in the audio callback");
    }catch(...){audio.run([&]{engine.stopProcessing();reference.stopProcessing();});throw;}
    audio.run([&]{engine.stopProcessing();reference.stopProcessing();});
    std::cout<<"PASS short-loop drain guard: 64-frame loop, "<<source->latencyFrames()<<" frames of latency, 4096 PCM values matched\n";
}

static void previewCoordinator(const std::filesystem::path &app,const std::filesystem::path &plugin,const std::filesystem::path &root,bool clap,bool isolated,bool plain=false){
    static_assert(std::atomic<LoopPlaybackPublication::Phase>::is_always_lock_free);
    {LoopPlaybackPublication p;check(p.cancel() && !p.claim(),"Cancelled publication was claimed");p.finish(true);check(p.phase()==LoopPlaybackPublication::Phase::Cancelled,"Successful cancellation became adopted");}
    {LoopPlaybackPublication p;check(p.claim() && !p.cancel(),"Applying publication was canceled");p.retry();check(p.cancel() && !p.claim(),"Deferred claim lost cancellation");}
    {LoopPlaybackPublication p;check(p.claim(),"Cannot claim publication");p.finish(true);p.reject();check(!p.cancel() && p.phase()==LoopPlaybackPublication::Phase::Adopted,"Adopted receipt was rewritten by retirement");}
    auto original=document(plugin,clap);original.loopRange=true;original.loopStart=Beat{};original.loopEnd=Beat(8000,24000);
    original.patterns[0].notes.resize(1);original.patterns[0].notes[0].duration=Beat(7000,24000);
    if(plain){original.patterns[0].midiControls.clear();original.automation.clear();}
    auto a=original,b=original;
    if(plain){a.patterns[0].notes[0].pitch.value=431;b.patterns[0].notes[0].pitch.value=449;}
    else{a.automation[0].points={{"preview-a",Beat{},.21}};b.automation[0].points={{"preview-b",Beat{},.63}};}
    const auto baseline=std::make_shared<const Document>(original),snapshotA=std::make_shared<const Document>(a),snapshotB=std::make_shared<const Document>(b);
    const auto worker=isolated?app:std::filesystem::path{};
    AudioEngine engine,oldReference,refA,refB;
    std::array<AudioEngine *,3> refs{&oldReference,&refA,&refB};
    engine.setLoop(true);engine.prepare(original,root,48000,false,worker,1024);engine.setMidiLoopRecording(true);
    for(unsigned i=0;i<3;++i){refs[i]->setLoop(true);refs[i]->prepare(i==0?original:i==1?a:b,root,48000,false,worker,1024);}
    LoopPlaybackPreview preview(engine,baseline);PreviewAudioOwner audio;
    std::array<float,254> actual{};std::array<std::array<float,254>,3> pcm{};
    cw::probe::Allocations allocations;unsigned total=0,compared=0,chosen=0,previous=0,adoptedAt=0;
    const auto identity=engine.renderInstrument(0);const auto latency=engine.latencyFrames();const auto pending=latency;
    auto pump=[&]{preview.pump();for(auto *e:refs)e->mainThreadTick();check(preview.error().empty(),preview.error().c_str());};
    auto step=[&](bool observe=true,unsigned explicitChoice=0){
        const auto count=std::min(127u,8000-total%8000);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        audio.run([&]{cw::probe::enter(&allocations);engine.process(actual.data(),count);cw::probe::leave();for(unsigned i=0;i<3;++i)refs[i]->process(pcm[i].data(),count);});
        check(!engine.takePluginProcessingError(),"Preview coordinator processing failed");
        for(auto *e:refs)check(!e->takePluginProcessingError(),"Preview reference failed");
        if(observe)pump();
        const unsigned next=observe?(*preview.actual()==original?0u:*preview.actual()==a?1u:2u):explicitChoice;
        if(next!=chosen){check(total%8000==0,"Preview baseline advanced before an actual boundary");previous=chosen;chosen=next;adoptedAt=total;}
        for(unsigned i=0;i<count*2;++i){const auto ref=total+i/2<adoptedAt+pending?previous:chosen;close(actual[i],pcm[ref][i],"Preview actual baseline or cancellation restored the wrong PCM history");++compared;}
        total+=count;
    };
    auto waitQueued=[&]{const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(30);while(!engine.playbackUpdatePending()){pump();check(std::chrono::steady_clock::now()<end,"Preview cold compilation/preparation timed out");if(!engine.playbackUpdatePending())step();}};
    const char *stage="initial-cancel";
    auto advanceUntil=[&](auto condition){const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(40);while(!condition()){step();if(std::chrono::steady_clock::now()>=end){std::cerr<<"PREVIEW stage="<<stage<<" total="<<total<<" adoptions="<<preview.adoptions()<<" pending="<<engine.playbackUpdatePending()<<" position="<<engine.position()<<" settled="<<preview.settled()<<" restoring="<<preview.restoring()<<std::endl;throw std::runtime_error("Preview publication/restoration timed out");}}};
    try{
        preview.request(snapshotA);pump();preview.restore(baseline);pump();
        check(preview.settled() && !preview.adoptions(),"Unconsumed compiler result survived restoration cancellation");
        step();preview.request(snapshotA);waitQueued();
        check(*preview.actual()==original && !preview.adoptions(),"Queued preview was mistaken for an adopted baseline");
        preview.restore(baseline);pump();check(!preview.settled(),"Cancelled-but-still-queued preview was reported settled");
        advanceUntil([&]{return preview.settled();});check(!preview.adoptions(),"Cancelled initial preview reached audio");
        preview.request(snapshotA);waitQueued();
        preview.request(snapshotB); // Latest capture coalesces; do not cancel the prepared A forever.
        stage="coalesced-first-adoption";advanceUntil([&]{return preview.adoptions()>=1;});
        check(*preview.actual()==a,"Coalescing skipped the prepared snapshot instead of publishing it");
        stage="coalesced-latest";advanceUntil([&]{return preview.settled();});check(*preview.actual()==b && preview.adoptions()==2,"Latest capture was not eventually adopted");
        // Cancel a ready candidate while B is still playing; then restore the
        // committed baseline using B as the actual source history.
        preview.request(snapshotA);waitQueued();preview.restore(baseline);
        stage="cancel-queued-restore";advanceUntil([&]{return preview.settled();});check(*preview.actual()==original && preview.adoptions()==3,"Unapplied candidate was adopted after successful cancellation");
        // Let audio adopt A but delay the control poll. A discard arriving in
        // this gap must observe the receipt and restore from A, not from base.
        preview.request(snapshotA);waitQueued();
        while(total%8000)step();
        step(false,1);check(*preview.actual()==original,"Control baseline changed without observing audio receipt");
        preview.restore(baseline);pump();check(*preview.actual()==a && preview.adoptions()==4,"Discard lost an adoption completed before control observation");
        stage="restore-adopted-before-poll";advanceUntil([&]{return preview.settled();});check(*preview.actual()==original && preview.adoptions()==5,"Adopted preview did not restore the committed history");
        // Unsupported snapshots surface an error, keep the original document
        // and audio, and permit an explicit restoration rather than spinning.
        auto invalid=std::make_shared<Document>(original);if(plain)invalid->automation.push_back(document(plugin,clap).automation[0]);invalid->automation[0].parameter="plugin:4294967295";preview.request(invalid);
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(preview.error().empty()){preview.pump();check(std::chrono::steady_clock::now()<end,"Invalid preview did not report failure");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        check(*preview.actual()==original && !engine.playbackUpdatePending(),"Failed preview changed actual playback");preview.restore(baseline);pump();check(preview.settled(),"Failed preview could not restore/settle");
        for(unsigned i=0;i<70;++i)step();
        check(original==*baseline && *snapshotA==a && *snapshotB==b,"Preview mutated capture/committed documents");
        check(engine.renderInstrument(0)==identity && engine.latencyFrames()==latency,"Preview coordinator replaced source/PDC");
        check(!allocations.allocations && !allocations.deallocations,"Preview publication allocated/deallocated on audio owner");
        audio.run([&]{engine.stopProcessing();for(auto *e:refs)e->stopProcessing();});preview.resetStopped();
    }catch(...){audio.run([&]{engine.stopProcessing();for(auto *e:refs)e->stopProcessing();});preview.resetStopped();throw;}
    std::cout<<"PLAIN="<<plain<<" PASS loop preview coordinator "<<(clap?"CLAP":"VST3")<<(isolated?" isolated":" direct")<<": "<<compared<<" reference samples; coalesced captures, actual-only baseline, queued cancellation, adopted-before-poll discard, 5 real adoptions, restore/error recovery, stable source/PDC, audio new/delete=0\n";
}

static void streamingHistory(const std::filesystem::path &app,const std::filesystem::path &clap,const std::filesystem::path &vst3,const std::filesystem::path &root,bool isolated,bool permitted,bool grow=false,bool curves=false){
    auto before=document(clap,true);auto second=document(vst3,false);
    before.loopRange=true;before.loopStart=Beat(6000,24000);before.loopEnd=Beat(30000,24000);before.clips[0].length=Beat(30000,24000);before.channels[0].pan=-1;
    auto channel=second.channels[0];channel.id="streaming-vst3";channel.pan=1;before.channels.push_back(channel);
    auto pattern=second.patterns[0];pattern.id="streaming-vst3-pattern";for(auto &n:pattern.notes){n.id+="-vst3";n.channelId=channel.id;}for(auto &c:pattern.midiControls){c.id+="-vst3";c.channelId=channel.id;}before.patterns.push_back(pattern);
    auto clip=before.clips[0];clip.id="streaming-vst3-clip";clip.patternId=pattern.id;before.clips.push_back(clip);
    auto automation=second.automation[0];automation.id+="-vst3";automation.channelId=channel.id;for(auto &point:automation.points)point.id+="-vst3";before.automation.push_back(automation);
    for(unsigned c=0;c<2;++c){auto &p=before.patterns[c];p.notes[0].duration=Beat(26000,24000);p.notes[1].start=Beat(12000,24000);p.notes[1].duration=Beat(14000,24000);p.midiControls[0].at={};if(c){p.notes[0].pitch.value=431;p.notes[1].pitch.value=554.365261954;}}
    if(grow)before.patterns[1].midiControls.clear();
    auto after=before;if(grow){auto pc=second.patterns[0].midiControls[0];pc.id+="-vst3";pc.channelId=channel.id;pc.at={};after.patterns[1].midiControls.push_back(pc);}
    for(unsigned c=0;c<2;++c){after.patterns[c].midiControls[0].controller=c?3:23;MidiControlEvent cc;cc.id="streaming-volume-"+std::to_string(c);cc.channelId=after.channels[c].id;cc.midiChannel=2;cc.controller=7;cc.value=c?71:51;after.patterns[c].midiControls.insert(after.patterns[c].midiControls.begin(),cc);}
    if(curves){after=before;for(unsigned c=0;c<2;++c){auto &lane=after.automation[c];lane.step=false;lane.points={{"streaming-curve-start-"+std::to_string(c),Beat{},c?.61:.17},{"streaming-curve-mid-"+std::to_string(c),Beat(17000,24000),c?.27:.68},{"streaming-curve-end-"+std::to_string(c),Beat(29000,24000),c?.48:.34}};}}
    const auto worker=isolated?app:std::filesystem::path{};AudioEngine engine,oldReference,newReference;
    for(auto *e:{&engine,&oldReference,&newReference})e->setLoop(true);
    engine.prepare(before,root,48000,false,worker,1024);oldReference.prepare(before,root,48000,false,worker,1024);newReference.prepare(after,root,48000,false,worker,1024);engine.setMidiLoopRecording(true);
    const std::array<IInstrument *,2> identity{engine.renderInstrument(0),engine.renderInstrument(1)};const auto latency=engine.latencyFrames();
    std::atomic<bool> started=false,done=false,abort=false,publicationStarted=false;std::atomic<unsigned> wraps=0,finishAfter=UINT_MAX;std::atomic<std::uint64_t> rendered=0;
    std::shared_ptr<EngineProgramLoopUpdate> observed;std::atomic<EngineProgramLoopUpdate *> published{nullptr};std::atomic<bool> releaseObserved=false;
    const std::array<unsigned,2> pendingFrames{latency,latency};
    std::exception_ptr failure;cw::probe::Allocations allocations;std::uint64_t compared=0;std::array<double,2> contrast{};
    std::thread audio([&]{try{
        std::array<float,512> actual{},oldPcm{},newPcm{};std::uint64_t total=0,settleUntil=0,adoptedAt=UINT64_MAX;bool adopted=false;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(90);
        while(!abort.load()){
            const bool boundary=total>=30000 && (total-30000)%24000==0;
            if(boundary)wraps.fetch_add(1);
            if(wraps.load()>=finishAfter.load())break;
            check(std::chrono::steady_clock::now()<deadline,"Streaming playback deadline expired");
            const auto end=total<30000?30000:30000+((total-30000)/24000+1)*24000;
            const auto count=unsigned(std::min<std::uint64_t>(256,end-total));
            cw::probe::enter(&allocations);engine.process(actual.data(),count);cw::probe::leave();oldReference.process(oldPcm.data(),count);newReference.process(newPcm.data(),count);
            check(!engine.takePluginProcessingError() && !oldReference.takePluginProcessingError() && !newReference.takePluginProcessingError(),"Concurrent preparation interrupted one of the live playback pools");
            for(unsigned i=0;i<count*2;++i)contrast[i%2]=std::max(contrast[i%2],std::abs(double(newPcm[i])-oldPcm[i]));
            if(!adopted)if(auto *status=published.load(std::memory_order_acquire);status && status->adopted()){
                check(permitted && publicationStarted.load() && boundary,"Mixed pool adopted outside one permitted boundary");
                adopted=true;adoptedAt=total;settleUntil=total+4096;releaseObserved.store(true,std::memory_order_release);
            }
            if(!grow || !adopted || total>=settleUntil)for(unsigned i=0;i<count*2;++i){
                const bool changed=adopted && (grow || total+i/2>=adoptedAt+pendingFrames[i%2]);
                close(actual[i],changed?newPcm[i]:oldPcm[i],"Streaming preparation changed old PCM or delivered an incorrect channel prefix");++compared;
            }
            total+=count;rendered.store(total);started=true;std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        if(!abort.load())check(adopted==permitted,"Streaming publication did not adopt, or vetoed history played");
    }catch(...){cw::probe::leave();failure=std::current_exception();}engine.stopProcessing();oldReference.stopProcessing();newReference.stopProcessing();done=true;});
    auto service=[&]{if(releaseObserved.exchange(false,std::memory_order_acq_rel))observed.reset();engine.mainThreadTick();oldReference.mainThreadTick();newReference.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));};
    std::uint64_t preparingFrames=0;
    try{
        while(!started.load() && !done.load())std::this_thread::sleep_for(std::chrono::milliseconds(1));check(started.load(),"Streaming audio did not start");
        const auto context=engine.playbackCompileContext();auto update=compilePlaybackChange(before,after,context,true);check(update && update->rebuiltLoopProgramMask==3 && update->createdLoopProgramMask==(grow?2u:0u),"Two-channel full history did not compile as one pool transaction");
        check(engine.queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Busy,"Streaming stage unexpectedly bypassed preparation");
        const auto prepareStart=rendered.load();const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
        while(wraps.load()<2 && !done.load()){check(std::chrono::steady_clock::now()<deadline,"Original pools failed to cycle during background preparation");service();}
        check(!done.load(),"Streaming audio failed before cancellation");update.reset();service();
        check(rendered.load()>prepareStart+24000,"Candidate cancellation was not exercised during continuing audio");
        update=compilePlaybackChange(before,after,engine.playbackCompileContext(),true);check(bool(update),"Streaming cancellation prevented a fresh history compile");
        if(!permitted)engine.deferMidiLoopPublication();publicationStarted=true;
        for(;;){check(!done.load(),"Streaming audio ended while retry pool was preparing");
            if(!observed && update->programLoop){observed=update->programLoop;published.store(observed.get(),std::memory_order_release);}
            const auto result=engine.queueCompiledPlayback(update,context.generation);if(result==PlaybackQueueResult::Queued)break;check(result==PlaybackQueueResult::Busy,"Streaming retry publication was rejected");check(std::chrono::steady_clock::now()<deadline,"Streaming next-loop pool preparation timed out");service();}
        preparingFrames=rendered.load()-prepareStart;finishAfter.store(wraps.load()+5);
        while(!done.load())service();audio.join();if(failure)std::rethrow_exception(failure);
    }catch(...){abort=true;if(audio.joinable())audio.join();if(failure)std::rethrow_exception(failure);throw;}
    engine.mainThreadTick();check(!engine.playbackUpdatePending(),"Streaming update was not reclaimed");
    for(unsigned c=0;c<2;++c)check((grow && c==1?((engine.renderInstrument(c)!=identity[c])==permitted):engine.renderInstrument(c)==identity[c]) && contrast[c]>.0001,"Mixed source identity changed or history contrast was inaudible");
    check(engine.latencyFrames()==latency && !allocations.allocations && !allocations.deallocations,"Concurrent history publication changed PDC or allocated/destroyed audio objects");
    std::cout<<(curves?"CURVES ":"")<<(grow?"PASS streaming pool growth CLAP/VST3 ":"PASS streaming mixed CLAP/VST3 ")<<(isolated?"isolated":"direct")<<(permitted?" adopted":" permission veto")<<": "<<compared<<" reference samples, "<<preparingFrames<<" frames while preparing/cancelling, "<<wraps.load()<<" wraps, contrasts="<<contrast[0]<<','<<contrast[1]<<"; source/PDC stable, audio new/delete=0\n";
}

static void manualLoop(const std::filesystem::path &app,const std::filesystem::path &plugin,const std::filesystem::path &root,bool clap,bool isolated,unsigned mode){
    auto d=document(plugin,clap);d.patterns[0].notes.resize(1);d.patterns[0].notes[0].duration=Beat(7000,24000);d.loopRange=true;d.loopStart=Beat(100,24000);d.loopEnd=Beat(8000,24000);
    const auto id=clap?0u:1002u;const bool noLane=mode==2,latch=mode==1,shortTouch=mode==3;const double held=latch?.5:.23;
    if(noLane)d.automation.clear();auto reference=d;
    if(noLane)reference.automation.push_back({"manual-reference",d.channels[0].id,clap?"plugin:0":"plugin:1002",true,true,{{"initial",Beat{},1},{"held",Beat(100,24000),held}}});
    else if(shortTouch){reference.automation[0].points.insert(reference.automation[0].points.begin()+1,{{"short",Beat(100,24000),.19},{"read",Beat(101,24000),.5}});}
    else{reference.automation[0].points.back().at=Beat(100,24000);reference.automation[0].points.back().value=held;}
    const auto worker=isolated?app:std::filesystem::path{};
    auto actualEngine=std::make_unique<AudioEngine>();
    auto heldEngine=std::make_unique<AudioEngine>();
    auto originalEngine=std::make_unique<AudioEngine>();
    auto &engine=*actualEngine,&heldReference=*heldEngine,&originalReference=*originalEngine;
    for(auto *e:{&engine,&heldReference,&originalReference})e->setLoop(true);
    engine.prepare(d,root,48000,false,worker,1024);heldReference.prepare(reference,root,48000,false,worker,1024);originalReference.prepare(d,root,48000,false,worker,1024);
    const auto latency=engine.latencyFrames(),release=35000u;std::atomic<bool> done=false;std::exception_ptr failure;cw::probe::Allocations allocations;unsigned compared=0,cycles=0;
    std::thread audio([&]{try{std::array<float,254> actual{},heldPcm{},originalPcm{};std::uint64_t previous=0;
        for(unsigned total=0;total<50000;){
            if(total==200 && !shortTouch){check(engine.previewTimelineRead(0,id,false),"Cannot begin manual loop override");if(!latch)check(engine.previewTimelineParameter(0,id,held,true),"Cannot set held loop parameter");if(mode==0)check(engine.previewTimelineRead(0,id,true) && engine.previewTimelineRead(0,id,false),"Cannot retouch before a queued release is rendered");}
            if(total==8000 && shortTouch)check(engine.previewTimelineRead(0,id,false) && engine.previewTimelineParameter(0,id,.19,true) && engine.previewTimelineRead(0,id,true),"Cannot queue a short gesture exactly at the loop boundary");
            if(total==release && !shortTouch)check(engine.previewTimelineRead(0,id,true),"Cannot release loop override");
            const auto nextBoundary=total<8000?8000:8000+((total-8000)/7900+1)*7900;
            auto count=std::min({127u,50000-total,nextBoundary-total});for(unsigned boundary:{200u,release})if(total<boundary)count=std::min(count,boundary-total);
            const auto at=engine.position();if(at<previous)++cycles;previous=at;
            cw::probe::enter(&allocations);engine.process(actual.data(),count);cw::probe::leave();heldReference.process(heldPcm.data(),count);originalReference.process(originalPcm.data(),count);
            check(!engine.takePluginProcessingError() && !heldReference.takePluginProcessingError() && !originalReference.takePluginProcessingError(),"Manual loop processing failed");
            const unsigned restore=noLane?8000+((release-8000)/7900+1)*7900:release;
            const bool stable=shortTouch || total<200 || (total>=200+latency+128 && total<release) || total>=restore+latency+128;
            const bool expectedHeld=shortTouch?(total>=8000 && total<15900):(total>=200 && total<release);
            if(stable)for(unsigned i=0;i<count*2;++i){
                const auto expected=expectedHeld?heldPcm[i]:originalPcm[i];
                if(std::abs(actual[i]-expected)>3e-6)
                    std::cerr<<"Manual loop mismatch at "<<total+i/2<<" mode="<<mode<<" clap="<<clap<<" isolated="<<isolated
                             <<" held="<<heldPcm[i]<<" original="<<originalPcm[i]<<" latency="<<latency<<'\n';
                close(actual[i],expected,"Loop/refill lost held value, read suppression or release");
                ++compared;
            }
            total+=count;std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }engine.stopProcessing();heldReference.stopProcessing();originalReference.stopProcessing();
    }catch(...){failure=std::current_exception();engine.stopProcessing();heldReference.stopProcessing();originalReference.stopProcessing();}done=true;});
    while(!done.load()){engine.mainThreadTick();heldReference.mainThreadTick();originalReference.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}audio.join();if(failure)std::rethrow_exception(failure);
    check(cycles>=6 && !allocations.allocations && !allocations.deallocations,"Loop manual inheritance missed refills or allocated in callback");
    auto saved=d;engine.captureStates(saved);check(saved==d,"Held loop parameter overwrote editable project state");
    std::cout<<"MANUAL_LOOP clap="<<clap<<" isolated="<<isolated<<" mode="<<mode<<" samples="<<compared<<" loops="<<cycles<<" cppAllocations=0 presetPreserved=1\n";
}

static void manualParameters(const std::filesystem::path &app,const std::filesystem::path &plugin,const std::filesystem::path &root,bool clap,bool isolated,bool ordinary=false){
    auto d=document(plugin,clap);d.patterns[0].notes.resize(1);d.patterns[0].notes[0].duration=Beat(7000,24000);
    if(ordinary)d.patterns[0].midiControls.clear();
    const auto worker=isolated?app:std::filesystem::path{};AudioEngine engine;engine.prepare(d,root,48000,false,worker,1024);
    std::unique_ptr<AudioEngine> unit;
    if(ordinary){auto full=d;for(auto &p:full.automation[0].points)p.value=1;
        full.automation[0].points.front().value=.5;full.automation[0].points.insert(full.automation[0].points.begin()+1,{"unity-after-note-on",Beat(1,24000),1});
        unit=std::make_unique<AudioEngine>();unit->prepare(full,root,48000,false,worker,1024);}
    const auto latency=engine.latencyFrames();const auto id=clap?0u:1002u;
    std::vector<std::pair<std::uint32_t,double>> writeValues;
    for(const auto &p:engine.instrument(0)->parameterSnapshot())if(!p.hidden && !p.programSelector && engine.instrument(0)->supportsParameterAutomation(p.id))writeValues.emplace_back(p.id,p.id==id?.41:p.value);
    check(clap || writeValues.size()>128,"Write probe did not exceed the former VST3 capacity");
    check(engine.hasPreparedProgramSource(0)!=ordinary,"Manual fixture has the wrong source path");
    check(!engine.previewTimelineParameter(0,id,NAN,true),"Invalid manual value was accepted");
    std::exception_ptr error;cw::probe::Allocations allocations;unsigned compared=0;
    std::thread audio([&]{try{
        std::array<float,254> out{},full{};
        // Ordered Touch Begin/Value/End, Write initial batch, Write change,
        // end-all and a same-callback short Touch must all reach the real DSP.
        for(unsigned at=0;at<6000;){
            if(ordinary){if(at==200 || at==1400 || at==2200)check(engine.instrument(0)->setAutomationParameter(id,at==200?.23:at==1400?.62:.19),"Original editor rejected manual audio value");
                if(at==1000)for(const auto &[p,v]:writeValues)check(engine.instrument(0)->setAutomationParameter(p,v),"Original editor rejected Write snapshot");}
            if(at==200){check(engine.previewTimelineRead(0,id,false),"Cannot begin Touch");check(engine.previewTimelineParameter(0,id,.23,true),"Cannot set Touch value");}
            if(at==600)check(engine.previewTimelineRead(0,id,true),"Cannot end Touch");
            if(at==1000){check(engine.previewTimelineParameters(0,writeValues),"Cannot arm Write batch");check(!engine.previewTimelineParameters(0,writeValues),"Overlapping Write batch was accepted");}
            if(at==1400)check(engine.previewTimelineParameter(0,id,.62,true),"Cannot change Write value");
            if(at==1800)check(engine.previewTimelineRead(0,UINT32_MAX,true),"Cannot finish Write");
            if(at==2200){check(engine.previewTimelineRead(0,id,false) && engine.previewTimelineParameter(0,id,.19,true) && engine.previewTimelineRead(0,id,true),"Cannot queue short Touch");}
            auto count=std::min(127u,6000-at);for(unsigned boundary:{200u,600u,1000u,1400u,1800u,2200u})if(at<boundary)count=std::min(count,boundary-at);
            cw::probe::enter(&allocations);engine.process(out.data(),count);cw::probe::leave();check(!engine.takePluginProcessingError(),"Manual parameter processing failed");
            if(unit)unit->process(full.data(),count);
            for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double gain=t<300?.5:.75;
                if(t>=200 && t<600)gain=.23;if(t>=1000 && t<1400)gain=.41;if(t>=1400 && t<1800)gain=.62;if(t==2200)gain=.19;
                double value=0;if(t>=0){if(clap)value=.02*gain*std::sin(2*std::numbers::pi*440*t/48000.+std::numbers::pi);else value=.11*gain+(t>=100?.1*gain+.003:0);}
                for(unsigned c=0;c<2;++c){const auto expected=ordinary?full[2*f+c]*gain/(t<=0?.5:1):value*Note::velocityPlaybackGain*(clap?(c?.75:1.5):.75);if(std::abs(out[2*f+c]-expected)>3e-6)std::cerr<<"manual clap="<<clap<<" isolated="<<isolated<<" output="<<at+f<<" source="<<t<<" latency="<<latency<<'\n';close(out[2*f+c],expected,"Touch/Write monitoring did not match manual/curve audio");++compared;}}
            at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }engine.stopProcessing();if(unit)unit->stopProcessing();
    }catch(...){error=std::current_exception();engine.stopProcessing();if(unit)unit->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    check(!allocations.allocations && !allocations.deallocations,"Manual timeline events allocated or destroyed C++ objects in the callback");
    auto captured=d;if(!ordinary){engine.captureStates(captured);check(captured==d,"Manual timeline monitoring overwrote project preset");}
    check(engine.previewTimelineParameter(0,id,.13,true),"Cannot queue stale manual value");engine.seek(0);
    std::thread reset([&]{try{std::array<float,254> out{};for(unsigned at=0;at<1500;){const auto count=std::min(127u,1500-at);engine.process(out.data(),count);check(!engine.takePluginProcessingError(),"Seek retained a stale manual transaction");at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}engine.stopProcessing();}catch(...){error=std::current_exception();engine.stopProcessing();}});reset.join();if(error)std::rethrow_exception(error);
    std::cout<<"ORDINARY="<<ordinary<<" MANUAL_TIMELINE clap="<<clap<<" isolated="<<isolated<<" samples="<<compared<<" writeParameters="<<writeValues.size()<<" touch=1 writeBatch=1 release=1 shortTouch=1 presetPreserved="<<(!ordinary)<<" originalEditorManual="<<ordinary<<" cppAllocations=0\n";
}

static void handoffGatePriority(){
    ProgramHandoffGate gate,first;
    check(gate.tryControlVisit(),"Initial GUI visit rejected");
    std::atomic<bool> tried=false;bool deferred=false;
    std::thread audio([&]{deferred=!gate.tryHandoff();tried.store(true,std::memory_order_release);});
    audio.join();check(tried.load(std::memory_order_acquire) && deferred,"Audio handoff did not defer an active GUI visit");
    gate.leaveControlVisit();
    for(unsigned i=0;i<1000;++i)check(!gate.tryControlVisit(),"Repeated GUI visits starved the waiting boundary");
    check(gate.tryHandoff(),"Next boundary failed after GUI visit finished");
    check(!gate.tryControlVisit(),"GUI entered during pointer exchange");gate.leaveHandoff();
    check(gate.tryControlVisit(),"GUI did not resume after adoption");
    check(!gate.tryHandoff(),"Handoff overlapped GUI cancellation scenario");gate.leaveControlVisit();gate.cancelHandoff();
    check(gate.tryControlVisit(),"Cancelled candidate left a GUI reservation");gate.leaveControlVisit();
    // A partial multi-source acquisition must not discard the failed source's
    // reservation when releasing gates already acquired for other sources.
    check(first.tryHandoff() && gate.tryControlVisit(),"Cannot stage multi-source contention");
    check(!gate.tryHandoff(),"Busy second source accepted handoff");first.leaveHandoff();gate.leaveControlVisit();
    check(!gate.tryControlVisit() && first.tryHandoff() && gate.tryHandoff(),"Partial acquisition lost next-boundary priority");
    first.leaveHandoff();gate.leaveHandoff();
    std::cout<<"HANDOFF_PRIORITY deferred=1 nextBoundary=1 cancellation=1 multiSource=1 blockedGuiVisits=1000\n";
}

enum class SourceLatencyCase { Fixed, Borrow, BorrowSeek, Grow, GrowRoute, GrowSidechain, Expanded, ExpandedSeek };
static void replaceSourceLatency(const std::filesystem::path &app,const std::filesystem::path &plugin,
                                 const std::filesystem::path &root,bool looping,bool isolated,bool increase,
                                 SourceLatencyCase mode=SourceLatencyCase::Fixed,bool useDevice=false){
    const bool clap=plugin.extension()==".clap";
    const bool expanded=mode==SourceLatencyCase::Expanded || mode==SourceLatencyCase::ExpandedSeek;
    const bool borrow=mode==SourceLatencyCase::Borrow || mode==SourceLatencyCase::BorrowSeek || expanded;
    const bool growGraph=mode==SourceLatencyCase::Grow || mode==SourceLatencyCase::GrowRoute ||
                          mode==SourceLatencyCase::GrowSidechain || expanded;
    const bool reroute=mode==SourceLatencyCase::GrowRoute;
    const bool sidechain=mode==SourceLatencyCase::GrowSidechain;
    constexpr unsigned effectBus=5;
    constexpr unsigned rate=48000,block=256,loopEnd=65536;
    // Include the next pass's source CC after both isolated inserts have
    // added their latency. Otherwise the capture misses the louder step.
    const unsigned finalFrame=looping?(useDevice && sidechain?132096:125952):90112;
    std::vector<float> devicePcm(useDevice?finalFrame*2:0);
    cw::probe::Allocations allocations;
    auto publication=std::make_shared<LoopPlaybackPublication>();
    struct DeviceCapture final : AudioCallbackObserver {
        std::vector<float> &pcm;
        cw::probe::Allocations &allocations;
        const LoopPlaybackPublication &publication;
        std::atomic<unsigned> stored{0};
        std::optional<std::pair<unsigned,unsigned>> adoptedBlock;
        bool rendered=false;
        DeviceCapture(std::vector<float> &p,cw::probe::Allocations &a,const LoopPlaybackPublication &receipt)
            :pcm(p),allocations(a),publication(receipt){}
        void enter() noexcept override {rendered=false;cw::probe::enter(&allocations);}
        void previewClock(const PreviewClockBlock &,std::uint64_t) noexcept override {rendered=true;}
        void leave(float *output,std::uint32_t frames) noexcept override {
            if(rendered){
                const auto begin=stored.load(std::memory_order_relaxed);
                const auto count=std::min(frames,unsigned(pcm.size()/2)-begin);
                if(!adoptedBlock && publication.phase()==LoopPlaybackPublication::Phase::Adopted)
                    adoptedBlock=std::pair{begin,begin+frames};
                std::copy_n(output,2*count,pcm.data()+2*begin);
                stored.store(begin+count,std::memory_order_release);
            }
            std::fill_n(output,2*frames,0.f);
            cw::probe::leave();
        }
    } deviceCapture(devicePcm,allocations,*publication);
    auto actual=std::make_unique<AudioEngine>();
    if(useDevice)std::cout<<"Open WASAPI source switch probe isolated="<<isolated<<" loop="<<looping<<std::endl;
    auto device=useDevice?std::make_unique<MiniaudioBackend>(*actual):nullptr;
    if(device)check(device->sampleRate()==rate,"Device latency fixture needs 48 kHz");
    const auto worker=isolated?app:std::filesystem::path{};
    const unsigned bridgeCapacity=device?device->pluginBridgeFrames():512;
    const unsigned bridge=isolated?bridgeCapacity:0,budget=(borrow?4096:128)+bridge;
    const unsigned initialBudget=growGraph?64+bridge:budget,growth=budget-initialBudget;
    std::vector<std::array<float,2>> history(std::max(1u,growth));
    check(!growGraph || increase,"Invalid growth fixture");
    auto snapshot=[&](double selector,bool reserve=false){
        auto instrument=makePlugin(plugin,rate,0,{});
        if(clap)instrument->setParameter(0,selector);
        else{
            instrument->setParameter(1002,selector);
            instrument->setParameter(1006,.6875); // Keep the fixture's port names stable at both latencies.
            if(reserve)instrument->setParameter(1015,.9921875);
        }
        return capturePluginState(*instrument);
    };
    const auto shortState=snapshot(.75),longState=snapshot(.25,borrow);
    Document before;before.bpm=120;before.masterGain=1;
    before.loopRange=looping;before.loopEnd=Beat(loopEnd,rate/2);
    auto &source=before.channels.front();
    source.kind=clap?"clap":"vst3";source.asset=pathToUtf8(plugin);source.pluginState=increase?shortState:longState;
    source.pan=-1;
    source.pluginOutputRoutes=clap?std::vector<int>{1}:std::vector<int>{1,-1,-1};
    auto &clip=before.clips.front();
    clip.length=Beat(6);clip.sourceOffset=Beat(1,100);
    auto &pattern=before.patterns.front();
    pattern.notes={{"latency-held",Beat(1,100),Beat(5),{PitchBinding::AbsoluteHz,431},.8,source.id}};
    pattern.notes.front().midiChannel=11;
    // Both fixtures map CC7 on channel 11 to gain without changing latency.
    pattern.midiControls={{"latency-before",Beat(1,100),source.id,11,7,22,false},
                          {"latency-after",Beat(56288,rate/2),source.id,11,7,85,false}};
    auto companion=source;companion.id="latency-budget-donor";companion.pan=1;companion.pluginState=growGraph?shortState:longState;
    before.channels.push_back(companion);
    if(growGraph){
        // Step the companion while both sources are still holding notes. A
        // constant companion would also pass with the original delay tap.
        pattern.midiControls.insert(pattern.midiControls.begin()+1,{"companion-before",Beat(1,100),companion.id,11,7,37,false});
        pattern.midiControls.push_back({"companion-after",Beat(56288,rate/2),companion.id,11,7,112,false});
        if(useDevice){
            pattern.midiControls.push_back({"companion-device-loop",Beat(24576,rate/2),companion.id,11,7,61,false});
            pattern.midiControls.push_back({"companion-device-linear",Beat(70528,rate/2),companion.id,11,7,49,false});
            std::stable_sort(pattern.midiControls.begin(),pattern.midiControls.end(),
                [](const auto &left,const auto &right){return left.at.value()<right.at.value();});
        }
    }
    auto note=pattern.notes.front();note.id="latency-other-note";note.channelId=companion.id;note.pitch.value=660;
    pattern.notes.push_back(note);
    if(reroute || sidechain)before.channels[1].pluginOutputRoutes.front()=3;
    if(sidechain){
        PluginSlot effect;
        effect.id="latency-preceding-effect";
        effect.asset=pathToUtf8(plugin.parent_path()/"Centweave-multiinput.vst3");
        before.mixer[effectBus].effects.push_back(effect);
        effect.id="latency-sidechain-effect";
        effect.inputRoutes={{1,1,false}};
        before.mixer[effectBus].effects.push_back(effect);
    }
    auto after=before;after.channels.front().pluginState=increase?longState:shortState;
    if(sidechain)after.mixer[effectBus].effects.back().inputRoutes.front().source=3;
    if(reroute){
        after.channels[0].pluginOutputRoutes.front()=2;
        after.channels[1].pluginOutputRoutes.front()=4;
    }

    struct RoutedAudio final : MixerBusObserver {
        std::array<std::array<float,block*2>,effectBus> inserts{};
        std::array<std::vector<float>,effectBus> captured;
        unsigned capacity=0;
        unsigned stored=0;
        explicit RoutedAudio(unsigned frames=0):capacity(frames){
            for(auto &bus:captured)bus.resize(std::size_t(frames)*2);
        }
        void capture(std::uint64_t,unsigned frames,
                     std::span<const std::array<float,512>> buses) noexcept override{
            if(buses.size()<=inserts.size())return;
            if(capacity){
                const auto count=std::min(frames,capacity-stored);
                for(std::size_t i=0;i<inserts.size();++i)
                    std::copy_n(buses[i+1].begin(),2*count,captured[i].data()+2*stored);
                stored+=count;
                return;
            }
            if(frames>block-stored)return;
            for(std::size_t i=0;i<inserts.size();++i)
                std::copy_n(buses[i+1].begin(),2*frames,inserts[i].begin()+2*stored);
            stored+=frames;
        }
    } routes(useDevice && (reroute || sidechain)?finalFrame:0),dryRoutes;
    auto old=std::make_unique<AudioEngine>();
    auto next=std::make_unique<AudioEngine>();
    for(auto *e:{actual.get(),old.get(),next.get()})e->setLoop(looping);
    auto dryOld=before,dryNew=after;
    if(sidechain){
        dryOld.mixer[effectBus].effects.back().inputRoutes.clear();
        dryNew.mixer[effectBus].effects.back().inputRoutes.clear();
    }
    actual->prepare(before,root,rate,false,worker,bridgeCapacity);
    old->prepare(dryOld,root,rate,false,worker,bridgeCapacity);
    next->prepare(dryNew,root,rate,false,worker,bridgeCapacity);
    if(device){
        const auto service=device->playbackServiceFrames();
        for(auto *e:{actual.get(),old.get(),next.get()})e->seek(0,service);
        device->enableTiming(true);
        device->attachObserver(&deviceCapture);
    }
    if(reroute || sidechain)actual->attachMixerBusObserver(&routes);
    if(sidechain)old->attachMixerBusObserver(&dryRoutes);
    const auto insertLatency=sidechain?2*(64+bridge):0u;
    auto *wrapper=actual->renderInstrument(0);
    auto *unchanged=actual->instrument(1);
    const auto generation=actual->playbackGeneration();
    check(actual->hasPreparedProgramSource(0) && (borrow?wrapper->latencyFrames()<budget:wrapper->latencyFrames()==initialBudget) &&
          actual->latencyFrames()==initialBudget+insertLatency && next->latencyFrames()==budget+insertLatency,
          "Latency donor did not reserve the expected PDC on the prepared source");
    check(actual->instrument(0)->latencyFrames()==(increase?64:128)+bridge &&
          next->instrument(0)->latencyFrames()==(increase?budget:64+bridge),"Fixture did not create distinct native latencies");

    unsigned frame=0,adoption=UINT32_MAX,compared=0;
    float contrast=0,companionRetimeContrast=0;
    const auto checkEngine=[&](AudioEngine &engine){
        if(engine.takePluginProcessingError())
            throw std::runtime_error(std::string(&engine==actual.get()?"Actual":"Reference")+
                " source failed at frame "+std::to_string(frame)+": "+engine.processingErrorReason());
    };
    auto compareBlock=[&](const float *current){
        std::array<float,block*2> previous{},incoming{};
        dryRoutes.stored=0;
        if(routes.capacity){
            check(frame+block<=routes.stored,"Missing device mixer samples during reroute");
            for(std::size_t i=0;i<routes.inserts.size();++i)
                std::copy_n(routes.captured[i].data()+2*frame,2*block,routes.inserts[i].begin());
        }else if(reroute || sidechain)check(routes.stored==block,"Missing mixer samples during reroute");
        old->process(previous.data(),block);
        if(sidechain)check(dryRoutes.stored==block,"Missing unconnected effect reference");
        next->process(incoming.data(),block);
        for(unsigned i=0;i<block;++i){
            const auto when=frame+i;
            const auto audibleHandoff=adoption==UINT32_MAX?UINT32_MAX:adoption+budget+insertLatency;
            const bool updated=when>=audibleHandoff;
            auto &stored=history[when%history.size()];
            // The test plugin can produce audio with no connected input.
            // Compare only its sidechain contribution to the insert signal.
            const auto baseLeft=sidechain?dryRoutes.inserts[effectBus-1][2*i]:0.f;
            const auto baseRight=sidechain?dryRoutes.inserts[effectBus-1][2*i+1]:0.f;
            const std::array<float,2> original={previous[2*i]-baseLeft,previous[2*i+1]-baseRight};
            auto outgoing=original;
            if(growth && adoption!=UINT32_MAX && when>=adoption+insertLatency){
                const auto mix=float(std::min(64u,when-adoption-insertLatency+1))/64.f;
                for(unsigned side=0;side<2;++side)outgoing[side]+=(stored[side]-outgoing[side])*mix;
            }
            stored=original;
            const auto wetLeft=sidechain?routes.inserts[effectBus-1][2*i]:0.f;
            const auto wetRight=sidechain?routes.inserts[effectBus-1][2*i+1]:0.f;
            const auto expectedLeft=updated?incoming[2*i]-baseLeft:outgoing[0];
            if(sidechain && std::abs(current[2*i]-wetLeft-expectedLeft)>3e-6)
                std::cerr<<"Sidechain at frame "<<when<<", adoption "<<adoption<<", insert latency "<<insertLatency
                         <<", old/new graph PDC "<<old->latencyFrames()<<'/'<<next->latencyFrames()
                         <<", master "<<current[2*i]<<", wet "<<wetLeft<<", dry insert "<<routes.inserts[0][2*i]<<'\n';
            if(useDevice && !sidechain && std::abs(current[2*i]-expectedLeft)>3e-6)
                std::cerr<<"Device PCM mismatch at "<<when<<" expected handoff="<<audibleHandoff<<'\n';
            close(current[2*i]-wetLeft,expectedLeft,"Latency replacement changed the handoff audio");
            close(current[2*i+1]-wetRight,outgoing[1],"Latency replacement affected the comparison track");
            if(sidechain){
                const auto blend=updated?float(std::min(64u,when-audibleHandoff+1))/64.f:0.f;
                const auto left=routes.inserts[0][2*i]*(1-blend);
                const auto right=routes.inserts[2][2*i+1]*blend;
                if(std::abs(wetLeft-baseLeft-left)>3e-6 || std::abs(wetRight-baseRight-right)>3e-6)
                    std::cerr<<"Aux input at "<<when<<" handoff="<<audibleHandoff<<" blend="<<blend
                             <<" wet="<<wetLeft<<'/'<<wetRight<<" baseline="<<baseLeft<<'/'<<baseRight<<'\n';
                close(wetLeft-baseLeft,left,"Sidechain stopped using the outgoing input away from the audible splice");
                close(wetRight-baseRight,right,"Sidechain switched to the new input away from the audible splice");
            }
            if(reroute){
                const auto blend=updated?float(std::min(64u,when-adoption-budget+1))/64.f:0.f;
                for(unsigned channel=0;channel<2;++channel){
                    const auto sample=2*i+channel, silent=2*i+1-channel;
                    const auto &oldBus=routes.inserts[2*channel];
                    const auto &newBus=routes.inserts[2*channel+1];
                    close(oldBus[sample],current[sample]*(1-blend),"Reroute changed the outgoing insert too early or late");
                    close(newBus[sample],current[sample]*blend,"Reroute missed the aligned new insert");
                    close(oldBus[silent],0,"Unexpected channel on the outgoing insert");
                    close(newBus[silent],0,"Unexpected channel on the new insert");
                }
            }
            if(updated){
                contrast=std::max(contrast,std::abs(incoming[2*i]-baseLeft-outgoing[0]));
                companionRetimeContrast=std::max(companionRetimeContrast,std::abs(original[1]-outgoing[1]));
            }
            ++compared;
        }
        frame+=block;
        for(auto *reference:{old.get(),next.get()}){
            reference->mainThreadTick();
            checkEngine(*reference);
        }
        if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(5));
    };
    const auto deviceDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    auto step=[&]{
        if(device){
            check(device->running() && std::chrono::steady_clock::now()<deviceDeadline,"Device capture stopped making progress");
            frame=deviceCapture.stored.load(std::memory_order_acquire);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }else{
            std::array<float,block*2> current{};
            routes.stored=0;
            cw::probe::enter(&allocations);actual->process(current.data(),block);cw::probe::leave();
            compareBlock(current.data());
        }
        actual->mainThreadTick();
        checkEngine(*actual);
    };
    if(device){
        std::cout<<"Start WASAPI source switch probe device="<<device->name()<<std::endl;
        device->start();
    }
    while(frame<10240)step();
    NativeSourceStaging bank;
    auto context=actual->playbackCompileContext();
    context.allowNative=true;
    context.nativeSources[0]=bank.request(after.channels.front(),context.sourceRoot,context.rate,context.offline,
                                         context.workerExecutable,context.bridgeFrames);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    while(context.nativeSources[0]->phase.load(std::memory_order_acquire)==PreparedPluginSource::Phase::Pending){
        bank.pump();
        if(device)step();
        check(std::chrono::steady_clock::now()<deadline,"Latency donor staging timed out");
    }
    auto update=compilePlaybackChange(before,after,context);
    check(update && update->programSourceReplacementMask==1 &&
          update->loopBoundary==looping && update->sourceLatencyGrowth==growth &&
          update->outputRoutes.size()==(reroute?2u:0u) && update->auxiliarySources.size()==(sidechain?1u:0u),
          "Latency change did not enter the prepared playback path");
    update->loopPublication=publication;
    unsigned warmFrames=0;
    bool waitedForHistory=false;
    for(;;){
        auto *pending=update.get();
        const auto result=actual->queueCompiledPlayback(update,context.generation);
        if(result==PlaybackQueueResult::Queued){
            check(looping || pending->adoptionTime.has_value(),"Missing linear adoption frame");
            adoption=looping?loopEnd:unsigned(pending->adoptionTime->frame);
            break;
        }
        check(result==PlaybackQueueResult::Busy && std::chrono::steady_clock::now()<deadline,
              "Compatible variable latency source could not be scheduled");
        if(expanded && actual->playbackUpdatePending()){
            check(actual->sourceMatches(0,before.channels.front()) &&
                  actual->latencyFrames()==initialBudget,"Delay history warmup changed the active mix");
            waitedForHistory=true;
            const auto oldFrame=frame;
            step();
            warmFrames+=frame-oldFrame;
            if(mode==SourceLatencyCase::ExpandedSeek && warmFrames==2*block){
                check(actual->playbackUpdatePending(),"Warmup finished before the cancellation test");
                actual->stopProcessing();old->stopProcessing();
                actual->seek(0);old->seek(0);
                check(!actual->playbackUpdatePending() && actual->latencyFrames()==initialBudget &&
                      actual->sourceMatches(0,before.channels.front()) &&
                      actual->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Stale,
                      "Stopped seek retained an unadopted history or accepted its stale source update");
                for(unsigned at=0;at<12288;at+=block){
                    std::array<float,block*2> a{},b{};
                    cw::probe::enter(&allocations);actual->process(a.data(),block);cw::probe::leave();
                    old->process(b.data(),block);
                    for(unsigned i=0;i<a.size();++i)close(a[i],b[i],"Aborted history left different audio after seek");
                    actual->mainThreadTick();old->mainThreadTick();
                    if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    check(!actual->takePluginProcessingError(),"Aborted history left a source error");
                }
                check(!allocations.allocations && !allocations.deallocations,"Aborted history allocated on audio");
                std::cout<<"PASS cancel expanded PDC on seek isolated="<<isolated<<" comparedFrames=12288\n";
                return;
            }
        }else{
            actual->mainThreadTick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    check(!expanded || (useDevice?waitedForHistory:warmFrames>=growth),"Expanded delay did not wait for real history");
    if(mode==SourceLatencyCase::BorrowSeek){
        while(frame<adoption+512)step();
        check(publication->phase()==LoopPlaybackPublication::Phase::Adopted &&
              actual->playbackUpdatePending(),"Delayed mixer tap did not remain pending at seek");
        actual->stopProcessing();next->stopProcessing();
        actual->seek(0);next->seek(0);
        check(!actual->playbackUpdatePending() && actual->latencyFrames()==budget &&
              actual->sourceMatches(0,after.channels.front()),"Seek discarded the adopted mix latency");
        for(unsigned at=0;at<12288;at+=block){
            std::array<float,block*2> a{},b{};
            actual->process(a.data(),block);next->process(b.data(),block);
            for(unsigned i=0;i<a.size();++i)close(a[i],b[i],"Seek did not install the borrowed mixer tap");
            actual->mainThreadTick();next->mainThreadTick();
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(5));
            check(!actual->takePluginProcessingError() && !next->takePluginProcessingError(),"Replacement seek processing failed");
        }
        std::cout<<"PASS seek during borrowed latency drain isolated="<<isolated<<" fixed PDC="<<budget
                 <<" comparedFrames=12288\n";
        return;
    }
    while(frame<finalFrame)step();
    if(device){
        check(device->stop(),"Could not stop WASAPI latency capture");
        actual->mainThreadTick();
        checkEngine(*actual);
        const auto timing=device->callbackTiming();
        const auto events=device->deviceEvents();
        const auto adoptedBlock=deviceCapture.adoptedBlock.value_or(std::pair{UINT32_MAX,UINT32_MAX});
        std::cout<<"WASAPI source switch device="<<device->name()<<" isolated="<<isolated<<" loop="<<looping
                 <<" period="<<device->period()<<" bridge="<<bridge<<" callbacks="<<timing.callbacks
                 <<" overBudget="<<timing.overBudget<<" adoption="<<adoption
                 <<" adoptedBlock=["<<adoptedBlock.first<<','<<adoptedBlock.second<<")\n";
        check(timing.coherent && timing.callbacks && !timing.invalid && !timing.overBudget &&
              events.started==1 && !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
              adoptedBlock.first<=adoption && adoption<adoptedBlock.second,
              "Source switch missed a device deadline, changed the device session or adopted at a different callback");
        frame=0;
        while(frame<finalFrame)compareBlock(devicePcm.data()+2*frame);
    }
    if(useDevice)std::cout<<"WASAPI PCM contrast="<<contrast<<" companionRetimeContrast="<<companionRetimeContrast
                          <<" hostAllocations="<<allocations.allocations<<" hostFrees="<<allocations.deallocations<<'\n';
    check(publication->phase()==LoopPlaybackPublication::Phase::Adopted && contrast>.02 &&
          (!growth || companionRetimeContrast>.02) && actual->sourceMatches(0,after.channels.front()) && actual->instrument(1)==unchanged &&
          actual->renderInstrument(0)==wrapper && actual->playbackGeneration()==generation &&
          actual->latencyFrames()==budget+insertLatency && !actual->takePlanRejection() &&
          !allocations.allocations && !allocations.deallocations,
          "Latency replacement reset the mixer, lost the new state or allocated on audio");
    if(!device){
        const auto pianoTest=std::uint64_t(1)<<63;
        for(auto *engine:{actual.get(),next.get()})
            check(engine->previewNote(pianoTest,0,554,.7,true),"Audition note could not be queued after replacement");
        for(unsigned i=0;i<5;++i)step();
        check(actual->instrument(0)->logicalVoices()==1,"Replacement editable source did not play the audition note");
        for(auto *engine:{actual.get(),next.get()})
            check(engine->previewNote(pianoTest,0,554,0,false),"Audition release could not be queued after replacement");
        for(unsigned i=0;i<5;++i)step();
        check(actual->instrument(0)->logicalVoices()==0 && !allocations.allocations && !allocations.deallocations,
              "Replacement audition release remained held or allocated");
    }
    std::cout<<"PASS "<<(clap?"CLAP":"VST3")<<" source latency "<<(borrow?"64->4096":increase?"64->128":"128->64")<<" loop="<<looping
             <<" isolated="<<isolated<<" PDC="<<initialBudget<<"->"<<budget<<" handoff="<<adoption
             <<" comparedFrames="<<compared<<" contrast="<<contrast
             <<" companionRetimeContrast="<<companionRetimeContrast<<" reroute="<<reroute
             <<" sidechain="<<sidechain<<" insertLatency="<<insertLatency<<" warmFrames="<<warmFrames<<'\n';
}

// Two microtonal voices, including one sounding across the edit, share a
// private program bank. Compare the future to a fresh render, including a
// step not aligned to either the control quantum or an audio buffer.
static void liveProgramCurve(const std::filesystem::path &plugin,bool clap,const std::filesystem::path &root,
                             const std::filesystem::path &worker){
    auto before=document(plugin,clap),after=before;
    after.automation.front().points.back()={"retimed",Beat(147,24000),.23};
    auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
    engine->prepare(before,root,48000,true,worker);reference->prepare(after,root,48000,true,worker);
    auto *receiver=engine->renderInstrument(0);
    const auto generation=engine->playbackGeneration();
    probe::Allocations trace;
    double peak=0;
    auto compare=[&](unsigned frames){
        std::exception_ptr failure;
        std::thread audio([&]{try{
            std::array<float,256> actual{},expected{};
            while(frames){
                const auto n=std::min(71u,frames);
                probe::enter(&trace);engine->process(actual.data(),n);probe::leave();
                reference->process(expected.data(),n);
                for(unsigned i=0;i<2*n;++i){
                    close(actual[i],expected[i],"Live program automation altered the held note or missed the step");
                    peak=std::max(peak,std::abs(double(actual[i])));
                }
                frames-=n;
            }
        }catch(...){probe::leave();failure=std::current_exception();}
        engine->stopProcessing();reference->stopProcessing();});
        audio.join();if(failure)std::rethrow_exception(failure);
    };
    compare(115);
    auto context=engine->playbackCompileContext();context.allowNative=true;
    check(context.programMask==1,"Missing private program fixture");
    auto update=compilePlaybackChange(before,after,context);
    check(update && !update->rebuiltLoopProgramMask &&
          engine->queueCompiledPlayback(update,generation)==PlaybackQueueResult::Queued,"Bound live program curve rejected");
    compare(3000);engine->mainThreadTick();
    check(peak>.0001 && receiver==engine->renderInstrument(0) && engine->playbackGeneration()==generation &&
          !engine->takePlanRejection() && !engine->takePluginProcessingError(),"Program curve replaced DSP, failed or was silent");
    check(!trace.allocations && !trace.deallocations,"Audio callback allocated or freed memory on curve adoption");
}
static void liveNewAutomationTargets(const std::filesystem::path &plugin,const std::filesystem::path &root){
    auto before=demoDocument();before.automation.clear();
    before.channels[0].kind="clap";before.channels[0].asset=pathToUtf8(plugin);
    const auto effect=newId();before.mixer[0].effects={{effect,pathToUtf8(plugin),{},0,true}};
    auto engine=std::make_unique<AudioEngine>();engine->prepare(before,root,48000);
    auto *instrument=engine->instrument(0),*processor=engine->effect(0,0);
    const auto generation=engine->playbackGeneration();
    probe::Allocations trace;
    auto render=[&](bool audible){
        std::array<float,4096> audio{};
        probe::enter(&trace);engine->process(audio.data(),2048);probe::leave();
        engine->mainThreadTick();
        const auto heard=std::ranges::any_of(audio.begin()+2048,audio.end(),[](float x){return std::abs(x)>.0001f;});
        check(heard==audible && !engine->takePlanRejection() && !engine->takePluginProcessingError(),"New native curve did not reach the running DSP");
    };
    render(true);
    const auto id=before.channels[0].id;
    auto edit=[&](Document next,bool audible){
        auto context=engine->playbackCompileContext();context.allowNative=true;
        auto update=compilePlaybackChange(before,next,context);
        const bool newBinding=next.automation.size()!=before.automation.size();
        check(update && engine->queueCompiledPlayback(update,generation)==PlaybackQueueResult::Queued,"Live binding refused");
        if(newBinding)check(!engine->setParameterAutomationRead(0,0,false),"Read changed while indices were being published");
        render(audible);before=std::move(next);
    };
    auto next=before;
    next.automation.push_back({newId(),id,"plugin:0",true,false,{{newId(),Beat{},0}}});
    auto invalid=next;invalid.automation.back().parameter="plugin:4294967295";
    auto context=engine->playbackCompileContext();context.allowNative=true;
    auto bad=compilePlaybackChange(before,invalid,context);
    check(!bad || engine->queueCompiledPlayback(bad,generation)==PlaybackQueueResult::Unsafe,"Unknown parameter bound during playback");
    edit(next,false);
    next.automation.front().points.front().value=.75;edit(next,true);
    check(engine->setParameterAutomationRead(0,0,false),"Could not manually take control of new lane");
    next.automation.front().points.front().value=0;
    next.automation.push_back({newId(),effect,"plugin:0",true,false,{{newId(),Beat{},.5}}});
    edit(next,true); // Existing disabled Read survives the additional effect lane.
    next.automation.back().points.front().value=0;edit(next,false);
    next.automation.back().points.front().value=.6;edit(next,true);
    check(engine->setParameterAutomationRead(0,0,true),"Read failed to resume");render(false);
    check(instrument==engine->instrument(0) && processor==engine->effect(0,0) && generation==engine->playbackGeneration(),
          "A new binding recreated the instrument or effect");
    check(!trace.allocations && !trace.deallocations,"Live binding adopted with an allocation or delete on the audio thread");
}
int main(int argc,char **argv){try{
    if(argc==2 && std::string_view(argv[1])=="handoff-gate"){handoffGatePriority();return 0;}
    check(argc==5 || argc==6 || argc==7,"Application, multibus CLAP/VST3 and output directory required");const auto root=std::filesystem::absolute(argv[4]);std::filesystem::create_directories(root);unsigned samples=0,cycles=0;
    const std::string_view mode=argc==7?argv[6]:"";
    if(mode=="curve-live"){
        liveNewAutomationTargets(std::filesystem::absolute(argv[5]),root);
        for(bool remote:{false,true})for(bool clap:{true,false})
            liveProgramCurve(std::filesystem::absolute(argv[clap?2:3]),clap,root,remote?std::filesystem::absolute(argv[1]):std::filesystem::path{});
        return 0;
    }
    if(mode=="source-latency-borrow-seek"){
        for(bool isolated:{false,true})
            replaceSourceLatency(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[3]),
                                 root,false,isolated,true,SourceLatencyCase::BorrowSeek);
        return 0;
    }
    if(mode=="source-latency-grow" || mode=="source-latency-grow-route" || mode=="source-latency-grow-sidechain" ||
       mode=="source-latency-grow-expanded" || mode=="source-latency-grow-expanded-device"){
        const bool useDevice=mode=="source-latency-grow-expanded-device";
        const auto test=mode=="source-latency-grow-route"?SourceLatencyCase::GrowRoute:
                        mode=="source-latency-grow-sidechain"?SourceLatencyCase::GrowSidechain:
                        (useDevice || mode=="source-latency-grow-expanded")?SourceLatencyCase::Expanded:SourceLatencyCase::Grow;
        for(bool isolated:{false,true})for(bool looping:{false,true})
            replaceSourceLatency(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[3]),
                                 root,looping,isolated,true,test,useDevice);
        if(test==SourceLatencyCase::Expanded && !useDevice)for(bool isolated:{false,true})
            replaceSourceLatency(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[3]),
                                 root,false,isolated,true,SourceLatencyCase::ExpandedSeek);
        return 0;
    }
    if(mode=="source-latency-grow-clap" || mode=="source-latency-grow-clap-device" ||
       mode=="source-latency-grow-clap-sidechain-device"){
        const bool useDevice=mode!="source-latency-grow-clap";
        const auto scenario=mode=="source-latency-grow-clap-sidechain-device"?SourceLatencyCase::GrowSidechain:SourceLatencyCase::Grow;
        for(bool isolated:{false,true})for(bool looping:{false,true})
            replaceSourceLatency(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),
                                 root,looping,isolated,true,scenario,useDevice);
        return 0;
    }
    if(mode=="source-latency" || mode=="source-latency-borrow"){
        const bool borrow=mode=="source-latency-borrow";
        for(bool isolated:{false,true})for(bool looping:{false,true})for(bool increase:{false,true}){
            if(borrow && !increase)continue;
            replaceSourceLatency(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[3]),
                                 root,looping,isolated,increase,borrow?SourceLatencyCase::Borrow:SourceLatencyCase::Fixed);
        }
        return 0;
    }
    if(mode=="recording-combined-tail" || mode=="recording-vst3-combined-tail"){
        const bool clap=mode=="recording-combined-tail";
        if(clap){
            _putenv_s("CENTWEAVE_TEST_RECORDING_TAIL","combined");
            _putenv_s("CENTWEAVE_TEST_CLAP_EXPRESSION_AUDIO","1");
        }else _putenv_s("CENTWEAVE_TEST_VST3_RECORDING_EXPRESSION_TAIL","1");
        for(bool isolated:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[clap?2:3]),
            root,clap,isolated,true,false,false,0,false,0,false,0,false,false,true,true,0,TailFixture::TestPlugin);
        return 0;
    }
    if(mode=="recording-steinberg-expression-tail"){
        const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        check(SUCCEEDED(com),"Cannot initialize the real VST3 probe apartment");
        struct Apartment {~Apartment(){CoUninitialize();}} apartment;
        for(bool isolated:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[3]),
            root,false,isolated,true,false,false,0,false,0,false,0,false,false,true,true,0,TailFixture::Steinberg);
        return 0;
    }
    if(mode=="recording-dexed-program-tail" || mode=="recording-dexed-program-tail-direct" ||
       mode=="recording-dexed-native-tail"){
        const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        check(SUCCEEDED(com),"Cannot initialize the real VST3 probe apartment");
        struct Apartment {~Apartment(){CoUninitialize();}} apartment;
        verifyDexedRelease(std::filesystem::absolute(argv[3]));
        if(mode=="recording-dexed-native-tail")return 0;
        const bool isolated=mode=="recording-dexed-program-tail";
        boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[3]),
            root,false,isolated,true,false,false,0,false,0,false,0,false,false,true,true,0,TailFixture::Dexed);
        return 0;
    }
    if(mode=="recording-dynamic-tail"){
        const auto app=std::filesystem::absolute(argv[1]),plugin=std::filesystem::absolute(argv[2]);
        for(const char *tailMode:{"dynamic-zero","dynamic-short"}){
            _putenv_s("CENTWEAVE_TEST_RECORDING_TAIL",tailMode);
            auto probe=makePlugin(plugin,48000,0,{});
            const unsigned initialTail=std::string_view(tailMode)=="dynamic-zero"?0u:64u;
            check(probe->tailFrames()==initialTail,"Unexpected initial dynamic-tail declaration");
            probe.reset();
            for(bool isolated:{false,true}){
                boundaryHistory(app,plugin,root,true,isolated,true,false,false,0,false,0,false,0,false,true,false,false,704);
                std::cout<<"PASS loop handoff dynamic release initial="<<initialTail<<" final=704 isolated="<<isolated<<'\n';
            }
        }
        return 0;
    }
    if(mode=="recording-pedal-tail" || mode=="recording-natural-tail" ||
       mode=="recording-unknown-tail" || mode=="recording-infinite-tail"){
        const bool indefinite=mode=="recording-unknown-tail" || mode=="recording-infinite-tail";
        const bool natural=mode!="recording-pedal-tail";
        if(indefinite)_putenv_s("CENTWEAVE_TEST_RECORDING_TAIL",mode=="recording-infinite-tail"?"infinite":"unknown");
        if(indefinite){
            auto probe=makePlugin(std::filesystem::absolute(argv[2]),48000,0,{});
            const auto expected=mode=="recording-infinite-tail"?std::optional<std::uint32_t>{UINT32_MAX}:std::nullopt;
            check(probe->tailFrames()==expected,"Test plug-in did not expose the requested tail metadata");
        }
        for(bool isolated:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),
            root,true,isolated,true,false,false,0,false,0,false,0,false,!natural,natural,indefinite);
        return 0;
    }
    if(argc==7 && std::string_view(argv[6])=="short-loop-drain"){shortLoopDrainGuard(std::filesystem::absolute(argv[3]),root);return 0;}
    if(argc==7 && std::string_view(argv[6])=="curve-paused-destruction"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})if(kind || isolated)boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,true,false,false,false,true,0,true);return 0;}
    if(argc==7 && std::string_view(argv[6])=="curve-first"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool permitted:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,permitted,true,false,false,true,4);return 0;}
    if(argc==7 && std::string_view(argv[6])=="curve-topology"){for(unsigned topology=1;topology<=3;++topology)for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool permitted:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,permitted,false,false,false,true,topology);return 0;}
    if(argc==7 && std::string_view(argv[6])=="curve-history"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool permitted:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,permitted,false,false,false,true);return 0;}
    if(argc==7 && (std::string_view(argv[6])=="clip-first-reroute" || std::string_view(argv[6])=="clip-first-reroute-undo")){
        for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})
            if(std::stoul(argv[5])==8 || std::stoul(argv[5])==kind*2+unsigned(isolated))
                boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,true,false,false,0,false,0,false,3,std::string_view(argv[6])=="clip-first-reroute-undo");
        return 0;
    }
    if(argc==7 && std::string_view(argv[6])=="clip-reroute"){
        for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})
            boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,true,false,false,0,false,0,false,2);
        return 0;
    }
    if(argc==7 && std::string_view(argv[6])=="clip-repeat-boundary"){
        for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})
            boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,true,false,false,0,false,0,false,4);
        return 0;
    }
    if(argc==7 && std::string_view(argv[6])=="clip-boundary"){
        for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})
            boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,true,false,false,0,false,0,false,true);
        return 0;
    }
    if(argc==7 && std::string_view(argv[6])=="boundary"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool permitted:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,permitted);return 0;}
    if(argc==7 && std::string_view(argv[6])=="preview-coordinator"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})previewCoordinator(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated);previewCoordinator(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),root,true,false,true);return 0;}
    if(argc==7 && std::string_view(argv[6])=="streaming-curves"){for(bool isolated:{false,true})for(bool permitted:{false,true})streamingHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),std::filesystem::absolute(argv[3]),root,isolated,permitted,false,true);return 0;}
    if(argc==7 && std::string_view(argv[6])=="streaming"){for(bool isolated:{false,true})for(bool permitted:{false,true})streamingHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),std::filesystem::absolute(argv[3]),root,isolated,permitted);return 0;}
    if(argc==7 && std::string_view(argv[6])=="first"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool permitted:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,permitted,true);
        for(bool isolated:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),root,true,isolated,true,true,false,0,false,0,false,5);
        return 0;}
    if(argc==7 && std::string_view(argv[6])=="growth"){for(bool isolated:{false,true})for(bool permitted:{false,true})streamingHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]),std::filesystem::absolute(argv[3]),root,isolated,permitted,true);return 0;}
    if(argc==7 && std::string_view(argv[6])=="manual-loop"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(unsigned mode=0;mode<4;++mode)if(std::stoul(argv[5])==8 || std::stoul(argv[5])==mode)manualLoop(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,mode);return 0;}
    if(argc==7 && std::string_view(argv[6])=="first-manual-history"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool permitted:{false,true})for(unsigned mode:{1u,2u})if(std::stoul(argv[5])==8 || std::stoul(argv[5])==kind*4+unsigned(isolated)*2+unsigned(permitted))boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,permitted,true,false,mode);return 0;}
    if(argc==7 && std::string_view(argv[6])=="manual-history"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool permitted:{false,true})if(std::stoul(argv[5])==8 || std::stoul(argv[5])==kind*4+unsigned(isolated)*2+unsigned(permitted))boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,permitted,false,false,true);return 0;}
    if(argc==7 && std::string_view(argv[6])=="ordinary-manual"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})manualParameters(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,true);return 0;}
    if(argc==7 && std::string_view(argv[6])=="manual"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})manualParameters(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated);return 0;}
    if(argc==7 && std::string_view(argv[6])=="reads"){for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool first:{false,true})boundaryHistory(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2+kind]),root,kind==0,isolated,true,first,true);return 0;}
    const bool mixed=argc==7;
    // Delay in the continuous output clock before projecting onto project
    // time. The first latency samples after a wrap belong to the old pass.
    const auto loopFrame=[](int frame){return frame<8000?frame:100+(frame-8000)%7900;};
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool offline:{false,true}){
        if(argc>=6 && unsigned(std::stoul(argv[5]))!=8 && unsigned(std::stoul(argv[5]))!=kind*4+unsigned(isolated)*2+unsigned(offline))continue;
        auto d=document(std::filesystem::absolute(argv[2+kind]),kind==0);
        if(argc==7){
            check(std::string_view(argv[6])=="mixed","Unknown program test mode");
            auto plain=d.patterns[0];plain.id="ordinary-pattern";plain.midiControls.clear();plain.notes.resize(1);
            d.patterns[0].notes.erase(d.patterns[0].notes.begin());
            auto clip=d.clips[0];clip.id="ordinary-clip";clip.patternId=plain.id;clip.length=Beat(200,24000);
            d.patterns.push_back(std::move(plain));d.clips.push_back(std::move(clip));
        }
        const auto original=d;const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        AudioEngine engine;engine.prepare(d,root,48000,offline,worker,1024);check(engine.renderInstrument(0)!=engine.instrument(0) && engine.renderInstrument(0)->usesPreparedProgramReceivers(),"Default engine did not prepare independent program playback");const auto latency=engine.latencyFrames();
        std::exception_ptr error;std::thread audio([&]{try{
            std::array<float,512> out{};unsigned at=0;const unsigned muteAt=latency+200,end=latency+1800;
            while(at<end){const auto count=std::min({127u,end-at,at<muteAt?muteAt-at:end-at});
                if(at==muteAt){auto mix=d;mix.mixer[2].muted=true;engine.updateMix(mix);}
                engine.process(out.data(),count);check(!engine.takePluginProcessingError(),"Default program engine processing failed");
                for(unsigned f=0;f<count;++f)for(unsigned c=0;c<2;++c){const double scale=at+f<muteAt?(kind?.75:c?.75:1.5):1;
                    close(out[2*f+c],wave(int(at+f)-int(latency),kind==0,mixed)*scale*Note::velocityPlaybackGain,"Default engine program audio or independent mixer routing changed");++samples;}
                at+=count;if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }engine.stopProcessing();
        }catch(...){error=std::current_exception();engine.stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
        auto captured=d;engine.captureStates(captured);check(captured==original,"Performed Program or automation overwrote the editable project preset");
        engine.updateMix(d);engine.seek(0);check(engine.setParameterAutomationRead(0,kind?1002:0,false),"Program source read toggle failed");
        std::thread held([&]{try{std::array<float,512> out{};unsigned at=0;while(at<512+latency){const auto count=std::min(73u,512+latency-at);engine.process(out.data(),count);
            for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double value=0;if(t>=0){const double g=t<300?.5:.75;value=kind?(wave(t,false,mixed)-(t>=100?.003:0))/g+(t>=100?.003:0):-wave(t,true,mixed)/g;}
                for(unsigned c=0;c<2;++c)close(out[2*f+c],value*Note::velocityPlaybackGain*(kind?.75:c?.75:1.5),"Disabled program automation still updated playback");}at+=count;if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(3));}engine.stopProcessing();
        }catch(...){error=std::current_exception();engine.stopProcessing();}});held.join();if(error)std::rethrow_exception(error);
        check(engine.setParameterAutomationRead(0,kind?1002:0,true),"Program source read restore failed");engine.seek(150);std::thread seek([&]{try{std::array<float,512> out{};
            for(unsigned at=0;at<512;){const auto count=std::min(73u,512-at);engine.process(out.data(),count);check(!engine.takePluginProcessingError(),"Program engine seek failed");
                for(unsigned f=0;f<count;++f)for(unsigned c=0;c<2;++c){close(out[2*f+c],wave(int(150+at+f)-int(latency),kind==0,mixed)*Note::velocityPlaybackGain*(kind?.75:c?.75:1.5),"Program engine seek retriggered or lost history");++samples;}at+=count;if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
            engine.stopProcessing();}catch(...){error=std::current_exception();engine.stopProcessing();}});seek.join();if(error)std::rethrow_exception(error);
        auto roundtrip=d;engine.captureStates(roundtrip);check(roundtrip==original,"Seek changed the project preset");
        if(!offline){
            // Save/control requests may legitimately process pending live MIDI.
            // Use an explicitly fresh source for an independent cold-DSP phase
            // oracle, rather than assuming seek resets arbitrary plugin DSP.
            engine.prepare(d,root,48000,false,worker,1024);const auto id=std::uint64_t(1)<<63;check(engine.previewNote(id,0,431,1,true,2),"Live preview note was not queued beside program playback");
            std::thread preview([&]{try{
                std::array<float,512> out{};unsigned at=0;const unsigned end=latency+1800;
                while(at<end){if(at==200)check(engine.previewNote(id,0,431,0,false,2),"Live preview note off was not queued");const auto count=std::min({127u,end-at,at<200?200-at:end-at});engine.process(out.data(),count);check(!engine.takePluginProcessingError(),"Program/live preview mixture failed");
                    for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double live=0;
                        if(kind==0 && t>=0 && t<264)live=.02*(t<200?1:(264-t)/64.)*std::sin(2*std::numbers::pi*431*t/48000.);
                        if(kind && t>=0 && t<328)live=.1+(t<200?.01:0);
                        for(unsigned c=0;c<2;++c){const auto expected=(wave(t,kind==0,mixed)+live)*Note::velocityPlaybackGain*(kind?.75:c?.75:1.5);
                            if(std::abs(out[2*f+c]-expected)>3e-6)std::cerr<<"preview kind="<<kind<<" isolated="<<isolated<<" frame="<<at+f<<" source="<<t<<" latency="<<latency<<" channel="<<c<<'\n';
                            close(out[2*f+c],expected,"Live preview disturbed program notes, buses or release tails");++samples;}}
                    at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }engine.stopProcessing();
            }catch(...){error=std::current_exception();engine.stopProcessing();}});preview.join();if(error)std::rethrow_exception(error);
            auto saved=d;engine.captureStates(saved);check(saved==original,"Live preview or timeline playback overwrote the project preset");
        }
        if(!offline)for(bool failOutgoing:{false,true}){
            if(failOutgoing && (kind || isolated || mixed))continue;
            auto loop=d;loop.loopRange=true;loop.loopStart=Beat(100,24000);loop.loopEnd=Beat(8000,24000);
            if(failOutgoing){
                Marker meter;meter.id="fault-meter";meter.type="meter";meter.numerator=13;meter.denominator=4;
                loop.markers.push_back(std::move(meter));
            }
            if(!kind){
                // Force audible samples to drain at the wrap. The CLAP
                // fixture's auxiliary gain responds to the current loop flag.
                auto note=loop.patterns[0].notes.back();
                note.id="loop-drain-note";note.start=Beat(7800,24000);note.duration=Beat(200,24000);
                loop.patterns[0].notes.push_back(std::move(note));
                loop.mixer[0].limiterEnabled=true;
                loop.mixer[0].limiterLookaheadMs=2;
            }
            const bool enableAfterPrepare=!kind && !isolated && !mixed && !failOutgoing;
            engine.setLoop(!enableAfterPrepare);
            engine.prepare(loop,root,48000,false,worker,1024);
            if(enableAfterPrepare)engine.setLoop(true);
            if(enableAfterPrepare){
                const auto fixture=std::filesystem::absolute(argv[2]);
                const auto module=GetModuleHandleW(fixture.c_str());
                const auto restart=module?reinterpret_cast<bool(*)()>(GetProcAddress(module,"cw_test_restart_loop_preroll")):nullptr;
                check(restart && restart(),"Could not request a restart on the last prepared loop spare");
                engine.mainThreadTick();
                check(!engine.takePluginProcessingError() && !engine.takePluginRestartRequest(),
                      "A standby receiver restart stopped the active program source");
            }
            const auto loopLatency=engine.latencyFrames();
            std::atomic<bool> done=false;cw::probe::Allocations allocations;std::thread looping([&]{try{
                std::array<float,512> out{};unsigned elapsed=0,failures=0;
                for(;elapsed<(failOutgoing?9600:8000+8*7900+loopLatency);elapsed+=127){
                    const auto at=engine.position();
                    cw::probe::enter(&allocations);engine.process(out.data(),127);cw::probe::leave();
                    check(!engine.takePluginProcessingError(),"Prepared program loop pool failed with owner pumping");
                    if(engine.takePreviousSourceError())++failures;
                    for(unsigned f=0;f<127;++f){
                        if(failOutgoing && elapsed+f>=8000+loopLatency-32 && elapsed+f<8000+loopLatency)continue;
                        const auto frame=loopFrame(int(elapsed+f));
                        const auto delayedFrame=loopFrame(int(elapsed+f)-int(loopLatency));
                        const auto drainTone=!kind && delayedFrame>=7800
                            ? .045*std::sin(2*std::numbers::pi*440*std::exp2(32./1200)*(delayedFrame-7800)/48000.+std::numbers::pi/2)
                            : 0.;
                        if(frame==100 && elapsed+f>=8000)++cycles;
                        for(unsigned c=0;c<2;++c){
                            const auto expected=(wave(delayedFrame,kind==0,mixed)+drainTone)*Note::velocityPlaybackGain*(kind?.5:c?.875:1.75);
                            if(std::abs(out[2*f+c]-expected)>3e-6)
                                std::cerr<<"loop handoff kind="<<kind<<" isolated="<<isolated<<" callbackStart="<<at
                                         <<" frame="<<frame<<" delayedFrame="<<delayedFrame<<" latency="<<loopLatency<<" channel="<<c<<'\n';
                            close(out[2*f+c],expected,"Program loop handoff changed source state, phase, routing or SDK loop context");++samples;
                        }}
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
                check(failures==unsigned(failOutgoing),"Outgoing fault was missing or reported more than once");
                engine.stopProcessing();
            }catch(...){error=std::current_exception();engine.stopProcessing();}done=true;});
            while(!done.load()){engine.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}looping.join();if(error)std::rethrow_exception(error);
            check(!allocations.allocations && !allocations.deallocations,"Program loop handoff allocated or destroyed C++ objects on the audio thread");
        }
        if(!offline && !mixed){
            auto loop=d;loop.loopRange=true;loop.loopStart=Beat(100,24000);loop.loopEnd=Beat(8000,24000);
            Channel native;native.id="overdub-source";native.kind="additive";native.asset.clear();native.gain=1;loop.channels.push_back(native);
            auto overdub=loop;
            Pattern take;take.id="overdub-pattern";
            Note n;n.id="overdub-note";n.channelId=native.id;n.start=Beat(900,24000);n.duration=Beat(1000,24000);n.pitch.value=431;n.velocity=1;
            take.notes.push_back(n);overdub.patterns.push_back(take);
            Clip clip;clip.id="overdub-clip";clip.patternId=take.id;clip.start=loop.loopStart;clip.length=Beat(7900,24000);overdub.clips.push_back(clip);
            engine.setLoop(true);engine.prepare(loop,root,48000,false,worker,1024);engine.setMidiLoopRecording(true);
            auto changedPlugin=overdub;changedPlugin.patterns[0].notes[0].pitch.value=433;
            check(!engine.queuePlaybackUpdate(loop,changedPlugin,true),"Loop overdub accepted changed private plugin replay");
            check(engine.queuePlaybackUpdate(loop,overdub,true),"Unchanged private plugin replay blocked another track's overdub");
            std::atomic<bool> done=false;
            std::thread audio([&]{try{
                std::array<float,512> out{};
                for(unsigned at=0;at<9200;){
                    const auto count=std::min(127u,9200-at);
                    engine.process(out.data(),count);check(!engine.takePluginProcessingError(),"Loop overdub interrupted prepared plugin playback");
                    if(at+count<=8000)check(!engine.instrument(1)->logicalVoices(),"Overdub sounded before the loop boundary");
                    for(unsigned f=0;f<count;++f){
                        const auto frame=loopFrame(int(at+f));
                        if(at+f>=8000 && frame>=1000)continue;
                        const auto delayedFrame=loopFrame(int(at+f)-int(latency));
                        for(unsigned c=0;c<2;++c){close(out[2*f+c],wave(delayedFrame,kind==0)*Note::velocityPlaybackGain*(kind?.5:c?.875:1.75),"Native overdub changed private plugin PCM");++samples;}
                    }
                    at+=count;
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
                check(engine.instrument(1)->logicalVoices()==1,"Native overdub was not adopted at the loop boundary");
                engine.stopProcessing();
            }catch(...){error=std::current_exception();engine.stopProcessing();}done=true;});
            while(!done.load()){engine.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            audio.join();if(error)std::rethrow_exception(error);
            engine.setMidiLoopRecording(false);
        }
        if(offline){
            const auto path=root/("program-range-"+std::to_string(kind)+(isolated?"-isolated":"-native")+".wav");std::filesystem::remove(path);
            check(!exportWav(d,root,path,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker,150./24000,800./24000),"Fixed program WAV range unexpectedly reported tail truncation");
            SF_INFO info{};auto *file=sf_wchar_open(path.c_str(),SFM_READ,&info);check(file && info.frames==650,"Program WAV range length changed");std::vector<float> pcm(std::size_t(info.frames)*2);check(sf_readf_float(file,pcm.data(),info.frames)==info.frames,"Program WAV read failed");sf_close(file);
            for(unsigned f=0;f<650;++f)for(unsigned c=0;c<2;++c){close(pcm[2*f+c],wave(150+int(f),kind==0,mixed)*Note::velocityPlaybackGain*(kind?.75:c?.75:1.5),"Program WAV differed from target musical audio");++samples;}
        }
    }
    std::cout<<"PASS default program engine: "<<samples<<" independently calibrated interleaved samples, "<<cycles<<" loop handoffs; CLAP/VST3 native/isolated realtime/offline, source preset preservation, mixer buses, seek and WAV range\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
