// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPosition.h"
#include "engine/ProgramClipReplayPlan.h"
#include "plugins/PluginHost.h"
#include "plugins/PreparedProgramInstrument.h"
#include "core/Paths.h"
#include <chrono>
#include <iostream>
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>
using namespace cw;
static void check(bool b,const char *m){if(!b)throw std::runtime_error(m);}
static Document document(const std::filesystem::path &path,const std::string &state,bool clap){
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.loopRange=false;
    auto &c=d.channels[0];c.kind=clap?"clap":"vst3";c.asset=pathToUtf8(path);c.preset=0;c.pluginState=state;
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
    for(unsigned i=0;i<3;++i){Note n;n.id="position-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;n.pitch.value=i==1?440*std::exp2(32./1200):431;
        n.start=Beat(i==0?0:i==1?200:700,24000);n.duration=Beat(i==0?400:i==1?600:300,24000);p.notes.push_back(n);}
    if(clap)p.notes[1].pitchCurve={{Beat{},0,false},{Beat(180,24000),25,true}};
    auto add=[&](unsigned frame,unsigned controller,unsigned value,MidiControlKind kind=MidiControlKind::Controller){MidiControlEvent e;e.id="position-event-"+std::to_string(p.midiControls.size());e.at=Beat(frame,24000);e.channelId=c.id;e.midiChannel=2;e.controller=controller;e.value=value;e.kind=kind;p.midiControls.push_back(e);};
    add(200,clap?127:7,0,MidiControlKind::ProgramChange);add(300,7,64);
    if(clap){add(350,64,127);add(400,123,0);add(600,121,0);}
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(1);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
    // A second plugin scope deliberately has no loadable binary. A source
    // position must own/filter only its requested instrument's dispatch.
    auto other=c;other.id="other-source";other.kind="clap";other.asset="not-loaded-other.clap";other.pluginState.clear();d.channels.push_back(other);
    auto n=p.notes[0];n.id="other-note";n.channelId=other.id;n.start=Beat(100,24000);n.duration=Beat(100,24000);p.notes.push_back(n);
    auto e=p.midiControls[0];e.id="other-program";e.channelId=other.id;e.at=Beat{};p.midiControls.insert(p.midiControls.begin(),e);
    std::stable_sort(p.midiControls.begin(),p.midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});return d;
}
struct MirrorOrigin final:IInstrument {
    std::vector<PluginParameter> snapshot;bool frozen=false;unsigned queries=0;
    bool noteOn(std::uint64_t,double,double)override{throw std::runtime_error("Mirror called origin DSP");}
    void noteOff(std::uint64_t)override{throw std::runtime_error("Mirror called origin DSP");}
    void releaseAllNotes(std::uint64_t)override{throw std::runtime_error("Mirror called origin DSP");}
    void silence()override{throw std::runtime_error("Mirror called origin DSP");}
    void render(float *,int)override{throw std::runtime_error("Mirror called origin DSP");}
    std::size_t logicalVoices()const override{throw std::runtime_error("Mirror called origin DSP");}
    std::vector<PluginParameter> parameterSnapshot()override{check(!frozen,"Mirror retained its origin SDK");++queries;return snapshot;}
    bool supportsParameterAutomation(std::uint32_t id)const override{check(!frozen,"Mirror queried origin on processing owner");return id!=UINT32_MAX;}
};
static void manualMirrors(char **argv){
    unsigned cases=0;
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
        const std::filesystem::path path=argv[2+kind];auto seed=makePlugin(path,48000,0,{});
        const auto params=seed->parameterSnapshot();const auto param=std::find_if(params.begin(),params.end(),[&](const auto &p){return p.id!=UINT32_MAX && !p.programSelector && seed->supportsParameterAutomation(p.id);});
        check(param!=params.end(),"Manual mirror fixture has no automatable parameter");const auto id=param->id;
        auto d=document(path,{},kind==0);auto plan=std::make_shared<const RenderPlan>(compilePlayback(d,48000));
        const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        for(unsigned mode=0;mode<8;++mode){
            MirrorOrigin origin;origin.snapshot={{id,"held",mode==6?NAN:.37},{UINT32_MAX,"invalid",0},{id+100000,"preset",0,true}};
            auto mirror=PreparedProgramPosition::manualMirror(0,origin,48000);origin.frozen=true;
            check(origin.queries==1 && mirror->supportsMirroredParameter(id) && !mirror->supportsMirroredParameter(id+100000),"Mirror copied invalid capabilities");
            auto target=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,100,worker,1024);
            auto next=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,100,worker,1024);
            check(target->instrument().supportsParameterAutomation(id),"Manual mirror target mismatch");
            std::exception_ptr failure;std::thread audio([&]{try{
                check(mirror->advanceManualClock(100000) && !mirror->advanceManualClock(99999),"Mirror clock followed wrapped position");
                check(!mirror->setManualParameter(id,NAN,true) && !mirror->setManualParameter(id,1.1,true) && !mirror->setManualParameter(UINT32_MAX,.2,true),"Mirror accepted illegal values");
                if(mode==7)check(mirror->observeManualParameter(id,.61),"Cannot observe ordinary automation");
                check(mirror->setManualRead(id,false),"Cannot latch ordinary touch");
                if(mode<5)check(mirror->setManualParameter(id,.23,true),"Cannot mirror ordinary manual value");
                if(mode==1 || mode==2 || mode==3 || mode==4)check(mirror->setManualRead(mode==4?UINT32_MAX:id,true),"Cannot end ordinary touch/write");
                if(mode==2 || mode==3 || mode==4)check(mirror->advanceManualClock(100001),"Cannot expire mirror hold");
                if(mode==3)check(mirror->setManualRead(id,false),"Cannot begin new gesture after release");
                auto &receiver=dynamic_cast<PreparedProgramInstrument &>(target->instrument());
                check(receiver.setAutomationParameter(id,.91) && target->inheritManualState(*mirror),"First pool did not inherit ordinary manual state");
                double value=0;check(receiver.lastAutomationValue(id,value),"Inherited value missing");
                const double expected=mode==2 || mode==4 || mode==6?.91:mode==5?.37:mode==7?.61:.23;
                check(std::abs(value-expected)<1e-12,"Mirror inherited future/expired/incorrect parameter value");
                if(mode==1){
                    std::array<float,2> out{};check(target->render(out.data(),1),"Cannot render one-sample release");
                    auto &receiverNext=dynamic_cast<PreparedProgramInstrument &>(next->instrument());
                    check(receiverNext.setAutomationParameter(id,.91) && next->inheritManualState(*target),"Cannot inherit after mirror release");
                    check(receiverNext.lastAutomationValue(id,value) && value==.91,"One-sample ordinary release became permanent at handoff");
                }
                target->stopProcessing();next->stopProcessing();
            }catch(...){failure=std::current_exception();target->stopProcessing();next->stopProcessing();}});audio.join();if(failure)std::rethrow_exception(failure);++cases;
        }
    }
    MirrorOrigin origin;for(unsigned i=0;i<513;++i)origin.snapshot.push_back({i,"",.4});
    auto mirror=PreparedProgramPosition::manualMirror(0,origin,48000);origin.frozen=true;
    for(unsigned i=0;i<512;++i)check(mirror->setManualParameter(i,.2,true),"Mirror rejected bounded Write state");
    check(!mirror->setManualParameter(512,.2,true) && mirror->setManualRead(UINT32_MAX,true) && mirror->advanceManualClock(1) && mirror->setManualParameter(512,.2,true),"Mirror capacity/release is not bounded or reusable");
    std::cout<<"PASS ordinary manual mirror: "<<cases<<" direct/isolated CLAP/VST3 handoffs; latch, Write, one-sample release, expiry, retouch, unknown value, observed automation and 512-slot capacity; no origin SDK access after construction\n";
}
static void channelModePositions(char **argv){
    constexpr double rate=48000;
    constexpr unsigned onset=200,frames=400;
    auto seed=makePlugin(argv[2],rate,0,{});
    check(seed->sendMidiCC({2,7,127}),"Mode position fixture volume rejected");
    std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
    auto d=document(argv[2],capturePluginState(*seed),true);
    d.channels.resize(1);
    auto &pattern=d.patterns[0];pattern.notes.resize(2);pattern.midiCaptureId="mode-position-capture";
    for(auto &note:pattern.notes){note.duration=Beat(600,24000);note.pitchCurve.clear();}
    auto &released=pattern.notes[0];released.midiOrder=2;released.midiCaptureId=pattern.midiCaptureId;
    auto &survivor=pattern.notes[1];survivor.start=Beat(onset*100+24,2400000);survivor.pitch.value=440;
    auto program=pattern.midiControls[1];program.at=Beat{};program.order=1;
    auto mode=program;mode.id="channel-mode-position";mode.kind=MidiControlKind::Controller;mode.order=3;
    mode.at=Beat(onset,24000);mode.orderAt=mode.at;
    auto edited=mode;edited.id="edited-volume-position";edited.at=survivor.start;
    edited.controller=7;edited.value=127;edited.order=0;edited.orderAt=Beat{};
    struct Scenario {unsigned controller;bool trimmed=false,sustain=false;};
    constexpr Scenario scenarios[]{{124},{125},{126},{127},{123,true},{123,true,true}};
    unsigned compared=0,trimCompared=0;
    for(const auto scenario:scenarios)for(bool isolated:{false,true}){
        const unsigned oldOnset=scenario.trimmed?100:onset;
        released.start=Beat(oldOnset,24000);released.midiOrderAt=released.start;
        d.clips[0].sourceOffset=scenario.trimmed?mode.at:Beat{};
        mode.controller=scenario.controller;mode.value=scenario.controller==126?1u:0u;
        pattern.midiControls={program,mode,edited};
        if(scenario.sustain){
            auto pedal=edited;pedal.id="trim-pedal-down";pedal.at=Beat(150,24000);pedal.controller=64;
            pattern.midiControls.insert(pattern.midiControls.begin()+1,pedal);
            pedal.id="trim-pedal-up";pedal.at=Beat(300,24000);pedal.value=0;
            pattern.midiControls.push_back(pedal);
        }
        const auto replay=compileProgramClipReplayPlan(d,compilePlayback(d,rate),rate);
        const auto &plan=replay.plan;
        const auto boundary=scenario.trimmed?unsigned(replay.prefixFrames):onset;
        const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        for(unsigned start:{boundary,boundary+1}){
            auto position=preparePluginProgramPosition(plan,0,d.channels[0],{},rate,start,worker,512,{},nullptr,true);
            const auto latency=position->latencyFrames();
            std::exception_ptr failure;
            std::thread audio([&]{try{
                std::array<float,256> out{};
                for(unsigned frame=start;frame<boundary+frames+latency;){
                    const unsigned count=std::min(113u,boundary+frames+latency-frame);
                    check(position->render(out.data(),int(count)),"Mode position continuation failed");
                    for(unsigned i=0;i<count;++i){
                        const int t=int(frame+i)-int(boundary+latency);
                        if(t<0){
                            if(scenario.trimmed)check(out[2*i]==0 && out[2*i+1]==0,"Trim leaked pre-boundary audio");
                            continue;
                        }
                        const double phase=2*std::numbers::pi*t/rate;
                        double expected=.06*std::sin(440*phase);
                        const int releaseStart=scenario.sustain?100:0;
                        const double oldGain=std::clamp((releaseStart+64-t)/64.,0.,1.);
                        const double oldPhase=2*std::numbers::pi*(t+onset-oldOnset)/rate;
                        expected+=.06*oldGain*std::sin(431*oldPhase);
                        check(std::abs(out[2*i]-expected)<2e-6 && out[2*i]==out[2*i+1],
                              "Mode position lost the released note's tail or changed the later note");
                        ++compared;
                        if(scenario.trimmed)++trimCompared;
                    }
                    frame+=count;
                }
                position->stopProcessing();
            }catch(...){failure=std::current_exception();position->stopProcessing();}});
            audio.join();if(failure)std::rethrow_exception(failure);
        }
    }
    std::cout<<"PASS CLAP channel modes at and after seek: "<<compared<<" stereo frames match the expected release and surviving voice\n";
    std::cout<<"PASS trimmed CLAP CC123: "<<trimCompared<<" stereo frames match continuous phase and release with and without sustain\n";
}
static void latePrefixPositions(char **argv,bool freeRunning=false){
    constexpr auto phaseEnvironment="CENTWEAVE_TEST_CLAP_FREE_RUNNING_ATTACK";
    if(freeRunning)check(_putenv_s(phaseEnvironment,"1")==0,"Could not enable the free-running CLAP fixture");
    struct PhaseEnvironment {
        const char *key;
        ~PhaseEnvironment(){if(key)_putenv_s(key,"");}
    } guard{freeRunning?phaseEnvironment:nullptr};
    constexpr unsigned after=1536;
    const unsigned first=48000*(freeRunning?2:60*6)+173, end=first+after;
    for(unsigned kind=0;kind<(freeRunning?1u:2u);++kind)for(bool isolated:{false,true}){
        const auto path=std::filesystem::absolute(pathFromUtf8(argv[2+kind]));
        const auto worker=isolated?std::filesystem::absolute(pathFromUtf8(argv[1])):std::filesystem::path{};
        auto d=document(path,{},kind==0);
        auto &pattern=d.patterns.front();
        pattern.midiControls.push_back({newId(),Beat{},d.channels.front().id,2,7,127,false});
        std::stable_sort(pattern.midiControls.begin(),pattern.midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
        d.clips.front().start=Beat(first,24000);
        auto plan=std::make_shared<const RenderPlan>(compilePlayback(d,48000));
        check(!plan->pluginDispatch.empty() && plan->pluginDispatch.front().frame==first,
              "Late source fixture contains a dispatch before its clip");
        auto linear=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,0,worker,512,{},nullptr,true);
        std::vector<float> reference((after+256)*2);
        const unsigned retained=first-256;
        std::array<float,512> pcm{},bus{};
        auto consume=[&](PreparedProgramPosition &position,unsigned limit,auto output){
            while(position.frame()<limit){
                const auto at=unsigned(position.frame());
                const auto block=std::min(256u,limit-at);
                check(position.render(pcm.data(),int(block)) && position.copyOutputBus(0,bus.data(),int(block)),
                      "Late source PCM block failed");
                for(unsigned i=0;i<2*block;++i){
                    check(pcm[i]==bus[i],"Late source changed its main output");
                    output(at*2+i,pcm[i]);
                }
            }
            position.stopProcessing();
        };
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        consume(*linear,first,[&](unsigned i,float sample){
            check(sample==0,"Inactive prepared receiver produced audio");
            if(i>=retained*2)reference[i-retained*2]=sample;
        });
        const auto referenceMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        consume(*linear,end,[&](unsigned i,float sample){reference[i-retained*2]=sample;});
        check(std::any_of(reference.begin(),reference.end(),[](float sample){return std::abs(sample)>.01f;}),
              "Late source comparison has no audible notes");
        for(unsigned target:{first-77,first,first+601}){
            const auto start=Clock::now();
            auto seek=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,target,worker,512,{},nullptr,true);
            const auto seekMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            check(seek->frame()==target,"Late preparation did not preserve the requested frame");
            float error=0;
            consume(*seek,end,[&](unsigned i,float sample){
                error=std::max(error,std::abs(sample-reference[i-retained*2]));
            });
            std::cout<<"LATE_PREFIX format="<<(kind?"vst3":"clap")<<" isolated="<<isolated
                     <<" freeRunning="<<freeRunning<<" first="<<first<<" seek="<<target
                     <<" manualPrefixMs="<<referenceMs<<" seekWithLoadMs="<<seekMs
                     <<" maxPcmError="<<error<<std::endl;
            check(error<2e-6f,"Position replay changed first-note phase, CC, notes or latency");
        }
    }
}
static void receiverGapReplay(char **argv){
    constexpr auto setting="CENTWEAVE_TEST_CLAP_FREE_RUNNING_ATTACK";
    check(_putenv_s(setting,"1")==0,"Could not enable the free-running CLAP fixture");
    struct RestoreEnvironment {
        const char *key;
        ~RestoreEnvironment(){_putenv_s(key,"");}
    } restore{setting};
    constexpr unsigned rate=48000, window=1280;
    const auto path=std::filesystem::absolute(pathFromUtf8(argv[2]));
    for(bool isolated:{false,true})for(bool keepReceiver:{false,true})
    for(const auto automation:{0u,1u,2u}){
        // Automated variants end exactly on a replay block boundary. There
        // is no ordinary render at the end to refresh the skipped snapshot.
        const unsigned target=rate*2+(automation?0:96);
        const unsigned late=target+77, end=target+window;
        const auto worker=isolated?std::filesystem::absolute(pathFromUtf8(argv[1])):std::filesystem::path{};
        auto d=document(path,{},true);
        d.channels.resize(1);
        auto &pattern=d.patterns[0];
        pattern.notes.resize(1);
        pattern.midiControls.clear();
        for(const unsigned controller:{7u,64u,66u})
            pattern.midiControls.push_back({newId(),Beat{},d.channels[0].id,2,controller,
                                            controller==7?127u:0u,false});
        auto &clip=d.clips[0];
        clip.length=Beat(600,rate/2);
        if(keepReceiver){
            clip.length=Beat(end+512,rate/2);
            auto attack=pattern.notes[0];
            attack.id=newId();attack.start=Beat(late,rate/2);
            pattern.notes.push_back(std::move(attack));
        }else{
            auto later=clip;
            later.id=newId();later.start=Beat(late,rate/2);
            d.clips.push_back(std::move(later));
        }
        if(automation){
            AutomationLane lane;
            lane.id="receiver-gap-gain";
            lane.channelId=d.channels[0].id;
            lane.parameter="plugin:0";
            lane.step=automation==1;
            lane.points={{"start",Beat{},.81},{"before-target",Beat(target-13,rate/2),.37},
                         {"at-target",Beat(target,rate/2),.62},{"after-onset",Beat(late+80,rate/2),.92}};
            d.automation.push_back(std::move(lane));
        }
        const auto plan=std::make_shared<const RenderPlan>(compilePlayback(d,rate));
        check(!plan->pluginDispatch.empty() && plan->pluginDispatch.front().frame==0,
              "Receiver gap fixture did not start its initial DSP at frame zero");
        auto sample=[&](PreparedProgramPosition &source){
            std::array<float,512> pcm{};
            std::array<float,window*2> kept{};
            while(source.frame()<end){
                const auto at=source.frame();
                // The target's point must stay pending until the first
                // sample there, even if the whole preceding gap was skipped.
                if(automation && at==target){
                    auto &bank=static_cast<PreparedProgramInstrument &>(source.instrument());
                    double value=0;
                    check(bank.lastAutomationValue(0,value) && std::abs(value-.37)<1e-12,
                          "Replay did not retain the last automation value before the target");
                }
                const auto boundary=at<target?target:end;
                const auto block=unsigned(std::min<std::uint64_t>(256,boundary-at));
                check(source.render(pcm.data(),int(block)),"Receiver gap rendering failed");
                for(auto f=std::max<std::uint64_t>(at,target);f<at+block;++f){
                    kept[2*(f-target)]=pcm[2*(f-at)];
                    kept[2*(f-target)+1]=pcm[2*(f-at)+1];
                }
            }
            source.stopProcessing();
            return kept;
        };
        auto linear=preparePluginProgramPosition(plan,0,d.channels[0],{},rate,0,worker,512,{},nullptr,true);
        const auto reference=sample(*linear);
        check(std::any_of(reference.begin(),reference.end(),[](float value){return std::abs(value)>.01f;}),
              "Receiver gap lost its later audible attack");
        PluginProgramPositionJob seek(plan,0,d.channels[0],{},rate,target,77,worker,512,{},
                                      true,false,nullptr,{},std::nullopt,nullptr,true);
        while(seek.status().phase==PluginProgramPositionJob::Phase::Replaying){
            seek.pump();
            std::this_thread::yield();
        }
        const auto status=seek.status();
        if(status.phase!=PluginProgramPositionJob::Phase::Ready)throw std::runtime_error(status.error);
        const auto timing=seek.replayTiming();
        auto ready=seek.take(77);
        check(ready && ready->frame()==target,"Receiver gap seek lost its target");
        const auto actual=sample(*ready);
        float error=0;
        for(std::size_t i=0;i<actual.size();++i)
            error=std::max(error,std::abs(actual[i]-reference[i]));
        std::cout<<"RECEIVER_GAP isolated="<<isolated<<" keepReceiver="<<keepReceiver
                 <<" automation="<<automation
                 <<" skippedFrames="<<timing.idleFramesSkipped<<" maxPcmError="<<error
                 <<" replayMs="<<std::chrono::duration<double,std::milli>(timing.rendered-timing.started).count()
                 <<std::endl;
        check(error<2e-6f,"Skipping a receiver gap changed its next attack or CC history");
        check(keepReceiver?timing.idleFramesSkipped==0:timing.idleFramesSkipped>=rate,
              "Replay did not distinguish inactive gaps from note-free active DSP");
    }
}
int main(int argc,char **argv){try{
    if(argc==5 && std::string_view(argv[4])=="manual-mirror"){manualMirrors(argv);return 0;}
    if(argc==5 && std::string_view(argv[4])=="late-prefix"){latePrefixPositions(argv);return 0;}
    if(argc==5 && std::string_view(argv[4])=="free-running-prefix"){latePrefixPositions(argv,true);return 0;}
    if(argc==5 && std::string_view(argv[4])=="receiver-gap"){receiverGapReplay(argv);return 0;}
    check(argc==4,"Application, voice CLAP and MIDI VST3 fixtures required");unsigned cases=0,compared=0;
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(double rate:{48000.,44100.}){
        const std::filesystem::path path=argv[2+kind];auto seed=makePlugin(path,rate,0,{});const MidiCCMessage cc{2,7,127};check(seed->sendMidiCC(cc),"Position origin CC rejected");
        std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
        auto d=document(path,capturePluginState(*seed),kind==0);const auto source=d.channels[0];auto plan=std::make_shared<const RenderPlan>(compilePlayback(d,rate));
        const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        auto reference=preparePluginProgramPosition(plan,0,source,{},rate,0,worker,1024);std::vector<float> golden(6000);
        std::exception_ptr error;std::thread linear([&]{try{
            reference->instrument().setPlaybackPreparation(true);unsigned at=0,chunk=0;const unsigned sizes[]{17,111,64,256,32,193};
            while(at<3000){const auto count=std::min(sizes[chunk++%6],3000-at);check(reference->render(golden.data()+at*2,int(count)),"Continuous source reference failed");at+=count;}
            reference->stopProcessing();reference->instrument().setPlaybackPreparation(false);
        }catch(...){error=std::current_exception();reference->stopProcessing();}});linear.join();if(error)std::rethrow_exception(error);
        const auto boundary=plan->events.front().frame;check(boundary==0,"Position reference lacks initial note");
        for(std::uint64_t start:{0u,199u,200u,601u,1023u,1301u}){
            std::atomic<std::uint64_t> progress{0};auto positioned=preparePluginProgramPosition(plan,0,source,{},rate,start,worker,1024,{},&progress);
            check(positioned->frame()==start && progress.load()==start,"Position replay did not end at requested unconsumed frame");
            std::array<float,512> out{},bus{};check(!positioned->copyOutputBus(0,bus.data(),1),"Prepared position exposed discarded pre-roll audio");
            std::thread continuation([&]{try{
                unsigned at=unsigned(start),chunk=0;const unsigned sizes[]{7,127,31,251};
                while(at<2600){const auto count=std::min(sizes[chunk++%4],2600-at);
                    check(positioned->render(out.data(),int(count)) && positioned->copyOutputBus(0,bus.data(),int(count)),"Position realtime continuation failed");
                    for(unsigned i=0;i<count*2;++i){check(std::abs(out[i]-golden[at*2+i])<2e-6 && std::abs(bus[i]-out[i])<1e-7,"Position replay changed phase, preset/CC/gates, tail, packet or latency history");++compared;}
                    at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }positioned->stopProcessing();
            }catch(...){error=std::current_exception();positioned->stopProcessing();}});continuation.join();if(error)std::rethrow_exception(error);++cases;
        }
        check(d.channels[0]==source,"Position preparation mutated project source state");
    }
    {
        auto d=document(argv[2],{},true);auto plan=std::make_shared<RenderPlan>(compilePlayback(d,48000));auto source=d.channels[0];source.asset="not-loaded.clap";
        std::stop_source stop;stop.request_stop();bool cancelled=false;
        try{preparePluginProgramPosition(plan,0,source,{},48000,0,{},1024,stop.get_token());}catch(const PluginPresetPreparationCancelled &){cancelled=true;}check(cancelled,"Position cancellation loaded SDK first");
        bool rejected=false;try{preparePluginProgramPosition(plan,0,source,{},48000,plan->length+1);}catch(const std::exception &e){rejected=std::string(e.what())=="Invalid program preparation position";}check(rejected,"Out-of-range position did not reject before loading");
        plan->pluginAutomation.push_back({0,1,{}});rejected=false;
        try{preparePluginProgramPosition(plan,0,d.channels[0],{},48000,0);}catch(const std::exception &e){rejected=std::string(e.what())=="Program position automation parameter is unavailable or selects a preset";}check(rejected,"Position preparation silently omitted unavailable source automation");
    }
    {
        auto d=document(argv[2],{},true);
        // Exercise cancellation during real DSP work. An inactive gap can
        // legitimately reach the requested position before the first poll.
        const Beat heldDuration(1200);
        d.clips[0].length=heldDuration;
        d.patterns[0].notes[0].duration=heldDuration;
        auto plan=std::make_shared<const RenderPlan>(compilePlayback(d,48000));
        std::atomic<std::uint64_t> progress{0};std::stop_source cancel;
        std::thread cancellation([&]{const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(!progress.load(std::memory_order_acquire) && std::chrono::steady_clock::now()<until)std::this_thread::sleep_for(std::chrono::milliseconds(1));cancel.request_stop();});
        bool cancelled=false;std::exception_ptr failure;
        try{preparePluginProgramPosition(plan,0,d.channels[0],{},48000,plan->length,{},1024,cancel.get_token(),&progress);}catch(const PluginPresetPreparationCancelled &){cancelled=true;}catch(...){failure=std::current_exception();}
        cancellation.join();if(failure)std::rethrow_exception(failure);
        check(cancelled && progress.load()>0 && progress.load()<plan->length,"In-progress position replay did not cancel without publishing a source");
    }
    channelModePositions(argv);
    std::cout<<"PASS program position: "<<cases<<" native/isolated CLAP/VST3 positions at 48/44.1 kHz, "<<compared<<" compared stereo samples; held voices, CC/pedals, phase/tails, unconsumed boundary, pending bridge, source isolation, cancellation and automation guard\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
