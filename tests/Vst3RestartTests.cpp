// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/DirectPluginThread.h"
#include "platform/Process.h"
#include "plugins/Vst3ParameterChanges.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PreparedProgramInstrument.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginWorker.h"
#include "plugins/PluginRenderPipeline.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include "engine/AudioEngine.h"
#include "engine/EngineProgramSources.h"
#include "engine/PluginProgramPosition.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sampler/TempoOnsetPool.h"
#include <sndfile.h>
#include <array>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include "PlaybackCursorEngineTestAccess.h"
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
using namespace cw;
static void check(bool v,const char *message){if(!v)throw std::runtime_error(message);}
static void verifyProjectNoteExpression(const std::filesystem::path &plugin,
                                        const std::filesystem::path &worker,
                                        const std::string &pluginState){
    Document project;
    project.masterGain=1;
    auto &track=project.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(plugin);
    track.pluginState=pluginState;
    track.mixer=0;
    track.pluginOutputRoutes={0,-1,-1};

    auto &clip=project.clips.front();
    clip.channelId=track.id;
    clip.length=Beat(2);
    project.loopRange=true;
    project.loopStart=Beat(3,4);
    project.loopEnd=Beat(3,2);
    auto &pattern=project.patterns.front();
    Note first{newId(),Beat(1,4),Beat(3,2),Pitch{PitchBinding::AbsoluteHz,440},.25,track.id};
    first.midiChannel=11;
    first.pressureCurve={{Beat{},.2,true}};
    first.brightnessCurve={{Beat{},.2,true}};
    Note second{newId(),Beat(1,2),Beat(3,4),Pitch{PitchBinding::AbsoluteHz,442},.5,track.id};
    second.midiChannel=11;
    second.pressureCurve={{Beat{},.8,true},{Beat(1,2),.1,true}};
    second.brightnessCurve={{Beat{},.7,true},{Beat(1,4),.45,true}};
    pattern.notes={first,second};
    pattern.masterExpression={
        {newId(),Beat{},track.id,11,.3,false},
        {newId(),Beat{},track.id,11,64./127,true},
        {newId(),Beat(5,8),track.id,11,.55,false},
        {newId(),Beat(5,8),track.id,11,.75,true}
    };
    const auto file=std::filesystem::temp_directory_path()/pathFromUtf8("centweave-vst3-expression-"+newId()+".cwv");
    struct RemoveProject {
        const std::filesystem::path &path;
        ~RemoveProject(){std::error_code error;std::filesystem::remove(path,error);}
    } removeProject{file};
    saveProject(project,file);
    const auto reopened=loadProject(file);
    check(reopened==project,"VST3 project changed note or manager expression on reopen");

    auto expected=[](bool secondActive,double managerPressure,double managerBrightness,
                     double secondPressure,double secondBrightness){
        const auto contribution=[&](double velocity,double pressure,double brightness){
            const auto p=.2+.6*std::max(pressure,managerPressure);
            const auto b=.25+.5*std::clamp(brightness+managerBrightness-64./127,0.,1.);
            return velocity*(.02*p+.04*b);
        };
        return .025+contribution(.25,.2,.2)+
            (secondActive?contribution(.5,secondPressure,secondBrightness):0.);
    };
    for(const bool isolated:{false,true}){
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(reopened,plugin.parent_path(),48000,true,
                        isolated?worker:std::filesystem::path{});
        auto render=[&](unsigned frames){
            std::vector<float> audio(frames*2);
            for(unsigned at=0;at<frames;at+=256){
                engine->process(audio.data()+2*at,std::min(256u,frames-at));
                check(!engine->takePluginProcessingError(),"VST3 project expression processing failed");
            }
            return audio;
        };
        auto verify=[&](const std::vector<float> &audio,unsigned frame,double amplitude){
            amplitude*=Note::velocityPlaybackGain;
            check(frame<audio.size()/2,"VST3 project expression sample outside capture");
            const double left=audio[2*frame],right=audio[2*frame+1];
            if(std::abs(left-amplitude)>1e-6 || std::abs(right-amplitude)>1e-6)
                std::cerr<<"VST3 project expression isolated="<<isolated<<" frame="<<frame
                         <<" observed="<<left<<','<<right<<" expected="<<amplitude<<'\n';
            check(std::abs(left-amplitude)<=1e-6 && std::abs(right-amplitude)<=1e-6,
                  "VST3 project expression did not preserve independent member and manager values");
        };
        const auto initial=render(44000);
        const auto latency=engine->latencyFrames();
        verify(initial,9000+latency,expected(false,.3,64./127,0,0));
        verify(initial,13500+latency,expected(true,.3,64./127,.8,.7));
        verify(initial,16700+latency,expected(true,.55,.75,.8,.7));
        verify(initial,21000+latency,expected(true,.55,.75,.8,.45));
        verify(initial,26600+latency,expected(true,.55,.75,.1,.45));
        verify(initial,32500+latency,expected(false,.55,.75,0,0));
        engine->stopProcessing();
        engine->seek(20000);
        const auto fromMiddle=render(13300);
        verify(fromMiddle,1300+latency,expected(true,.55,.75,.8,.45));
        verify(fromMiddle,6600+latency,expected(true,.55,.75,.1,.45));
        verify(fromMiddle,12500+latency,expected(false,.55,.75,0,0));
        engine->stopProcessing();
        engine->setLoop(true);
        engine->seek(18000);
        const auto looped=render(54000);
        for(unsigned pass=0;pass<3;++pass){
            const auto start=pass*18000+latency;
            verify(looped,start+3000,expected(true,.55,.75,.8,.45));
            verify(looped,start+8600,expected(true,.55,.75,.1,.45));
            verify(looped,start+14500,expected(false,.55,.75,0,0));
        }
        engine->stopProcessing();
    }
    std::cout<<"PASS VST3 project member and manager pressure/brightness, save/reopen, seek and three loops\n";
}
static void verifyExpiredVst3Receiver(const std::filesystem::path &plugin,const std::string &state){
    constexpr MidiControlAddress lane{9,2};
    auto expired=makePlugin(plugin,48000,0,state);
    auto *controller=expired.get();
    std::vector<PreparedProgramInstrument::Receiver> receivers;
    receivers.push_back({1,lane,std::nullopt,0,std::move(expired)});
    receivers.push_back({2,lane,std::nullopt,UINT64_MAX,makePlugin(plugin,48000,0,state)});
    auto actual=std::make_unique<PreparedProgramInstrument>(std::move(receivers));
    receivers.clear();
    receivers.push_back({2,lane,std::nullopt,UINT64_MAX,makePlugin(plugin,48000,0,state)});
    auto reference=std::make_unique<PreparedProgramInstrument>(std::move(receivers));
    for(auto *bank:{actual.get(),reference.get()})
        check(bank->startMidiNoteInProgramReceiver(2,201,431,.25,{},lane),
              "Private prepared VST3 note was rejected");

    std::array<float,512> full{},expected{},bus{},expectedBus{};
    for(unsigned block=0;block<6;++block){
        if(block==2){
            controller->setParameter(1005,.875);
            check(controller->processingSuspendedForRestart(),"Expired SDK controller did not request an I/O rescan");
            check(!actual->processingSuspendedForRestart() && !actual->takeRestartRequest(),
                  "Expired SDK controller restarted the audible program bank");
        }
        for(auto *bank:{actual.get(),reference.get()})bank->setEventProjectFrame(block*256);
        actual->render(full.data(),256);
        reference->render(expected.data(),256);
        check(full==expected && !actual->takeProcessingError(),"Expired SDK rescan interrupted the audible program");
        for(std::size_t output=0;output<actual->outputBusCount();++output){
            check(actual->copyOutputBus(output,bus.data(),256) &&
                  reference->copyOutputBus(output,expectedBus.data(),256) && bus==expectedBus,
                  "Expired SDK rescan interrupted a routed output bus");
        }
    }
    check(actual->logicalVoices()==1 && std::any_of(full.begin(),full.end(),[](float sample){return std::abs(sample)>1e-5f;}),
          "Private prepared VST3 test did not sustain audio");
    actual->stopProcessing();reference->stopProcessing();
    std::cout<<"PASS expired native VST3 I/O notification preserves active program PCM and every routed output\n";
}
#ifdef _WIN32
static void verifyProcessingHandoff(const std::filesystem::path &plugin,const std::string &state){
    constexpr auto variable=L"CENTWEAVE_TEST_VST3_RESET_DELAY_ON_PROCESSING";
    check(SetEnvironmentVariableW(variable,L"1"),"Could not configure VST3 delay reset fixture");
    struct ResetFixture {const wchar_t *name;~ResetFixture(){SetEnvironmentVariableW(name,nullptr);}} reset{variable};
    Document project;
    project.bpm=120;
    auto &track=project.channels.front();
    track.kind="vst3";track.asset=pathToUtf8(plugin);track.pluginState=state;
    auto &clip=project.clips.front();clip.channelId=track.id;clip.length=Beat(2);
    Note note{newId(),Beat{},Beat(1,48),Pitch{PitchBinding::AbsoluteHz,431},.75,track.id};
    note.midiChannel=11;
    project.patterns.front().notes={note};
    project.patterns.front().midiControls={{newId(),Beat{},track.id,11,7,127,false}, {newId(),Beat(1,96),track.id,11,66,127,false}};
    auto plan=std::make_shared<const RenderPlan>(compilePlayback(project,48000));
    using Job=PluginProgramPositionJob;
    const auto finish=[](Job &job){
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(job.status().phase==Job::Phase::Replaying && std::chrono::steady_clock::now()<deadline){
            job.pump();std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    for(const bool retry:{false,true}){
        constexpr unsigned initial=2048,continued=3072,observe=256;
        Job job(plan,0,track,plugin.parent_path(),48000,initial,1);
        finish(job);
        auto actual=job.take(1);
        check(bool(actual),"Reset-on-processing VST3 replay did not prepare");
        if(retry){
            check(job.resume(actual,continued),"Reset-on-processing VST3 replay could not resume");
            finish(job);
            actual=job.take(1);
            check(bool(actual),"Resumed reset-on-processing VST3 replay did not prepare");
        }
        auto reference=preparePluginProgramPosition(plan,0,track,plugin.parent_path(),48000,0);
        const auto position=retry?continued:initial;
        std::exception_ptr error;
        std::thread audio([&]{try{
            std::array<float,2*observe> actualAudio{},referenceAudio{},actualBus{},referenceBus{};
            for(std::size_t bus=0;bus<actual->instrument().outputBusCount();++bus)
                check(!actual->copyOutputBus(bus,actualBus.data(),observe),
                      "An unpublished history block appeared as live routed output");
            for(unsigned at=0;at<position;at+=observe)
                check(reference->render(referenceAudio.data(),observe),"Continuous VST3 reference failed");
            check(reference->render(referenceAudio.data(),observe) && actual->render(actualAudio.data(),observe),
                  "VST3 processing handoff failed");
            check(std::abs(referenceAudio.front())>1e-5f,"Continuous VST3 reference was silent at handoff");
            check(actualAudio==referenceAudio,"VST3 processing handoff cleared the replayed delay line");
            for(std::size_t bus=0;bus<actual->instrument().outputBusCount();++bus){
                check(actual->copyOutputBus(bus,actualBus.data(),observe) &&
                      reference->copyOutputBus(bus,referenceBus.data(),observe) && actualBus==referenceBus,
                      "VST3 processing handoff changed a routed output");
            }
        }catch(...){error=std::current_exception();}
        actual->stopProcessing();reference->stopProcessing();
        });
        audio.join();
        if(error)std::rethrow_exception(error);
    }
    std::cout<<"PASS VST3 processing handoff preserves replayed delay on first adoption and retry\n";
}
#endif
static void verifyTransportSamplePosition(const std::filesystem::path &plugin,
                                          const std::filesystem::path &worker){
    constexpr unsigned rate=48000;
    auto seed=makePlugin(plugin,rate,0,{});
    seed->setParameter(1002,.75);
    seed->setParameter(1007,.96875);
    const auto state=capturePluginState(*seed);

    for(const bool isolated:{false,true}){
        const auto workerPath=isolated?worker:std::filesystem::path{};
        for(const unsigned sourceKind:{0u,1u,2u}){
            const bool instrument=sourceKind!=0;
            Document project;
            project.masterGain=1;
            project.bpm=120;
            project.tempo={{newId(),Beat(1),60,false}};
            project.loopRange=true;
            project.loopStart=Beat(5,4);
            project.loopEnd=Beat(3,2);
            project.clips.front().length=Beat(3);
            project.patterns.front().notes.clear();
            auto &track=project.channels.front();
            track.kind=instrument?"vst3":"sampler";
            track.asset=instrument?pathToUtf8(plugin):std::string{};
            if(instrument){
                track.pluginState=state;
                track.pluginOutputRoutes={0,-1,-1};
                if(sourceKind==2){
                    project.clips.front().sourceOffset=Beat(1,4);
                    project.patterns.front().notes.push_back({newId(),Beat{},Beat(3),
                        Pitch{PitchBinding::AbsoluteHz,440},.5,track.id});
                }
            }else{
                PluginSlot slot;
                slot.id=newId();
                slot.asset=pathToUtf8(plugin);
                slot.state=state;
                project.mixer.front().effects.push_back(slot);
            }

            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(project,plugin.parent_path(),rate,true,workerPath,512);
            const auto latency=engine->latencyFrames();
            check(latency<=1024,"Unexpected latency in VST3 transport probe");
            engine->setLoop(true);
            engine->seek(45600);
            const auto sampleAt=[](unsigned offset){
                return offset<2400?45600+offset:36000+offset-2400;
            };
            const std::array<unsigned,5> blockSizes{127,256,59,256,131};
            unsigned rendered=0,verified=0;
            for(unsigned block=0;rendered<6200;++block){
                std::array<float,512> audio{};
                const auto frames=blockSizes[block%blockSizes.size()];
                engine->process(audio.data(),frames);
                check(!engine->takePluginProcessingError(),"VST3 song transport probe failed");
                for(unsigned i=0;i<frames;++i){
                    const auto at=rendered+i;
                    // Choose stable samples both before and after the loop
                    // transition, independent of delay reset/fade policy.
                    if(at<latency+128 || (at>=2400 && at<2400+latency+128))continue;
                    const auto expected=float(double(sampleAt(at-latency))*(instrument?Note::velocityPlaybackGain:1)/65536.);
                    const auto observed=audio[2*i];
                    if(std::abs(observed-expected)>1e-6)
                        std::cerr<<"VST3 song time isolated="<<isolated<<" sourceKind="<<sourceKind
                                 <<" at="<<at<<" latency="<<latency<<" observed="<<observed
                                 <<" expected="<<expected<<'\n';
                    check(std::abs(observed-expected)<=1e-6,"VST3 reported the wrong song sample after tempo change or loop");
                    ++verified;
                }
                rendered+=frames;
            }
            check(verified>2500,"VST3 transport probe skipped too many frames");
            engine->stopProcessing();
        }
    }
    std::cout<<"PASS VST3 sample-clock transport after tempo change and loop, ordinary and prepared sources plus Insert, direct and isolated\n";
}
enum class OrdinaryAudition {
    Notes,SoundOff,Damper,DamperLift,Sostenuto,SostenutoLift,Both,ResetControllers,AllNotesOff,DamperAllNotesOff,
    ScoreWaitingCc,ScoreBoundaryCc
};
static void verifyActivationOnlySourceLatency(const std::filesystem::path &path,const std::filesystem::path &worker,
                                              bool manualTouch=false,OrdinaryAudition audition=OrdinaryAudition::Notes){
    const bool cutAudition=audition==OrdinaryAudition::SoundOff || audition==OrdinaryAudition::AllNotesOff;
    const bool resetControllers=audition==OrdinaryAudition::ResetControllers;
    const bool damperAllNotesOff=audition==OrdinaryAudition::DamperAllNotesOff;
    const bool scoreBoundaryCc=audition==OrdinaryAudition::ScoreBoundaryCc;
    const bool scoreControls=audition==OrdinaryAudition::ScoreWaitingCc || scoreBoundaryCc;
    const bool sostenuto=audition==OrdinaryAudition::Sostenuto || audition==OrdinaryAudition::SostenutoLift ||
                         audition==OrdinaryAudition::Both;
    const bool damper=audition==OrdinaryAudition::Damper || audition==OrdinaryAudition::DamperLift ||
                      audition==OrdinaryAudition::Both || resetControllers || damperAllNotesOff;
    const bool liftDuring=audition==OrdinaryAudition::DamperLift || audition==OrdinaryAudition::SostenutoLift ||
                          resetControllers;
    constexpr unsigned auditionChannel=11;
    constexpr unsigned block=256,waitingFrame=8192,queueFrame=16384,laterFrame=24576;
    for(const bool isolated:{false,true}){
        // The exhausted isolated bridge primes with three callback blocks of lead.
        const auto adoptionFrame=queueFrame+(isolated?3*block:0);
        auto project=demoDocument();
        project.bpm=120;
        auto &track=project.channels.front();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pluginOutputRoutes={0,-1,-1};
        auto seed=makePlugin(path,48000,0,{});
        seed->setParameter(1002,.75);
        seed->setParameter(1006,.6875);
        track.pluginState=capturePluginState(*seed);
        auto &pattern=project.patterns.front();
        pattern.notes={{newId(),Beat{},Beat(8),Pitch{PitchBinding::AbsoluteHz,440},.8,track.id}};
        if(scoreControls){
            const auto addCc=[&](unsigned frame,unsigned value){
                pattern.midiControls.push_back({newId(),Beat(frame,24000),track.id,11,7,value,false});
            };
            addCc(1024,26);
            addCc(waitingFrame,89);
            if(scoreBoundaryCc)addCc(adoptionFrame,107);
            addCc(laterFrame,33);
        }
        project.clips.front().length=Beat(8);
        if(manualTouch)project.automation.push_back({newId(),track.id,"plugin:1011",true,true,
            {{newId(),Beat{},.2}}});
        const auto workerPath=isolated?worker:std::filesystem::path{};
        const auto bridge=isolated?1024u:0u;
        auto engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        engine->prepare(project,path.parent_path(),48000,false,workerPath,1024);
        check(!engine->hasPreparedProgramSource(0),"Late-latency test needs the ordinary source path");
        const auto generation=engine->playbackGeneration();
        std::array<float,2*block> pcm{};
        const auto advance=[&]{
            const auto position=engine->position();
            engine->process(pcm.data(),block);
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
            engine->mainThreadTick();
            check(engine->position()==position+block && engine->playbackGeneration()==generation &&
                  !engine->takePluginProcessingError(),"Late source latency interrupted playback");
        };
        const auto level=[&]{
            double mean=0;
            for(float sample:pcm)mean+=sample;
            return mean/pcm.size();
        };
        for(unsigned i=0;i<12;++i)advance();
        const auto authoredLevel=level();
        double previousEdit=0.;
        for(const auto latency:{128u,64u}){
            auto *source=engine->instrument(0);
            check(source->latencyFrames()==(latency==128?64:128)+bridge && source->logicalVoices()>0,
                  "Late source latency fixture did not start a held note");
            const auto beforeAudition=level();
            double pedalContribution=0.;
            if(damper || sostenuto){
                const auto command=[&](unsigned cc,unsigned value){
                    check(engine->previewControlChange(0,auditionChannel,cc,value),"Could not enqueue audition pedal");
                    advance();
                };
                if(damper && !sostenuto)command(64,127);
                check(engine->previewNote(313,0,440,.8,true,auditionChannel) &&
                      engine->previewExpression(313,0,.8,true),"Could not start the pedal-held audition");
                for(unsigned i=0;i<8;++i)advance();
                pedalContribution=level()-beforeAudition;
                check(pedalContribution>.005,"The pedal fixture did not hear the initial audition note");
                if(sostenuto){
                    command(66,127);
                    check(engine->previewNote(314,0,440,.8,true,auditionChannel) &&
                          engine->previewExpression(314,0,.6,true),"Could not start a note after sostenuto capture");
                    for(unsigned i=0;i<8;++i)advance();
                    check(level()-beforeAudition-pedalContribution>.005,"Uncaptured note did not sound");
                    check(engine->previewNote(314,0,440,0,false,auditionChannel),"Could not release uncaptured note");
                    for(unsigned i=0;i<8;++i)advance();
                    check(std::abs(level()-beforeAudition-pedalContribution)<1e-6,
                          "Sostenuto held a note that started after capture");
                    if(damper)command(64,127);
                }
                if(!damperAllNotesOff){
                    check(engine->previewNote(313,0,440,0,false,auditionChannel),"Could not physically release pedal-held note");
                    for(unsigned i=0;i<8;++i)advance();
                    check(std::abs(level()-beforeAudition-pedalContribution)<1e-6,"Pedal lost the held voice before rebuild");
                }
            }
            if(cutAudition){
                check(engine->previewNote(311,0,440,.8,true,2) && engine->previewNote(312,0,440,.8,true,3) &&
                      engine->previewExpression(311,0,.8,true) && engine->previewExpression(312,0,.6,true),
                      "Could not start the two audition channels");
                for(unsigned i=0;i<8;++i)advance();
                check(source->logicalVoices()==3 && source->isNoteHeld(311) && source->isNoteHeld(312),
                      "Both audition notes must be sounding before quiescence");
            }
            double heldLevel=0;
            if(manualTouch){
                check(engine->previewTimelineRead(0,1011,false) &&
                      engine->previewTimelineParameter(0,1011,.8,true) &&
                      source->setAutomationParameter(1011,.8),"Could not establish ordinary VST3 Touch");
                for(unsigned i=0;i<8;++i)advance();
                heldLevel=level();
                check(heldLevel>authoredLevel+.02,"Ordinary VST3 Touch did not change PCM before restart");
            }
            check(source->setAutomationParameter(1006,.8125),"Late source latency command was rejected");
            for(unsigned i=0;i<24 && !source->processingSuspendedForRestart();++i)advance();
            check(engine->takePluginRestartRequests().sources==1 && engine->requestSourceQuiescence(0),
                  "Late source latency did not quiesce");
            for(unsigned i=0;i<24 && !engine->sourceReadyForRestartCapture(0);++i)advance();
            const double edit=latency==128?.75:.375;
            check(engine->sourceReadyForRestartCapture(0) && source->setLiveParameter(2030,edit),
                  "Late source latency could not queue a pending GUI edit");
            if(scoreControls){
                check(engine->position()<=waitingFrame,"Score CC reached the old receiver before quiescence");
                while(engine->position()<queueFrame)advance();
                check(engine->sourceReadyForRestartCapture(0),"Waiting score CC disturbed quiescence");
            }
            if(cutAudition){
                const auto cc=audition==OrdinaryAudition::SoundOff?120u:123u;
                check(engine->previewControlChange(0,2,cc,0),"Could not queue the audition release command");
                advance();
                check(engine->sourceReadyForRestartCapture(0),"Audition release changed captured source ownership");
            }
            if(liftDuring || damperAllNotesOff){
                unsigned cc=sostenuto?66:64;
                if(resetControllers)cc=121;
                if(damperAllNotesOff)cc=123;
                check(engine->previewControlChange(0,auditionChannel,cc,0),
                      "Could not enqueue the audition pedal or channel command during quiescence");
                advance();
            }
            auto next=project;
            AudioEngine::SourceRestartTiming preparation;
            const auto priorMidi=scoreControls?engine->playbackCompileContext().midi:nullptr;
            if(scoreControls)check(priorMidi && !priorMidi->events.empty(),"Score CC snapshot was not prepared");
            check(engine->queueSourceRestart(project,next,0,&preparation,true,false,false,0,nullptr,{},true),
                  "Host refused a source latency change that only appears on reactivation");
            if(scoreControls)check(preparation.queueFrame==queueFrame && preparation.primedFrame==adoptionFrame,
                                   "Ordinary VST3 did not prime the scheduled score CC boundary");
            check(preparation.initializedFromActivatedState,
                  "Ordinary source initialized with the stale latency and needed a second state restore");
            if(manualTouch && latency==64)
                check(engine->previewTimelineRead(0,1011,true),"Could not queue the Touch release before adoption");
            for(unsigned i=0;i<32 && engine->playbackUpdatePending();++i)advance();
            for(unsigned i=0;i<8;++i)advance();
            check(!engine->takePluginRestartRequests() && engine->instrument(0)->latencyFrames()==latency+bridge &&
                  engine->latencyFrames()==128+bridge && engine->instrument(0)->logicalVoices()>0,
                  "Late source latency lost PDC, the held note or pending restart state");
            check(std::any_of(pcm.begin(),pcm.end(),[](float v){return std::abs(v)>1e-5f;}),
                  "Late source latency left the track silent");
            if(scoreControls){
                const auto refreshedMidi=engine->playbackCompileContext().midi;
                check(refreshedMidi && refreshedMidi!=priorMidi &&
                      refreshedMidi->events.size()==priorMidi->events.size(),
                      "Ordinary VST3 did not publish its refreshed score CC checkpoint snapshot");
                const auto baseline=beforeAudition+project.masterGain*(-.05+.02*edit);
                const auto expected=[&](unsigned value){return baseline+project.masterGain*.2*(double(value)-26)/127;};
                const auto matchesPcm=[&](unsigned value){
                    const auto sample=expected(value);
                    return std::ranges::all_of(pcm,[&](float actual){return std::abs(actual-sample)<1e-6;});
                };
                const auto adopted=level();
                std::cout<<"ORDINARY_RESTART_SCORE_CC isolated="<<isolated<<" boundary="<<scoreBoundaryCc
                         <<" adoption="<<engine->sourceRestartAdoptedFrame()<<" level="<<adopted
                         <<" expected="<<expected(scoreBoundaryCc?107:89)<<std::endl;
                check(engine->sourceRestartAdoptedFrame()==adoptionFrame,
                      "Ordinary VST3 did not adopt at the scheduled test boundary");
                check(matchesPcm(scoreBoundaryCc?107:89),
                      "Ordinary VST3 lost a waiting or boundary score CC");
                while(engine->position()<laterFrame+engine->latencyFrames()+512)advance();
                check(matchesPcm(33) && engine->instrument(0)->logicalVoices()==1,
                      "Ordinary VST3 did not continue scheduled CC or lost the held score note");
                std::cout<<"ORDINARY_RESTART_SCORE_CC_LATER isolated="<<isolated<<" boundary="<<scoreBoundaryCc
                         <<" level="<<level()<<" expected="<<expected(33)<<std::endl;
            }
            if(cutAudition){
                auto *replacement=engine->instrument(0);
                check(replacement->logicalVoices()==2 && !replacement->isNoteHeld(311) && replacement->isNoteHeld(312),
                      "Rebuilt VST3 resurrected the silenced audition or removed an unrelated voice");
                const auto beforeRelease=level();
                check(engine->previewNote(312,0,440,0,false,3),"Could not release the unaffected audition note");
                for(unsigned i=0;i<8;++i)advance();
                const auto audible=beforeRelease-level();
                check(replacement->logicalVoices()==1 && audible>.003,
                      "Unaffected audition was inaudible or its release removed the arrangement note");
                std::cout<<"ORDINARY_RESTART_AUDITION_RELEASE isolated="<<isolated<<" latency="<<latency
                         <<" cc="<<(audition==OrdinaryAudition::SoundOff?120:123)
                         <<" survivingAuditionLevel="<<audible<<std::endl;
            }
            if(damper || sostenuto){
                // The fixture's latency toggle changes the constant CC2
                // signal, and the queued GUI edit adds its own constant.
                const auto baseline=beforeAudition+project.masterGain*
                    ((latency==128?-.05:.05)+.02*(edit-previousEdit));
                const auto held=level()-baseline;
                check(std::abs(held-(liftDuring?0.:pedalContribution))<1e-6,
                      "Rebuilt VST3 changed the pedal-held audition PCM");
                if(!liftDuring){
                    check(engine->previewControlChange(0,auditionChannel,sostenuto?66:64,0),
                          "Could not lift the restored audition pedal");
                    for(unsigned i=0;i<8;++i)advance();
                    if(damper && sostenuto){
                        check(std::abs(level()-baseline-pedalContribution)<1e-6,
                              "Lifting sostenuto released a voice still held by damper");
                        check(engine->previewControlChange(0,auditionChannel,64,0),"Could not lift remaining damper");
                        for(unsigned i=0;i<8;++i)advance();
                    }
                }
                check(std::abs(level()-baseline)<1e-6 && engine->instrument(0)->logicalVoices()==1,
                      "Lifting audition pedals left a stuck voice or cut the arrangement");
                std::cout<<"ORDINARY_RESTART_PEDAL isolated="<<isolated<<" latency="<<latency
                         <<" mode="<<unsigned(audition)<<" held="<<held<<" expected="<<(liftDuring?0.:pedalContribution)
                         <<" released="<<level()-baseline<<std::endl;
            }
            if(manualTouch){
                // Reactivation also changes CC2 in this fixture, and the
                // queued GUI edit contributes separately to the same output.
                const auto configurationDelta=(latency==128?-.05:.05)+.02*(edit-previousEdit);
                const auto expectedHeld=heldLevel+project.masterGain*configurationDelta;
                const auto expectedRead=expectedHeld-project.masterGain*.2*(.8-.2);
                std::cout<<"ORDINARY_RESTART_TOUCH isolated="<<isolated<<" latency="<<latency
                         <<" expectedHeld="<<expectedHeld<<" expectedRead="<<expectedRead
                         <<" after="<<level()<<std::endl;
                if(latency==128){
                    check(std::abs(level()-expectedHeld)<1e-6,"Ordinary VST3 lost a held Touch at restart");
                    check(engine->previewTimelineRead(0,1011,true),"Could not release Touch after restart");
                    for(unsigned i=0;i<8;++i)advance();
                }
                check(std::abs(level()-expectedRead)<1e-6,
                      "Ordinary VST3 failed to resume the authored automation after Touch release");
            }
            previousEdit=edit;
            auto reopened=makePlugin(path,48000,0,next.channels.front().pluginState);
            const auto parameters=reopened->parameters();
            const auto pending=std::ranges::find_if(parameters,[](const auto &p){return p.id==2030;});
            check(reopened->latencyFrames()==latency && pending!=parameters.end() && std::abs(pending->value-edit)<1e-7,
                  "Late source latency or pending parameter disappeared on reopen");
            project=std::move(next);
            std::cout<<"PASS held VST3 source with activation-only latency isolated="<<isolated
                     <<" latency="<<latency+bridge<<" pdc="<<engine->latencyFrames()
                     <<" activatedStateInitialization="<<preparation.initializedFromActivatedState
                     <<" touch="<<manualTouch
                     <<" captureMs="<<preparation.captureMs<<" instanceMs="<<preparation.instanceMs<<'\n';
            if(scoreControls)break;
        }
        engine->stopProcessing();
    }
}

enum class OriginPedals {None,Damper,DamperLift,Sostenuto,SostenutoLift,Both};
static void verifyPreparedOriginLatency(const std::filesystem::path &path,const std::filesystem::path &worker,
                                       bool growGraphDuringPlayback=false,bool growFromOrigin=false,
                                       OriginPedals pedals=OriginPedals::None){
    constexpr unsigned rate=48000,frames=128;
    auto seed=makePlugin(path,rate,0,{});
    seed->setParameter(1002,growGraphDuringPlayback || growFromOrigin?.75:.25);
    seed->setParameter(1006,.6875);
    Document project;
    project.bpm=120;
    project.masterGain=1;
    auto &track=project.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(path);
    track.pluginState=capturePluginState(*seed);
    track.pluginOutputRoutes={0,-1,-1};
    project.clips.front().length=Beat(8);
    auto &pattern=project.patterns.front();
    pattern.notes={{newId(),Beat{},Beat(6),{PitchBinding::AbsoluteHz,440},.5,track.id}};
    pattern.notes.front().midiChannel=11;
    pattern.midiControls={{newId(),Beat(1,32),track.id,11,66,127,false}};
    // Only the independent arrangement sends the sample-position ramp.
    project.automation.push_back({newId(),track.id,"plugin:1007",true,true,{{newId(),Beat{},.96875}}});
    if(growGraphDuringPlayback){
        auto other=track;
        other.id=newId();
        other.muted=true;
        project.channels.push_back(std::move(other));
    }else if(growFromOrigin){
        // An independent ramp on the right verifies the common delay taps
        // while the arrangement and the restarting audition share the left.
        track.pan=-1;
        auto other=track;
        other.id=newId();
        other.pan=1;
        seed->setParameter(1007,.96875);
        other.pluginState=capturePluginState(*seed);
        project.channels.push_back(std::move(other));
    }

    for(const bool isolated:{false,true}){
        const auto bridge=isolated?512u:0u;
        const auto budget=128u+bridge;
        auto authored=project;
        auto engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        engine->prepare(authored,path.parent_path(),rate,false,isolated?worker:std::filesystem::path{},512);
        auto *timeline=engine->renderInstrument(0);
        const auto generation=engine->playbackGeneration();
        const auto timelineLatency=(growGraphDuringPlayback || growFromOrigin?64u:128u)+bridge;
        check(engine->hasPreparedProgramSource(0) && engine->latencyFrames()==timelineLatency,
              "Origin latency fixture did not prepare the independent timeline");
        std::array<float,frames*2> pcm{};
        std::array<float,frames> preview{};
        const auto nsAt=[](std::uint64_t frame){
            return 1'000'000'000ULL+(frame*1'000'000'000ULL+rate/2)/rate;
        };
        if(growGraphDuringPlayback){
            auto *other=engine->instrument(1);
            const auto tick=[&]{
                engine->process(pcm.data(),frames);
                if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                engine->mainThreadTick();
                check(engine->playbackGeneration()==generation && engine->renderInstrument(0)==timeline &&
                      !engine->takePluginProcessingError(),"Parallel source growth rebuilt the timeline");
            };
            for(unsigned i=0;i<16;++i)tick();
            check(other->setAutomationParameter(1006,.8125),"Could not grow the parallel source latency");
            for(unsigned i=0;i<24 && !other->processingSuspendedForRestart();++i)tick();
            check(engine->takePluginRestartRequests().sources==2 && engine->requestSourceQuiescence(1),
                  "Could not quiesce the parallel source");
            for(unsigned i=0;i<24 && !engine->sourceReadyForRestartCapture(1);++i)tick();
            auto next=authored;
            check(engine->queueSourceRestart(authored,next,1,nullptr,true),"Could not queue parallel source growth");
            for(unsigned i=0;i<32 && engine->playbackUpdatePending();++i)tick();
            check(engine->latencyFrames()==budget && timeline->latencyFrames()==timelineLatency &&
                  engine->instrument(1)!=other && !engine->playbackUpdatePending(),
                  "Parallel source did not grow only the graph budget");
            authored=std::move(next);
        }
        unsigned retimedFrames=0;
        const auto advance=[&](unsigned count=0){
            if(!count)count=frames;
            const auto from=engine->position();
            const auto previousBudget=engine->latencyFrames();
            engine->processInputAt(nullptr,0,pcm.data(),count,nsAt(from));
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
            engine->mainThreadTick();
            const auto activeBudget=engine->latencyFrames();
            const bool retimed=activeBudget!=previousBudget;
            check(engine->position()==from+count && engine->playbackGeneration()==generation &&
                  (activeBudget==budget || (growFromOrigin && activeBudget==timelineLatency)) &&
                  (!retimed || (growFromOrigin && activeBudget==budget && activeBudget==previousBudget+64)) &&
                  engine->renderInstrument(0)==timeline && timeline->latencyFrames()==timelineLatency &&
                  !engine->takePluginProcessingError(),"Editable source restart interrupted the independent timeline");
            if(from<activeBudget)return;
            if(retimed)check(count>=64,"Editable source test must see the complete retiming crossfade");
            for(unsigned i=0;i<count;++i){
                auto arrangement=float(double(from+i-activeBudget)*Note::velocityPlaybackGain/65536.);
                if(retimed && i<64){
                    const auto outgoing=float(double(from+i-previousBudget)*Note::velocityPlaybackGain/65536.);
                    arrangement=outgoing+(arrangement-outgoing)*(float(i+1)/64.f);
                    ++retimedFrames;
                }
                preview[i]=pcm[2*i]-arrangement;
                const auto rightError=std::abs(pcm[2*i+1]-(growFromOrigin?arrangement:pcm[2*i]));
                check(preview[i]>=-1e-6f && rightError<1e-6f,
                      "Editable source restart replaced or misaligned the arrangement output");
            }
        };
        while(engine->position()<4096)advance();
        const bool pedalTest=pedals!=OriginPedals::None;
        const bool selected=pedals==OriginPedals::Sostenuto || pedals==OriginPedals::SostenutoLift ||
                            pedals==OriginPedals::Both;
        const unsigned previewChannel=pedalTest?11u:0u, pedal=selected?66u:64u;
        const float idlePreview=preview.back();
        if(pedalTest && !selected){
            check(engine->previewControlChange(0,previewChannel,64,127),"Could not press the audition damper");
            advance();
        }
        check(engine->previewNote(91,0,440,.8,true,previewChannel),"Could not start the audition note");
        for(unsigned i=0;i<12;++i)advance();
        if(pedalTest){
            check(engine->previewExpression(91,0,.2,true),"Could not establish the note marker baseline");
            for(unsigned i=0;i<8;++i)advance();
        }
        const auto unmarkedPreview=preview.back();
        if(pedalTest){
            check(engine->previewExpression(91,0,.8,true),"Could not mark the pedal-held note's PCM");
            for(unsigned i=0;i<8;++i)advance();
        }
        const auto capturedPreview=preview.back();
        const auto capturedExpression=capturedPreview-unmarkedPreview;
        if(pedalTest)check(capturedExpression>.005f,"The captured note has no independent PCM marker");
        check(capturedPreview-idlePreview>.01f,"The original preview route was silent");
        if(selected){
            check(engine->previewControlChange(0,previewChannel,66,127),"Could not capture the first key");
            advance();
            check(engine->previewNote(92,0,440,.8,true,previewChannel),"Could not play a key after the capture");
            check(engine->previewExpression(92,0,.6,true),"Could not mark the uncaptured note's PCM");
            for(unsigned i=0;i<12;++i)advance();
            if(engine->instrument(0)->logicalVoices()!=2 || preview.back()-capturedPreview<=.005f)throw std::runtime_error(
                  "The second key did not contribute to the audition (voices="+
                  std::to_string(engine->instrument(0)->logicalVoices())+", before="+
                  std::to_string(capturedPreview)+", after="+std::to_string(preview.back())+")");
            check(engine->previewNote(92,0,440,0,false,previewChannel),"Could not release the uncaptured key");
        }
        if(pedalTest){
            check(engine->previewNote(91,0,440,0,false,previewChannel),"Could not release the pedal-held key");
            for(unsigned i=0;i<8;++i)advance();
            check(engine->instrument(0)->logicalVoices()==unsigned(selected) &&
                  std::abs(preview.back()-capturedPreview)<1e-6f,
                  "The pedal did not retain exactly the expected physically released note");
        }
        if(pedals==OriginPedals::Both){
            check(engine->previewControlChange(0,previewChannel,64,127),"Could not add the damper to the captured note");
            advance();
        }
        for(const auto nativeLatency:{64u,128u}){
            if((growGraphDuringPlayback || growFromOrigin) && nativeLatency==64u)continue;
            auto *origin=engine->instrument(0);
            check((pedalTest || origin->logicalVoices()>0) && origin->setAutomationParameter(1006,.8125),
                  "Could not request activation-only latency change on the audition source");
            // The old path can retain PCM both inside the audition receiver
            // and in the graph delay shared with its independent timeline.
            const auto buffered=engine->latencyFrames()-origin->latencyFrames();
            const auto quiesceFrames=buffered || isolated?32u:frames;
            for(unsigned i=0;i<32 && !origin->processingSuspendedForRestart();++i)advance(quiesceFrames);
            const auto oldPreview=preview[quiesceFrames-1];
            unsigned preserved=0;
            bool gap=false;
            const auto checkOutgoing=[&](float sample){
                if(std::abs(sample)<1e-6f){gap=true;return;}
                check(!gap && oldPreview>.01f && std::abs(sample-oldPreview)<1e-6f,
                      "Retiring audition output skipped, shifted or repeated buffered audio");
                ++preserved;
            };
            check(engine->takePluginRestartRequests().sources==1 && engine->requestSourceQuiescence(0),
                  "Editable source latency request did not quiesce");
            unsigned elapsed=0;
            for(unsigned i=0;i<24 && !engine->sourceReadyForRestartCapture(0);++i){
                advance(quiesceFrames);
                for(unsigned n=0;n<quiesceFrames;++n)checkOutgoing(preview[n]);
                elapsed+=quiesceFrames;
            }
            check(engine->sourceReadyForRestartCapture(0),"Audio owner did not release the editable source");
            const bool liftedWhileQuiesced=pedals==OriginPedals::DamperLift || pedals==OriginPedals::SostenutoLift;
            if(liftedWhileQuiesced){
                check(engine->previewControlChange(0,previewChannel,pedal,0),"Could not lift the pedal during suspension");
                advance(quiesceFrames);
            }
            auto next=authored;
            check(engine->queueSourceRestart(authored,next,0,nullptr,true),
                  "Host rejected an editable-source latency change with reserved PDC history");
            for(unsigned at=0;at<budget+frames;at+=frames){
                advance();
                for(unsigned i=0;i<frames;++i){
                    if(at+i<budget){
                        if(!growFromOrigin)checkOutgoing(preview[i]);
                    }else if(liftedWhileQuiesced)check(std::abs(preview[i]-idlePreview)<1e-6f,
                        "Lifting the damper during suspension resurrected a released note");
                    else check(preview[i]-idlePreview>.01f,"Restored audition output started on the wrong sample");
                }
            }
            if(!growFromOrigin)check(preserved>=buffered+(isolated?bridge-256u:0u) && preserved<=buffered+bridge,
                  "Audition restart did not preserve the expected bridge and compensation prefix");
            else check(retimedFrames==64 && engine->latencyFrames()==budget && engine->eqInputLatencyFrames(0)==budget,
                       "Editable source did not adopt the new graph latency and EQ clock");
            check(!engine->programOriginRestartPending() && !engine->takePluginRestartRequests() &&
                  engine->instrument(0)!=origin && engine->instrument(0)->latencyFrames()==nativeLatency+bridge &&
                  engine->instrument(0)->logicalVoices()==unsigned(!pedalTest || (selected && !liftedWhileQuiesced)),
                  "Editable source did not restore the audition gate state");
            check(makePlugin(path,rate,0,next.channels.front().pluginState)->latencyFrames()==nativeLatency,
                  "Editable source lost its new latency on reopen");
            authored=std::move(next);
            std::cout<<"PASS PREPARED_ORIGIN_LATENCY isolated="<<isolated
                     <<" nativeDelay="<<nativeLatency<<" alignedAuditionFrame="<<budget
                     <<" graphGrew="<<(growGraphDuringPlayback || growFromOrigin)<<" grewFromOrigin="<<growFromOrigin
                     <<" retimedFrames="<<retimedFrames<<" preservedOldFrames="<<preserved
                     <<" quiesceFrames="<<elapsed<<" pedals="<<unsigned(pedals)<<'\n';
        }
        if(selected)for(unsigned i=0;i<8;++i)advance();
        const auto heldAfterRestart=preview.back();
        if(selected && pedals!=OriginPedals::SostenutoLift){
            check(engine->previewExpression(91,0,.2,true),"Could not address the restored captured note");
            for(unsigned i=0;i<8;++i)advance();
            // A restart may change the fixture's constant preset signal.
            // Compare the captured note's own contribution on each instance.
            const auto expression=heldAfterRestart-preview.back();
            if(std::abs(expression-capturedExpression)>=1e-6f)throw std::runtime_error(
                "Sostenuto did not restore the captured note's own expression PCM (expected="+
                std::to_string(capturedExpression)+", actual="+std::to_string(expression)+
                ", before="+std::to_string(heldAfterRestart)+", after="+std::to_string(preview.back())+")");
            check(engine->previewExpression(91,0,.8,true),"Could not restore the captured note's expression marker");
            for(unsigned i=0;i<8;++i)advance();
        }
        if(pedals==OriginPedals::Damper || pedals==OriginPedals::Sostenuto || pedals==OriginPedals::Both)
            check(engine->previewControlChange(0,previewChannel,pedal,0),"Could not lift the migrated audition pedal");
        else if(!pedalTest)
            check(engine->previewNote(91,0,440,.8,false,previewChannel),"Could not release the migrated audition note");
        if(pedals==OriginPedals::Both){
            for(unsigned i=0;i<8;++i)advance();
            check(!engine->instrument(0)->logicalVoices() && std::abs(preview.back()-heldAfterRestart)<1e-6f,
                  "Lifting sostenuto interrupted the note still held by damper");
            check(engine->previewControlChange(0,previewChannel,64,0),"Could not lift the remaining damper");
        }
        for(unsigned i=0;i<8 && engine->instrument(0)->logicalVoices();++i)advance();
        check(!engine->instrument(0)->logicalVoices(),"Audition release was lost after the latency handoffs");
        if(growFromOrigin){
            for(unsigned i=0;i<8;++i)advance();
            check(std::all_of(preview.begin(),preview.end(),[&](float value){return std::abs(value-idlePreview)<1e-6f;}),
                  "Independent arrangement did not settle at the new latency or retained a released audition voice");
        }
        if(growGraphDuringPlayback){
            std::array<double,128> keys{};
            keys[69]=440.;
            std::optional<PluginInputContinuation> continuation;
            const std::array<PluginPresetControl,1> controls{MidiCCMessage{11,66,0}};
            for(const auto route:{"new","history","continuation"}){
                if(std::string_view(route)=="history"){
                    check(engine->primePluginInputHistory(0,controls,true)==0,
                          "Controller history was rejected after the origin latency changed");
                    continuation=engine->capturePluginInputContinuation(0,false);
                    check(continuation->controls.size()==1,"Controller history was lost");
                }else if(std::string_view(route)=="continuation"){
                    engine->primePluginInputContinuation(0,*continuation);
                }
                engine->configureMidiInput(0,keys,MidiPerformance{},0);
                check(engine->supportsLiveControllerInput(0,11,66),"Native MIDI audition did not open");
                for(unsigned i=0;i<8;++i)advance();
                const auto idle=preview.back();
                constexpr unsigned intraBlock=23;
                const auto verifyMidiBoundary=[&](std::uint32_t packet,bool on){
                    check(engine->enqueueMidiInput({packet,0,nsAt(engine->position()+intraBlock)}),
                          "MIDI packet was rejected after the latency change");
                    for(unsigned block=0;block<(budget+intraBlock)/frames+2;++block){
                        advance();
                        for(unsigned i=0;i<frames;++i){
                            const auto audible=std::abs(preview[i]-idle)>1e-4f;
                            const auto crossed=block*frames+i>=budget+intraBlock;
                            check(audible==(crossed==on),"MIDI audition edge used the wrong sample");
                        }
                    }
                };
                verifyMidiBoundary(0x00644592,true);
                verifyMidiBoundary(0x00004582,false);
                const auto timing=engine->midiInputTiming();
                check(timing.received==2 && timing.dispatched==2 && !timing.late && !engine->takeMidiInputFailure(),
                      "MIDI input timing reported a lost or late event");
                std::cout<<"PASS PREPARED_ORIGIN_MIDI isolated="<<isolated<<" route="<<route
                         <<" midiOffset="<<intraBlock<<" audibleOffset="<<budget+intraBlock<<'\n';
            }
        }
        engine->stopProcessing();
    }
}

#ifdef _WIN32
static void verifyIsolatedMissedCover(const std::filesystem::path &plugin,const std::filesystem::path &worker){
    struct Fixture {
        HANDLE signal=nullptr,ack=nullptr;
        std::ostringstream text;
        std::streambuf *previous=std::cerr.rdbuf(text.rdbuf());
        ~Fixture(){
            std::cerr.rdbuf(previous);
            if(std::uncaught_exceptions())std::cerr<<text.view();
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",nullptr);
            _putenv_s("CENTWEAVE_TRACE_PROGRAM_RESTART_TIMING","");
            if(ack)CloseHandle(ack);
            if(signal)CloseHandle(signal);
        }
        std::optional<std::uint64_t> frame(std::string_view marker){
            const auto messages=text.view();
            const auto at=messages.rfind(marker);
            if(at==std::string_view::npos)return {};
            return std::stoull(std::string(messages.substr(at+marker.size())));
        }
    } fixture;
    const auto name=L"Local\\CentweaveMissedCover-"+pathFromUtf8(newId()).wstring();
    fixture.signal=CreateEventW(nullptr,FALSE,FALSE,name.c_str());
    fixture.ack=CreateEventW(nullptr,FALSE,FALSE,(name+L"-ack").c_str());
    check(fixture.signal && fixture.ack && SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",name.c_str()) &&
          !_putenv_s("CENTWEAVE_TRACE_PROGRAM_RESTART_TIMING","1"),"Could not set up missed-cover fixture");

    constexpr unsigned rate=48000,bridge=1536;
    auto seed=makePlugin(plugin,rate,0,{});
    seed->setParameter(1002,.75);
    Document project;
    auto &track=project.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(plugin);
    track.pluginState=capturePluginState(*seed);
    auto &clip=project.clips.front();
    clip.length=Beat(4);
    auto &pattern=project.patterns.front();
    pattern.notes={{newId(),Beat{},Beat(2),{PitchBinding::AbsoluteHz,440},.5,track.id}};
    pattern.notes.front().midiChannel=11;
    pattern.midiControls={{newId(),Beat(1,32),track.id,11,66,127,false}};
    const auto plan=compilePlayback(project,rate);
    std::vector<std::unique_ptr<IInstrument>> origins;
    origins.push_back(makeRemotePlugin(worker,plugin,rate,0,track.pluginState,bridge));
    std::atomic<std::uint64_t> loopMode{0};
    EngineProgramSources sources(project,plan,origins,plugin.parent_path(),rate,false,loopMode,worker,bridge);
    auto *source=sources.source(0);
    check(source,"Missed-cover fixture did not build an independent receiver");
    std::array<float,512> pcm{};
    std::uint64_t cursor=0;
    const auto render=[&](unsigned count){
        source->setEventProjectFrame(cursor);
        source->render(pcm.data(),int(count));
        cursor+=count;
        check(!sources.takeProcessingError(),"Missed-cover replay lost the playing receiver");
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    };
    for(unsigned i=0;i<14;++i){render(256);sources.mainThreadTick();}
    const auto sounding=pcm[0];
    check(std::abs(sounding)>1e-4f && SetEvent(fixture.signal),"Could not trigger restart on the held note");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(6);
    const auto nextCoverBoundary=[&]{
        while(std::chrono::steady_clock::now()<deadline){
            sources.mainThreadTick();
            const auto distance=sources.restartBoundary(cursor,1024);
            if(distance<=512)return cursor+distance;
            render(64);
        }
        return std::uint64_t{0};
    };
    const auto first=nextCoverBoundary();
    check(first>cursor,"The first isolated bridge cover was not published in time");
    check(WaitForSingleObject(fixture.ack,0)==WAIT_OBJECT_0,"The held receiver did not consume the fixture restart");

    // Model an in-flight render segment that did not see the newly published
    // boundary. The next segment must hand the unconsumed candidate back.
    while(cursor<=first)render(unsigned(std::min<std::uint64_t>(256,first+1-cursor)));
    render(1);
    const auto second=nextCoverBoundary();
    check(second>cursor && second>first,"The same bridge cover did not reach a later position");
    while(cursor<second)render(sources.restartBoundary(cursor,64));
    for(unsigned i=0;i<8;++i){
        const auto count=sources.restartBoundary(cursor,64);
        render(count);
        for(unsigned j=0;j<count;++j)check(std::abs(pcm[2*j]-sounding)<1e-6f,
            "Retried isolation cover did not preserve the held note's output");
        sources.mainThreadTick();
    }
    const auto comparedThrough=cursor;
    constexpr std::string_view ready="PROGRAM_RESTART_COVER_READY frame=";
    while(!fixture.frame(ready) && std::chrono::steady_clock::now()<deadline){
        render(sources.restartBoundary(cursor,256));
        sources.mainThreadTick();
    }
    check(fixture.frame("PROGRAM_RESTART_COVER_MISSED frame=")==first &&
          fixture.frame("PROGRAM_RESTART_COVER_ADVANCE frame=")==first && fixture.frame(ready)==second,
          "The late isolated cover did not continue its existing DSP and bridge history");
    sources.stopProcessing();
    std::cout<<"PASS isolated cover reused its DSP and bridge after a missed boundary first="
             <<first<<" next="<<second<<" checkedThrough="<<comparedThrough<<'\n';
}

static void verifyNamedOutputCover(const std::filesystem::path &plugin,const std::filesystem::path &worker,bool faultActiveCover=false){
    struct Outputs {
        HANDLE mapping=nullptr,signal=nullptr,ack=nullptr,ownerMapping=nullptr;
        volatile LONG *mode=nullptr,*owner=nullptr;
        ~Outputs(){
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_OUTPUT_CONTROL",nullptr);
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",nullptr);
            if(owner)UnmapViewOfFile(const_cast<LONG *>(owner));
            if(ownerMapping)CloseHandle(ownerMapping);
            if(ack)CloseHandle(ack);
            if(signal)CloseHandle(signal);
            if(mode)UnmapViewOfFile(const_cast<LONG *>(mode));
            if(mapping)CloseHandle(mapping);
        }
    } outputs;
    const auto name=L"Local\\CentweaveNamedCover-"+pathFromUtf8(newId()).wstring();
    outputs.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(LONG),name.c_str());
    check(outputs.mapping!=nullptr,"Could not create the named-output layout control");
    outputs.mode=static_cast<volatile LONG *>(MapViewOfFile(outputs.mapping,FILE_MAP_WRITE,0,0,sizeof(LONG)));
    check(outputs.mode && SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_OUTPUT_CONTROL",name.c_str()),
          "Could not publish the named-output layout control");
    const auto signalName=name+L"-restart";
    outputs.signal=CreateEventW(nullptr,FALSE,FALSE,signalName.c_str());
    outputs.ack=CreateEventW(nullptr,FALSE,FALSE,(signalName+L"-ack").c_str());
    check(outputs.signal && outputs.ack &&
          SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",signalName.c_str()),
          "Could not set up the named-output restart signal");
    if(faultActiveCover){
        // Only the synchronous audio owner can take the injected restart.
        outputs.ownerMapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(LONG),
                                                (signalName+L"-owner").c_str());
        check(outputs.ownerMapping,"Could not declare the restart signal owner");
        outputs.owner=static_cast<volatile LONG *>(MapViewOfFile(outputs.ownerMapping,FILE_MAP_WRITE,0,0,sizeof(LONG)));
        check(outputs.owner,"Could not map the restart signal owner");
        InterlockedExchange(outputs.owner,static_cast<LONG>(GetCurrentThreadId()));
    }
    InterlockedExchange(outputs.mode,0);

    constexpr unsigned rate=48000,bridge=1536;
    auto seed=makePlugin(plugin,rate,0,{});
    seed->setParameter(1002,.75);
    Document project;
    auto &track=project.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(plugin);
    track.pluginState=capturePluginState(*seed);
    track.pluginOutputRoutes={-1,0,-1};
    project.clips.front().length=Beat(8);
    auto &pattern=project.patterns.front();
    pattern.notes={{newId(),Beat{},Beat(1,16),{PitchBinding::AbsoluteHz,440},.75,track.id}};
    pattern.notes.front().midiChannel=11;
    pattern.midiControls={{newId(),Beat{},track.id,11,7,127,false},{newId(),Beat(1,32),track.id,11,66,127,false}};
    project.automation.push_back({newId(),track.id,"plugin:1002",true,true,{{newId(),Beat{},.75}}});
    const auto plan=compilePlayback(project,rate);
    const bool isolated=!worker.empty();
    if(!isolated){
        auto shortLoop=project;
        shortLoop.loopRange=true;
        shortLoop.loopStart=Beat{};
        shortLoop.loopEnd=Beat(1,32); // 750 samples at 120 BPM and 48 kHz.
        {
            PluginProgramPositionJob start(std::make_shared<const RenderPlan>(compilePlayback(shortLoop,rate)),
                0,shortLoop.channels.front(),plugin.parent_path(),rate,0,42,{},512,{},false,true);
            check(start.finished() && !start.take(42),"Empty VST3 replay waited on a worker or skipped publication");
            start.pump();
            auto origin=start.take(42);
            check(origin && origin->frame()==0,"Empty VST3 replay lost the loop origin");
        }
        auto shortEngine=std::make_unique<AudioEngine>();
        shortEngine->setLoop(true);
        shortEngine->prepare(shortLoop,plugin.parent_path(),rate,false,{},512,true);
        check(shortEngine->hasPreparedProgramSource(0) && shortEngine->latencyFrames()==64 &&
              shortEngine->renderInstrument(0)->latencyFrames()==64,
              "A short prepared loop cannot hold the direct protection delay");
        std::array<float,256> shortAudio{};
        for(unsigned i=0;i<16;++i){
            shortEngine->process(shortAudio.data(),128);
            shortEngine->mainThreadTick();
        }
        check(shortEngine->capturePosition()>=2048 && !shortEngine->takePluginProcessingError(),
              "A short prepared loop stopped with protection enabled");
        shortEngine->stopProcessing();

        shortLoop.masterGain=1;
        shortLoop.channels.front().pan=-1;
        auto ordinary=shortLoop.channels.front();
        ordinary.id=newId();
        ordinary.pan=1;
        shortLoop.channels.push_back(ordinary);
        shortLoop.patterns.front().notes.push_back(
            {newId(),Beat{},Beat(1,64),{PitchBinding::AbsoluteHz,523.25},.5,ordinary.id});
        constexpr unsigned comparisonFrames=4096;
        const auto captureMixedLoop=[&](bool protect){
            auto mixed=std::make_unique<AudioEngine>();
            mixed->setLoop(true);
            mixed->prepare(shortLoop,plugin.parent_path(),rate,false,{},512,protect);
            check(mixed->hasPreparedProgramSource(0) && !mixed->hasPreparedProgramSource(1),
                  "Mixed loop must have one prepared and one ordinary source");
            check(mixed->renderInstrument(0)->latencyFrames()==64 &&
                  mixed->latencyFrames()==(protect?directVst3PlaybackProtectionFrames:64),
                  "Mixed loop lost the ordinary track's mixer protection");
            std::vector<float> audio((comparisonFrames+directVst3PlaybackProtectionFrames)*2);
            for(std::size_t offset=0;offset<audio.size();offset+=256){
                mixed->process(audio.data()+offset,128);
                mixed->mainThreadTick();
            }
            if(mixed->takePluginProcessingError())
                throw std::runtime_error(std::string("Mixed short loop stopped during ")+
                    (protect?"protected":"low-latency")+" capture at "+std::to_string(mixed->capturePosition())+
                    " frames: "+mixed->processingErrorReason());
            mixed->stopProcessing();
            return audio;
        };
        const auto lowLatency=captureMixedLoop(false);
        const auto protectedMix=captureMixedLoop(true);
        float leftPeak=0,rightPeak=0;
        for(unsigned frame=0;frame<comparisonFrames;++frame){
            const auto reference=(frame+64)*2;
            const auto protectedFrame=(frame+directVst3PlaybackProtectionFrames)*2;
            leftPeak=std::max(leftPeak,std::abs(lowLatency[reference]));
            rightPeak=std::max(rightPeak,std::abs(lowLatency[reference+1]));
            check(std::abs(lowLatency[reference]-protectedMix[protectedFrame])<=1e-6f &&
                  std::abs(lowLatency[reference+1]-protectedMix[protectedFrame+1])<=1e-6f,
                  "Mixer protection changed the aligned audio in a mixed short loop");
        }
        check(leftPeak>.01f && rightPeak>.01f,"Both tracks must sound in the mixed loop");

        constexpr std::uint64_t prefix=64,live=1001,fallback=2048;
        std::atomic<std::uint64_t> committed{live};
        const PluginProgramPositionJob::RestartCursor replayCursor{&committed,prefix,0,false,true};
        PluginProgramPositionJob spare(std::make_shared<const RenderPlan>(plan),0,track,plugin.parent_path(),rate,512,1,{},bridge,{},false,false,
                                      nullptr,{},std::nullopt,nullptr,false,false,{},replayCursor);
        const auto waitForPosition=[&](std::uint64_t expected){
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(spare.status().phase==PluginProgramPositionJob::Phase::Replaying && std::chrono::steady_clock::now()<deadline){
                spare.pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto status=spare.status();
            check(status.phase==PluginProgramPositionJob::Phase::Ready && status.frame==expected && status.target==expected,
                  "Direct standby replay crossed its expected committed boundary");
        };
        waitForPosition(512);
        check(spare.extend(fallback),"Could not promote the warmed direct standby");
        waitForPosition(live+prefix);
        auto missed=spare.take(1);
        committed.store(1451,std::memory_order_release);
        check(missed && spare.resume(missed,fallback),"Could not resume an unadopted direct standby");
        waitForPosition(fallback);
        std::cout<<"PASS direct standby committed boundary="<<live+prefix<<" missedBoundaryFallback="<<fallback<<std::endl;

        // A trial can start cold, or resume a verified checkpoint with the
        // original processing state and the next pending control intact.
        enum class TrialStart {Cold,Warmed,Resumed};
        static std::atomic<unsigned> replayWakes{0};
        struct TrialWakeProbe {
            TrialWakeProbe(){setPluginRestartWakeup([]() noexcept {replayWakes.fetch_add(1,std::memory_order_relaxed);});}
            ~TrialWakeProbe(){setPluginRestartWakeup(nullptr);}
        } wakeProbe;
        for(const auto mode:{TrialStart::Cold,TrialStart::Warmed,TrialStart::Resumed})
          for(const auto value:{.25,.875,.9375}){
            constexpr std::uint64_t editFrame=768;
            const auto target=editFrame+(mode==TrialStart::Resumed?2048u:256u);
            const bool cold=mode==TrialStart::Cold,warm=mode==TrialStart::Warmed;
            ProgramManualHistory history;
            history.append(512,{1002,.875,false,true},false);
            history.append(editFrame,{1005,value,false,true},true);
            auto start=preparePluginProgramPosition(std::make_shared<const RenderPlan>(plan),0,
                track,plugin.parent_path(),rate,0);
            PluginProgramPositionJob trial(std::move(start),cold?target:editFrame,1,true,&history,
                history.pass(),warm?editFrame:UINT64_MAX,false,cold?std::optional{editFrame}:std::nullopt);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            if(!cold){
                while(trial.status().phase==PluginProgramPositionJob::Phase::Replaying &&
                      std::chrono::steady_clock::now()<deadline){
                    trial.pump();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                check(trial.status().phase==PluginProgramPositionJob::Phase::Ready,
                      "Verified loop trial did not warm up to the pending control");
                if(warm){
                    check(!trial.startDirectRestartTrial(target,editFrame-1),
                          "Warmed trial accepted a speculative write before its replay position");
                    check(trial.startDirectRestartTrial(target,editFrame,editFrame),
                          "Warmed trial failed to continue at its pending control");
                }else{
                    auto prefix=trial.take(1);
                    check(prefix && prefix->frame()==editFrame && prefix->confirmReplayControls(),
                          "Direct trial lost its verified prefix");
                    check(!trial.resume(prefix,target,editFrame-1),
                          "Resumed trial accepted a probe before its replay position");
                    replayWakes.store(0,std::memory_order_relaxed);
                    check(trial.resume(prefix,target,editFrame),
                          "Resumed trial failed to probe the next control group");
                }
            }
            while(!trial.finished() && std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const bool dspRestart=value==.9375;
            check(trial.finished() && trial.replayRestartDetected()==dspRestart,
                  "Speculative VST3 DSP restart was not distinguished from a stable render");
            if(mode==TrialStart::Resumed && value==.875){
                // The controller has not been pumped. Expect one wake from
                // processing the probed command and one from replay completion.
                while(replayWakes.load(std::memory_order_relaxed)<2 && std::chrono::steady_clock::now()<deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                check(replayWakes.load(std::memory_order_relaxed)==2,
                      "Resumed VST3 trial did not request early controller feedback service");
            }
            trial.pump();
            const auto status=trial.status();
            if(dspRestart || value==.875){
                check(status.phase==PluginProgramPositionJob::Phase::Failed && !trial.take(1),
                      "Rejected VST3 trial state became eligible for adoption");
            }else{
                auto stable=trial.take(1);
                check(stable && stable->frame()==target && stable->confirmReplayControls(),
                      "Stable VST3 probe lost its verified state");
            }
        }
        std::cout<<"PASS cold, warmed and resumed direct trials accept stable controls and reject DSP or controller restart\n";

        constexpr std::uint64_t firstEdit=512,prefixEnd=768,replayEnd=1536;
        ProgramManualHistory history;
        history.append(firstEdit,{1002,.875,false,true},true);
        history.append(prefixEnd,{1005,.875,false,true},true);
        const auto restartPlan=std::make_shared<const RenderPlan>(plan);
        auto controlPrefix=preparePluginProgramPosition(restartPlan,0,track,plugin.parent_path(),rate,0);
        auto coldStandby=preparePluginProgramPosition(restartPlan,0,track,plugin.parent_path(),rate,0);
        PluginProgramPositionJob verified(std::move(controlPrefix),prefixEnd,1,true,&history);
        PluginProgramPositionJob parked(std::move(coldStandby),firstEdit,1,true,&history,history.pass(),0,true);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(verified.status().phase==PluginProgramPositionJob::Phase::Replaying &&
              std::chrono::steady_clock::now()<deadline){
            verified.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto checkpoint=verified.take(1);
        check(checkpoint && checkpoint->frame()==prefixEnd && checkpoint->confirmReplayControls(),
              "The first control group could not be verified");
        check(!verified.resume(checkpoint,replayEnd,std::nullopt,prefixEnd+1),
              "The safe replay accepted controls beyond the verified prefix");
        check(verified.resume(checkpoint,replayEnd,std::nullopt,prefixEnd) &&
              parked.extend(replayEnd,UINT64_MAX,std::nullopt,prefixEnd),
              "Could not keep the verified prefix while the parked standby probes");
        while((verified.status().phase==PluginProgramPositionJob::Phase::Replaying ||
               parked.status().phase==PluginProgramPositionJob::Phase::Replaying) &&
              std::chrono::steady_clock::now()<deadline){
            verified.pump();
            parked.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto safe=verified.take(1);
        check(safe && safe->frame()==replayEnd && safe->confirmReplayControls() &&
              parked.status().phase==PluginProgramPositionJob::Phase::Failed,
              "The pending restart contaminated the safe replay or escaped the trial");
        std::array<ProgramRestartOverride,PreparedProgramPosition::manualValueCapacity> controls{};
        const auto count=safe->captureVerifiedRestartAutomation(replayEnd,controls);
        const auto retained=std::span(controls).first(count);
        check(std::ranges::any_of(retained,[](const auto &edit){return edit.id==1002 && edit.value==.875;}) &&
              std::ranges::none_of(retained,[](const auto &edit){return edit.id==1005;}),
              "The safe cover lost the verified value or kept an unconfirmed command");
        safe->stopProcessing();
        std::cout<<"PASS verified direct prefix kept its control while the parked trial rejected a restart\n";
    }
    std::vector<std::unique_ptr<IInstrument>> origins;
    if(isolated)origins.push_back(makeRemotePlugin(worker,plugin,rate,0,track.pluginState,bridge));
    else origins.push_back(makePlugin(plugin,rate,0,track.pluginState));
    std::atomic<std::uint64_t> loopMode{0};
    EngineProgramSources sources(project,plan,origins,plugin.parent_path(),rate,false,loopMode,worker,bridge);
    auto *source=sources.source(0);
    check(source,"Named-output fixture did not build an independent VST3 receiver");
    const std::array route{Vst3OutputIdentity{"New auxiliary output",2,false}};
    std::array<float,512> mix{},retained{},extra{};
    std::uint64_t frame=0;
    unsigned validPrefix=0;
    const auto process=[&](bool service=true){
        const auto count=sources.restartBoundary(frame,128);
        source->setEventProjectFrame(frame);
        source->render(mix.data(),int(count));
        check(!sources.takeProcessingError() && !source->takeRestartRequest(),"Named-output restart stopped playback");
        check(source->copyOutputBus(1,retained.data(),int(count)),"Named-output fixture lost its retained bus");
        source->copyAdditionalVst3Output(route[0],extra.data(),int(count));
        validPrefix=source->additionalOutputRestartPrefix(int(count)).value_or(count);
        frame+=count;
        if(service){
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            sources.mainThreadTick();
        }
        return count;
    };
    while(frame<4096)process();
    InterlockedExchange(outputs.mode,2);
    check(SetEvent(outputs.signal),"Could not expand the named-output layout");
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(source->unassignedOutputBusMask()!=8 && std::chrono::steady_clock::now()<deadline){
        check(frame<20000,"Scheduled expanded named-output layout was not adopted");
        process();
    }
    check(source->unassignedOutputBusMask()==8 && !source->processingSuspendedForRestart() &&
          WaitForSingleObject(outputs.ack,0)==WAIT_OBJECT_0,
          "Named-output fixture never adopted the expanded layout");
    sources.setAdditionalOutputRoutes(0,route);
    const auto stable=frame+std::max(6144u,bridge*4);
    while(frame<stable)process();
    const float before=extra[0];
    check(before>.1f && std::abs(extra[0]+.8f*retained[0])<1e-6f,
          "Named-output fixture did not route matching expanded stereo buses");

    check(SetEvent(outputs.signal),"Could not request a same-layout VST3 restart");
    bool waiting=false,edited=false,adopted=false;
    unsigned missingWhileWaiting=0,heardWaitingEdit=0,compared=0,comparedGapSamples=0;
    float maxDifference=0,maxGapDifference=0;
    const auto until=frame+20000;
    while(frame<until){
        const auto wasWaiting=source->processingSuspendedForRestart();
        const auto count=process();
        const auto nowWaiting=source->processingSuspendedForRestart();
        waiting|=nowWaiting;
        if(waiting && nowWaiting && !edited){
            check(sources.setManualParameter(0,1002,.95,true),"Could not edit the verified automation lane while rebuilding");
            edited=true;
        }
        if(wasWaiting && !nowWaiting)adopted=true;
        if(waiting && (wasWaiting || adopted)){
            for(unsigned sample=0;sample<2*count;++sample){
                if(sample<2*validPrefix){
                    maxDifference=std::max(maxDifference,std::abs(extra[sample]+.8f*retained[sample]));
                    ++compared;
                }else if(nowWaiting){
                    maxGapDifference=std::max(maxGapDifference,std::abs(extra[sample]+.8f*retained[sample]));
                    ++comparedGapSamples;
                    if(sample%2==0)++missingWhileWaiting;
                }
                if(nowWaiting && sample<2*validPrefix && sample%2==0){
                    // Only a running standby can output the waiting edit before the final handoff.
                    if(std::abs(extra[sample]-(before+.01f))<1e-6f)++heardWaitingEdit;
                }
            }
        }
        if(faultActiveCover && nowWaiting && heardWaitingEdit>=64){
            const auto at=frame;
            const auto expectedFrames=unsigned(32-at%32);
            check(SetEvent(outputs.signal),"Could not restart the active standby");
            const auto rendered=process(false);
            check(rendered>expectedFrames && source->processingSuspendedForRestart() &&
                  WaitForSingleObject(outputs.ack,0)==WAIT_OBJECT_0,
                  "The active standby did not consume the restart inside the render block");
            std::cout<<"ACTIVE_STANDBY_PREFIX frame="<<at<<" rendered="<<rendered<<" expected="<<expectedFrames
                     <<" actual="<<validPrefix<<" named="<<extra[0]<<std::endl;
            check(validPrefix==expectedFrames,"The active standby discarded audio completed before its own restart");
            for(unsigned i=0;i<2*validPrefix;++i)
                check(std::abs(extra[i]-(before+.01f))<1e-6f && std::abs(extra[i]+.8f*retained[i])<1e-6f,
                      "The recovered standby prefix changed its named or retained output");
            const auto recoveryLimit=frame+rate/2;
            bool recovered=false;
            while(frame<recoveryLimit){
                const auto next=process();
                if(source->processingSuspendedForRestart() || validPrefix!=next)continue;
                const auto last=2*(next-1);
                if(std::abs(extra[last]-(before+.01f))<1e-6f &&
                   std::abs(extra[last]+.8f*retained[last])<1e-6f){
                    recovered=true;
                    break;
                }
            }
            check(recovered,"The original handoff did not recover both buses after the standby restarted");
            std::cout<<"ACTIVE_STANDBY_RECOVERED frame="<<frame<<std::endl;
            sources.stopProcessing();
            return;
        }
        if(adopted && std::abs(extra[2*count-2]-(before+.01f))<1e-6f){
            std::cout<<"NAMED_RESTART_COVER isolated="<<isolated<<" frames="<<compared/2
                     <<" rawGap="<<missingWhileWaiting<<" editedStandbyFrames="<<heardWaitingEdit
                     <<" maxDifference="<<maxDifference<<" gapSamples="<<comparedGapSamples
                     <<" maxGapDifference="<<maxGapDifference<<" after="<<extra[2*count-2]<<std::endl;
            break;
        }
    }
    check(!faultActiveCover,"No active standby was observed before handoff");
    check(waiting && edited && adopted && WaitForSingleObject(outputs.ack,0)==WAIT_OBJECT_0 &&
          heardWaitingEdit>=64 && maxDifference<1e-6f &&
          std::abs(extra[0]-(before+.01f))<1e-6f,"Standby did not keep named and retained buses aligned through adoption");
    check(isolated || missingWhileWaiting<=128,"Direct standby exceeded a one-segment gap at handoff");
    check(maxGapDifference<1e-6f,"Named output and retained bus faded differently during a restart gap");
    sources.stopProcessing();
}

static void verifyPreparedLatencyBudget(const std::filesystem::path &plugin,const std::filesystem::path &worker,
                                        bool deferredEdits=false,bool shareGraphBudget=false){
    struct FixtureControl {
        HANDLE mapping=nullptr;
        volatile LONG *mode=nullptr;
        bool bound=false;
        ~FixtureControl(){
            if(bound)SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_OUTPUT_CONTROL",nullptr);
            if(mode)UnmapViewOfFile(const_cast<LONG *>(mode));
            if(mapping)CloseHandle(mapping);
        }
        void set(LONG value){InterlockedExchange(mode,value);}
    } fixture;
    const auto name=L"Local\\CentweavePreparedLatency-"+pathFromUtf8(newId()).wstring();
    fixture.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(LONG),name.c_str());
    check(fixture.mapping!=nullptr,"Unable to create the prepared latency fixture");
    fixture.mode=static_cast<volatile LONG *>(MapViewOfFile(fixture.mapping,FILE_MAP_WRITE,0,0,sizeof(LONG)));
    check(fixture.mode!=nullptr,"Unable to map the prepared latency fixture");
    fixture.bound=SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_OUTPUT_CONTROL",name.c_str())!=0;
    check(fixture.bound,"Unable to bind the prepared latency fixture");
    constexpr unsigned rate=48000,frames=128;
    const LONG initialLayout=shareGraphBudget?4:0;
    const LONG replacementLayout=shareGraphBudget?0:4;
    fixture.set(initialLayout);
    auto seed=makePlugin(plugin,rate,0,{});
    seed->setParameter(1002,.75);
    if(deferredEdits)seed->setParameter(1011,.25);
    seed->setParameter(1007,.96875); // Project-frame ramp from the processor.
    const auto state=capturePluginState(*seed);
    Document project;
    project.bpm=120;
    project.masterGain=1;
    auto &track=project.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(plugin);
    track.pluginState=state;
    track.pluginOutputRoutes={0,-1,-1};
    project.clips.front().length=Beat(4);
    auto &pattern=project.patterns.front();
    pattern.notes={{newId(),Beat{},Beat(1,16),{PitchBinding::AbsoluteHz,440},.5,track.id}};
    pattern.notes.front().midiChannel=11;
    pattern.midiControls={{newId(),Beat(1,32),track.id,11,66,127,false},
                          {newId(),Beat(1),track.id,11,66,0,false}};
    if(deferredEdits)
        project.automation.push_back({newId(),track.id,"plugin:1007",true,true,
                                      {{newId(),Beat{},.96875}}});
    if(shareGraphBudget){
        track.pan=-1;
        auto anchor=makePlugin(plugin,rate,0,{});
        anchor->setParameter(1002,.25);
        anchor->setParameter(1007,.96875);
        Channel other;
        other.id=newId();
        other.kind="vst3";
        other.asset=pathToUtf8(plugin);
        other.pluginState=capturePluginState(*anchor);
        other.pluginOutputRoutes={1,-1,-1};
        other.mixer=1;
        other.pan=1;
        project.channels.push_back(std::move(other));
    }
    for(const bool isolated:{false,true}){
        fixture.set(initialLayout);
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(project,plugin.parent_path(),rate,false,isolated?worker:std::filesystem::path{},512);
        engine->setLoop(false);
        auto *receiver=engine->renderInstrument(0);
        const unsigned bridge=isolated?512:0;
        const unsigned budget=(shareGraphBudget?128:64)+bridge;
        check(engine->hasPreparedProgramSource(0) && engine->latencyFrames()==budget,
              "Prepared source did not start with the expected latency budget");
        const auto receiverBudget=receiver->latencyFrames();
        if(shareGraphBudget)
            check(!engine->hasPreparedProgramSource(1) && engine->renderInstrument(1)->latencyFrames()==budget,
                  "Parallel track did not establish the existing graph budget");
        const auto generation=engine->playbackGeneration();
        std::array<float,frames*2> pcm{};
        const auto advance=[&]{
            const auto from=engine->position();
            engine->process(pcm.data(),frames);
            std::this_thread::sleep_for(std::chrono::milliseconds(isolated?3:2));
            engine->mainThreadTick();
            check(engine->position()==from+frames && engine->playbackGeneration()==generation &&
                  engine->hasPreparedProgramSource(0) && engine->renderInstrument(0)==receiver &&
                  engine->latencyFrames()==budget && receiver->latencyFrames()==receiverBudget,
                  "Prepared latency change moved the cursor or changed the mixer budget");
            check(!engine->takePluginProcessingError(),"Prepared latency change failed processing");
            check(!engine->takePluginRestartRequests(),"Native latency change forced an entire graph restart");
            if(shareGraphBudget && from>=4096)
                for(unsigned i=0;i<frames;++i){
                    const auto expected=(Note::velocityPlaybackGain* (float(double(from+i-budget)/65536.)+.125f));
                    check(std::abs(pcm[2*i+1]-expected)<1e-6f,
                          "Parallel track shifted or dropped frames during restart");
                }
            return from;
        };
        const auto verifyPcm=[&](std::uint64_t from,float rampOffset){
            for(unsigned i=0;i<frames;++i){
                const auto ramp=float(double(from+i-budget)/65536.);
                const auto left=(ramp+rampOffset)*Note::velocityPlaybackGain,right=(ramp+(shareGraphBudget?.125f:rampOffset))*Note::velocityPlaybackGain;
                check(std::abs(pcm[2*i]-left)<1e-6f && std::abs(pcm[2*i+1]-right)<1e-6f,
                      "Replayed receiver has the wrong delay or lost its preroll");
            }
        };
        while(engine->position()<4096)advance();
        verifyPcm(advance(),shareGraphBudget?.125f:0.f);
        fixture.set(replacementLayout);
        auto factoryCheck=makePlugin(plugin,rate,0,state);
        check(factoryCheck->latencyFrames()==(shareGraphBudget?64u:32u),
              "Replacement fixture did not report its new native latency");
        factoryCheck.reset();
        check(engine->previewTimelineParameter(0,1005,.9375,true),"Could not request the prepared source restart");
        bool suspended=false,adopted=false;
        constexpr unsigned bursts=3, writesPerBurst=128;
        const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(4);
        while(engine->position()<24000 && std::chrono::steady_clock::now()<limit){
            advance();
            if(receiver->processingSuspendedForRestart()){
                if(!suspended && deferredEdits){
                    check(engine->previewTimelineRead(0,1007,false),"Could not begin the suspended gesture");
                    std::array<std::pair<std::uint32_t,double>,writesPerBurst> edits;
                    // Keep the receiver suspended by withholding the control visit.
                    // Each block can consume its own batch without filling the UI queue.
                    for(unsigned burst=0;burst<bursts;++burst){
                        for(unsigned i=0;i<edits.size();++i)edits[i]={1007,(i&1)?.96875:.5};
                        if(burst+1==bursts)edits.back().second=0;
                        check(engine->previewTimelineParameters(0,edits),"Could not queue the suspended parameter burst");
                        engine->process(pcm.data(),frames);
                        check(receiver->processingSuspendedForRestart() && !engine->takePluginProcessingError(),
                              "Suspended gesture exhausted the restart edit queue");
                    }
                }
                suspended=true;
            }else if(suspended){adopted=true;break;}
        }
        check(adopted,"Prepared restart did not adopt its replacement");
        // The new receiver has a pre-filled 32-frame pad. Allow the existing
        // outgoing prefix and crossfade to end before measuring steady PDC.
        for(unsigned remaining=budget+128;remaining>0;remaining-=std::min(remaining,frames))advance();
        if(deferredEdits){
            const auto verifyLevel=[&](float expected){
                check(std::all_of(pcm.begin(),pcm.end(),[&](float value){return std::abs(value-expected*Note::velocityPlaybackGain)<1e-6f;}),
                      "Adopted receiver lost its latest gesture value or CC66 voice");
            };
            for(unsigned i=0;i<4;++i){advance();verifyLevel(.1275f);}
            while(engine->position()<24000+budget+frames)advance();
            advance();verifyLevel(.125f);
            check(engine->previewTimelineRead(0,1007,true),"Could not end the recovered gesture");
            for(unsigned remaining=budget+128;remaining>0;remaining-=std::min(remaining,frames))advance();
        }
        for(unsigned i=0;i<4;++i)verifyPcm(advance(),shareGraphBudget?0.f:.125f);
        check(receiverBudget==budget,"Independent receiver did not use the existing graph compensation");
        engine->stopProcessing();
        std::cout<<"PASS PREPARED_LATENCY_BUDGET isolated="<<isolated
                 <<" nativeDelay="<<(shareGraphBudget?"32->64":"64->32")
                 <<" budget="<<budget<<" exactFrames=512"
                 <<" deferredWrites="<<(deferredEdits?bursts*writesPerBurst:0)<<std::endl;
    }
}
#endif
enum class RestartHistory { Independent, Recorded, SysEx };

static void verifyRestartEventPrefix(const std::filesystem::path &plugin,RestartHistory history=RestartHistory::Independent,
                                     const std::filesystem::path &worker={}){
    const bool isolated=!worker.empty();
    const bool useSignal=history!=RestartHistory::Independent || isolated;
    const bool opaque=history==RestartHistory::SysEx;
    constexpr unsigned rate=48000,block=256,triggerAt=2048;
    const unsigned controlAt=triggerAt+(isolated?835:33),programAt=controlAt+160,newNoteAt=programAt+20;
    const unsigned laterControlAt=programAt+126,secondProgramAt=programAt+196,secondNoteAt=secondProgramAt+32;
    const unsigned end=triggerAt+block*(isolated?9:3),clipEnd=isolated?8192:4096;
    const auto waitForBridges=[&]{if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(8));};
    auto seed=makePlugin(plugin,rate,0,{});
    seed->setParameter(1002,.75);
    Document project;
    auto &channel=project.channels.front();
    channel.kind="vst3";
    channel.asset=pathToUtf8(plugin);
    channel.pluginState=capturePluginState(*seed);
    auto &pattern=project.patterns.front();
    for(unsigned midiChannel:{6u,11u}){
        Note note{newId(),Beat{},Beat(clipEnd,24000),{PitchBinding::AbsoluteHz,440},.5,channel.id};
        note.midiChannel=midiChannel;
        pattern.notes.push_back(note);
    }
    Note next{newId(),Beat(newNoteAt,24000),Beat(800,24000),{PitchBinding::AbsoluteHz,523.25},.7,channel.id};
    next.midiChannel=6;
    pattern.notes.push_back(next);
    next.id=newId();
    next.start=Beat(secondNoteAt,24000);
    next.pitch.value=466.16;
    pattern.notes.push_back(next);
    pattern.midiControls={
        {newId(),Beat{},channel.id,6,7,80,false},
        {newId(),Beat{},channel.id,11,7,48,false},
        {newId(),Beat(controlAt,24000),channel.id,11,7,112,false},
        {newId(),Beat(programAt,24000),channel.id,6,5,0,false,MidiControlKind::ProgramChange},
        {newId(),Beat(laterControlAt,24000),channel.id,11,7,83,false},
        {newId(),Beat(secondProgramAt,24000),channel.id,6,3,0,false,MidiControlKind::ProgramChange}
    };
    project.clips.front().length=Beat(clipEnd,24000);
    if(history==RestartHistory::Recorded){
        Pattern::PluginInputState input{channel.id,channel.kind,channel.asset,channel.preset,channel.pluginState,{}};
        input.controls.push_back({Pattern::PluginInputControl::Kind::Parameter,0,1007,.125});
        pattern.pluginInputStates.push_back(std::move(input));
    }
    if(opaque){
        pattern.midiSysEx.push_back({newId(),Beat(1000,24000),channel.id,{0xf0,0x7d,0x21,0xf7}});
        pattern.midiSysEx.push_back({newId(),Beat(programAt+102,24000),channel.id,{0xf0,0x7d,0x49,0xf7}});
    }

    auto healthyScene=project;
    std::erase_if(healthyScene.patterns.front().notes,[](const Note &note){return note.midiChannel==6;});
    auto &referenceControls=healthyScene.patterns.front().midiControls;
    std::erase_if(referenceControls,[](const MidiControlEvent &event){return event.midiChannel==6;});
    // Keep the reference prepared without adding a receiver to the test window.
    referenceControls.push_back({newId(),Beat(clipEnd-128,24000),channel.id,11,5,0,false,MidiControlKind::ProgramChange});
    const auto plan=std::make_shared<const RenderPlan>(compilePlayback(project,rate));
    const auto healthyPlan=std::make_shared<const RenderPlan>(compilePlayback(healthyScene,rate));
    const auto handoff=std::find_if(plan->midiEvents.begin(),plan->midiEvents.end(),[&](const auto &event){
        return event.kind==0 && event.frame==programAt && event.messageKind==MidiControlKind::ProgramChange;
    });
    check(handoff!=plan->midiEvents.end() && handoff->pluginProgramReceiver,
          "Restart event-prefix fixture did not compile the new receiver");
    const auto secondHandoff=std::find_if(plan->midiEvents.begin(),plan->midiEvents.end(),[&](const auto &event){
        return event.kind==0 && event.frame==secondProgramAt && event.messageKind==MidiControlKind::ProgramChange;
    });
    check(secondHandoff!=plan->midiEvents.end() && secondHandoff->pluginProgramReceiver &&
          secondHandoff->pluginProgramReceiver!=handoff->pluginProgramReceiver,
          "The second Program Change did not compile a distinct receiver");
    const auto noteInReceiver=[&](unsigned frame,std::uint64_t key){
        return std::any_of(plan->events.begin(),plan->events.end(),[&](const auto &e){
            return e.on && !e.pitch && !e.expression && e.frame==frame && e.pluginProgramReceiver==key;
        });
    };
    check(noteInReceiver(newNoteAt,handoff->pluginProgramReceiver) &&
          noteInReceiver(secondNoteAt,secondHandoff->pluginProgramReceiver),
          "New notes did not select their respective program receivers");

    const auto original=std::find_if(plan->pluginProgramReceivers.begin(),plan->pluginProgramReceivers.end(),
        [&](const auto &r){return r.address==handoff->address && r.event==SIZE_MAX;});
    check(original!=plan->pluginProgramReceivers.end(),"Could not resolve the restarting receiver");
    if(history!=RestartHistory::Independent)
        check(opaque?bool(plan->pluginSysEx):bool(plan->pluginProgramHistories[original->history].input),
              "The test plan lost the shared source history");
    // Only a processor with a live MIDI 6 note consumes this auto-reset
    // event. A CC trigger would reach other shared-capture processors.
#ifdef _WIN32
    struct RestartSignal {
        HANDLE signal=nullptr,ack=nullptr;
        ~RestartSignal(){
            if(signal)CloseHandle(signal);
            if(ack)CloseHandle(ack);
        }
    } fixture;
    std::unique_ptr<PreparedProgramPosition> actual;
    if(useSignal){
        const auto name=L"Local\\Centweave-shared-restart-"+std::to_wstring(GetCurrentProcessId());
        fixture.signal=CreateEventW(nullptr,FALSE,FALSE,name.c_str());
        fixture.ack=CreateEventW(nullptr,FALSE,FALSE,(name+L"-ack").c_str());
        check(fixture.signal && fixture.ack,"Could not create the scoped restart signal");
        {
            struct ClearSignal {
                ~ClearSignal(){
                    SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",nullptr);
                    SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",nullptr);
                }
            } clear;
            check(SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",name.c_str()) &&
                  SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",L"6"),
                  "Could not configure the scoped restart signal");
            actual=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
        }
    }else actual=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
#else
    check(!useSignal,"Shared restart fixture requires Windows");
    auto actual=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
#endif
    auto reference=preparePluginProgramPosition(healthyPlan,0,channel,{},rate,0,worker,512);
    auto cover=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
    auto fullReference=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
    auto &instrument=actual->instrument();
    std::array<float,block*2> pcm{},expected{},covered{},fullPcm{};
    while(actual->frame()<triggerAt){
        check(actual->render(pcm.data(),block,{},true) && reference->render(expected.data(),block) &&
              cover->render(covered.data(),block) && fullReference->render(fullPcm.data(),block),
              "Restart event-prefix render failed before the handoff");
        waitForBridges();
        instrument.mainThreadTick();
        reference->instrument().mainThreadTick();
        cover->instrument().mainThreadTick();
        fullReference->instrument().mainThreadTick();
    }
    check(instrument.logicalVoices()==2 && !instrument.processingSuspendedForRestart(),
          "Restart event-prefix fixture did not establish two running receivers");
#ifdef _WIN32
    if(useSignal)check(SetEvent(fixture.signal),"Could not trigger the scoped restart");
    else
#endif
        check(instrument.controlChange(handoff->address,7,119),"Restart event-prefix command rejected");
    const auto latency=actual->latencyFrames();
    const auto first=controlAt+latency,later=laterControlAt+latency;
    check(first<programAt+latency && later<end,"Test window does not enclose both CC edges");
    float healthyError=0,coverError=0;
    unsigned newProgramFrames=0;
    bool wholeBlocks=true,notified=false,firstEdge=false,laterEdge=false;
    for(unsigned at=triggerAt;at<end;at+=block){
        if(instrument.processingSuspendedForRestart()){
            const auto kept=actual->drainRestartAudio(pcm.data(),block,at,true);
            wholeBlocks&=kept==block;
        }else{
            check(actual->render(pcm.data(),block,{},true),"Initial restart block failed");
            wholeBlocks&=actual->restartRenderPrefix()==block;
        }
        check(actual->copyOutputBus(0,pcm.data(),block) &&
              reference->render(expected.data(),block) && reference->copyOutputBus(0,expected.data(),block),
              "Healthy receiver or its reference failed to render");
        for(const auto edge:{first,later})if(edge>at && edge<at+block){
            const auto index=2*(edge-at);
            check(std::abs(expected[index]-expected[index-2])>1e-4f,"Reference CC did not land at its output frame");
            (edge==first?firstEdge:laterEdge)=true;
        }
        check(cover->renderMissingReceiverAudio(covered.data(),block,*actual) &&
              cover->copyOutputBus(0,covered.data(),block) &&
              fullReference->render(fullPcm.data(),block) && fullReference->copyOutputBus(0,fullPcm.data(),block),
              "Selective cover and full project reference did not render");
        waitForBridges();
        instrument.mainThreadTick();
        reference->instrument().mainThreadTick();
        cover->instrument().mainThreadTick();
        fullReference->instrument().mainThreadTick();
        notified|=instrument.takeRestartRequest();
        for(auto frame=std::max(at,first);frame<at+block;++frame)for(unsigned output=0;output<2;++output){
            const auto index=2*(frame-at)+output;
            // The opaque-history fixture's foreign Program parameter is
            // normalized to [0, 1] across eight programs and mixed at .007.
            const float mirrored=opaque?(frame>=secondProgramAt+latency?.003f:
                frame>=programAt+latency?.005f:0.f):0.f;
            healthyError=std::max(healthyError,std::abs(pcm[index]-(expected[index]+mirrored)));
            coverError=std::max(coverError,std::abs(pcm[index]+covered[index]-fullPcm[index]));
            if(output==0 && frame>=newNoteAt+latency && std::abs(covered[index])>1e-4f)
                ++newProgramFrames;
        }
    }
#ifdef _WIN32
    if(useSignal)check(WaitForSingleObject(fixture.ack,0)==WAIT_OBJECT_0,"MIDI 6 did not consume the restart signal");
#endif
    check(notified && instrument.processingSuspendedForRestart() && firstEdge && laterEdge &&
          actual->restartMissingFrame(original->key,first)<=first,
          "The fixture did not report a dropped MIDI 6 receiver before the comparison");
    std::cout<<"RESTART_EVENT_PREFIX history="<<int(history)<<" isolated="<<isolated<<" kept="<<wholeBlocks<<" comparisonFrames="<<end-first
             <<" healthyError="<<healthyError<<" coverError="<<coverError<<" newProgramFrames="<<newProgramFrames<<std::endl;
    check(wholeBlocks && actual->frame()==end && healthyError<1e-6f,
          "The later Program Change interrupted the independent receiver");
    check(coverError<1e-6f && newProgramFrames>0 &&
          actual->restartMissingFrame(handoff->pluginProgramReceiver,programAt)==programAt &&
          actual->restartMissingFrame(secondHandoff->pluginProgramReceiver,secondProgramAt)==secondProgramAt,
          "Selective standby lost or doubled the new program receiver");
    actual->stopProcessing();
    reference->stopProcessing();
    cover->stopProcessing();
    fullReference->stopProcessing();
}

static void verifyHealthyPreparedReceiver(const std::filesystem::path &plugin,const std::filesystem::path &worker,
                                          unsigned mode,bool selective=false){
    constexpr unsigned rate=48000,frames=128,newOnset=4805,programAt=2301,secondStart=5633,managerAt=6049,firstEnd=6181;
    constexpr unsigned managerBrightnessAt=6107,managerPitchAt=6121,sysExStart=6307,sysExAt=sysExStart+83;
    constexpr unsigned stoppedResetAt=3979,resetAt=6473,end=7296;
    auto seed=makePlugin(plugin,rate,0,{});
    seed->setParameter(1002,.75); // Stable native latency before the scoped change.
    seed->setParameter(1013,.3125); // Enable the fixture's audible tuning expression.
    Document project;
    auto &channel=project.channels.front();
    channel.kind="vst3";
    channel.asset=pathToUtf8(plugin);
    channel.pluginState=capturePluginState(*seed);
    auto &pattern=project.patterns.front();
    for(const unsigned midiChannel:{6u,11u}){
        Note note{newId(),Beat{},Beat(4177,24000),{PitchBinding::AbsoluteHz,440},.5,channel.id};
        note.midiChannel=midiChannel;
        pattern.notes.push_back(std::move(note));
        Note next{newId(),Beat(newOnset,24000),Beat(firstEnd-newOnset,24000),{PitchBinding::AbsoluteHz,523.25},.6,channel.id};
        next.midiChannel=midiChannel;
        next.pressureCurve={{Beat{},.25,true},{Beat(120,24000),.7,true}};
        next.brightnessCurve={{Beat{},.55,true},{Beat(220,24000),.3,true}};
        next.pitchCurve={{Beat{},0,true},{Beat(360,24000),46,true}};
        pattern.notes.push_back(std::move(next));
    }
    pattern.midiControls={{newId(),Beat{},channel.id,11,66,0,false},
                          {newId(),Beat(1531,24000),channel.id,6,7,17,false},
                          {newId(),Beat(1531,24000),channel.id,11,7,120,false},
                          {newId(),Beat(programAt,24000),channel.id,11,5,0,false,MidiControlKind::ProgramChange},
                          {newId(),Beat(3033,24000),channel.id,11,7,24,false},
                          {newId(),Beat(3581,24000),channel.id,11,66,127,false},
                          {newId(),Beat(stoppedResetAt,24000),channel.id,6,121,0,false},
                          {newId(),Beat(4096,24000),channel.id,11,7,90,false},
                          {newId(),Beat(4470,24000),channel.id,11,66,0,false}};
    project.clips.front().length=Beat(firstEnd,24000);
    Pattern following;
    following.id=newId();
    Note overlap{newId(),Beat{},Beat(2800,24000),{PitchBinding::AbsoluteHz,466.16},.85,channel.id};
    overlap.midiChannel=11;
    following.notes.push_back(std::move(overlap));
    following.masterExpression.push_back({newId(),Beat(managerAt-secondStart,24000),channel.id,11,.6,false});
    following.masterExpression.push_back({newId(),Beat(managerBrightnessAt-secondStart,24000),channel.id,11,.8,true});
    following.masterPitch.push_back({newId(),Beat(managerPitchAt-secondStart,24000),channel.id,11,65});
    following.midiControls.push_back({newId(),Beat(resetAt-secondStart,24000),channel.id,11,121,0,false});
    Clip second;
    second.id=newId();
    second.patternId=following.id;
    second.start=Beat(secondStart,24000);
    second.length=Beat(2800,24000);
    project.clips.push_back(std::move(second));
    project.patterns.push_back(std::move(following));
    Pattern command;
    command.id=newId();
    command.midiSysEx.push_back({newId(),Beat{},channel.id,{0xf0,0x7d,0x21,0xf7}});
    command.midiSysEx.push_back({newId(),Beat(sysExAt-sysExStart,24000),channel.id,{0xf0,0x7d,0x49,0xf7}});
    Clip third;
    third.id=newId();
    third.patternId=command.id;
    third.start=Beat(sysExStart,24000);
    third.length=Beat(640,24000);
    project.clips.push_back(std::move(third));
    project.patterns.push_back(std::move(command));
    if(mode)project.automation.push_back({newId(),channel.id,"plugin:1011",true,mode==1,
        {{newId(),Beat{},.15},{newId(),Beat(1437,24000),.8},
         {newId(),Beat(2237,24000),.3},{newId(),Beat(3001,24000),.6}}});
    const auto plan=std::make_shared<const RenderPlan>(compilePlayback(project,rate));
    check(plan->pluginProgramReceivers.size()==5,"Restart fixture did not create the scopes and a preset receiver");
    check(std::any_of(plan->midiEvents.begin(),plan->midiEvents.end(),[&](const auto &e){return e.kind==2 && e.frame==firstEnd;}) &&
          std::any_of(plan->midiEvents.begin(),plan->midiEvents.end(),[&](const auto &e){return e.kind==4 && e.frame==managerAt;}) &&
          std::any_of(plan->midiEvents.begin(),plan->midiEvents.end(),[&](const auto &e){return e.kind==3 && e.frame==managerPitchAt;}) &&
          std::count_if(plan->midiEvents.begin(),plan->midiEvents.end(),[&](const auto &e){
              return e.kind==0 && e.controller==121 && (e.frame==resetAt || e.frame==stoppedResetAt);
          })==2 &&
          std::any_of(plan->pluginDispatch.begin(),plan->pluginDispatch.end(),[&](const auto &e){return e.sysEx && e.frame==sysExAt;}),
          "Restart fixture did not place the manager events, SysEx and both CC121 resets");
    const auto restarting=std::find_if(plan->pluginProgramReceivers.begin(),plan->pluginProgramReceivers.end(),
                                       [](const auto &r){return r.address.channel==6;});
    check(restarting!=plan->pluginProgramReceivers.end(),"Healthy restart fixture lost the scoped receiver");
    auto healthyScene=project;
    std::erase_if(healthyScene.patterns.front().notes,[](const Note &note){return note.midiChannel==6;});
    std::erase_if(healthyScene.patterns.front().midiControls,[](const MidiControlEvent &event){return event.midiChannel==6;});
    const auto healthyPlan=std::make_shared<const RenderPlan>(compilePlayback(healthyScene,rate));
    const auto applyHold=[&](PreparedProgramPosition &position){
        if(mode==3)check(position.setManualRead(1011,false) && position.setManualParameter(1011,.47,true),
                         "Could not establish the manual override before restart");
    };
    for(const bool isolated:{false,true}){
        const auto backend=isolated?worker:std::filesystem::path{};
        std::array<float,end*2> referencePcm{};
        {
            auto reference=preparePluginProgramPosition(healthyPlan,0,channel,{},rate,0,backend,512);
            std::array<float,frames*2> mix{};
            for(unsigned at=0;at<end;at+=frames){
                if(at==1024)applyHold(*reference);
                check(reference->render(mix.data(),frames) &&
                      reference->copyOutputBus(0,referencePcm.data()+at*2,frames),
                      "Independent automated reference failed");
                if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
                reference->instrument().mainThreadTick();
            }
            reference->stopProcessing();
        }
        std::array<float,end*2> fullReference{};
        std::unique_ptr<PreparedProgramPosition> cover;
        if(selective){
            auto reference=preparePluginProgramPosition(plan,0,channel,{},rate,0,backend,512);
            std::array<float,frames*2> mix{};
            for(unsigned at=0;at<end;at+=frames){
                if(at==1024)applyHold(*reference);
                check(reference->render(mix.data(),frames) && reference->copyOutputBus(0,fullReference.data()+2*at,frames),
                      "Full reference for the selective standby failed to render");
                if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
                reference->instrument().mainThreadTick();
            }
            reference->stopProcessing();
            cover=preparePluginProgramPosition(plan,0,channel,{},rate,0,backend,512);
        }
        auto position=preparePluginProgramPosition(plan,0,channel,{},rate,0,backend,512);
        auto &instrument=position->instrument();
        check(instrument.supportsLivePitch() && instrument.supportsPressure() && instrument.supportsBrightness(),
              "Healthy restart fixture did not expose the requested expressions");
        std::array<float,frames*2> pcm{},main{};
        const auto process=[&]{
            check(position->render(pcm.data(),frames,{},true),"Healthy restart fixture failed to render");
            if(cover){
                check(cover->render(main.data(),frames),"Selective standby failed to advance");
                cover->instrument().mainThreadTick();
            }
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
            instrument.mainThreadTick();
        };
        while(position->frame()<1024)process();
        applyHold(*position);
        if(cover)applyHold(*cover);
        check(instrument.logicalVoices()==2,"Healthy restart fixture did not start both voices");
        check(!instrument.processingSuspendedForRestart(),"Fixture notified a restart before the scoped command");
        check(instrument.controlChange(restarting->address,7,119),"Scoped restart command failed");
        while(!instrument.processingSuspendedForRestart() && position->frame()<end/2)process();
        check(instrument.processingSuspendedForRestart() && instrument.takeRestartRequest(),
              "Scoped restart did not stop its own receiver");
        const auto suspendedAt=position->frame();
        const auto latency=position->latencyFrames();
        unsigned measured=0,recovered=0;
        float low=std::numeric_limits<float>::infinity(),high=-low;
        std::array<float,frames*2> contribution{};
        for(auto at=suspendedAt;at<end;at+=frames){
            const auto kept=position->drainRestartAudio(pcm.data(),frames,at,true);
            const bool copied=position->copyOutputBus(0,main.data(),frames);
            if(kept!=frames || position->frame()!=at+frames || !copied)
            {
                std::cerr<<"HEALTHY_PREPARED_RESTART isolated="<<isolated<<" mode="<<mode<<" at="<<at
                         <<" kept="<<kept<<" frame="<<position->frame()<<" copied="<<copied<<'\n';
                for(const auto &ref:plan->pluginDispatch)if(ref.frame>=at && ref.frame<at+frames && ref.midi){
                    const auto &e=plan->midiEvents[ref.index];
                    std::cerr<<"  frame="<<ref.frame<<" kind="<<e.kind<<" lazy="<<e.lazyControlScope
                             <<" key="<<e.pluginProgramReceiver<<" channel="<<e.address.channel<<'\n';
                }
            }
            check(kept==frames && position->frame()==at+frames && copied,
                  "Healthy receiver did not continue past the stopped receiver's queue");
            if(cover){
                check(cover->renderMissingReceiverAudio(contribution.data(),frames,*position) &&
                      cover->copyOutputBus(0,contribution.data(),frames),
                      "Selective standby failed to expose the missing receiver");
                cover->instrument().mainThreadTick();
            }
            if(at>=suspendedAt+latency+frames){
                for(unsigned i=0;i<frames;++i){
                    const auto expected=referencePcm[2*(at+i)];
                    if(std::abs(main[2*i]-expected)>=1e-6f || main[2*i]!=main[2*i+1])
                        std::cerr<<"RESTART_AUTOMATION_PCM isolated="<<isolated<<" mode="<<mode
                                 <<" frame="<<at+i<<" latency="<<latency<<" actual="<<main[2*i]
                                 <<" expected="<<expected<<'\n';
                    check(std::abs(main[2*i]-expected)<1e-6f && main[2*i]==main[2*i+1],
                          "Healthy receiver changed the reference audio or automation timing");
                    if(cover){
                        const auto target=fullReference[2*(at+i)];
                        const auto actual=main[2*i]+contribution[2*i];
                        if(std::abs(actual-target)>=1e-6f)
                            std::cerr<<"RESTART_SELECTIVE_PCM isolated="<<isolated<<" mode="<<mode<<" frame="<<at+i
                                     <<" actual="<<actual<<" target="<<target<<" contribution="<<contribution[2*i]<<'\n';
                        check(std::abs(actual-target)<1e-6f && contribution[2*i]==contribution[2*i+1],
                              "Selective standby doubled a healthy receiver or lost recovered audio");
                        if(std::abs(contribution[2*i])>1e-5f)++recovered;
                    }
                    low=std::min(low,main[2*i]);
                    high=std::max(high,main[2*i]);
                }
                measured+=frames;
            }
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        check(measured>=1024 && position->frame()==end,"Outgoing position stopped before the controller reset");
        check(instrument.logicalVoices()==2,"Healthy onset or release was lost, or the stopped receiver was modified");
        for(const unsigned edge:{0u,120u,220u,360u}){
            const auto sample=2*(newOnset+edge+latency);
            check(std::abs(referencePcm[sample]-referencePcm[sample-2])>2e-5f,
                  "Restart fixture's note or expression did not produce a measurable change");
        }
        for(const unsigned edge:{secondStart,managerAt,managerBrightnessAt,managerPitchAt,firstEnd,sysExAt,resetAt}){
            const auto sample=2*(edge+latency);
            if(std::abs(referencePcm[sample]-referencePcm[sample-2])<=2e-5f)
                std::cerr<<"RESTART_SCOPE_PCM isolated="<<isolated<<" mode="<<mode<<" sourceFrame="<<edge<<'\n';
            check(std::abs(referencePcm[sample]-referencePcm[sample-2])>2e-5f,
                  "Program or overlapping scope did not produce a measurable change");
        }
        if(mode==0){
            auto otherPreset=healthyScene;
            for(auto &event:otherPreset.patterns.front().midiControls)
                if(event.kind==MidiControlKind::ProgramChange)event.controller=0;
            const auto otherPlan=std::make_shared<const RenderPlan>(compilePlayback(otherPreset,rate));
            const auto sample=newOnset+latency+32;
            auto other=preparePluginProgramPosition(otherPlan,0,channel,{},rate,sample,backend,512);
            check(other->render(pcm.data(),1) && other->copyOutputBus(0,main.data(),1) &&
                  std::abs(main[0]-referencePcm[2*sample])>.0025f,
                  "Switching to the selected Program did not produce a distinguishable preset");
            other->stopProcessing();
        }
        check(high-low>.04f,"MIDI controller fixture did not change the healthy receiver's rendered gain");
        position->stopProcessing();
        if(cover){
            cover->stopProcessing();
            check(recovered>=128,"Selective standby did not contribute a sustained receiver");
        }
        std::cout<<"PASS HEALTHY_PREPARED_RESTART isolated="<<isolated<<" mode="<<mode<<" comparedFrames="<<measured
                 <<" recoveredFrames="<<recovered<<'\n';
    }
}
static void verifyRepeatedIsolatedRestart(const std::filesystem::path &path,const std::filesystem::path &worker,
                                          const std::string &state,unsigned count){
    std::array<float,512> pcm{};
    auto document=demoDocument();
    auto &track=document.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(path);
    track.pluginState=state;
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(document,path.parent_path(),48000,false,worker,1280);
    const auto generation=engine->playbackGeneration();
    const auto advance=[&]{
        engine->process(pcm.data(),256);
        engine->mainThreadTick();
        check(!engine->takePluginProcessingError(),"Repeated isolated restart lost realtime processing");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    };
    for(unsigned i=0;i<8;++i)advance();
    for(unsigned restart=0;restart<count;++restart){
        check(engine->instrument(0)->setAutomationParameter(1005,.9375),"Could not trigger isolated restart");
        for(unsigned i=0;i<24 && !engine->instrument(0)->processingSuspendedForRestart();++i)advance();
        check(engine->requestSourceQuiescence(0),"Repeated isolated restart could not quiesce");
        advance();
        auto target=document;
        AudioEngine::SourceRestartTiming timing;
        check(engine->sourceReadyForRestartCapture(0) && engine->queueSourceRestart(document,target,0,&timing),
              "Repeated isolated restart could not queue");
        std::cout<<"REPEAT_ISOLATED_RESTART count="<<restart+1<<" launchMs="<<timing.worker.launchMs
                 <<" pluginMs="<<timing.worker.pluginMs<<'\n';
        check(timing.worker.launchMs==0 && timing.worker.pluginMs>0,"Restart consumed a cold worker");
        document=std::move(target);
        for(unsigned i=0;i<24 && engine->playbackUpdatePending();++i)advance();
        check(!engine->playbackUpdatePending() && engine->playbackGeneration()==generation,
              "Repeated isolated restart replaced the transport generation");
    }
    engine->stopProcessing();
}
static void verifyInsertPaddingLending(const std::filesystem::path &path,
                                       const std::filesystem::path &workerPath,
                                       const Document &document){
    const auto root=path.parent_path();
    std::array<float,512> pcm{};
    // Isolate the second Insert's steady contribution. Its reserved
    // 64 frames become the first Insert's real latency after growth.
    auto project=document;
    project.masterGain=1;
    project.mixer[2].effects.clear();
    project.automation.clear();
    auto seed=makePlugin(path,48000,0,{});
    seed->setParameter(1002,.75);
    project.mixer[0].effects={{newId(),pathToUtf8(path),capturePluginState(*seed),0,true,{}}};
    seed->setParameter(1002,.25);
    seed->setParameter(1011,.1);
    project.mixer[0].effects.push_back({newId(),pathToUtf8(path),capturePluginState(*seed),0,true,{}});
    auto marked=project;
    seed->setParameter(1011,.7);
    marked.mixer[0].effects[1].state=capturePluginState(*seed);
    auto control=std::make_unique<AudioEngine>(),actual=std::make_unique<AudioEngine>();
    control->prepare(project,root,48000,true,workerPath);
    actual->prepare(marked,root,48000,true,workerPath);
    const auto budget=actual->latencyFrames();
    const auto initialDonorInput=actual->effectInputLatencyFrames(0,1);
    const auto bridge=workerPath.empty()?0u:512u;
    auto warm=[&]{
        for(unsigned block=0;block<12;++block){
            actual->process(pcm.data(),256);
            control->process(pcm.data(),256);
        }
    };
    auto stage=[&](std::size_t slot,double value){
        const std::array<AudioEngine *,2> graphs{actual.get(),control.get()};
        for(auto *graph:graphs)check(graph->effect(0,slot)->setAutomationParameter(1002,value),
                                      "Cannot change the Insert padding fixture latency");
        bool ready=false;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!ready && std::chrono::steady_clock::now()<deadline){
            ready=true;
            for(auto *graph:graphs){
                graph->process(pcm.data(),256);
                graph->mainThreadTick();
                if(graph->takePluginRestartRequest() && !graph->effectReadyForRestartCapture(0,slot))
                    check(graph->requestEffectQuiescence(0,slot),"Cannot quiesce the Insert padding fixture");
                ready=graph->effectReadyForRestartCapture(0,slot) && graph->effectRestartAudioDrained(0,slot) && ready;
                check(!graph->takePluginProcessingError(),"Insert padding fixture stopped during preparation");
            }
            if(!ready && !workerPath.empty())std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        check(ready && actual->position()==control->position(),"Insert padding fixture did not reach a common boundary");
        for(auto *graph:graphs){
            auto replacement=(graph==actual.get()?marked:project).mixer[0].effects[slot];
            replacement.state=captureRestartingPluginState(*graph->effect(0,slot),true);
            check(graph->queueEffectReplacement(0,slot,replacement),"Insert padding fixture could not stage the replacement");
        }
    };
    warm();
    stage(1,.75);
    warm();
    actual->mainThreadTick();control->mainThreadTick();
    check(actual->latencyFrames()==budget && actual->effect(0,1)->latencyFrames()==64+bridge,
          "Downstream Insert did not establish its spare 64 frames");
    const auto *donor=actual->effect(0,1);
    stage(0,.25);
    std::array<float,128> left{},right{};
    double largestError=0;
    unsigned firstBadFrame=1024,lastBadFrame=0,worstFrame=0,badSamples=0;
    float worstMarked=0,worstControl=0;
    for(unsigned offset=0;offset<1024;offset+=64){
        actual->process(left.data(),64);
        control->process(right.data(),64);
        for(unsigned i=0;i<left.size();++i){
            const auto frame=offset+i/2;
            const auto error=std::abs(double(left[i])-right[i]-.15);
            if(error>=1e-6){
                firstBadFrame=std::min(firstBadFrame,frame);
                lastBadFrame=frame;
                ++badSamples;
            }
            if(error>largestError){
                largestError=error;
                worstFrame=frame;
                worstMarked=left[i];
                worstControl=right[i];
            }
        }
    }
    actual->mainThreadTick();control->mainThreadTick();
    const bool retained=actual->effect(0,1)==donor;
    const auto actualLatency=actual->latencyFrames();
    const auto upstreamLatency=actual->effect(0,0)->latencyFrames();
    const auto donorInput=actual->effectInputLatencyFrames(0,1);
    const bool actualError=actual->takePluginProcessingError(),controlError=control->takePluginProcessingError();
    const bool passed=largestError<1e-6 && retained && upstreamLatency==128+bridge &&
        actualLatency==budget && donorInput==initialDonorInput+64 && !actualError && !controlError;
    if(!passed)std::cerr<<"INSERT_PADDING_MISMATCH isolated="<<!workerPath.empty()
        <<" retained="<<retained<<" latency="<<actualLatency<<" expectedLatency="<<budget
        <<" upstream="<<upstreamLatency<<" expectedUpstream="<<128+bridge
        <<" donorInput="<<donorInput<<" expectedInput="<<initialDonorInput+64
        <<" markedError="<<actualError<<" controlError="<<controlError
        <<" badSamples="<<badSamples<<" first="<<firstBadFrame<<" last="<<lastBadFrame
        <<" worstFrame="<<worstFrame<<" maxError="<<largestError
        <<" marked="<<worstMarked<<" control="<<worstControl<<std::endl;
    check(passed,"Lending downstream padding interrupted its wet audio or changed total compensation");
    actual->stopProcessing();control->stopProcessing();
    std::cout<<"PASS retained downstream Insert wet audio isolated="<<!workerPath.empty()
             <<" comparedFrames=1024 maxError="<<largestError<<'\n';
}
static void verifyInsertReusesLiveBusPadding(const std::filesystem::path &path,
                                            const std::filesystem::path &worker){
    constexpr unsigned frames=256;
    constexpr std::size_t firstBus=1,secondBus=2,monitorBus=3;
    Document document;
    document.masterGain=1;
    document.channels.front().kind="sampler";
    document.channels.front().asset.clear();
    document.patterns.front().notes.clear();
    auto seed=makePlugin(path,48000,0,{});
    seed->setParameter(1002,.75);
    seed->setParameter(1006,.6875); // Keep the input ports stable as the delay changes.
    const auto initialState=capturePluginState(*seed);
    for(const auto bus:{0u,1u,2u})
        document.mixer[bus].effects={{newId(),pathToUtf8(path),initialState,0,true,{}}};
    document.mixer[0].effects[0].inputRoutes={{1,int(monitorBus),false}};
    constexpr unsigned step=8192;
    document.automation.push_back({newId(),"","fader:3:db",true,true,
        {{newId(),Beat{},-60},{newId(),Beat(step,24000),0}}});
    struct MonitorStep final:MixerBusObserver {
        std::uint64_t firstLoud=UINT64_MAX;
        void capture(std::uint64_t first,unsigned count,std::span<const std::array<float,512>> buses) noexcept override {
            // The monitor input spans [16,268]/4096. Its -60 dB and unity ranges never overlap.
            for(unsigned i=0;i<count && firstLoud==UINT64_MAX;++i)
                if(buses[monitorBus][2*i]>1e-3f)firstLoud=first+i;
        }
    } monitor;

    const auto isolated=!worker.empty();
    auto graph=std::make_unique<AudioEngine>();
    graph->prepare(document,path.parent_path(),48000,true,worker);
    graph->setInputMonitor(true,monitorBus,0);
    const auto initialBudget=graph->latencyFrames();
    const auto initialMasterInput=graph->effectInputLatencyFrames(0,0);
    const auto generation=graph->playbackGeneration();
    std::array<float,2*frames> pcm{},referencePcm{};
    const auto render=[&](AudioEngine &engine,auto &output,bool tick=true){
        const auto position=engine.position();
        std::array<float,2*frames> input{};
        for(unsigned frame=0;frame<frames;++frame)
            for(unsigned side=0;side<2;++side)
                input[2*frame+side]=float(16+((position+frame)*37+side*29)%253)/4096.f;
        engine.processInputAt(input.data(),2,output.data(),frames,0);
        if(tick)engine.mainThreadTick();
        check(engine.position()==position+frames && !engine.takePluginProcessingError(),
              "Parallel Insert fixture interrupted playback");
    };
    const auto advance=[&]{
        render(*graph,pcm);
        check(graph->playbackGeneration()==generation,"Parallel Insert restart changed the playback generation");
    };
    const auto settle=[&]{for(unsigned block=0;block<12;++block)advance();};
    const auto raise=[&](std::size_t bus){
        auto *effect=graph->effect(bus,0);
        const auto oldLatency=effect->latencyFrames();
        check(effect->setAutomationParameter(1002,.25),"Parallel Insert rejected the latency change");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        for(;;){
            advance();
            const auto requested=graph->takePluginRestartRequests();
            if(requested.effects[bus])
                check(graph->requestEffectQuiescence(bus,0),"Cannot quiesce the parallel Insert");
            if(graph->effectReadyForRestartCapture(bus,0) && graph->effectRestartAudioDrained(bus,0))break;
            check(std::chrono::steady_clock::now()<deadline,"Parallel Insert did not drain its old audio");
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
        }
        auto &slot=document.mixer[bus].effects[0];
        slot.state=captureRestartingPluginState(*effect,true);
        check(graph->queueEffectReplacement(bus,0,slot,nullptr,true,true),
              "Cannot queue the parallel Insert replacement");
        if(bus==firstBus){
            // The audio owner adopts the extra 64 frames before the GUI reclaims the old Insert.
            const auto expected=step+graph->eqInputLatencyFrames(monitorBus)+64;
            check(graph->position()<expected-64,"Parallel Insert fixture missed the fader step");
            graph->attachMixerBusObserver(&monitor);
            while(graph->position()<=expected)render(*graph,pcm,false);
            graph->attachMixerBusObserver(nullptr);
            check(graph->latencyFrames()==initialBudget+64 && graph->effectReplacementPending() &&
                  monitor.firstLoud==expected,"Sibling fader did not follow live PDC before Insert reclamation");
            graph->mainThreadTick();
        }
        settle();
        check(graph->effect(bus,0)->latencyFrames()==oldLatency+64 && !graph->effectReplacementPending(),
              "Parallel Insert did not adopt its new native latency");
    };

    settle();
    raise(firstBus);
    check(graph->latencyFrames()==initialBudget+64 && graph->effectInputLatencyFrames(0,0)==initialMasterInput+64,
          "First Insert restart did not establish shared bus padding");
    const auto alignedEqInput=graph->eqInputLatencyFrames(monitorBus);
    raise(secondBus);
    check(graph->latencyFrames()==initialBudget+64 && graph->effectInputLatencyFrames(0,0)==initialMasterInput+64 &&
          graph->eqInputLatencyFrames(monitorBus)==alignedEqInput,
          "Second Insert restart grew compensation despite already having parallel padding");

    auto reference=std::make_unique<AudioEngine>();
    reference->prepare(document,path.parent_path(),48000,true,worker);
    reference->setInputMonitor(true,monitorBus,0);
    check(reference->latencyFrames()==graph->latencyFrames(),"Live and freshly prepared parallel bus PDC differ");
    while(reference->position()<graph->position())render(*reference,referencePcm);
    float stereoDifference=0;
    for(unsigned block=0;block<8;++block){
        advance();
        render(*reference,referencePcm);
        for(unsigned sample=0;sample<pcm.size();++sample)
            check(std::abs(pcm[sample]-referencePcm[sample])<1e-6f,
                  "Parallel Insert restart misaligned the master mix or sidechain PCM");
        for(unsigned frame=0;frame<frames;++frame)
            stereoDifference=std::max(stereoDifference,std::abs(pcm[2*frame]-pcm[2*frame+1]));
    }
    check(stereoDifference>1e-3f,"Parallel Insert comparison did not capture the stereo monitor signal");
    graph->stopProcessing();
    reference->stopProcessing();
    std::cout<<"PASS parallel Inserts reuse live bus compensation isolated="<<isolated
             <<" fixedPdc="<<initialBudget+64<<" comparedFrames="<<8*frames
             <<" monitorStereoDifference="<<stereoDifference<<'\n';
}
static void verifyMixerLatencyEditRelease(const std::filesystem::path &path){
    constexpr unsigned frames=32;
    constexpr std::size_t bus=1;
    Document document;
    document.masterGain=1;
    document.patterns.front().notes.clear();
    auto seed=makePlugin(path,48000,0,{});
    seed->setParameter(1002,.75);
    seed->setParameter(1006,.6875);
    const auto state=capturePluginState(*seed);
    document.mixer[bus].effects={{newId(),pathToUtf8(path),state,0,true,{}}};
    auto &parallel=document.channels.front();
    parallel.kind="vst3";
    parallel.asset=pathToUtf8(path);
    parallel.pluginState=state;
    parallel.mixer=2;
    parallel.pluginOutputRoutes={2,-1,-1};
    auto graph=std::make_unique<AudioEngine>();
    graph->prepare(document,path.parent_path(),48000,true);
    graph->setInputMonitor(true,int(bus),0);
    auto *effect=graph->effect(bus,0);
    const auto generation=graph->playbackGeneration();
    constexpr std::array monitor{.125f,.25f};
    constexpr float parallelMain=.075f*Note::velocityPlaybackGain;
    constexpr std::array dry{parallelMain+monitor[0],parallelMain+monitor[1]};
    // Insert rendering sums all three SDK outputs. Each carries half of
    // the input, while their generated signal weights sum to 1.25.
    const auto wet=[&](float generated){
        return std::array{parallelMain+1.5f*monitor[0]+1.25f*generated,
                          parallelMain+1.5f*monitor[1]+1.25f*generated};
    };
    const auto oldWet=wet(.075f),newWet=wet(.025f);
    // The fixture applies this command only on activation. Give its host
    // control the same classification as an actual Oversampling slider.
    const PluginParameter control{1006,"Oversampling",.6875};
    std::array<float,2*frames> input{},pcm{};
    for(unsigned frame=0;frame<frames;++frame)
        std::copy(monitor.begin(),monitor.end(),input.begin()+2*frame);
    const auto advance=[&]{
        graph->processInputAt(input.data(),2,pcm.data(),frames,0);
        graph->mainThreadTick();
        check(graph->settleEffectControlEdit() && !graph->takePluginProcessingError() &&
              graph->playbackGeneration()==generation,"Mixer latency edit interrupted playback");
    };
    const auto compare=[&](unsigned frame,const auto &expected,const char *message){
        if(std::abs(pcm[2*frame]-expected[0])<1e-6f &&
           std::abs(pcm[2*frame+1]-expected[1])<1e-6f)return;
        std::cerr<<"Mixer edit frame="<<graph->position()-frames+frame
                 <<" observed="<<pcm[2*frame]<<','<<pcm[2*frame+1]
                 <<" expected="<<expected[0]<<','<<expected[1]
                 <<" insertPeak="<<graph->busPeak(bus)<<" parallelPeak="<<graph->busPeak(2)
                 <<" graphPdc="<<graph->latencyFrames()<<'\n';
        throw std::runtime_error(message);
    };
    const auto submit=[&](double value){
        check(graph->editLiveEffectParameter(bus,0,control,value),"Cannot stage the mixer latency edit");
    };
    const auto waitForCommand=[&]{
        for(unsigned block=0;block<16 && graph->effectControlEditPending();++block)advance();
        check(!graph->effectControlEditPending(),"Mixer latency command never left the dry guard");
    };
    const auto makeReplacement=[&]{
        bool requested=false;
        for(unsigned block=0;block<16 && !graph->effectRestartAudioDrained(bus,0);++block){
            advance();
            if(!requested && graph->takePluginRestartRequests().effects[bus]){
                check(graph->requestEffectQuiescence(bus,0),"Cannot quiesce the edited Insert");
                requested=true;
            }
        }
        check(requested && graph->effectReadyForRestartCapture(bus,0) && graph->effectRestartAudioDrained(bus,0),
              "The mixer edit never completed its Insert restart notification");
        auto &slot=document.mixer[bus].effects[0];
        slot.state=captureRestartingPluginState(*effect,true);
        check(graph->queueEffectReplacement(bus,0,slot,nullptr,true,true),
              "The mixer edit could not publish its reactivated Insert");
    };
    for(unsigned block=0;block<64;++block)advance();
    compare(frames-1,oldWet,"Mixer edit baseline is missing the wet Insert or the parallel track");
    submit(.8125);
    waitForCommand();
    makeReplacement();
    for(unsigned block=0;block<8;++block){
        advance();
        for(unsigned frame=0;frame<frames;++frame){
            const auto mix=std::clamp((float(block*frames+frame+1)-128.f)/64.f,0.f,1.f);
            std::array<float,2> expected{};
            for(unsigned side=0;side<2;++side)expected[side]=dry[side]+(newWet[side]-dry[side])*mix;
            compare(frame,expected,"Adopted Insert did not return to wet audio after its own 128-frame warm-up");
        }
    }
    check(graph->effect(bus,0)==effect && graph->latencyFrames()==192,
          "Mixer edit did not retain the Insert and update compensation");

    // The next command quantizes to the same setting. With no restart to
    // confirm, the usual timeout still protects late plugin notifications.
    submit(.6875);
    waitForCommand();
    for(unsigned block=0;block<8;++block)advance();
    compare(frames-1,dry,"A mixer edit without a confirming restart released its dry guard early");
    for(unsigned block=0;block<64;++block)advance();
    compare(frames-1,newWet,"The mixer edit without a latency change never returned to wet audio");

    submit(.8125);
    waitForCommand();
    makeReplacement();
    submit(.8125);
    advance();
    compare(frames-1,dry,"The adopted Insert released dry audio with a newer edit pending");
    waitForCommand();
    makeReplacement();
    document.mixer[bus].effects[0].enabled=false;
    graph->updateMix(document);
    for(unsigned block=0;block<8;++block)advance();
    compare(frames-1,dry,"The mixer change re-enabled a bypassed Insert or altered its parallel mix");
    graph->stopProcessing();
    // Different controls can arrive before the first dry acknowledgement.
    // Coalesce each control independently, and drain both on immediate Stop.
    const PluginParameter second{1002,"OS Quality",.75};
    submit(.6875);
    for(unsigned i=0;i<256;++i)
        check(graph->editLiveEffectParameter(bus,0,second,(i+1)/512.),
              "An overlapping mixer control was refused");
    check(graph->settleEffectControlEdit(true) && !graph->effectControlEditPending(),
          "Immediate Stop left pending insert controls");
    const auto applied=effect->parameters();
    const auto updated=std::find_if(applied.begin(),applied.end(),[&](const auto &v){return v.id==second.id;});
    check(updated!=applied.end() && std::abs(updated->value-.5)<1e-7,
          "A rapid mixer gesture did not retain the final value");
    std::cout<<"PASS mixer latency edit warmFrames=128 wetFadeFrames=64 comparedFrames=256; late notification window, coalesced edit and bypass\n";
}
static float verifyDirectRestartOverlap(const std::filesystem::path &path,bool lateEdit=false){
    constexpr unsigned blockFrames=32;
    const unsigned rate=48000;
    std::array<float,512> pcm{};
    auto seed=makePlugin(path,rate,0,{});
    seed->setParameter(1002,.75);
    auto document=demoDocument();
    auto &track=document.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(path);
    track.pluginState=capturePluginState(*seed);
    auto second=track;
    second.id=newId();
    second.mixer=1;
    document.channels.push_back(second);
    auto note=document.patterns.front().notes.front();
    note.id=newId();
    note.channelId=second.id;
    document.patterns.front().notes.push_back(note);

    auto engine=std::make_unique<AudioEngine>();
    engine->setLoop(false);
    engine->prepare(document,path.parent_path(),rate,false);
    const auto generation=engine->playbackGeneration();
    const auto advance=[&](unsigned frames){
        engine->process(pcm.data(),frames);
        engine->mainThreadTick();
        check(!engine->takePluginProcessingError(),"Direct overlap left a processing error");
    };
    for(unsigned i=0;i<8;++i)advance(256);
    check(engine->latencyFrames()==64 && !engine->takePluginRestartRequests(),
          "Direct overlap fixture started with unexpected latency metadata");
    for(unsigned trackIndex=0;trackIndex<2;++trackIndex)
        check(engine->instrument(trackIndex)->setLiveParameter(1006,.8125),"Cannot start a direct restart");
    advance(blockFrames);
    const auto requests=engine->takePluginRestartRequests();
    check(requests.sources==3 && engine->sourceReadyForRestartCapture(0),"First direct source did not quiesce");
    auto draft=document;
    check(engine->queueSourceRestart(document,draft,0),"Could not queue the first direct handoff");
    document=std::move(draft);

    advance(blockFrames);
    check(engine->playbackUpdatePending(),"Fixture did not leave a previous handoff to overlap");
    const auto eligible=engine->sourceReadyForRestartCapture(1);
    if(eligible)engine->stageFollowingSourceRestart(document,requests.sources,true);
    constexpr double editValue=.875;
    if(lateEdit)check(engine->instrument(1)->setLiveParameter(2030,editValue),
                      "Could not edit the suspended VST3 after its replacement was prepared");
    for(unsigned i=0;i<8 && engine->playbackUpdatePending();++i)advance(blockFrames);
    check(engine->sourceReadyForRestartCapture(1),"Second direct source did not quiesce");
    draft=document;
    AudioEngine::SourceRestartTiming timing;
    check(engine->queueSourceRestart(document,draft,1,&timing),"Could not queue the second direct handoff");
    std::cout<<"DIRECT_RESTART_OVERLAP block="<<blockFrames<<" earlyCapture="<<eligible
             <<" staged="<<timing.preparedDuringPreviousHandoff
             <<" prepareFrame="<<timing.prepareStartFrame<<" publishFrame="<<timing.publishFrame<<std::endl;
    check(eligible,"Second direct restart was not eligible for early preparation");
    if(!lateEdit)check(timing.preparedDuringPreviousHandoff && timing.prepareStartFrame<timing.publishFrame,
                       "Second direct restart waited for retirement before preparing");
    for(unsigned i=0;i<8 && engine->playbackUpdatePending();++i)advance(blockFrames);
    check(!engine->playbackUpdatePending() && engine->playbackGeneration()==generation &&
          engine->instrument(0)->latencyFrames()==128 && engine->instrument(1)->latencyFrames()==128 &&
          engine->latencyFrames()==128,"Direct overlap changed transport or left inconsistent PDC");
    for(unsigned i=0;i<4;++i)advance(128);
    if(lateEdit){
        const auto value=[](IInstrument &plugin){
            const auto parameters=plugin.parameterSnapshot();
            const auto edit=std::ranges::find_if(parameters,[](const auto &p){return p.id==2030;});
            check(edit!=parameters.end(),"Missing VST3 late-edit parameter");
            return edit->value;
        };
        auto saved=makePlugin(path,rate,0,draft.channels[1].pluginState);
        const auto liveParameter=value(*engine->instrument(1));
        const auto savedParameter=value(*saved);
        std::cout<<"DIRECT_RESTART_LATE_EDIT liveValue="<<liveParameter<<" savedValue="<<savedParameter
                 <<" frame="<<engine->position()<<" busPeak="<<engine->busPeak(1)<<std::endl;
        check(!timing.preparedDuringPreviousHandoff && liveParameter==editValue && savedParameter==editValue,
              "Staged VST3 replaced a newer edit with its older snapshot");
    }
    const auto peak=engine->busPeak(1);
    engine->stopProcessing();
    return peak;
}

static void verifyQueuedDirectRestartOverlap(const std::filesystem::path &path,bool lateEdit,bool headlessStop=false){
    constexpr unsigned trackCount=3,rate=48000,blockFrames=32,budget=128,end=3584;
    constexpr std::uint32_t allTracks=(1u<<trackCount)-1;
    auto document=demoDocument();
    document.bpm=120;
    document.masterGain=1;
    document.patterns.front().notes.clear();
    document.channels.resize(trackCount,document.channels.front());
    for(unsigned i=0;i<trackCount;++i){
        auto seed=makePlugin(path,rate,0,{});
        seed->setParameter(1002,i==1?.75:.25);
        seed->setParameter(1006,.6875); // Both latencies retain the same port identities.
        seed->setParameter(1007,.96875);
        seed->setParameter(1008,.4375);
        auto &track=document.channels[i];
        if(i)track.id=newId();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pluginState=capturePluginState(*seed);
        track.pluginOutputRoutes={int(2+i),-1,-1};
        Note note{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,440},.8,track.id};
        note.midiChannel=11;
        document.patterns.front().notes.push_back(note);
    }
    for(unsigned at:{0u,2101u,2219u,2711u,3167u})
        for(unsigned i=0;i<trackCount;++i)
            document.patterns.front().midiControls.push_back({newId(),Beat(at,24000),
                document.channels[i].id,11,7,at==0?26u:30u+i*9+at%59,false});
    struct Capture final:MixerBusObserver {
        explicit Capture(unsigned frames):pcm(frames) {}
        std::vector<std::array<float,6>> pcm;
        std::array<std::uint64_t,3> adopted{};
        bool truncated=false;
        void capture(std::uint64_t first,unsigned frames,
                     std::span<const std::array<float,512>> buses) noexcept override {
            if(first+frames>pcm.size() || buses.size()<5){truncated=true;return;}
            for(unsigned frame=0;frame<frames;++frame)
                for(unsigned track=0;track<3;++track)
                    for(unsigned side=0;side<2;++side)
                        pcm[first+frame][2*track+side]=buses[2+track][2*frame+side];
        }
        void sourceRestart(std::size_t track,SourceRestartStage stage,std::uint64_t frame) noexcept override {
            if(track<adopted.size() && stage==SourceRestartStage::Adopted)adopted[track]=frame;
        }
    } actual(end),continuous(end);
    auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
    engine->setLoop(false);
    reference->setLoop(false);
    engine->prepare(document,path.parent_path(),rate,false);
    reference->prepare(document,path.parent_path(),rate,false);
    engine->attachMixerBusObserver(&actual);
    reference->attachMixerBusObserver(&continuous);
    const auto generation=engine->playbackGeneration();
    const auto advance=[&](unsigned frames){
        std::array<float,512> pcm{};
        engine->process(pcm.data(),frames);
        reference->process(pcm.data(),frames);
        engine->mainThreadTick();
        check(!engine->takePluginProcessingError() && !engine->takePlanRejection() &&
              engine->playbackGeneration()==generation && engine->latencyFrames()==budget,
              "Queued direct overlap changed the device graph or PDC");
    };
    for(unsigned i=0;i<8;++i)advance(256);
    check(!engine->takePluginRestartRequests(),"Queued overlap fixture produced unsolicited restart");
    for(unsigned i=0;i<trackCount;++i){
        check(!engine->hasPreparedProgramSource(i) &&
              engine->instrument(i)->setLiveParameter(1006,.8125),"Cannot start an ordinary direct restart");
    }
    // Leave only the original primary/first-companion stop budget in
    // audio. The third receiver yields ownership with the primary's block.
    advance(blockFrames);
    const auto companionReleased=engine->capturePosition();
    constexpr double editValue=.875;
    if(headlessStop){
        const auto requests=engine->takePluginRestartRequests();
        auto *third=engine->instrument(2);
        check(requests.sources==allTracks && !third->announcedRestartLatency() &&
              third->setLiveParameter(2030,editValue),"Headless stop did not see the released, unstopped source");
        auto savedDocument=document;
        // The headless transport has no hardware stop callback to finish
        // setProcessing(false) before the control owner captures its state.
        engine->captureStates(savedDocument,true,&requests);
        check(third->announcedRestartLatency().has_value(),"Headless state capture skipped the deferred SDK stop");
        auto saved=makePlugin(path,rate,0,savedDocument.channels[2].pluginState);
        const auto parameters=saved->parameterSnapshot();
        const auto edit=std::ranges::find_if(parameters,[](const auto &parameter){return parameter.id==2030;});
        check(edit!=parameters.end() && edit->value==editValue,"Headless stop lost the pending VST3 parameter edit");
        engine->reset();
        check(!engine->playbackUpdatePending() && !engine->sourceReadyForRestartCapture(2),
              "Headless reset retained a source restart receipt");
        reference->stopProcessing();
        std::cout<<"DIRECT_RESTART_HEADLESS_CAPTURE released="<<companionReleased
                 <<" savedValue="<<edit->value<<std::endl;
        return;
    }
    advance(blockFrames);
    const auto requests=engine->takePluginRestartRequests();
    check(requests.sources==allTracks && engine->sourceReadyForRestartCapture(0),
          "First direct source did not acknowledge quiescence");
    check(engine->prepareNativeRestartGroup(document,0,allTracks&~1u,true) &&
          !engine->prepareNativeRestartGroup(document,0,allTracks&~1u,true),
          "Could not prepare the first two sources on separate service visits");
    auto draft=document;
    std::uint32_t published=0;
    AudioEngine::SourceRestartTiming firstTiming;
    check(engine->queueSourceRestart(document,draft,0,&firstTiming,true,true,false,allTracks&~1u,&published,{},true) &&
          published==3,"The first two tracks did not publish together");
    document=std::move(draft);
    const auto pendingFrame=engine->capturePosition();
    // No process() between publication and this visit. The first cohort is
    // visible to the control owner and has not been adopted by the audio owner.
    check(engine->playbackUpdatePending() && !actual.adopted[0],"First cohort was not waiting for adoption");
    engine->stageFollowingSourceRestart(document,requests.sources,true);
    check(engine->playbackUpdatePending() && !actual.adopted[0] && engine->capturePosition()==pendingFrame,
          "Early preparation advanced or invalidated the published transaction");
    if(lateEdit)check(engine->instrument(2)->setLiveParameter(2030,editValue),
                      "Cannot change the stopped third source after speculative preparation");
    for(unsigned i=0;i<12 && engine->playbackUpdatePending();++i)advance(blockFrames);
    check(firstTiming.primedFrame && actual.adopted[0]==*firstTiming.primedFrame &&
          actual.adopted[0]==actual.adopted[1] && engine->sourceReadyForRestartCapture(2),
          "The early preparation delayed first-cohort adoption or did not leave the third source eligible");
    draft=document;
    AudioEngine::SourceRestartTiming timing;
    check(engine->queueSourceRestart(document,draft,2,&timing,true,false,false,0,nullptr,{},true),
          "The third source could not publish");
    check(timing.quiescedFrame==companionReleased &&
          (lateEdit?!timing.preparedDuringPreviousHandoff:
             (timing.preparedDuringPreviousHandoff && timing.prepareStartFrame==pendingFrame)),
          "The third source needed an extra audio block or used a stale snapshot");
    while(engine->position()<end)advance(blockFrames);
    check(!actual.truncated && !continuous.truncated && actual.adopted[2]>actual.adopted[1],
          "The queued overlap did not capture the third source's handoff");
    float error=0,minimum=1;
    for(unsigned i=0;i<trackCount;++i){
        check(engine->instrument(i)->logicalVoices()==1 &&
              engine->instrument(i)->latencyFrames()==(i==1?128u:64u),"The queued overlap lost a held voice or latency");
        for(auto at=actual.adopted[i]+budget;at<end;++at)for(unsigned side=0;side<2;++side){
            const auto value=actual.pcm[at][2*i+side];
            error=std::max(error,std::abs(value-continuous.pcm[at][2*i+side]));
            minimum=std::min(minimum,std::abs(value));
        }
    }
    if(lateEdit){
        auto saved=makePlugin(path,rate,0,draft.channels[2].pluginState);
        for(auto *source:{saved.get(),engine->instrument(2)}){
            const auto parameters=source->parameterSnapshot();
            const auto edit=std::ranges::find_if(parameters,[](const auto &parameter){return parameter.id==2030;});
            check(edit!=parameters.end() && edit->value==editValue,"Speculative state discarded the newer VST3 parameter edit");
        }
    }
    std::cout<<"DIRECT_RESTART_PENDING_OVERLAP edit="<<lateEdit<<" released="<<companionReleased
             <<" prepare="<<timing.prepareStartFrame
             <<" firstAdopted="<<actual.adopted[0]<<" nextAdopted="<<actual.adopted[2]
             <<" reused="<<timing.preparedDuringPreviousHandoff<<" error="<<error<<std::endl;
    check(error<1e-6f && minimum>.001f,"Queued overlap changed post-handoff CC7 timing or PCM");
    engine->stopProcessing();
    reference->stopProcessing();
}

static void verifyDirectRestartLateEdit(const std::filesystem::path &path){
    const auto unchanged=verifyDirectRestartOverlap(path);
    const auto edited=verifyDirectRestartOverlap(path,true);
    // The fixture mixes the main, half-level, and inverted quarter-level outputs.
    constexpr float summedPorts=1.f+.5f-.25f;
    check(unchanged>.001f && std::abs((edited-unchanged)-summedPorts*Note::velocityPlaybackGain*.02f*.875f)<1e-6f,
          "VST3 late edit was saved but did not reach replacement audio");
}

static void verifyVst3PrepaidParameterQueues(){
    constexpr Steinberg::int32 initialCapacity=128,smallerCapacity=144,prepaidCapacity=176,expandedCapacity=192;
    cw::Parameters changes(initialCapacity);
    Steinberg::int32 index=-1;
    changes.maximumOffset=127;
    auto *first=changes.addParameterData(0,index);
    check(first && index==0 && first->addPoint(17,.75,index)==Steinberg::kResultOk,
          "Could not seed a live VST3 parameter before reserving backing");
    changes.values.front().authoredSerial=19;
    const auto checkFirst=[&]{
        auto *queue=changes.getParameterData(0);
        Steinberg::int32 offset=-1;
        Steinberg::Vst::ParamValue value=0;
        check(queue && queue->getParameterId()==0 && queue->getPointCount()==1 &&
              queue->getPoint(0,offset,value)==Steinberg::kResultOk && offset==17 && value==.75 &&
              changes.values.front().authoredSerial==19 && changes.values.front().maximumOffset==127,
              "Reserving VST3 queue backing lost an existing authored point");
    };
    const auto fill=[&](Steinberg::int32 limit){
        for(auto id=changes.getParameterCount();id<limit;++id)
            check(changes.addParameterData(Steinberg::Vst::ParamID(id),index) && index==id,
                  "VST3 queue rejected a parameter within its logical extent");
        check(!changes.addParameterData(Steinberg::Vst::ParamID(limit),index) &&
              changes.getParameterCount()==limit && !changes.getParameterData(limit),
              "VST3 queue admitted a parameter beyond its logical extent");
    };

    changes.reserveStorage(prepaidCapacity);
    check(changes.values.size()==initialCapacity && changes.getParameterCount()==1 && !changes.getParameterData(1),
          "Prepaid VST3 backing became visible before a logical resize");
    checkFirst();
    const auto *prepaidBacking=changes.values.data();
    changes.reserve(smallerCapacity);
    check(changes.values.size()==smallerCapacity && changes.values.data()==prepaidBacking &&
          changes.getParameterCount()==1,"Smaller VST3 metadata exposed or moved prepaid backing");
    fill(smallerCapacity);
    changes.reserve(prepaidCapacity);
    check(changes.values.size()==prepaidCapacity && changes.values.data()==prepaidBacking &&
          changes.getParameterCount()==smallerCapacity && !changes.getParameterData(smallerCapacity),
          "Expanding within prepaid backing exposed unused VST3 queues");
    fill(prepaidCapacity);
    changes.reserve(expandedCapacity);
    check(changes.values.size()==expandedCapacity && changes.getParameterCount()==prepaidCapacity &&
          !changes.getParameterData(prepaidCapacity),"Expansion beyond prepaid VST3 backing changed the queue extent");
    checkFirst();
    fill(expandedCapacity);
    std::cout<<"PASS prepaid VST3 parameter backing and logical queue extents\n";
}

enum class DirectRestartReserve {None, RequirePreinitialized, DefaultActivationFallback};
enum class DirectRestartShadow {None,Cover,RejectEdit};
static void verifyNaturalRestartPadding(const std::filesystem::path &path,int fullBudgetTrack,
                                        bool single=false,bool missPublication=false,
                                        DirectRestartReserve reserve=DirectRestartReserve::None,
                                        DirectRestartShadow shadowMode=DirectRestartShadow::None){
    constexpr unsigned budget=4096,block=256,trigger=8192,end=15360;
    constexpr unsigned shadowWait=4*block;
    const bool requireReserve=reserve==DirectRestartReserve::RequirePreinitialized;
    const bool shadow=shadowMode!=DirectRestartShadow::None;
    const bool rejectShadow=shadowMode==DirectRestartShadow::RejectEdit;
    const auto primary=single?unsigned(fullBudgetTrack):0u;
    const auto requested=single?1u<<primary:7u;
    auto document=demoDocument();
    document.bpm=120;
    document.masterGain=1;
    auto &pattern=document.patterns.front();
    pattern.notes.clear();
    document.channels.resize(4,document.channels.front());
    std::array<unsigned,2> oldLatency{};
    for(unsigned i=0;i<4;++i){
        const bool fullBudget=i==3 || int(i)==fullBudgetTrack;
        auto seed=makePlugin(path,48000,0,{});
        seed->setParameter(1002,i==0?.75:.25);
        seed->setParameter(1006,.6875);
        seed->setParameter(1007,i<2?.96875:0.);
        seed->setParameter(1008,.4375);
        if(fullBudget)seed->setParameter(1015,.9921875);
        auto &track=document.channels[i];
        if(i)track.id=newId();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pluginState=capturePluginState(*seed);
        track.pluginOutputRoutes={int(2+i),-1,-1};
        if(i>=2)continue;
        oldLatency[i]=fullBudget?budget:i==0?64u:128u;
        Note note{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,440},.8,track.id};
        note.midiChannel=shadow && i==1?2:11;
        pattern.notes.push_back(note);
    }
    for(const auto [at,value]:{std::pair{0,31},std::pair{8515,103},std::pair{8913,54},std::pair{9805,79}})
        for(unsigned track=0;track<2;++track)
            pattern.midiControls.push_back({newId(),Beat(at,24000),document.channels[track].id,11,7,unsigned(value+track),false});
    struct Capture final:MixerBusObserver {
        std::vector<std::array<float,4>> pcm=std::vector<std::array<float,4>>(end);
        std::array<std::uint64_t,2> adopted{};
        AudioEngine *engine=nullptr,*reference=nullptr;
        std::uint64_t missedTarget=0,publicationFrame=0;
        bool truncated=false;
        void beforePrimedSourceRestartPublication(std::uint64_t target) noexcept override {
            if(!engine || missedTarget)return;
            missedTarget=target;
            std::array<float,block*2> scratch{};
            engine->process(scratch.data(),block);
            reference->process(scratch.data(),block);
            publicationFrame=engine->capturePosition();
        }
        void capture(std::uint64_t first,unsigned frames,
                     std::span<const std::array<float,512>> buses) noexcept override {
            if(first+frames>pcm.size() || buses.size()<4){truncated=true;return;}
            for(unsigned at=0;at<frames;++at)
                for(unsigned track=0;track<2;++track)
                    for(unsigned side=0;side<2;++side)
                        pcm[first+at][2*track+side]=buses[2+track][2*at+side];
        }
        void sourceRestart(std::size_t track,SourceRestartStage stage,std::uint64_t frame) noexcept override {
            if(track<adopted.size() && stage==SourceRestartStage::Adopted)adopted[track]=frame;
        }
    } actual,continuous;
#ifdef _WIN32
    struct ReserveFixture {
        HANDLE factoryGate=nullptr;
        const wchar_t *defaultActivationFlag=nullptr;
        ~ReserveFixture(){
            if(defaultActivationFlag)SetEnvironmentVariableW(defaultActivationFlag,nullptr);
            if(!factoryGate)return;
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_FACTORY_PAUSE",nullptr);
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESERVE_SINGLE_ACTIVATION",nullptr);
            CloseHandle(factoryGate);
        }
    } reserveFixture;
    if(requireReserve){
        const auto gateName=L"Local\\CentweaveVst3Reserve-"+std::to_wstring(GetCurrentProcessId())+
            L"-"+std::to_wstring(GetTickCount64());
        reserveFixture.factoryGate=CreateEventW(nullptr,TRUE,FALSE,gateName.c_str());
        check(reserveFixture.factoryGate &&
              SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_FACTORY_PAUSE",gateName.c_str()),
              "Could not configure the direct reserve's factory check");
    }
    if(reserve==DirectRestartReserve::DefaultActivationFallback){
        constexpr auto flag=L"CENTWEAVE_TEST_VST3_REQUIRE_DEFAULT_ACTIVATION";
        check(SetEnvironmentVariableW(flag,L"1"),"Could not require a default-first VST3 activation");
        reserveFixture.defaultActivationFlag=flag;
    }
    struct ShadowRestartSignal {
        HANDLE signal=nullptr,ack=nullptr,mapping=nullptr;
        LONG *owner=nullptr;
        ~ShadowRestartSignal(){
            if(!signal)return;
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",nullptr);
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL_LATENCY",nullptr);
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",nullptr);
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_OLDEST",nullptr);
            if(owner)UnmapViewOfFile(owner);
            if(mapping)CloseHandle(mapping);
            if(ack)CloseHandle(ack);
            CloseHandle(signal);
        }
    } shadowSignal;
    if(shadow){
        const auto name=L"Local\\Centweave-raw-shadow-restart-"+std::to_wstring(GetCurrentProcessId());
        shadowSignal.signal=CreateEventW(nullptr,FALSE,FALSE,name.c_str());
        check(shadowSignal.signal,"Could not create the raw shadow's audio restart signal");
        shadowSignal.ack=CreateEventW(nullptr,FALSE,FALSE,(name+L"-ack").c_str());
        shadowSignal.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,
                                                4*sizeof(LONG),(name+L"-owner").c_str());
        check(shadowSignal.ack && shadowSignal.mapping,"Could not create the raw shadow's audio restart acknowledgement");
        shadowSignal.owner=static_cast<LONG *>(MapViewOfFile(shadowSignal.mapping,FILE_MAP_WRITE,0,0,4*sizeof(LONG)));
        check(shadowSignal.owner,"Could not map the raw shadow's audio restart owner");
        shadowSignal.owner[0]=-1;
        // Select the first live receiver even if a warmed shadow or the
        // reference graph happens to process the same MIDI channel.
        check(SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",name.c_str()) &&
              SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL_LATENCY",L"1") &&
              SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",L"11") &&
              SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_OLDEST",L"1"),
              "Could not bind the raw shadow's audio-only restart trigger");
    }
#endif
    auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
    if(reserve!=DirectRestartReserve::None)engine->setDirectVst3RestartReserve(true);
    if(shadow)engine->setDirectVst3ShadowCover(true);
    for(auto *graph:{engine.get(),reference.get()}){
        graph->setLoop(false);
        graph->prepare(document,path.parent_path(),48000,false,{},512,false);
        check(graph->latencyFrames()==budget,"Natural restart fixture did not establish PDC");
    }
    if(missPublication){
        actual.engine=engine.get();
        actual.reference=reference.get();
    }
    engine->attachMixerBusObserver(&actual);
    reference->attachMixerBusObserver(&continuous);
    const auto generation=engine->playbackGeneration();
    auto advance=[&]{
        std::array<float,block*2> scratch{};
        engine->process(scratch.data(),block);
        reference->process(scratch.data(),block);
        engine->mainThreadTick();
        check(!engine->takePluginProcessingError() && !engine->takePlanRejection() &&
              !reference->takePluginProcessingError() && engine->position()==reference->position() &&
              engine->playbackGeneration()==generation && engine->latencyFrames()==budget,
              "Natural restart interrupted the graph or changed compensation");
    };
    while(engine->position()<trigger)advance();
#ifdef _WIN32
    if(requireReserve)
        check(engine->position()==trigger && SetEvent(reserveFixture.factoryGate) &&
              SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESERVE_SINGLE_ACTIVATION",L"1"),
              "Could not arm the factory and activation checks after live playback began");
#endif
    const std::array<IInstrument *,2> outgoing{engine->instrument(0),engine->instrument(1)};
    if(rejectShadow){
        // A repeated value is still an accepted authored write, but the
        // fixture's ramp and the uninterrupted oracle remain unchanged.
        auto &source=*outgoing[primary];
        const auto before=directVst3ShadowState(source);
        check(before && source.applyProjectParameter(1008,.4375)==.4375,
              "Could not queue the shadow-invalidating authored write");
        const auto after=directVst3ShadowState(source);
        check(after && after->editRevision!=before->editRevision,
              "The repeated authored value did not advance the VST3 edit revision");
    }
    for(unsigned track=0;track<2;++track){
        if(!(requested&(1u<<track)))continue;
        auto &source=*outgoing[track];
        check(!engine->hasPreparedProgramSource(track) && source.latencyFrames()==oldLatency[track] &&
              source.logicalVoices()==1 && (shadow || source.setLiveParameter(1006,.875)),
              "Could not trigger a hard restart on an ordinary padded source");
    }
#ifdef _WIN32
    if(shadow)check(SetEvent(shadowSignal.signal),"Could not request the audio-only VST3 latency restart");
#endif
    // The existing native cohort path requires two waiting companions.
    if(!single)check(engine->instrument(2)->setLiveParameter(1006,.875),"Could not suspend the second companion");
    advance();
    check(engine->takePluginRestartRequests().sources==requested,"Unexpected source restart requests in the trigger block");
#ifdef _WIN32
    if(shadow)check(WaitForSingleObject(shadowSignal.ack,0)==WAIT_OBJECT_0,
                   "Live VST3 audio did not acknowledge its activation-only restart");
#endif
    std::array<std::uint64_t,2> oldAudioEnds{};
    for(unsigned track=0;track<2;++track){
        if(!(requested&(1u<<track)))continue;
        const auto cut=directVst3RestartTransportCut(*outgoing[track]);
        check(cut && *cut==trigger+block,"Hard restart did not stop at the triggering block");
        oldAudioEnds[track]=*cut+budget-oldLatency[track];
    }
    if(single){
        check(engine->requestSourceQuiescence(primary) && engine->sourceReadyForRestartCapture(primary),
              "Single source did not hand over after the trigger block");
        if(shadow){
            const auto delayed=engine->position()+shadowWait;
            while(engine->position()<delayed)advance();
            check(engine->sourceReadyForRestartCapture(primary),"The raw shadow fixture could not capture the suspended source");
            const auto supplied=engine->directVst3ShadowFrames();
            check(rejectShadow?supplied==0:supplied>=shadowWait,
                  "The raw shadow made the wrong decision while restart capture was withheld");
        }
    }else{
        advance();
        check(engine->sourceReadyForRestartCapture(primary) &&
              engine->prepareNativeRestartGroup(document,primary,2,true) &&
              !engine->prepareNativeRestartGroup(document,primary,2,true),
              "Natural padding fixture could not stage the initial restart cohort");
    }
    auto draft=document;
    AudioEngine::SourceRestartTiming timing;
    std::uint32_t published=0;
    const auto queuePosition=engine->position();
    check(engine->queueSourceRestart(document,draft,primary,&timing,true,false,false,
                                     single?0u:2u,&published,{},true),
          "Could not queue a natural-padding restart");
    if(reserve!=DirectRestartReserve::None){
        std::cout<<"DIRECT_VST3_RESERVE track="<<primary<<" used="<<timing.preloadedDirectVst3
                 <<" constructionAttempts="<<timing.directVst3.constructionAttempts
                 <<" compatibilityFallbacks="<<timing.directVst3.compatibilityFallbacks
                 <<" queue="<<timing.queueFrame<<" primed="<<timing.primedFrame.value_or(0)<<std::endl;
        check(queuePosition==trigger+block && timing.queueFrame==queuePosition &&
              timing.primedFrame==queuePosition && engine->position()==queuePosition,
              "Direct reserve fixture did not prepare the first unrendered frame");
        if(requireReserve)
            check(timing.preloadedDirectVst3 && timing.directVst3.constructionAttempts==0,
                  "Direct reserve fixture created a fresh replacement");
        else
            check(!timing.preloadedDirectVst3 && timing.directVst3.compatibilityFallbacks>0,
                  "Direct reserve restore did not fall back to default-first activation");
    }
    document=std::move(draft);
    std::cout<<"NATURAL_PDC_QUEUE full="<<fullBudgetTrack<<" primary="<<primary
             <<" mask="<<published<<" primed="<<timing.primedFrame.value_or(0)<<" single="<<single<<std::endl;
    check(published==(single?requested:3u),"Natural PDC fixture published unexpected sources");
    if(single)check(timing.primedFrame.has_value(),"Single full-budget restart was published cold");
    if(missPublication){
        std::cout<<"NATURAL_PDC_MISSED_PUBLICATION track="<<primary<<" missed="<<actual.missedTarget
                 <<" attempted="<<actual.publicationFrame<<" retry="<<*timing.primedFrame<<std::endl;
        check(actual.missedTarget==trigger+block && actual.publicationFrame==actual.missedTarget+block &&
              actual.publicationFrame==reference->capturePosition(),
              "The fixture did not miss the first publication by one synchronized block");
    }
    while(engine->position()<end)advance();
    check(!actual.truncated && !continuous.truncated,"Natural restart capture lost a block");
    bool continuity=true;
    for(unsigned track=0;track<2;++track){
        const bool restarted=(published&(1u<<track))!=0;
        const auto expectedLatency=restarted?(oldLatency[track]==64?128u:64u):oldLatency[track];
        check(bool(actual.adopted[track])==restarted && (engine->instrument(track)!=outgoing[track])==restarted &&
              engine->instrument(track)->latencyFrames()==expectedLatency &&
              engine->instrument(track)->logicalVoices()==1 &&
              !engine->instrument(track)->processingSuspendedForRestart(),
              "Natural PDC handoff changed a receiver or its held voice unexpectedly");
        unsigned silent=0, firstSilent=end, lastSilent=0, firstMismatch=end, firstOutgoingMismatch=end;
        float error=0;
        for(unsigned at=shadow?0u:trigger;at<end;++at){
            const bool outgoing=restarted && at<actual.adopted[track];
            // A full-budget track may run out of old PCM while publication is delayed.
            const bool expectedGap=(!single || missPublication) && int(track)==fullBudgetTrack && outgoing && at>=oldAudioEnds[track];
            const bool rejectedShadowGap=rejectShadow && track==primary && outgoing && at>=oldAudioEnds[track];
            for(unsigned side=0;side<2;++side){
                const auto expected=continuous.pcm[at][2*track+side];
                const auto value=actual.pcm[at][2*track+side];
                if(at>=trigger)check(expected>.01f,"Continuous oracle must be audible over the entire handoff");
                if(at>=trigger && side==0 && std::abs(value)<1e-6f){
                    ++silent;
                    firstSilent=std::min(firstSilent,at);
                    lastSilent=at;
                }
                if(rejectedShadowGap){
                    constexpr unsigned taperFrames=64;
                    const auto elapsed=at-oldAudioEnds[track];
                    const auto gain=elapsed<taperFrames?float(taperFrames-1-elapsed)/taperFrames:0.f;
                    const auto fallback=continuous.pcm[oldAudioEnds[track]-1][2*track+side]*gain;
                    check(std::abs(value-fallback)<1e-6f,
                          "Invalidated shadow did not preserve the ordinary taper and silence");
                    continue;
                }
                if(expectedGap)continue;
                const auto difference=std::abs(value-expected);
                error=std::max(error,difference);
                if(difference>=1e-6f){
                    firstMismatch=std::min(firstMismatch,at);
                    if(outgoing)firstOutgoingMismatch=std::min(firstOutgoingMismatch,at);
                }
            }
        }
        std::cout<<"NATURAL_PDC_PCM full="<<fullBudgetTrack<<" track="<<track
                 <<" oldEnds="<<oldAudioEnds[track]<<" adopted="<<actual.adopted[track]
                 <<" gap="<<silent<<" firstSilent="<<firstSilent<<" lastSilent="<<lastSilent
                 <<" firstMismatch="<<firstMismatch<<" maxError="<<error
                 <<" firstOutgoingMismatch="<<firstOutgoingMismatch
                 <<" suspended="<<engine->instrument(track)->processingSuspendedForRestart()<<std::endl;
        if(int(track)==fullBudgetTrack){
            if(rejectShadow)continuity&=silent>=shadowWait-63 && firstSilent==oldAudioEnds[track]+63 &&
                lastSilent+1==actual.adopted[track] && actual.adopted[track]==*timing.primedFrame;
            else if(shadow)continuity&=!silent && actual.adopted[track]>=trigger+block+shadowWait &&
                actual.adopted[track]==*timing.primedFrame;
            else if(missPublication)continuity&=silent>0 && lastSilent+1==actual.adopted[track] &&
                actual.adopted[track]==actual.publicationFrame && actual.adopted[track]==*timing.primedFrame;
            else if(single)continuity&=!silent && actual.adopted[track]==trigger+block &&
                actual.adopted[track]==*timing.primedFrame;
            else continuity&=silent>0 && silent<=449 && lastSilent<actual.adopted[track];
        }else if(restarted)
            continuity&=!silent && actual.adopted[track]+64<=oldAudioEnds[track];
        else continuity&=!silent;
        continuity&=error<1e-6f;
    }
    check(continuity,"A source with valid PDC audio lost its aligned handoff or drifted after adoption");
    if(shadow){
        const auto supplied=engine->directVst3ShadowFrames();
        if(rejectShadow)check(!supplied,"Invalidated shadow supplied audio after the forced wait");
        std::cout<<"DIRECT_VST3_SHADOW rejectEdit="<<rejectShadow<<" supplied="<<supplied
                 <<" frames="<<end<<" adopted="<<actual.adopted[primary]<<" PDC="<<budget<<std::endl;
    }
#ifdef _WIN32
    if(requireReserve)
        check(WaitForSingleObject(reserveFixture.factoryGate,0)==WAIT_OBJECT_0,
              "Factory rejection was disarmed before the PCM comparison completed");
#endif
    engine->stopProcessing();
    reference->stopProcessing();
}

static void verifyActivationOnlyInsertLatency(const std::filesystem::path &path,
                                              const std::filesystem::path &worker){
#ifdef _WIN32
    const auto name=L"Local\\CentweaveVst3FactoryPause-"+std::to_wstring(GetCurrentProcessId())+
        L"-"+std::to_wstring(GetTickCount64());
    struct FactoryPause {
        HANDLE handle;
        ~FactoryPause(){
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_FACTORY_PAUSE",nullptr);
            if(handle)CloseHandle(handle);
        }
    } factoryPaused{CreateEventW(nullptr,TRUE,FALSE,name.c_str())};
    check(factoryPaused.handle && SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_FACTORY_PAUSE",name.c_str()),
          "Cannot create the VST3 fixture factory pause");
#endif
    std::array<float,512> pcm{};
    for(const bool isolated:{false,true})for(const bool stablePorts:{true,false}){
        Document project;
        project.patterns.front().notes.clear();
        project.channels.front().asset.clear();
        project.channels.front().kind="sampler";
        PluginSlot slot;
        slot.id=newId();
        slot.asset=pathToUtf8(path);
        auto seed=makePlugin(path,48000,0,{});
        seed->setParameter(1002,.75);
        seed->setParameter(1006,.6875); // Keep the fixture ports stable across latency changes.
        slot.state=capturePluginState(*seed);
        if(!stablePorts)slot.inputRoutes.push_back({1,1,false});
        project.mixer.front().effects.push_back(slot);
        const auto workerPath=isolated?worker:std::filesystem::path{};
        auto graph=std::make_unique<AudioEngine>();
        graph->prepare(project,path.parent_path(),48000,false,workerPath,1024);
        auto *original=graph->effect(0,0);
        const auto initialBudget=graph->latencyFrames();
        const auto initialLatency=original->latencyFrames();
        const auto generation=graph->playbackGeneration();
        const auto advance=[&]{
            const auto previous=graph->position();
            graph->process(pcm.data(),256);
            graph->mainThreadTick();
            check(graph->position()==previous+256 && graph->playbackGeneration()==generation &&
                  !graph->takePluginProcessingError(),"Deferred-latency Insert interrupted transport");
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
        };
        for(unsigned i=0;i<8;++i)advance();
        for(unsigned newLatency:{initialLatency+64,initialLatency}){
            const auto previousLatency=original->latencyFrames();
            check(original->setAutomationParameter(1006,stablePorts?.8125:.84375),"Deferred latency command was rejected");
            for(unsigned i=0;i<24 && !original->processingSuspendedForRestart();++i)advance();
            check(graph->takePluginRestartRequests().effects[0]==1 &&
                  graph->requestEffectQuiescence(0,0),"Deferred latency did not quiesce the Insert");
            for(unsigned i=0;i<24 && !graph->effectRestartAudioDrained(0,0);++i)advance();
            check(graph->effectReadyForRestartCapture(0,0) && graph->effectRestartAudioDrained(0,0),
                  "Deferred-latency Insert did not drain its old wet audio");
            const double edit=newLatency>initialLatency?.75:.375;
            check(original->setLiveParameter(2030,edit),"Quiesced Insert did not accept the GUI edit");
            slot.state=captureRestartingPluginState(*original,true);
            check(original->announcedRestartLatency()==previousLatency &&
                  makePlugin(path,48000,0,slot.state)->latencyFrames()==previousLatency-(isolated?1024:0),
                  "Deferred latency unexpectedly appeared before reactivation");
            const auto oldBudget=graph->latencyFrames();
            auto mirror=project.mixer.front().effects.front();
            const auto queued=[&]{
#ifdef _WIN32
                struct ResetPause { HANDLE handle; ~ResetPause(){if(handle)ResetEvent(handle);} } reset{
                    stablePorts?factoryPaused.handle:nullptr};
                if(stablePorts)check(SetEvent(factoryPaused.handle),"Cannot pause the VST3 fixture factory");
#endif
                return graph->queueEffectReplacement(0,0,slot,&mirror,true,true);
            }();
            check(queued,"Host refused to adopt the activation-only latency and layout");
            if(!stablePorts)
                check(slot.inputRoutes==std::vector<PluginInputRoute>{{newLatency>initialLatency?2u:1u,1,false}},
                      "Post-activation port change lost the sidechain route");
            check(graph->latencyFrames()==oldBudget,"Graph used new compensation before adoption");
            auto reopened=makePlugin(path,48000,0,mirror.state);
            check(slot==mirror && reopened->latencyFrames()==newLatency-(isolated?1024:0),
                  "Reopening the published Insert state lost the activated latency");
            reopened->render(pcm.data(),256);
            const auto wet=(newLatency>initialLatency?.025:.075)+.02*edit;
            const bool reopenedError=reopened->takeProcessingError(),reopenedRestart=reopened->takeRestartRequest();
            const bool reopenedBus=reopened->copyOutputBus(0,pcm.data(),256);
            const bool reopenedReady=!reopenedError && !reopenedRestart && reopenedBus;
            if(!reopenedReady || std::abs(pcm.back()-wet)>=2e-6)
                std::cerr<<"Retained reopen isolated="<<isolated<<" latency="<<newLatency<<" error="<<reopenedError
                         <<" restart="<<reopenedRestart<<" bus="<<reopenedBus<<" wet="<<pcm.back()<<" expected="<<wet<<'\n';
            check(reopenedReady && std::abs(pcm.back()-wet)<2e-6,
                  "Reopening the retained Insert lost the pending edit on DSP");
            reopened->stopProcessing();
            for(unsigned i=0;i<12;++i)advance();
            const auto pending=graph->takePluginRestartRequests();
            const auto sameReceiver=graph->effect(0,0)==original;
            const auto reachedLatency=graph->effect(0,0)->latencyFrames();
            if(sameReceiver!=stablePorts || reachedLatency!=newLatency || graph->latencyFrames()!=initialBudget+64 ||
               graph->effectReplacementPending() || pending){
                std::cerr<<"Deferred latency isolated="<<isolated<<" retained="<<sameReceiver
                         <<" actual="<<reachedLatency<<" expected="<<newLatency
                         <<" budget="<<graph->latencyFrames()<<" expectedBudget="<<initialBudget+64
                         <<" replacementPending="<<graph->effectReplacementPending()
                         <<" insertRestart="<<pending.effects[0]<<std::endl;
                throw std::runtime_error("Deferred-latency reactivation lost the instance or compensation");
            }
            check(std::any_of(pcm.begin(),pcm.end(),[](float value){return std::abs(value)>1e-5f;}),
                  "Reactivated Insert did not resume wet output");
            original=graph->effect(0,0);
            check(original->copyOutputBus(0,pcm.data(),256) && std::abs(pcm.back()-wet)<2e-6,
                  "Reactivated Insert resumed with stale DSP parameters");
            std::cout<<"PASS VST3 activation-only latency and pending edit isolated="<<isolated
                     <<" retained="<<sameReceiver
                     <<" latency="<<newLatency<<" wet="<<pcm.back()<<'\n';
        }
        graph->stopProcessing();
        std::cout<<"PASS VST3 Insert reveals delayed latency after activation, isolated="<<isolated
                 <<" stablePorts="<<stablePorts<<'\n';
    }
}
static void verifyRestartPreservesTempo(const std::filesystem::path &plugin,const std::filesystem::path &worker,
                                       bool usePreparedScore){
    const auto sample=std::filesystem::temp_directory_path()/("centweave-restart-tempo-"+newId()+".wav");
    struct RemoveWave {
        const std::filesystem::path &file;
        ~RemoveWave(){std::error_code error;std::filesystem::remove(file,error);}
    } cleanup{sample};
    SF_INFO info{};
    info.channels=1;info.samplerate=48000;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
    auto *wave=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);
#else
    auto *wave=sf_open(sample.c_str(),SFM_WRITE,&info);
#endif
    check(wave,"Cannot create restart tempo fixture");
    std::vector<float> tone(48000);
    for(std::size_t i=0;i<tone.size();++i)tone[i]=.2f*float(std::sin(double(i)*.056451327));
    const auto written=sf_writef_float(wave,tone.data(),tone.size());
    const auto closed=sf_close(wave);
    check(written==sf_count_t(tone.size()) && !closed,"Cannot write restart tempo fixture");

    auto project=demoDocument();
    project.bpm=120;
    auto &track=project.channels.front();
    track.kind="vst3";track.asset=pathToUtf8(plugin);track.pluginOutputRoutes={0,-1,-1};
    auto seed=makePlugin(plugin,48000,0,{});
    seed->setParameter(1002,.75);seed->setParameter(1006,.6875);
    track.pluginState=capturePluginState(*seed);
    const auto pluginTrack=track.id;
    Channel tempo;
    tempo.id=newId();tempo.kind="sampler";tempo.asset=pathToUtf8(sample);tempo.mixer=1;
    tempo.sampler.tempoSync=true;tempo.sampler.sourceBpm=240;tempo.sampler.rootHz=431.25;
    tempo.sampler.tempoVoices=1;tempo.sampler.loop=true;tempo.sampler.release=0;
    project.channels.push_back(tempo);
    auto &notes=project.patterns.front().notes;
    constexpr unsigned later=8192,unrelatedNotes=20000,block=256;
    notes={{newId(),Beat{},Beat(4),{PitchBinding::AbsoluteHz,440},.7,pluginTrack},
           {newId(),Beat{},Beat(64,24000),{PitchBinding::AbsoluteHz,440.125},.7,tempo.id},
           {newId(),Beat(later,24000),Beat(2048,24000),{PitchBinding::AbsoluteHz,466.5},.7,tempo.id}};
    for(unsigned i=0;i<unrelatedNotes;++i)
        notes.push_back({"far-tempo-"+std::to_string(i),Beat(8192+i,256),Beat(1,256),
                         {PitchBinding::AbsoluteHz,445.5},.7,tempo.id});
    project.clips.front().channelId.clear();
    project.clips.front().length=Beat(128);
    const auto plan=compilePlayback(project,48000);
    const auto onset=std::find_if(plan.events.begin(),plan.events.end(),[](const auto &e){return e.channel==1 && e.on && e.frame==later;});
    check(onset!=plan.events.end(),"Future tempo event missing");
    const TempoOnset key{onset->id,onset->playback.scope,onset->playback.originFrame,later,
                         onset->historyAt(later,48000).sampleOffsetSeconds,onset->hz};
    for(bool isolated:{false,true}){
        auto engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        engine->prepare(project,plugin.parent_path(),48000,false,isolated?worker:std::filesystem::path{},1024);
        auto *sampler=dynamic_cast<SamplerInstrument *>(engine->instrument(1));
        check(sampler && !sampler->readyTempoOnset(key),"Tempo fixture must prepare its future note on the refill worker");
        std::array<float,512> pcm{};
        const auto advance=[&]{
            engine->process(pcm.data(),block);
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
            engine->mainThreadTick();
            check(!engine->takePluginProcessingError(),"Restart tempo fixture reported processing failure");
        };
        for(unsigned i=0;i<12;++i)advance();
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!sampler->readyTempoOnset(key)){
            check(std::chrono::steady_clock::now()<until,"Future tempo preparation timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto *source=engine->instrument(0);
        check(source->setAutomationParameter(1006,.8125),"Cannot announce the source latency change");
        for(unsigned i=0;i<16 && !source->processingSuspendedForRestart();++i)advance();
        check(engine->takePluginRestartRequests().sources==1 && engine->requestSourceQuiescence(0),
              "Dynamic-latency source did not request quiescence");
        for(unsigned i=0;i<16 && !engine->sourceReadyForRestartCapture(0);++i)advance();
        check(engine->sourceReadyForRestartCapture(0) && engine->position()<later,"Restart missed the pre-onset window");
        auto next=project;
        AudioEngine::SourceRestartTiming timing;
        check(engine->queueSourceRestart(project,next,0,&timing,true,false,false,0,nullptr,{},usePreparedScore),
              "Cannot queue the mixed-project source restart");
        for(unsigned i=0;i<8 && engine->playbackUpdatePending();++i)advance();
        check(!engine->playbackUpdatePending() && engine->position()<later &&
              engine->instrument(0)->latencyFrames()==128+(isolated?1024u:0u) &&
              engine->instrument(0)->logicalVoices()==1,"VST3 restart lost its held note or updated latency");
        const auto after= sampler->tempoOnsetPoolStats();
        std::cout<<"RESTART_TEMPO isolated="<<isolated<<" reuseScore="<<usePreparedScore<<" unrelated="<<unrelatedNotes
                 <<" prepareMs="<<timing.prepareMs<<" retired="<<after.retired
                 <<" ready="<<sampler->readyTempoOnset(key)<<std::endl;
        check(after.retired==0 && sampler->readyTempoOnset(key),"Unchanged tempo note lost its prepared state");
        while(engine->position()<=later+block)advance();
        check(sampler->tempoOnsetPoolStats().taken==1 && sampler->preparedTempoStarts()==2 &&
              !sampler->tempoPreparationMisses(),"Future tempo note did not take its original prepared state");
    }
}
static void verifyPreloadedWorkers(const std::filesystem::path &plugin,const std::filesystem::path &worker){
    auto seed=makePlugin(plugin,48000,0,{});
    seed->setParameter(1002,.75);
    const auto state=capturePluginState(*seed);
    PluginWorkerAudioClient::Standby first(worker,true),second(worker,true);
    check(first.beginVst3Load(plugin,48000,0,state) && second.beginVst3Load(plugin,48000,0,state),
          "Could not submit both VST3 loads before polling either reply");
    check(!first.beginVst3Load(plugin,48000,0,state),"Standby accepted duplicate VST3 loads");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(4);
    using Result=PluginWorkerAudioClient::Result;
    for(;;){
        const auto a=first.pollVst3Load(),b=second.pollVst3Load();
        if(a==Result::Ready && b==Result::Ready)break;
        check(a!=Result::Failed && b!=Result::Failed && std::chrono::steady_clock::now()<deadline,
              "Parallel VST3 startup failed");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    bool rejected=false;
    try{PluginWorkerAudioClient mismatched(worker,plugin,48000,0,5000,state+" ",&first);}
    catch(const std::exception &){rejected=true;}
    check(rejected && first.available(),"A mismatched state consumed a prepared standby");
    PluginRenderStandby firstRender,secondRender;
    auto a=makeRemotePlugin(worker,plugin,48000,0,state,1024,&first,&firstRender);
    auto b=makeRemotePlugin(worker,plugin,48000,0,state,1024,&second,&secondRender);
    for(auto *receiver:{a.get(),b.get()}){
        const auto parameters=receiver->parameterSnapshot();
        const auto gain=std::find_if(parameters.begin(),parameters.end(),[](auto &p){return p.id==1002;});
        check(receiver->latencyFrames()==seed->latencyFrames()+1024 && gain!=parameters.end() && gain->value==.75,
              "Adopted worker lost its startup state or latency");
    }
    check(!first.available() && !second.available() &&
          isolatedStartupTiming(*a).launchMs==0 && isolatedStartupTiming(*b).launchMs==0 &&
          a->setLiveParameter(1002,.5) && b->setLiveParameter(1002,.25),
          "Prepared workers did not retain exclusive control ownership");
    const auto firstState=captureRestartingPluginState(*a,true);
    const auto secondState=captureRestartingPluginState(*b,true);
    std::array<RestartStateCapture,3> snapshots{{{a.get()},{b.get()},{a.get()}}};
    captureRestartingPluginStates(snapshots);
    check(firstState!=secondState && snapshots[0].state==firstState && snapshots[1].state==secondState && !snapshots[2].state,
          "Parallel capture diverged from the serial snapshots or reused a pending worker");
    check(a->setLiveParameter(1002,.375) && b->setLiveParameter(1002,.625),
          "Parallel snapshot did not return control ownership");
    std::cout<<"PASS two VST3 workers preloaded before either reply; mismatched state rejected; owner controls work\n";
}
static void verifyOpeningAudioPrefix(const std::filesystem::path &plugin){
    using Job=PluginProgramPositionJob;
    constexpr unsigned rate=48000,first=512,restartAt=4000,block=256;
    auto seed=makePlugin(plugin,rate,0,{});
    seed->setParameter(1002,.75);
    const auto inputs=seed->inputBusInfo();
    const auto outputs=seed->outputBusInfo();
    Document project;
    project.bpm=120;
    auto &track=project.channels.front();
    track.kind="vst3";track.asset=pathToUtf8(plugin);track.pluginState=capturePluginState(*seed);
    project.clips.front().length=Beat(2);
    auto &pattern=project.patterns.front();
    pattern.notes={{newId(),Beat{},Beat(1),{PitchBinding::AbsoluteHz,440},.75,track.id},
                   {newId(),Beat{},Beat(1),{PitchBinding::AbsoluteHz,450},.5,track.id}};
    pattern.notes[0].midiChannel=11;
    pattern.notes[1].midiChannel=6;
    pattern.midiControls={{newId(),Beat{},track.id,11,7,127,false},
                          {newId(),Beat(1409,24000),track.id,11,7,64,false},
                          {newId(),Beat(restartAt,24000),track.id,6,96,119,false}};
    auto plan=std::make_shared<const RenderPlan>(compilePlayback(project,rate));
    std::vector<std::uint64_t> keys;
    for(const auto &receiver:plan->pluginProgramReceivers)if(receiver.channel==0)keys.push_back(receiver.key);
    check(keys.size()==2,"Opening fixture must have two program receivers");
    Job::OpeningAudio cached(first,8192,unsigned(outputs.size()),std::move(keys));
    check(!cached.covers(first,1),"Unrendered opening audio was readable");
    Job job(plan,0,track,plugin.parent_path(),rate,cached.endFrame(),1,{},512,{},false,false,
            nullptr,{},std::nullopt,nullptr,false,false,{},std::nullopt,0,nullptr,UINT64_MAX,
            std::nullopt,false,Job::OpeningCapture{cached,inputs,outputs});
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(job.status().phase==Job::Phase::Replaying && std::chrono::steady_clock::now()<deadline){
        job.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto status=job.status();
    check(status.phase==Job::Phase::Failed && status.error.find("opening playback reserve requested")!=std::string::npos,
          "Later authored CC did not stop speculative opening replay");
    const auto through=unsigned(cached.readyThrough.load(std::memory_order_acquire));
    check(through==first+(restartAt-first)/block*block && cached.covers(first,through-first) &&
          !cached.covers(first,through-first+1) && !cached.covers(through,1) && !cached.covers(first-1,1),
          "Opening replay did not publish exactly the prefix before the failed block");
    auto reference=preparePluginProgramPosition(plan,0,track,plugin.parent_path(),rate,0);
    std::array<float,block*2> pcm{},port{};
    double peak=0;
    for(unsigned at=0;at<through;at+=block){
        check(reference->render(pcm.data(),block),"Opening reference could not render its valid prefix");
        if(at<first)continue;
        check(std::equal(pcm.begin(),pcm.end(),cached.at(0,at)),"Published opening aggregate differs from the reference");
        for(unsigned bus=0;bus<outputs.size();++bus){
            check(reference->copyOutputBus(bus,port.data(),block) &&
                  std::equal(port.begin(),port.end(),cached.at(1+bus,at)),
                  "Published opening bus differs from the reference");
            for(unsigned i=0;i<port.size();++i){
                float sum=0;
                for(unsigned receiver=0;receiver<cached.receiverKeys.size();++receiver)
                    sum+=cached.receiverAt(receiver,bus,at)[i];
                check(std::abs(sum-port[i])<=1e-6f,"Published opening receiver audio does not sum to its bus");
                peak=std::max(peak,std::abs(double(sum)));
            }
        }
    }
    check(peak>.01,"The retained opening audio was silent");
    reference->stopProcessing();
    std::cout<<"PASS opening VST3 PCM prefix: authored CC checkpoint, "<<through-first
             <<" exact frames, "<<outputs.size()<<" outputs and two receivers; failed block stayed private\n";
#ifdef _WIN32
    auto expected=std::make_unique<AudioEngine>();
    expected->setLoop(false);
    expected->prepare(project,plugin.parent_path(),rate);
    expected->seek(first);

    struct LiveRestart {
        HANDLE signal=nullptr,ack=nullptr,mapping=nullptr;
        volatile LONG *owner=nullptr;
        ~LiveRestart(){
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",nullptr);
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",nullptr);
            if(owner)UnmapViewOfFile(const_cast<LONG *>(owner));
            if(mapping)CloseHandle(mapping);
            if(ack)CloseHandle(ack);
            if(signal)CloseHandle(signal);
        }
    } restart;
    const auto name=L"Local\\CentweaveOpeningPrefix-"+std::to_wstring(GetCurrentProcessId());
    restart.signal=CreateEventW(nullptr,FALSE,FALSE,name.c_str());
    restart.ack=CreateEventW(nullptr,FALSE,FALSE,(name+L"-ack").c_str());
    restart.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(LONG),(name+L"-owner").c_str());
    check(restart.signal && restart.ack && restart.mapping,"Could not create the opening playback restart signal");
    restart.owner=static_cast<volatile LONG *>(MapViewOfFile(restart.mapping,FILE_MAP_WRITE,0,0,sizeof(LONG)));
    check(restart.owner &&
          SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",name.c_str()) &&
          SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",L"11"),
          "Could not configure the opening playback restart signal");
    // Private replay threads must never take the live restart request.
    InterlockedExchange(restart.owner,static_cast<LONG>(GetCurrentThreadId()));
    auto live=std::make_unique<AudioEngine>();
    live->setLoop(false);
    live->prepare(project,plugin.parent_path(),rate);
    live->seek(first);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    constexpr unsigned signalAt=first+4*block,stopAt=signalAt+6*block;
    static_assert(stopAt<restartAt);
    std::array<float,block*2> livePcm{},expectedPcm{};
    double peakWhileWaiting=0;
    for(unsigned at=first;at<stopAt;at+=block){
        if(at==signalAt)check(SetEvent(restart.signal),"Could not trigger the live opening restart");
        // No control tick can build or publish a standby during this window.
        expected->process(expectedPcm.data(),block);
        live->process(livePcm.data(),block);
        if(at>=signalAt)for(float sample:expectedPcm)peakWhileWaiting=std::max(peakWhileWaiting,std::abs(double(sample)));
        for(unsigned sample=0;sample<livePcm.size();++sample)
            if(std::abs(livePcm[sample]-expectedPcm[sample])>1e-6f)
                throw std::runtime_error("Opening playback PCM differs at frame "+std::to_string(at+sample/2));
    }
    // Put the last published reserve frame inside one live block, with no
    // authored event at the cache boundary to split the callback for us.
    constexpr unsigned cachePrefix=96;
    check(through>stopAt+cachePrefix && through+block-cachePrefix<=restartAt,
          "Opening boundary probe needs a complete block before the later restart");
    const auto straddle=through-cachePrefix;
    const auto comparePrefix=[&](unsigned at,unsigned render,unsigned compare){
        expected->process(expectedPcm.data(),render);
        live->process(livePcm.data(),render);
        for(unsigned sample=0;sample<2*compare;++sample)
            if(std::abs(livePcm[sample]-expectedPcm[sample])>1e-6f)
                throw std::runtime_error("Partial opening playback PCM differs at frame "+std::to_string(at+sample/2));
    };
    for(auto at=stopAt;at<straddle;){
        const auto count=std::min(block,straddle-at);
        comparePrefix(at,count,count);
        at+=count;
    }
    comparePrefix(straddle,block,cachePrefix);
    check(WaitForSingleObject(restart.ack,0)==WAIT_OBJECT_0 && peakWhileWaiting>.01 &&
          !live->takePluginProcessingError(),"Opening playback did not sustain through the live restart");
    std::cout<<"PASS partial opening playback reserve: "<<cachePrefix<<" exact frames at "<<straddle
             <<"; cache ends "<<through<<" inside the "<<block<<"-frame render\n";
    live->stopProcessing();expected->stopProcessing();
    std::cout<<"PASS opening VST3 PCM coverage without control service: "<<stopAt-signalAt
             <<" frames with two receivers and a later reserve failure\n";
#endif
}
static void verifyRestartHistoryGrowth(const std::filesystem::path &path,const std::filesystem::path &worker){
    constexpr unsigned rate=48000,block=256,newLatency=4096;
    auto seed=makePlugin(path,rate,0,{});
    seed->setParameter(1002,.75);
    seed->setParameter(1007,.96875);
    auto document=demoDocument();
    document.masterGain=1;
    auto &source=document.channels.front();
    source.kind="vst3";
    source.asset=pathToUtf8(path);
    source.pluginState=capturePluginState(*seed);
    source.pluginOutputRoutes={0,-1,-1};
    source.pan=-1;
    auto unchanged=source;
    unchanged.id=newId();
    unchanged.mixer=1;
    unchanged.pluginOutputRoutes={1,-1,-1};
    unchanged.pan=1;
    document.channels.push_back(std::move(unchanged));
    document.clips.front().length=Beat(8);

    for(const bool isolated:{false,true}){
        const auto bridge=isolated?512u:0u;
        const auto oldBudget=64+bridge,newBudget=newLatency+bridge;
        auto engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        engine->prepare(document,path.parent_path(),rate,false,isolated?worker:std::filesystem::path{},512);
        auto *retiring=engine->instrument(0);
        auto *unaffected=engine->instrument(1);
        const auto generation=engine->playbackGeneration();
        unsigned retimed=0,compared=0,restarted=0;
        auto draft=document;
        AudioEngine::SourceRestartTiming timing;
        std::array<float,2*block> pcm;
        const auto tick=[&](bool compare=false){
            const auto from=engine->position();
            const auto previousBudget=engine->latencyFrames();
            engine->process(pcm.data(),block);
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
            engine->mainThreadTick();
            check(engine->position()==from+block && engine->playbackGeneration()==generation &&
                  engine->instrument(1)==unaffected && !engine->takePluginProcessingError(),
                  "Latency history growth interrupted the running graph");
            if(!compare)return;
            const auto budget=engine->latencyFrames();
            const bool grew=previousBudget!=budget;
            if(grew){
                check(previousBudget==oldBudget && budget==newBudget && engine->sourceRestartAdoptedFrame()==from,
                      "Latency history growth used an unexpected adoption boundary");
                ++retimed;
            }
            for(unsigned i=0;i<block;++i){
                float expected=float(double(from+i-budget)*Note::velocityPlaybackGain/65536.);
                if(grew && i<64){
                    const auto prior=float(double(from+i-oldBudget)*Note::velocityPlaybackGain/65536.);
                    expected=prior+(expected-prior)*(float(i+1)/64.f);
                }
                if(std::abs(pcm[2*i+1]-expected)>=1e-6f)
                    throw std::runtime_error("Untouched VST3 PCM mismatch at frame "+std::to_string(from+i)+
                        ": "+std::to_string(pcm[2*i+1])+" vs "+std::to_string(expected));
                if(budget==newBudget && from+i>=engine->sourceRestartAdoptedFrame()+newBudget+64){
                    check(std::abs(pcm[2*i]-expected)<1e-6f,
                          "Restarted track did not align with the unchanged track");
                    ++restarted;
                }
                ++compared;
            }
        };
        for(unsigned i=0;i<24;++i)tick();
        check(engine->latencyFrames()==oldBudget && !engine->takePluginRestartRequests() &&
              retiring->setLiveParameter(1015,.9921875),
              "Could not start the large VST3 latency change");
        for(unsigned i=0;i<24 && !engine->sourceReadyForRestartCapture(0);++i)tick(true);
        check(engine->takePluginRestartRequests().sources==1 && engine->sourceReadyForRestartCapture(0),
              "VST3 did not suspend for large latency growth");
        const auto announced=retiring->announcedRestartLatency();
        const auto queued=engine->queueSourceRestart(document,draft,0,&timing,true);
        std::cout<<"VST3_GROWTH_REQUEST isolated="<<isolated<<" announced="<<announced.value_or(0)
                 <<" queued="<<queued<<" history="<<engine->sourceRestartHistoryPending(0)
                 <<" generation="<<engine->playbackGeneration()<<std::endl;
        check(!queued &&
              engine->sourceRestartHistoryPending(0) && draft==document &&
              engine->playbackUpdatePending() && engine->latencyFrames()==oldBudget,
              "Large VST3 restart rejected online growth instead of filling its history");
        check(!engine->queueSourceRestart(document,draft,0,&timing,true) && draft==document,
              "A second request published the restart before the history was ready");
        const auto warmingAt=engine->position();
        for(unsigned i=0;i<32 && engine->sourceRestartHistoryPending(0);++i){
            tick(true);
            check(engine->latencyFrames()==oldBudget,"The old tap moved while filling latency history");
        }
        check(!engine->sourceRestartHistoryPending(0) && engine->position()-warmingAt>=newLatency-64 &&
              engine->queueSourceRestart(document,draft,0,&timing,true) && draft!=document,
              "VST3 restart could not use the filled latency history");
        for(unsigned i=0;i<32;++i)tick(true);
        check(retimed==1 && restarted>=1024 && engine->instrument(0)!=retiring &&
              engine->instrument(0)->latencyFrames()==newBudget && !engine->playbackUpdatePending(),
              "Large latency restart left playback or the graph in an unfinished state");
        engine->stopProcessing();
        std::cout<<"PASS large VST3 restart history isolated="<<isolated<<" latency="<<oldBudget
                 <<"->"<<newBudget<<" unaffectedFrames="<<compared<<" alignedFrames="<<restarted<<'\n';
    }
}
enum class DirectRestartRead { None, Disable, Toggle, Unchanged, ToggleWithHeldNote };
static void verifyDirectRestartAtReadyBoundary(const std::filesystem::path &path,DirectRestartRead readEdit,
                                               bool withTitles=false,bool withUnrelatedControllers=false){
    constexpr auto variable=L"CENTWEAVE_TEST_VST3_LATENCY_TITLES";
    if(withTitles)check(SetEnvironmentVariableW(variable,L"1"),"Could not set up a combined VST3 latency and titles notice");
    struct ResetFixture {
        const wchar_t *name;
        ~ResetFixture(){if(name)SetEnvironmentVariableW(name,nullptr);}
    } reset{withTitles?variable:nullptr};
    const bool heldNote=readEdit==DirectRestartRead::ToggleWithHeldNote;
    const bool toggle=heldNote || readEdit==DirectRestartRead::Toggle;
    const bool changed=toggle || readEdit==DirectRestartRead::Disable;
    constexpr unsigned rate=48000,block=256,latency=128;
    auto seed=makePlugin(path,rate,0,{});
    seed->setParameter(1002,.75);
    if(!heldNote)seed->setParameter(1007,.96875);
    auto document=demoDocument();
    document.masterGain=1;
    auto &track=document.channels.front();
    if(heldNote){
        auto &notes=document.patterns.front().notes;
        notes={{newId(),Beat{},Beat(1,6),Pitch{PitchBinding::AbsoluteHz,440},.5,track.id}};
        notes.front().midiChannel=2;
    }
    track.kind="vst3";
    track.asset=pathToUtf8(path);
    track.pluginState=capturePluginState(*seed);
    track.pluginOutputRoutes={0,-1,-1};
    if(readEdit!=DirectRestartRead::None)document.automation.push_back({newId(),track.id,"plugin:1011",true,true,
        {{newId(),Beat{},.25},{newId(),Beat(1,4),.875}}});
    constexpr unsigned unrelatedControllers=128;
    if(withUnrelatedControllers){
        auto unrelated=track;
        unrelated.id=newId();
        unrelated.muted=true;
        document.clips.front().channelId.clear();
        for(unsigned i=0;i<unrelatedControllers;++i)
            document.patterns.front().midiControls.push_back({newId(),Beat(64+16*i,24000),unrelated.id,11,7,32+i%64,false});
        document.channels.push_back(std::move(unrelated));
    }
    auto engine=std::make_unique<AudioEngine>();
    engine->setLoop(false);
    engine->prepare(document,path.parent_path(),rate,false);
    check(!engine->hasPreparedProgramSource(0),"Direct restart boundary fixture needs the ordinary source");
    const auto priorMidi=engine->playbackCompileContext().midi;
    check(priorMidi!=nullptr,"Direct restart boundary fixture has no prepared MIDI snapshot");
    if(withUnrelatedControllers){
        const auto authored=std::ranges::count_if(priorMidi->events,[](const auto &event){
            return event.kind==0 && event.messageKind==MidiControlKind::Controller && event.controller==7;
        });
        check(std::size_t(authored)==unrelatedControllers &&
              std::ranges::all_of(priorMidi->events,[](const auto &event){return event.channel==1;}),
              "Direct restart boundary fixture contains an unexpected unrelated MIDI schedule");
    }else check(priorMidi->events.empty(),"Direct restart boundary fixture unexpectedly contains controller events");
    std::array<float,2*block> pcm{};
    const auto tick=[&]{
        engine->process(pcm.data(),block);
        engine->mainThreadTick();
        check(!engine->takePluginProcessingError(),"Direct restart boundary fixture failed to render");
    };
    for(unsigned i=0;i<8;++i)tick();
    auto *retiring=engine->instrument(0);
    check(engine->latencyFrames()==64 && retiring->setLiveParameter(1006,.8125),
          "Could not request the direct VST3 latency change");
    for(unsigned i=0;i<8 && !engine->sourceReadyForRestartCapture(0);++i)tick();
    check(engine->takePluginRestartRequests().sources==1 && engine->sourceReadyForRestartCapture(0),
          "Direct VST3 did not stop at the restart boundary");
    const auto generation=engine->playbackGeneration(),boundary=engine->position();
    auto draft=document;
    AudioEngine::SourceRestartTiming timing;
    check(engine->queueSourceRestart(document,draft,0,&timing,true,false,false,0,nullptr,{},true) &&
          timing.primedFrame==boundary && timing.queueFrame==boundary,
          "The warmed VST3 was not queued at the first unrendered frame");
    if(readEdit==DirectRestartRead::Unchanged)
        check(engine->setParameterAutomationRead(0,1011,true),"Could not repeat the enabled Read setting");
    if(changed){
        check(engine->setParameterAutomationRead(0,1011,false),"Could not turn Read off while the replacement was queued");
        if(toggle)check(engine->setParameterAutomationRead(0,1011,true),"Could not re-enable Read before handoff");
        tick();
        check(!engine->takePlanRejection() && engine->playbackUpdatePending() &&
              engine->instrument(0)==retiring && engine->position()==boundary+block,
              "Changing Read discarded the whole restart instead of just the primed audio");
        tick();
        check(engine->instrument(0)!=retiring && engine->sourceRestartAdoptedFrame()==boundary+block &&
              engine->latencyFrames()==latency && engine->playbackGeneration()==generation &&
              engine->position()==boundary+2*block && !engine->takePlanRejection(),
              "The VST3 replacement did not resume on the running graph");
        if(heldNote){
            auto reference=std::make_unique<AudioEngine>();
            reference->setLoop(false);
            reference->prepare(draft,path.parent_path(),rate,false);
            std::array<float,2*block> expected{};
            for(std::uint64_t frame=0;frame<engine->position();frame+=block)
                reference->process(expected.data(),block);
            float maximumError=0;
            constexpr unsigned comparedBlocks=16;
            for(unsigned i=0;i<comparedBlocks;++i){
                tick();
                reference->process(expected.data(),block);
                for(std::size_t sample=0;sample<pcm.size();++sample)
                    maximumError=std::max(maximumError,std::abs(pcm[sample]-expected[sample]));
            }
            std::cout<<"VST3 rewind held-note pcmError="<<maximumError
                     <<" comparedFrames="<<comparedBlocks*block<<" adopted="<<boundary+block<<std::endl;
            check(!reference->takePluginProcessingError() && maximumError<1e-6f,
                  "VST3 rewind retained held-note state from the discarded preroll");
            reference->stopProcessing();
            engine->stopProcessing();
            return;
        }
        tick();
        const auto outputStart=engine->position()-block;
        for(unsigned i=0;i<block;++i){
            const auto expected=float(double(outputStart+i-latency)*Note::velocityPlaybackGain/65536.);
            check(std::abs(pcm[2*i]-expected)<1e-6f && std::abs(pcm[2*i+1]-expected)<1e-6f,
                  "VST3 after a Read edit lost sample alignment");
        }
        engine->stopProcessing();
        std::cout<<"PASS direct VST3 Read edit recovery toggle="<<(readEdit==DirectRestartRead::Toggle)
                 <<" boundary="<<boundary
                 <<" adopted="<<boundary+block<<" comparedFrames="<<block<<'\n';
        return;
    }
    tick();
    check(engine->latencyFrames()==latency && engine->sourceRestartAdoptedFrame()==boundary &&
          engine->position()==boundary+block && engine->playbackGeneration()==generation &&
          engine->instrument(0)!=retiring,"The warmed VST3 missed its ready boundary");
    check(engine->playbackCompileContext().midi==priorMidi,
          "The VST3 restart replaced a MIDI snapshot with no controllers on the restarting source");
    for(unsigned i=0;i<block;++i){
        const auto expected=float(double(boundary+i-latency)*Note::velocityPlaybackGain/65536.);
        check(std::abs(pcm[2*i]-expected)<1e-6f && std::abs(pcm[2*i+1]-expected)<1e-6f,
              "The first VST3 replacement block was not sample-aligned");
    }
    engine->stopProcessing();
    std::cout<<"PASS direct VST3 ready boundary="<<boundary<<" comparedFrames="<<block<<'\n';
}
enum class DirectRestartParameterEdit {BeforeAdoption,AfterAdoption,AfterAdoptionWithoutReclaim};
static bool verifyDirectRestartLateParameter(const std::filesystem::path &path,DirectRestartParameterEdit when){
    constexpr unsigned rate=48000,block=256;
    constexpr std::uint32_t parameter=2030;
    constexpr double editedValue=.875;
    const bool afterAdoption=when!=DirectRestartParameterEdit::BeforeAdoption;
    const bool holdReclamation=when==DirectRestartParameterEdit::AfterAdoptionWithoutReclaim;
    const auto parameterValue=[&](IInstrument &instrument){
        const auto parameters=instrument.parameterSnapshot();
        const auto found=std::ranges::find_if(parameters,[&](const auto &entry){return entry.id==parameter;});
        check(found!=parameters.end(),"Late edit fixture parameter is missing");
        return found->value;
    };
    auto seed=makePlugin(path,rate,0,{});
    seed->setParameter(1002,.75);
    if(holdReclamation)
        check(seed->applyProjectParameter(1004,.3125)==.3125,"Could not configure a non-automatable edit");
    auto document=demoDocument();
    document.masterGain=1;
    document.automation.clear();
    auto &track=document.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(path);
    track.pluginState=capturePluginState(*seed);
    track.pluginOutputRoutes={0,-1,-1};
    Note held{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,440},.5,track.id};
    held.midiChannel=2;
    document.patterns.front().notes={held};

    auto engine=std::make_unique<AudioEngine>();
    engine->setLoop(false);
    engine->prepare(document,path.parent_path(),rate,false);
    auto *outgoing=engine->instrument(0);
    check(!engine->hasPreparedProgramSource(0) && engine->latencyFrames()==64 &&
          outgoing->supportsParameterAutomation(parameter)==!holdReclamation &&
          parameterValue(*outgoing)!=editedValue,
          "Late edit fixture did not start on an ordinary direct source");
    std::array<float,2*block> pcm{},expected{};
    const auto tick=[&]{
        engine->process(pcm.data(),block);
        engine->mainThreadTick();
        check(!engine->takePluginProcessingError() && !engine->takePlanRejection(),
              "Late edit fixture failed to render");
    };
    for(unsigned i=0;i<8;++i)tick();
    check(outgoing->logicalVoices()==1 && outgoing->setLiveParameter(1006,.8125),
          "Could not request the fixture's latency restart");
    for(unsigned i=0;i<8 && !engine->sourceReadyForRestartCapture(0);++i)tick();
    check(engine->takePluginRestartRequests().sources==1 && engine->sourceReadyForRestartCapture(0),
          "Late edit fixture did not reach source quiescence");
    const auto generation=engine->playbackGeneration();
    auto draft=document;
    AudioEngine::SourceRestartTiming timing;
    check(engine->queueSourceRestart(document,draft,0,&timing,true,false,false,0,nullptr,{},true) &&
          timing.primedFrame.has_value() && engine->playbackUpdatePending() && !engine->sourceRestartAdoptedFrame(),
          "Late edit fixture did not publish a warmed replacement");
    if(afterAdoption){
        // Hold the editable owner deliberately after the audio callback adopts.
        for(unsigned i=0;i<8 && !engine->sourceRestartAdoptedFrame();++i)engine->process(pcm.data(),block);
        check(engine->sourceRestartAdoptedFrame()==*timing.primedFrame && engine->instrument(0)==outgoing,
              "Late edit fixture did not reach adoption before control reclamation");
    }
    const auto applyEdit=[&](IInstrument &source,double value){
        if(holdReclamation)return source.applyProjectParameter(parameter,value)==value;
        return source.setLiveParameter(parameter,value);
    };
    const auto editFrame=engine->position();
    check(applyEdit(*outgoing,editedValue) &&
          engine->previewTimelineParameter(0,parameter,editedValue,false),
          "Could not queue the late edit through the ordinary plugin panel path");

    const auto makeReference=[&](std::uint64_t frame){
        auto reference=std::make_unique<AudioEngine>();
        reference->setLoop(false);
        reference->prepare(draft,path.parent_path(),rate,false);
        while(reference->position()<frame)reference->process(expected.data(),block);
        check(reference->position()==frame,"The reference did not reach the parameter edit frame");
        check(applyEdit(*reference->instrument(0),editedValue),"Could not set the reference parameter");
        return reference;
    };
    std::unique_ptr<AudioEngine> reference;
    float unreclaimedError=0;
    std::optional<std::uint64_t> firstExpectedEditFrame,firstAudibleEditFrame;
    if(holdReclamation){
        reference=makeReference(editFrame);
        const float uneditedSample=expected.back();
        check(reference->latencyFrames()==128,"The edited reference does not have the new latency");
        check(std::abs(uneditedSample)>.01f,"The reference held note is not sounding at the edit frame");
        for(unsigned i=0;i<3;++i){
            const auto begin=engine->position();
            check(reference->position()==begin,"Reference and restarted engine diverged before the callback");
            engine->process(pcm.data(),block);
            reference->process(expected.data(),block);
            check(engine->instrument(0)==outgoing && engine->playbackUpdatePending(),
                  "The control-side owner reclaimed the source before the test completed");
            for(std::size_t sample=0;sample<pcm.size();++sample){
                const auto frame=begin+sample/2;
                if(!firstExpectedEditFrame && std::abs(expected[sample]-uneditedSample)>1e-6f)
                    firstExpectedEditFrame=frame;
                if(!firstAudibleEditFrame && std::abs(pcm[sample]-uneditedSample)>1e-6f)
                    firstAudibleEditFrame=frame;
                unreclaimedError=std::max(unreclaimedError,std::abs(pcm[sample]-expected[sample]));
            }
        }
        check(firstExpectedEditFrame==editFrame+reference->latencyFrames(),
              "The reference did not expose the edit at the expected sample");
    }

    for(unsigned i=0;i<12 && engine->playbackUpdatePending();++i)tick();
    check(engine->sourceRestartAdoptedFrame() && engine->instrument(0)!=outgoing &&
          engine->playbackGeneration()==generation && engine->latencyFrames()==128,
          "Late parameter did not leave the transport on the adopted graph");
    if(!reference)reference=makeReference(0);
    const auto compareAt=engine->position()+(holdReclamation?0:2*block);
    while(engine->position()<compareAt)tick();
    while(reference->position()<compareAt)reference->process(expected.data(),block);
    const double finalValue=holdReclamation?.625:editedValue;
    const float previousSample=expected.back();
    if(holdReclamation)
        check(applyEdit(*engine->instrument(0),finalValue) &&
              engine->previewTimelineParameter(0,parameter,finalValue,false) &&
              applyEdit(*reference->instrument(0),finalValue),
              "Could not queue a second edit after control reclamation");
    float error=0;
    std::optional<std::uint64_t> secondExpectedEditFrame;
    for(unsigned i=0;i<4;++i){
        const auto begin=engine->position();
        tick();
        reference->process(expected.data(),block);
        for(std::size_t j=0;j<pcm.size();++j){
            if(holdReclamation && !secondExpectedEditFrame && std::abs(expected[j]-previousSample)>1e-6f)
                secondExpectedEditFrame=begin+j/2;
            error=std::max(error,std::abs(pcm[j]-expected[j]));
        }
    }
    if(holdReclamation)
        check(secondExpectedEditFrame==compareAt+reference->latencyFrames(),
              "The reference did not expose the second edit at the expected sample");
    check(!reference->takePluginProcessingError(),"Late edit reference failed to render");
    const auto live=parameterValue(*engine->instrument(0));
    engine->stopProcessing();
    reference->stopProcessing();
    auto saved=draft;
    engine->captureStates(saved,true);
    const auto reopened=makePlugin(path,rate,0,saved.channels.front().pluginState);
    const auto persisted=parameterValue(*reopened);
    if(holdReclamation)
        std::cout<<"DIRECT_RESTART_UNRECLAIMED_PARAMETER expectedFirst="<<firstExpectedEditFrame.value_or(0)
                 <<" audibleFirst="<<firstAudibleEditFrame.value_or(0)<<" pcmError="<<unreclaimedError<<std::endl;
    std::cout<<"DIRECT_RESTART_LATE_PARAMETER afterAdoption="<<afterAdoption<<" editFrame="<<editFrame
             <<" adopted="<<engine->sourceRestartAdoptedFrame()<<" live="<<live
             <<" saved="<<persisted<<" pcmError="<<error<<std::endl;
    return live==finalValue && persisted==finalValue && error<1e-6f &&
        (!holdReclamation || (firstAudibleEditFrame==firstExpectedEditFrame && unreclaimedError<1e-6f));
}
static void verifyRepeatedNativeVst3Silence(const std::filesystem::path &path) {
    constexpr unsigned block=256;
    constexpr float idleTone=.075f, firstTone=idleTone+.01f, resumedTone=idleTone+.005f;
    auto source=makePlugin(path,48000,0,{});
    // The latency fixture always contributes CC2 to the main output.
    // Pin it above the latency-change threshold before the first sample.
    check(source->applyProjectParameter(1002,.75)==.75,"Could not set the fixture's stable idle signal");
    check(source->applyProjectParameter(1000,.5)==.5,"Could not enable the fixture's channel-zero voice signal");
    const auto latency=source->latencyFrames();
    check(latency>0 && latency<block,"Repeated-silence fixture needs a bounded native delay");
    std::array<float,block*2> pcm{};
    const auto render=[&](float delayed,float current,const char *message){
        source->render(pcm.data(),block);
        check(!source->takeProcessingError() && !source->takeRestartRequest() &&
              source->copyOutputBus(0,pcm.data(),block),"Repeated native silence stopped VST3 processing");
        for(unsigned frame=0;frame<block;++frame){
            const auto expected=frame<latency?delayed:current;
            check(std::abs(pcm[2*frame]-expected)<1e-6f && std::abs(pcm[2*frame+1]-expected)<1e-6f,message);
        }
    };
    render(0,idleTone,"The fixture's idle signal did not match its configured level");
    check(source->noteOn(1,440,.5),"Could not start the first native VST3 voice");
    render(idleTone,firstTone,"The first native VST3 voice was not audible");

    // The original onset reached the processor. This second onset is still
    // queued when Stop and the next seek ask the same receiver to be silent.
    check(source->noteOn(2,550,.75),"Could not queue the onset to cancel");
    source->silence();
    source->silence();
    check(source->noteOn(3,660,.25),"Could not start the resumed native VST3 voice");
    render(firstTone,resumedTone,"The first VST3 voice or canceled onset leaked into resumed playback");
    source->noteOff(3);
    render(resumedTone,idleTone,"A native VST3 voice remained audible after the resumed note ended");
    source->stopProcessing();
    check(!source->takeProcessingError(),"The repeated-silence fixture could not stop processing");
    std::cout<<"PASS repeated native VST3 silence latency="<<latency<<" comparedFrames="<<4*block<<'\n';
}
#ifdef _WIN32
static void verifyStoppedPendingStateCapture(const std::filesystem::path &path){
    constexpr auto rate=48000;
    constexpr auto blockFrames=256;
    constexpr auto latency=128;
    constexpr auto editValue=.875;
    auto seed=makePlugin(path,rate,0,{});
    seed->setParameter(1002,.25);
    const auto state=capturePluginState(*seed);

    constexpr auto flag=L"CENTWEAVE_TEST_VST3_STRICT_STOPPED_CAPTURE";
    check(SetEnvironmentVariableW(flag,L"1"),"Could not require strict VST3 processing during stopped capture");
    struct ResetFixture {const wchar_t *name;~ResetFixture(){SetEnvironmentVariableW(name,nullptr);}} reset{flag};
    auto source=makeVst3ForLatencyRestart(path,rate,0,state);
    check(source->latencyFrames()==latency,"Stopped capture fixture started with the wrong latency");
    std::array<float,blockFrames*2> pcm{},resumed{},reopenedPcm{};
    const auto render=[&](IInstrument &instrument,auto &samples){
        std::thread processing([&]{instrument.render(samples.data(),blockFrames);});
        processing.join();
        check(!instrument.takeProcessingError() && !instrument.takeRestartRequest() &&
              instrument.copyOutputBus(0,samples.data(),blockFrames),"Stopped capture fixture could not render");
    };
    render(*source,pcm);
    check(std::abs(pcm.back()-.025f)<1e-6f,"Stopped capture fixture did not fill the delay line");
    source->stopProcessing();
    check(!source->takeProcessingError() && source->setLiveParameter(2030,editValue),
          "Could not queue a VST3 edit while stopped");
    const auto saved=capturePluginState(*source);

    auto reopened=makeVst3ForLatencyRestart(path,rate,0,saved);
    check(reopened->latencyFrames()==latency,"Stopped capture changed saved latency");
    render(*source,resumed);
    render(*reopened,reopenedPcm);
    check(resumed==reopenedPcm,"Resumed and reopened VST3 rendered different PCM after stopped capture");
    for(unsigned frame=0;frame<blockFrames;++frame){
        const auto expected=frame<latency?0.f:float(.025+.02*editValue);
        check(std::abs(resumed[2*frame]-expected)<1e-6f && std::abs(resumed[2*frame+1]-expected)<1e-6f,
              "Stopped capture lost the pending DSP edit or changed the latency prefix");
    }
    source->stopProcessing();
    reopened->stopProcessing();
    std::cout<<"PASS stopped VST3 pending state capture savedDsp="<<editValue
             <<" latency="<<latency<<" comparedFrames="<<blockFrames<<'\n';
}
#endif

#ifdef _WIN64
static void verifyDirectVst3ModuleLifetime(const std::filesystem::path &plugin){
    // A plain loader reference keeps the counters readable after the last SDK lease.
    SharedLibrary fixture(plugin);
    const auto read=reinterpret_cast<void (*)(DWORD *,DWORD *,DWORD *,DWORD *)>(
        fixture.symbol("ReadTestVst3ModuleLifetime"));
    check(read!=nullptr,"Missing VST3 module lifetime probe");
    const auto snapshot=[&]{
        struct Lifetime {DWORD inits,exits,initThread,exitThread;} result{};
        read(&result.inits,&result.exits,&result.initThread,&result.exitThread);
        return result;
    };
    const auto before=snapshot();
    using SetProbe=void (*)(void (*)(void *,bool),void *);
    const auto setProbe=reinterpret_cast<SetProbe>(fixture.symbol("SetTestVst3LoadProbe"));
    check(setProbe!=nullptr,"Missing VST3 factory concurrency probe");
    struct LoadProbe {
        std::mutex mutex;
        std::condition_variable changed;
        unsigned creates=0,initializes=0;
        bool factoryOverlap=false,componentOverlap=false;
        void enter(bool factory){
            std::unique_lock lock(mutex);
            auto &calls=factory?creates:initializes;
            ++calls;
            changed.notify_all();
            if(calls!=1)return;
            // Hold the first factory call open for a competing owner. Once
            // it returns both components must be free to initialize together.
            if(factory)factoryOverlap=changed.wait_for(lock,std::chrono::milliseconds(250),[&]{return creates>=2;});
            else componentOverlap=changed.wait_for(lock,std::chrono::seconds(3),[&]{return initializes>=2;});
        }
    } probe;
    struct ClearProbe {
        SetProbe set;
        ~ClearProbe(){set(nullptr,nullptr);}
    } clear{setProbe};
    setProbe([](void *context,bool factory){static_cast<LoadProbe *>(context)->enter(factory);},&probe);
    DirectPluginThread firstOwner,secondOwner;
    firstOwner.start();
    secondOwner.start();
    const auto open=[&]{return makeVst3(plugin,48000,0);};
    auto opening=firstOwner.submit(open);
    {
        std::unique_lock lock(probe.mutex);
        check(probe.changed.wait_for(lock,std::chrono::seconds(3),[&]{return probe.creates>0;}),
              "First SDK owner did not reach VST3 createInstance");
    }
    auto second=secondOwner.invoke(open);
    auto first=opening.get();
    check(probe.creates==2 && probe.initializes==2,"Missing VST3 factory or component load callbacks");
    check(!probe.factoryOverlap,"Two SDK owners entered the shared VST3 factory concurrently");
    check(probe.componentOverlap,"VST3 factory lock serialized independent component initialization");
    check(directPluginOwner(*first)==&firstOwner && directPluginOwner(*second)==&secondOwner,
          "VST3 instances did not use distinct SDK owners");
    const auto both=snapshot();
    check(both.inits==before.inits+1 && both.exits==before.exits && both.initThread,
          "Overlapping VST3 owners did not share one module initialization");
    // Release the original instance first. Its SDK loop stays alive.
    first.reset();
    const auto remaining=snapshot();
    check(remaining.inits==both.inits && remaining.exits==both.exits,
          "VST3 module lifetime ended while a second owner still held a lease");
    second.reset();
    const auto after=snapshot();
    check(after.inits==both.inits && after.exits==both.exits+1,
          "Final VST3 lease did not produce exactly one ExitDll");
    check(after.exitThread==both.initThread,"VST3 ExitDll ran on a different thread than InitDll");
    std::cout<<"PASS direct VST3 module shared by two SDK owners, serialized factory, parallel initialization, InitDll and ExitDll on thread "
             <<both.initThread<<'\n';
}
#endif

static void verifyPausedInsertRestartPrefix(const std::filesystem::path &path,
                                             const std::filesystem::path &worker){
    Document project;
    project.masterGain=1;
    project.channels.front().kind="sampler";
    project.channels.front().asset.clear();
    project.patterns.front().notes.clear();
    auto seed=makePlugin(path,48000,0,{});
    seed->setParameter(1002,.75); // Fixed 64-frame delay, three outputs.
    seed->setParameter(1006,.6875);
    project.mixer[1].effects={{newId(),pathToUtf8(path),capturePluginState(*seed),0,true,{}}};
    auto graph=std::make_unique<AudioEngine>();
    graph->prepare(project,path.parent_path(),48000,false,worker,512);
    graph->setInputMonitor(true,1,0);
    auto *fx=graph->effect(1,0);
    check(fx && graph->latencyFrames()==576,"Missing 512+64 frame Insert delay");
    std::array<float,512> input{},pcm{};
    const auto render=[&](unsigned frames){
        graph->processInputAt(input.data(),2,pcm.data(),frames,0);
        check(!graph->takePluginProcessingError(),"Isolated Insert restart processing failed");
    };
    // Wait for completed replies without switching the bridge to offline mode.
    graph->beginPausedInputMonitoring();
    fx->setPlaybackPreparation(true);
    input.fill(.125f);
    for(unsigned block=0;block<3;++block)render(256);
    check(std::abs(pcm.back()-.28125f)<1e-6f,"Paused Insert did not retain the monitor input");
    graph->stopProcessing();
    fx->setPlaybackPreparation(false);
    // Settling the stopped bridge clears its discard clock, but setProcessing
    // leaves the fixture's last 64 samples in the native delay line.
    graph->resumePausedPlayback(256);
    fx->setPlaybackPreparation(true);
    input.fill(.25f);
    check(fx->setAutomationParameter(1005,.9375),"Cannot trigger first-block Insert restart");
    render(256);
    check(fx->processingSuspendedForRestart(),"The first resumed reply did not suspend the Insert");
    render(256); // The suspended drain consumes the remaining bridge padding.
    render(97);  // The triggering reply straddles the native delay boundary.
    for(unsigned i=0;i<2*64;++i)
        check(pcm[i]==0.f,"Suspended Insert replayed the paused monitor input");
    // All three outputs include half the input. Their generated gains sum to 1.25.
    for(unsigned i=2*64;i<2*97;++i)
        check(std::abs(pcm[i]-(1.5f*.25f+1.25f*.075f))<1e-6f,
              "Suspended Insert lost or shifted its first valid wet samples");
    graph->stopProcessing();
    fx->setPlaybackPreparation(false);
    std::cout<<"PASS paused Insert restart drains only fresh wet audio\n";
}
int main(int argc,char **argv){try{
    if(argc==4 && std::string_view(argv[3])=="paused-insert-restart-prefix"){
        verifyPausedInsertRestartPrefix(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                        std::filesystem::absolute(pathFromUtf8(argv[2])));
        return 0;
    }
#ifdef _WIN64
    if(argc==4 && std::string_view(argv[3])=="direct-vst3-module-lifetime"){
        verifyDirectVst3ModuleLifetime(std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }
#endif
    if(argc==4 && std::string_view(argv[3])=="direct-vst3-repeat-silence"){
        verifyRepeatedNativeVst3Silence(std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="manual-history-recycle"){
        ProgramManualHistory history;
        constexpr unsigned perPass=1024,passes=8;
        for(unsigned pass=0;pass<passes;++pass){
            history.beginPass();
            for(unsigned frame=0;frame<perPass;++frame)
                history.append(frame,{1002,double(pass)/passes,false,true},false);
            check(history.complete() && !history.published().empty(),
                  "Loop control history ran out of storage across completed passes");
        }
        const auto previousPass=history.pass();
        history.append(perPass,{1002,.75,false,true},true);
        history.discardUnconfirmedFrom(previousPass,perPass);
        std::barrier boundary(2);
        bool oldEntriesPreserved=false;
        std::thread reader([&]{
            const auto snapshot=history.published(previousPass);
            boundary.arrive_and_wait();
            boundary.arrive_and_wait();
            const auto entries=snapshot.entries();
            oldEntriesPreserved=entries.size()==perPass+1 && entries.front().frame==0 &&
                entries.back().frame==perPass && entries.back().edit.value==.75 &&
                history.discarded(entries.back());
        });
        boundary.arrive_and_wait();
        history.beginPass();
        const auto fallbackPass=history.pass();
        for(unsigned frame=0;frame<perPass;++frame)
            history.append(frame,{1002,.25,false,true},false);
        const bool fallbackBounded=!history.complete() && history.published(previousPass).empty() &&
            fallbackPass!=previousPass;
        boundary.arrive_and_wait();
        reader.join();
        check(fallbackBounded && oldEntriesPreserved,"Loop wrap recycled a live reader or lost its bounded fallback");
        history.beginPass();
        for(unsigned frame=0;frame<=perPass;++frame)
            history.append(frame,{1002,.5,false,true},true);
        const auto recovered=history.published();
        check(history.complete() && recovered.entries().size()==perPass+1 &&
              recovered.entries().back().edit.value==.5 && !history.discarded(recovered.entries().back()),
              "The next loop did not regain capacity or reset discarded controls");
        std::cout<<"PASS manual history through "<<passes<<" passes and "<<perPass*passes<<" writes\n";
        return 0;
    }
    if(argc==4){
        const std::string_view mode=argv[3];
        const auto readEdit=mode=="direct-restart-read-edit"?DirectRestartRead::Disable:
            mode=="direct-restart-read-toggle"?DirectRestartRead::Toggle:
            mode=="direct-restart-read-toggle-held"?DirectRestartRead::ToggleWithHeldNote:
            mode=="direct-restart-read-unchanged"?DirectRestartRead::Unchanged:DirectRestartRead::None;
        const bool withTitles=mode=="direct-restart-with-titles";
        const bool withUnrelatedControllers=mode=="direct-restart-unrelated-midi";
        if(mode=="direct-restart-ready-boundary" || withTitles || withUnrelatedControllers || readEdit!=DirectRestartRead::None){
            verifyDirectRestartAtReadyBoundary(std::filesystem::absolute(pathFromUtf8(argv[1])),readEdit,withTitles,withUnrelatedControllers);
            return 0;
        }
        if(mode=="direct-restart-late-parameter"){
            const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
            const bool queued=verifyDirectRestartLateParameter(fixture,DirectRestartParameterEdit::BeforeAdoption);
            const bool adopted=verifyDirectRestartLateParameter(fixture,DirectRestartParameterEdit::AfterAdoption);
            check(queued && adopted,"Direct VST3 restart discarded an accepted parameter edit");
            return 0;
        }
        if(mode=="direct-restart-unreclaimed-parameter"){
            const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
            check(verifyDirectRestartLateParameter(fixture,DirectRestartParameterEdit::AfterAdoptionWithoutReclaim),
                  "The direct VST3 edit did not reach the adopted DSP before control-side reclamation");
            return 0;
        }
    }
    if(argc==4 && std::string_view(argv[3])=="restart-history-growth"){
        verifyRestartHistoryGrowth(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                   std::filesystem::absolute(pathFromUtf8(argv[2])));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="opening-audio-prefix"){
        verifyOpeningAudioPrefix(std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }
#ifdef _WIN32
    if(argc==4 && std::string_view(argv[3])=="stopped-pending-state-capture"){
        verifyStoppedPendingStateCapture(std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="direct-restart-many-pending-parameters"){
        const auto path=std::filesystem::absolute(pathFromUtf8(argv[1]));
        auto seed=makePlugin(path,48000,0,{});
        seed->setParameter(1002,.25);
        const auto native=encodePluginState(seed->saveState());
        std::ostringstream snapshot;
        snapshot<<"cwv-plugin-state:{\"version\":1,\"native\":\""<<native<<"\",\"parameters\":[";
        for(unsigned id=2143;id>=2000;--id){
            if(id!=2143)snapshot<<',';
            snapshot<<"{\"id\":"<<id<<",\"value\":"<<(id==2030?.625:0.)<<",\"pending\":true}";
        }
        snapshot<<"]}";
        const auto state=snapshot.str();
        auto reference=makePlugin(path,48000,0,native);
        reference->setParameter(2030,.625);
        std::array<float,512> expected{};
        reference->render(expected.data(),256);
        check(std::abs(expected[256])>.03f,"Many-pending reference did not render its pending DSP edit");
        constexpr unsigned runs=12;
        double constructionMs=0;
        for(unsigned trial=0;trial<runs;++trial){
            const auto start=std::chrono::steady_clock::now();
            auto replacement=makeVst3ForLatencyRestart(path,48000,0,state);
            constructionMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
            std::array<float,512> actual{};
            replacement->render(actual.data(),256);
            check(!replacement->takeProcessingError() && replacement->latencyFrames()==128 && actual==expected,
                  "Batched pending VST3 snapshot did not restore the expected PCM or latency");
            replacement->stopProcessing();
        }
        reference->stopProcessing();
        std::cout<<"VST3_SNAPSHOT_PENDING entries=144 runs="<<runs
                 <<" meanConstructionMs="<<constructionMs/runs<<" pcmEqual=1\n";
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="direct-restart-initial-state"){
        const auto path=std::filesystem::absolute(pathFromUtf8(argv[1]));
        auto seed=makePlugin(path,48000,0,{});
        seed->setParameter(1002,.25);
        const auto state=capturePluginState(*seed);
        auto reference=makePlugin(path,48000,0,state);
        std::array<float,512> expected{},actual{};
        check(reference->latencyFrames()==128 && reference->noteOn(42,431,.8),"Reference latency restart note failed");
        reference->render(expected.data(),256);
        check(std::ranges::any_of(expected,[](float v){return std::abs(v)>1e-6f;}),"Reference latency restart note was silent");
        for(const auto flag:{L"CENTWEAVE_TEST_VST3_FORBID_SECOND_ACTIVATION",
                             L"CENTWEAVE_TEST_VST3_REQUIRE_DEFAULT_ACTIVATION",
                             L"CENTWEAVE_TEST_VST3_REQUIRE_STATE_BEFORE_DEFAULT_READ"}){
            check(SetEnvironmentVariableW(flag,L"1"),"Could not set startup fixture mode");
            struct RestoreFixture {const wchar_t *flag;~RestoreFixture(){SetEnvironmentVariableW(flag,nullptr);}} restore{flag};
            auto replacement=makeVst3ForLatencyRestart(path,48000,0,state);
            check(replacement->latencyFrames()==128 && replacement->inputBusCount()==reference->inputBusCount() &&
                  replacement->outputBusCount()==reference->outputBusCount() &&
                  replacement->noteOn(42,431,.8),"Replacement startup changed latency, ports or note readiness");
            replacement->render(actual.data(),256);
            check(actual==expected && !replacement->takeProcessingError(),"Replacement startup changed PCM");
            std::wcout<<L"VST3_RESTART_STARTUP_POLICY "<<flag<<L" pcmEqual=1\n";
        }
        const auto native=encodePluginState(seed->saveState());
        const auto pending="cwv-plugin-state:{\"version\":1,\"native\":\""+native+
            "\",\"parameters\":[{\"id\":1007,\"value\":0.96875,\"pending\":true}]}";
        {
            constexpr auto flag=L"CENTWEAVE_TEST_VST3_REJECT_NATIVE_SAVE";
            check(SetEnvironmentVariableW(flag,L"1"),"Could not set native state-save fixture mode");
            struct RestoreFixture {const wchar_t *flag;~RestoreFixture(){SetEnvironmentVariableW(flag,nullptr);}} restore{flag};
            auto replacement=makeVst3ForLatencyRestart(path,48000,0,pending);
            check(replacement->latencyFrames()==128,"Pending snapshot changed latency");
            bool rejected=false;
            try{capturePluginState(*replacement);}catch(const std::exception &){rejected=true;}
            check(rejected,"VST3 fixture did not reject native state capture");
            replacement->setTransportSamplePosition(512);
            replacement->render(actual.data(),256);
            for(unsigned i=128;i<256;++i){
                const auto ramp=float(double(512+i-128)/65536.);
                check(std::abs(actual[2*i]-ramp)<1e-6f && std::abs(actual[2*i+1]-ramp)<1e-6f,
                      "Corrected VST3 parameter was not applied to the processor");
            }
        }
        std::cout<<"PASS direct VST3 single activation and default-first compatibility fallback\n";
        return 0;
    }
#endif
    if(argc==4 && std::string_view(argv[3])=="preloaded-workers"){
        verifyPreloadedWorkers(std::filesystem::absolute(pathFromUtf8(argv[1])),
                               std::filesystem::absolute(pathFromUtf8(argv[2])));
        return 0;
    }
    if(argc==4 && (std::string_view(argv[3])=="restart-preserves-tempo" ||
                   std::string_view(argv[3])=="restart-recompile-tempo")){
        verifyRestartPreservesTempo(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                    std::filesystem::absolute(pathFromUtf8(argv[2])),
                                    std::string_view(argv[3])=="restart-preserves-tempo");
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="insert-late-latency"){
        verifyActivationOnlyInsertLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                          std::filesystem::absolute(pathFromUtf8(argv[2])));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="insert-reuses-live-bus-padding"){
        const auto path=std::filesystem::absolute(pathFromUtf8(argv[1]));
        verifyInsertReusesLiveBusPadding(path,{});
        verifyInsertReusesLiveBusPadding(path,std::filesystem::absolute(pathFromUtf8(argv[2])));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="mixer-latency-edit-release"){
        verifyMixerLatencyEditRelease(std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="direct-restart-overlap"){
        verifyDirectRestartOverlap(std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="direct-restart-pending-overlap"){
        const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
        verifyQueuedDirectRestartOverlap(fixture,false);
        verifyQueuedDirectRestartOverlap(fixture,true);
        verifyQueuedDirectRestartOverlap(fixture,false,true);
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="direct-restart-natural-pdc"){
        const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
        for(int fullBudgetTrack:{-1,0,1})verifyNaturalRestartPadding(fixture,fullBudgetTrack);
        return 0;
    }
    if(argc==4 && (std::string_view(argv[3])=="direct-restart-single-pdc" ||
                   std::string_view(argv[3])=="direct-restart-single-pdc-missed")){
        const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const bool missPublication=std::string_view(argv[3])=="direct-restart-single-pdc-missed";
        for(int fullBudgetTrack:{0,1})verifyNaturalRestartPadding(fixture,fullBudgetTrack,true,missPublication);
        return 0;
    }
#ifdef _WIN32
    if(argc==4 && (std::string_view(argv[3])=="direct-restart-shadow-cover" ||
                   std::string_view(argv[3])=="direct-restart-shadow-cover-reject-edit")){
        const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const auto mode=std::string_view(argv[3])=="direct-restart-shadow-cover"?
            DirectRestartShadow::Cover:DirectRestartShadow::RejectEdit;
        verifyNaturalRestartPadding(fixture,0,true,false,DirectRestartReserve::None,mode);
        return 0;
    }
    if(argc==4 && (std::string_view(argv[3])=="direct-restart-single-pdc-reserve" ||
                   std::string_view(argv[3])=="direct-restart-single-pdc-reserve-fallback")){
        const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const auto reserve=std::string_view(argv[3])=="direct-restart-single-pdc-reserve"?
            DirectRestartReserve::RequirePreinitialized:DirectRestartReserve::DefaultActivationFallback;
        if(reserve==DirectRestartReserve::RequirePreinitialized)verifyVst3PrepaidParameterQueues();
        for(int fullBudgetTrack:{0,1})verifyNaturalRestartPadding(fixture,fullBudgetTrack,true,false,reserve);
        return 0;
    }
#endif
    if(argc==4 && std::string_view(argv[3]).starts_with("direct-restart-natural-pdc=")){
        const auto fixture=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const auto variant=std::stoi(argv[3]+sizeof("direct-restart-natural-pdc=")-1);
        check(variant>=-1 && variant<=1,"Unknown natural PDC variant");
        verifyNaturalRestartPadding(fixture,variant);
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="direct-restart-overlap-edit"){
        verifyDirectRestartLateEdit(std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }

    if(argc==4 && (std::string_view(argv[3])=="insert-padding-direct" ||
                   std::string_view(argv[3])=="insert-padding-isolated")){
        const auto path=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const auto worker=std::filesystem::absolute(pathFromUtf8(argv[2]));
        auto seed=makePlugin(path,48000,0,{});
        seed->setParameter(1002,.25);
        auto document=demoDocument();
        document.channels[0].kind="vst3";
        document.channels[0].asset=pathToUtf8(path);
        document.channels[0].pluginState=capturePluginState(*seed);
        auto routed=document.channels[0];
        routed.id=newId();
        routed.mixer=2;
        document.channels.push_back(routed);
        auto note=document.patterns[0].notes.front();
        note.id=newId();
        note.channelId=routed.id;
        document.patterns[0].notes.push_back(note);
        verifyInsertPaddingLending(path,std::string_view(argv[3])=="insert-padding-isolated"?
                                   worker:std::filesystem::path{},document);
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="repeat-isolated-restart"){
        const auto path=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const auto worker=std::filesystem::absolute(pathFromUtf8(argv[2]));
        auto seed=makePlugin(path,48000,0,{});
        std::array<float,512> pcm{};
        seed->render(pcm.data(),256);
        seed->mainThreadTick();
        check(seed->takeRestartRequest(),"Missing initial latency notification");
        seed->stopProcessing();
        check(seed->refreshStoppedMetadata() && seed->latencyFrames()==128,"Cannot initialize repeated restart fixture");
        seed->render(pcm.data(),256);
        seed->stopProcessing();
        verifyRepeatedIsolatedRestart(path,worker,capturePluginState(*seed),8);
        return 0;
    }
#ifdef _WIN32
    if(argc==4 && (std::string_view(argv[3])=="named-restart-cover-isolated" ||
                   std::string_view(argv[3])=="named-restart-cover-direct" ||
                   std::string_view(argv[3])=="named-restart-cover-direct-fault")){
        const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const auto worker=std::string_view(argv[3])=="named-restart-cover-isolated"?
            std::filesystem::absolute(pathFromUtf8(argv[2])):std::filesystem::path{};
        verifyNamedOutputCover(plugin,worker,std::string_view(argv[3])=="named-restart-cover-direct-fault");
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="isolated-missed-cover"){
        verifyIsolatedMissedCover(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                  std::filesystem::absolute(pathFromUtf8(argv[2])));
        return 0;
    }
#endif
    if(argc==4 && std::string_view(argv[3])=="restart-event-prefix"){
        const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[1]));
        const auto worker=std::filesystem::absolute(pathFromUtf8(argv[2]));
        for(const auto &backend:{std::filesystem::path{},worker})
            for(const auto history:{RestartHistory::Independent,RestartHistory::Recorded,RestartHistory::SysEx})
                verifyRestartEventPrefix(plugin,history,backend);
        return 0;
    }
    if(argc==4 && (std::string_view(argv[3])=="healthy-prepared-receiver" ||
                   std::string_view(argv[3])=="selective-prepared-receiver")){
        for(unsigned mode:{0u,1u,2u,3u})
            verifyHealthyPreparedReceiver(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                          std::filesystem::absolute(pathFromUtf8(argv[2])),mode,
                                          std::string_view(argv[3])=="selective-prepared-receiver");
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="prepared-origin-sostenuto"){
        for(const auto pedals:{OriginPedals::Sostenuto,OriginPedals::SostenutoLift,OriginPedals::Both})
            verifyPreparedOriginLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                        std::filesystem::absolute(pathFromUtf8(argv[2])),false,true,pedals);
        return 0;
    }
    if(argc==4 && (std::string_view(argv[3])=="prepared-origin-latency" ||
                  std::string_view(argv[3])=="prepared-origin-graph-growth" ||
                  std::string_view(argv[3])=="prepared-origin-own-growth" ||
                  std::string_view(argv[3])=="prepared-origin-damper" ||
                  std::string_view(argv[3])=="prepared-origin-damper-lift")){
        const std::string_view mode=argv[3];
        const auto damper=mode=="prepared-origin-damper"?OriginPedals::Damper:
            mode=="prepared-origin-damper-lift"?OriginPedals::DamperLift:OriginPedals::None;
        verifyPreparedOriginLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                    std::filesystem::absolute(pathFromUtf8(argv[2])),
                                    std::string_view(argv[3])=="prepared-origin-graph-growth",
                                    mode=="prepared-origin-own-growth" || damper!=OriginPedals::None,damper);
        return 0;
    }
#ifdef _WIN32
    if(argc==4 && (std::string_view(argv[3])=="prepared-latency-budget" ||
                  std::string_view(argv[3])=="prepared-deferred-gesture" ||
                  std::string_view(argv[3])=="prepared-shared-graph-budget")){
        verifyPreparedLatencyBudget(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                    std::filesystem::absolute(pathFromUtf8(argv[2])),
                                    std::string_view(argv[3])=="prepared-deferred-gesture",
                                    std::string_view(argv[3])=="prepared-shared-graph-budget");
        return 0;
    }
#endif
    if(argc==4 && (std::string_view(argv[3])=="source-late-latency" ||
                   std::string_view(argv[3])=="source-late-latency-touch" ||
                   std::string_view(argv[3])=="source-late-latency-sound-off")){
        verifyActivationOnlySourceLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                          std::filesystem::absolute(pathFromUtf8(argv[2])),
                                          std::string_view(argv[3])=="source-late-latency-touch",
                                          std::string_view(argv[3])=="source-late-latency-sound-off"?
                                              OrdinaryAudition::SoundOff:OrdinaryAudition::Notes);
        return 0;
    }
    if(argc==4 && std::string_view(argv[3])=="ordinary-preview-pedals"){
        for(const auto mode:{OrdinaryAudition::Damper,OrdinaryAudition::DamperLift,
                             OrdinaryAudition::Sostenuto,OrdinaryAudition::SostenutoLift,OrdinaryAudition::Both})
            verifyActivationOnlySourceLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                              std::filesystem::absolute(pathFromUtf8(argv[2])),false,mode);
        return 0;
    }
    if(argc==4){
        constexpr std::pair<std::string_view,OrdinaryAudition> cases[]{
            {"ordinary-preview-reset",OrdinaryAudition::ResetControllers},
            {"ordinary-preview-all-notes-off",OrdinaryAudition::AllNotesOff},
            {"ordinary-preview-damper-all-notes-off",OrdinaryAudition::DamperAllNotesOff},
            {"ordinary-score-waiting-cc",OrdinaryAudition::ScoreWaitingCc},
            {"ordinary-score-boundary-cc",OrdinaryAudition::ScoreBoundaryCc}
        };
        for(const auto &[name,mode]:cases)if(name==argv[3]){
            verifyActivationOnlySourceLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                              std::filesystem::absolute(pathFromUtf8(argv[2])),false,mode);
            return 0;
        }
    }
    check(argc==3,"Runtime-latency VST3 fixture and worker executable required");
#ifdef _WIN64
    verifyDirectVst3ModuleLifetime(std::filesystem::absolute(pathFromUtf8(argv[1])));
#endif
#ifdef _WIN32
    verifyStoppedPendingStateCapture(std::filesystem::absolute(pathFromUtf8(argv[1])));
#endif
    verifyMixerLatencyEditRelease(std::filesystem::absolute(pathFromUtf8(argv[1])));
    verifyInsertReusesLiveBusPadding(std::filesystem::absolute(pathFromUtf8(argv[1])),{});
    verifyInsertReusesLiveBusPadding(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                    std::filesystem::absolute(pathFromUtf8(argv[2])));
    verifyPreparedOriginLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                std::filesystem::absolute(pathFromUtf8(argv[2])));
    verifyPreparedOriginLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                std::filesystem::absolute(pathFromUtf8(argv[2])),true);
    verifyPreparedOriginLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                std::filesystem::absolute(pathFromUtf8(argv[2])),false,true);
    verifyPreparedOriginLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                std::filesystem::absolute(pathFromUtf8(argv[2])),false,true,OriginPedals::Damper);
#ifdef _WIN32
    verifyPreparedLatencyBudget(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                std::filesystem::absolute(pathFromUtf8(argv[2])));
#endif
    verifyActivationOnlySourceLatency(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                      std::filesystem::absolute(pathFromUtf8(argv[2])));
    verifyTransportSamplePosition(argv[1],argv[2]);
    auto source=makePlugin(argv[1],48000,0,{});check(source->latencyFrames()==64,"Initial latency differs");
    std::array<float,512> pcm{};
    source->render(pcm.data(),256);source->mainThreadTick();
    check(!source->takeProcessingError() && source->takeRestartRequest(),"Controller latency notification missing or became a processing error");
    check(source->latencyFrames()==64 && !source->takeRestartRequest(),"Latency changed before reactivation or notification was not coalesced");
    check(!source->refreshStoppedMetadata(),"Processing component allowed a control-owner reactivation");
    for(unsigned block=0;block<4;++block){
        pcm.fill(1);source->render(pcm.data(),256);
        check(std::all_of(pcm.begin(),pcm.end(),[](float x){return x==0;}),"Old VST3 DSP continued after latency notification");
        pcm.fill(1);check(source->copyOutputBus(0,pcm.data(),256),"Suspended output was not a valid bus");
        check(std::all_of(pcm.begin(),pcm.end(),[](float x){return x==0;}),"Suspended VST3 output retained stale samples");
        check(!source->takeProcessingError(),"Suspension became a processing error");
    }
    source->stopProcessing();bool wrongOwner=true;std::thread wrongThread([&]{wrongOwner=source->refreshStoppedMetadata();});wrongThread.join();
    check(!wrongOwner,"Non-owner thread reactivated the component");
    check(source->refreshStoppedMetadata(),"Stopped latency refresh did not reactivate the component");
    check(source->latencyFrames()==128,"Reactivated component retained its old latency");
    pcm.fill(0);source->render(pcm.data(),256);
    for(unsigned i=0;i<128;++i)check(pcm[2*i]==0 && pcm[2*i+1]==0,"In-place reactivation did not reset the latency ring");
    check(std::abs(pcm[256])>1e-5,"In-place reactivation produced no delayed audio");
    source->stopProcessing();const auto state=capturePluginState(*source);
#ifdef _WIN32
    verifyProcessingHandoff(argv[1],state);
#endif
    auto restored=makePlugin(argv[1],48000,0,state);check(restored->latencyFrames()==128,"Restored state lost latency");
    check(restored->noteOn(72,431,.8),"Restored note rejected");pcm.fill(0);restored->render(pcm.data(),256);
    for(unsigned i=0;i<128;++i)check(pcm[2*i]==0 && pcm[2*i+1]==0,"Restored DSP latency shorter than declared");
    check(std::abs(pcm[256])>1e-5 && std::abs(pcm[257])>1e-5,"Restored DSP latency longer than declared or output silent");
    restored->mainThreadTick();check(!restored->takeRestartRequest() && !restored->takeProcessingError(),"Restored fixture restarted again");restored->stopProcessing();
    for(double fault:{.75,1.}){
    auto rejected=makePlugin(argv[1],48000,0,{});check(rejected->setLiveParameter(1004,fault),"Activation-failure fixture edit rejected");
    rejected->render(pcm.data(),256);rejected->mainThreadTick();check(rejected->takeRestartRequest(),"Activation-failure fixture did not request reactivation");
    rejected->stopProcessing();check(!rejected->refreshStoppedMetadata(),"Rejected activation was reported as ready");
    pcm.fill(1);rejected->render(pcm.data(),256);check(rejected->takeProcessingError(),"Inactive failed candidate did not fail closed");
    check(std::all_of(pcm.begin(),pcm.end(),[](float x){return x==0;}),"Rejected activation emitted audio");
    check(!rejected->refreshStoppedMetadata(),"Faulted candidate resumed metadata negotiation");
    }
    const auto path=std::filesystem::absolute(pathFromUtf8(argv[1]));
    const auto worker=std::filesystem::absolute(pathFromUtf8(argv[2]));
    verifyExpiredVst3Receiver(path,state);
    verifyPausedInsertRestartPrefix(path,worker);
    const auto verifyPendingValue=[&](const std::string &snapshot,double value){
        auto replacement=makePlugin(path,48000,0,snapshot);
        replacement->render(pcm.data(),256);
        check(!replacement->takeProcessingError() && !replacement->takeRestartRequest(),
              "Replacement failed with pending edit snapshot");
        check(replacement->copyOutputBus(0,pcm.data(),256) &&
              std::abs(double(pcm.back())-(.025+.02*value))<2e-6,
              "The restored controller showed the edit but the replacement DSP did not receive it");
        replacement->stopProcessing();
    };
    for(const bool earlyFlush:{false,true}){
        auto ordered=makePlugin(path,48000,0,state);
        ordered->render(pcm.data(),256);
        check(!ordered->takeProcessingError() && !ordered->takeRestartRequest(),"Ordered VST3 fixture did not stabilize");
        if(earlyFlush)check(ordered->setAutomationParameter(1006,.78125),"Preceding VST3 parameter was rejected");
        const std::array<MidiParameterValue,2> commands{{{1006,earlyFlush?1.:.78125},{1006,.625}}};
        check(ordered->sendMidiParameterBatch(commands) && ordered->noteOn(81,431,.8),
              "Could not queue VST3 ordered CC and its subsequent note");
        pcm.fill(1);
        ordered->render(pcm.data(),256);
        check(!ordered->takeProcessingError() && ordered->processingSuspendedForRestart() &&
              ordered->takeRestartRequest() && !ordered->completedAudioBeforeRestart() &&
              ordered->restartRenderPrefix()==0 &&
              std::all_of(pcm.begin(),pcm.end(),[](float value){return value==0.f;}),
              "VST3 rendered audio on an I/O layout invalidated by a zero-length flush");
        for(std::size_t bus=0;bus<ordered->outputBusCount();++bus){
            check(ordered->copyOutputBus(bus,pcm.data(),256) &&
                  std::all_of(pcm.begin(),pcm.end(),[](float value){return value==0.f;}),
                  "VST3 zero-length restart leaked an old bus");
        }
        ordered->stopProcessing();
        ordered->setParameter(2030,.625);
        verifyPendingValue(captureRestartingPluginState(*ordered,true),.625);

        PluginWorkerAudioClient client(worker,path,48000,0,5000,state);
        PluginRenderPipeline pipeline(client);
        auto request=std::make_unique<worker::Wire>();
        request->frames=256;
        for(unsigned i=0;i<4;++i){
            request->projectFrame=i*request->frames;
            check(pipeline.processPreparing(*request,pcm.data()),"Isolated VST3 flush fixture did not prime");
        }
        constexpr unsigned restartAt=96;
        request->projectFrame=4*request->frames;
        check(client.requestParameter(2030,.375,1),"Could not publish the pending worker edit");
        request->eventCount=3;
        request->events[0]={1006,earlyFlush?5u:11u,restartAt,.78125,0};
        request->events[1]={1006,11,restartAt,1.,0};
        request->events[2]={2030,8,restartAt,.375,0,1};
        check(pipeline.processPreparing(*request,pcm.data()) && client.restartPending(),
              "Isolated VST3 flush restart was treated as a processing fault");
        unsigned preserved=0;
        std::array<float,512> main{};
        for(;;){
            const auto available=pipeline.takeRestartAudio(pcm.data(),256);
            if(!available)break;
            check(available<=256 && pipeline.copyOutputBus(0,main.data(),int(available)) &&
                  std::all_of(main.begin(),main.begin()+2*available,[](float value){return std::abs(value)>.001f;}),
                  "Ordered VST3 restart lost earlier queued output");
            preserved+=available;
            check(preserved<=pipeline.latencyFrames(),"Isolated VST3 drain reopened the gap");
            if(available<256)break;
        }
        const auto pending=client.pendingParameterValues();
        check(pending.size()==1 && pending.front().id==2030 && pending.front().value==.375,
              "Worker acknowledged a queued edit that never reached the suspended processor");
        check(preserved==pipeline.latencyFrames()-request->frames+restartAt &&
              !pipeline.takeRestartAudio(pcm.data(),256),
              "Isolated VST3 drain crossed the zero-length flush boundary");
        client.setParameter(2030,.5); // Worker control owner, with its processor already stopped.
        verifyPendingValue(client.saveProjectState(true),.5);
        std::cout<<"PASS VST3 ordered flush restart early="<<earlyFlush<<" preserved="<<preserved<<'\n';
    }
    {
        auto proxy=makeRemotePlugin(worker,path,48000,0,state);
        proxy->setOfflineRender(true);
        for(unsigned i=0;i<4;++i)proxy->render(pcm.data(),256);
        const MidiParameterValue trigger{1006,.78125};
        check(proxy->sendMidiParameterBatch({&trigger,1}),"Could not arm proxy I/O restart");
        proxy->render(pcm.data(),256);
        check(!proxy->takeProcessingError() && proxy->takeRestartRequest() &&
              proxy->setLiveParameter(2030,.875),"Proxy did not accept an edit during handoff");
        verifyPendingValue(captureRestartingPluginState(*proxy,true),.875);
        std::cout<<"PASS VST3 pending GUI edit reached DSP from native, worker, and parent snapshots\n";
    }
    auto expressionSeed=makePlugin(path,48000,0,state);
    check(expressionSeed->setAutomationParameter(1012,.3125),"VST3 expression fixture state edit rejected");
    expressionSeed->render(pcm.data(),256);
    check(!expressionSeed->takeProcessingError(),"VST3 expression fixture state edit failed");
    expressionSeed->stopProcessing();
    const auto remappedExpressionState=capturePluginState(*expressionSeed);
    expressionSeed.reset();
    for(const bool isolated:{false,true}){
        for(const unsigned channel:{0u,11u}){
            const auto &expressionState=channel==11?remappedExpressionState:state;
            auto expressive=isolated?makeRemotePlugin(worker,path,48000,0,expressionState)
                                    :makePlugin(path,48000,0,expressionState);
            expressive->setOfflineRender(true);
            check(expressive->supportsPressure() && expressive->supportsBrightness() &&
                  !expressive->supportsLivePitch(),"VST3 expression capability mismatch");
            auto sample=[&]{
                for(unsigned block=0;block<8;++block){
                    expressive->render(pcm.data(),256);
                    check(!expressive->takeProcessingError(),"VST3 expressive note processing failed");
                }
                check(!expressive->takeRestartRequest(),"VST3 expressive note unexpectedly restarted");
                // The fixture also sends scaled copies to its auxiliary buses.
                check(expressive->copyOutputBus(0,pcm.data(),256),"VST3 expression fixture main bus unavailable");
                return pcm.back();
            };
            check(expressive->noteOnMidiChannel(1,440,.25,channel),"VST3 first same-key note rejected");
            const auto firstOnly=sample();
            check(expressive->noteOnMidiChannel(2,442,.5,channel),"VST3 second same-key note rejected");
            const auto both=sample();
            check(!expressive->setPressure(3,.25) && !expressive->setBrightness(2,1.1) &&
                  !expressive->setPressure(2,std::numeric_limits<double>::quiet_NaN()),
                  "VST3 accepted an invalid note expression");
            check(expressive->setPressure(2,.25),"VST3 physical pressure rejected");
            const auto pressure=sample();
            check(std::abs(pressure-both-.02*.35*.5)<1e-6,"VST3 pressure targeted the wrong voice or range");
            check(expressive->setBrightness(2,.75),"VST3 brightness rejected");
            const auto brightness=channel==11?.625:.75;
            const auto modulated=sample();
            check(std::abs(modulated-pressure-.04*brightness*.5)<1e-6,
                  "VST3 brightness targeted the wrong voice, type or range");
            expressive->noteOff(2);
            check(!expressive->setPressure(2,.5) && expressive->isNoteHeld(1) &&
                  std::abs(sample()-firstOnly)<1e-6,"VST3 expression affected the other same-key note");
            check(expressive->noteOnMidiChannel(3,442,.5,channel) &&
                  expressive->setPressure(3,.25) && expressive->setBrightness(3,.75) &&
                  std::abs(sample()-modulated)<1e-6,"VST3 initial expression arrived before Note On");
        }
    }
    {
        auto remapped=makePlugin(path,48000,0,state);
        check(remapped->noteOnMidiChannel(1,440,.5,11),"VST3 expression refresh note rejected");
        auto renderMainBus=[&]{
            remapped->render(pcm.data(),256);
            check(!remapped->takeProcessingError() && remapped->copyOutputBus(0,pcm.data(),256),
                  "VST3 expression refresh main bus unavailable");
            return pcm.back();
        };
        const auto unmodulated=renderMainBus();
        check(remapped->setPressure(1,.75),"VST3 pressure rejected before mapping refresh");
        remapped->setParameter(1012,.3125);
        check(remapped->takeRestartRequest() && !remapped->setBrightness(1,.75),
              "VST3 accepted expression after its mapping was invalidated");
        check(std::abs(renderMainBus()-unmodulated)<1e-6,
              "VST3 delivered queued pressure to the invalidated mapping");
        remapped->noteOff(1);
        remapped->render(pcm.data(),256);
        remapped->stopProcessing();
        check(remapped->refreshStoppedMetadata() && remapped->noteOnMidiChannel(2,440,.5,11) &&
              remapped->setPressure(2,.25),"VST3 did not adopt refreshed pressure mapping");
        check(std::abs(renderMainBus()-unmodulated-.02*.35*.5)<1e-6,
              "VST3 pressure failed after stopped mapping refresh");
    }
    std::cout<<"PASS VST3 same-key pressure, brightness, restored and changed mappings\n";
    verifyProjectNoteExpression(path,worker,remappedExpressionState);
#ifdef _WIN32
    {
        // Hold the fixture until a second request is queued. Then hold the
        // dispatcher after the real restart reply but before it retires that request.
        const auto name=L"Local\\Centweave.Vst3Restart."+std::to_wstring(GetCurrentProcessId());
        const auto event=CreateEventW(nullptr,TRUE,FALSE,name.c_str());
        check(event,"Could not create VST3 restart gate");
        struct Gate {
            HANDLE event;
            ~Gate(){CloseHandle(event);}
        } gate{event};
        auto makeWorker=[&]{
            check(SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_GATE",name.c_str()),
                  "Could not set VST3 restart gate");
            struct ClearGateName {
                ~ClearGateName(){SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_GATE",nullptr);}
            } clearGateName;
            return std::make_unique<PluginWorkerAudioClient>(worker,path,48000,0,5000,state);
        };
        auto client=makeWorker();
        PluginRenderPipeline bridge(*client,1024);
        static std::atomic<bool> restartSignalled{false}, releaseDispatcher{false};
        struct Release {
            HANDLE event;
            ~Release(){
                SetEvent(event);
                releaseDispatcher.store(true,std::memory_order_release);
                releaseDispatcher.notify_one();
                setPluginRestartWakeup(nullptr);
            }
        } release{event};
        setPluginRestartWakeup([]() noexcept{
            restartSignalled.store(true,std::memory_order_release);
            releaseDispatcher.wait(false,std::memory_order_acquire);
        });
        auto request=std::make_unique<worker::Wire>();
        request->frames=256;
        request->projectFrame=0;
        check(bridge.processPreparing(*request,pcm.data()),"Could not prime the paused restart fixture");
        request->projectFrame=256;
        request->eventCount=2;
        request->events[0]={1005,5,0,.96875,0};
        request->events[1]={1005,5,192,0,0};
        check(bridge.process(*request,pcm.data()),"Could not submit the gated restart packet");
        request->projectFrame=512;
        request->eventCount=0;
        check(bridge.process(*request,pcm.data()) && bridge.diagnostics().submitted==3,
              "Could not reserve a local packet behind the restart");
        check(SetEvent(event),"Could not release the worker's DSP");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(4);
        while(!restartSignalled.load(std::memory_order_acquire) && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(restartSignalled.load(std::memory_order_acquire) && client->restartPending() &&
              bridge.completedJobs()==2,"Dispatcher did not hold the queued packet behind the valid reply");
        check(bridge.waitForRestartSnapshot(20) && !client->saveProjectState(true).empty(),
              "Snapshot waited for a local packet that could never reach the worker");
        check(bridge.completedJobs()==2,"Snapshot required the dispatcher to retire the local packet");
        check(bridge.takeRestartAudio(pcm.data(),256)==256 && bridge.takeRestartAudio(pcm.data(),256)==256 &&
              bridge.takeRestartAudio(pcm.data(),256)==192 && std::abs(pcm[382])>1e-6f &&
              !bridge.takeRestartAudio(pcm.data(),256),
              "Snapshot handoff lost valid PCM or extended the captured prefix");
        std::cout<<"PASS restart snapshot with local queue still pending: 192 valid frames"<<std::endl;
    }
#endif
    {
        PluginWorkerAudioClient client(worker,path,48000,0,5000,state);
        auto request=std::make_unique<worker::RenderRequest>();
        request->frames=256;
        request->eventCount=2;
        request->events[0]={1005,5,0,.9375,0};
        request->events[1]={1005,5,192,0,0};
        check(client.submit(*request),"Restart audio packet rejected");
        std::uint32_t active=0;
        auto result=PluginWorkerAudioClient::Result::Pending;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(result==PluginWorkerAudioClient::Result::Pending && std::chrono::steady_clock::now()<deadline)
            result=client.wait(pcm.data(),active,5);
        check(result==PluginWorkerAudioClient::Result::Ready && client.takeRestartRequest() &&
              client.renderedFrames()==192,"Worker dropped the completed segment that requested restart");
        std::array<float,512> bus{};
        for(unsigned i=0;i<3;++i){
            check(client.copyOutputBus(i,bus.data(),256) && std::abs(bus[300])>1e-6 &&
                  std::all_of(bus.begin()+384,bus.end(),[](float v){return v==0;}),
                  "Worker lost a completed bus or published an unprocessed suffix");
        }
    }
    {
        PluginWorkerAudioClient client(worker,path,48000,0,5000,state);
        PluginRenderPipeline pipeline(client);
        auto request=std::make_unique<worker::Wire>();
        request->frames=256;
        check(pipeline.processPreparing(*request,pcm.data()),"Could not prime restart bridge");
        request->projectFrame=256;
        request->eventCount=2;
        request->events[0]={1005,5,0,.9375,0};
        request->events[1]={1005,5,192,0,0};
        check(pipeline.processPreparing(*request,pcm.data()) && client.restartPending(),
              "Restart request did not reach the bridge");
        request->eventCount=0;
        request->projectFrame=512;
        const auto submitted=pipeline.diagnostics().submitted;
        check(pipeline.process(*request,pcm.data()) && pipeline.lastRenderPrefix()==256 &&
              pipeline.processingSuspendedForRestart(),
              "Bridge lost the complete interval or its restart state");
        check(pipeline.diagnostics().submitted==submitted,
              "Suspended bridge published an unnecessary packet");
        std::array<float,512> main{},aux{};
        const auto checkAuxiliaryPrefix=[&](unsigned frames){
            check(pipeline.copyOutputBus(0,main.data(),int(frames)) &&
                  std::abs(main[2*frames-1])>1e-6f,"Isolated restart reference bus was silent");
            check(client.outputBusInfo().size()==3,"Isolated restart fixture lost its two auxiliaries");
            for(unsigned bus=1;bus<3;++bus){
                check(pipeline.copyOutputBus(bus,aux.data(),int(frames)),"Isolated restart auxiliary bus missing");
                const float gain=bus==1?.5f:-.25f;
                for(unsigned i=0;i<2*frames;++i)
                    check(std::abs(aux[i]-gain*main[i])<1e-7f,
                          "Isolated restart auxiliary audio changed routing or sample alignment");
            }
        };
        checkAuxiliaryPrefix(256);
        check(pipeline.waitForRestartSnapshot() && !client.saveProjectState().empty(),
              "Worker snapshot could not be captured before draining the rest of the audio");
        checkAuxiliaryPrefix(256); // Worker capture must not reset the audio owner's bus extent.
        request->projectFrame=768;
        pcm.fill(0);
        std::barrier startDrain(2);
        unsigned drained=0;
        std::jthread audio([&]{
            startDrain.arrive_and_wait();
            drained=pipeline.takeRestartAudio(pcm.data(),256);
        });
        startDrain.arrive_and_wait();
        const auto simultaneousSnapshot=client.saveProjectState();
        audio.join();
        check(!simultaneousSnapshot.empty() && drained==192,
              "Concurrent snapshot disrupted the restart audio boundary");
        check(std::abs(pcm[382])>1e-6f &&
              std::all_of(pcm.begin()+384,pcm.end(),[](float sample){return sample==0;}),
              "Restart bridge lost PCM or emitted unavailable samples");
        checkAuxiliaryPrefix(192);
        for(std::size_t bus=0;bus<client.outputBusInfo().size();++bus){
            std::array<float,512> page{};
            check(pipeline.copyOutputBus(bus,page.data(),192) && std::abs(page[382])>1e-6f &&
                  !pipeline.copyOutputBus(bus,page.data(),193),"Bridge drain published an invalid bus extent");
        }
        check(pipeline.takeRestartAudio(pcm.data(),256)==0 &&
              !pipeline.copyOutputBus(0,pcm.data(),1),"Bridge drain skipped the gap or retained its bus extent");
        request->projectFrame=960;
        pcm.fill(1);
        check(pipeline.process(*request,pcm.data()) && pipeline.lastRenderPrefix()==0 &&
              std::all_of(pcm.begin(),pcm.end(),[](float sample){return sample==0;}),
              "Normal bridge render resumed a retired audio interval");
        check(pipeline.drainForSnapshot() && pipeline.diagnostics().submitted==submitted &&
              !client.saveProjectState().empty(),
              "Restart snapshot did not drain the original packets without publishing new work");
    }
    {
        PluginWorkerAudioClient client(worker,path,48000,0,5000,state);
        PluginRenderPipeline pipeline(client);
        auto request=std::make_unique<worker::Wire>();
        request->frames=256;
        request->eventCount=2;
        request->events[0]={1005,5,0,.9375,0};
        request->events[1]={1005,5,192,0,0};
        check(pipeline.processPreparing(*request,pcm.data()) && client.restartPending(),
              "Startup restart was not published");
        std::array<float,512> page{};
        pcm.fill(1);
        check(pipeline.takeRestartAudio(pcm.data(),256)==256 &&
              pipeline.copyOutputBus(0,page.data(),256) &&
              std::all_of(pcm.begin(),pcm.end(),[](float sample){return sample==0;}) &&
              std::all_of(page.begin(),page.end(),[](float sample){return sample==0;}),
              "Startup padding closed the restart drain before queued audio was due");
        check(pipeline.takeRestartAudio(pcm.data(),256)==192 &&
              pipeline.copyOutputBus(0,page.data(),192) && std::abs(pcm[383])>1e-6 &&
              std::abs(page[383])>1e-6 && !pipeline.takeRestartAudio(pcm.data(),256),
              "Startup restart lost completed audio or crossed its first gap");
    }
    {
        auto isolated=makeRemotePlugin(worker,path,48000,0,state);
        isolated->setOfflineRender(true);
        for(unsigned block=0;block<4;++block)isolated->render(pcm.data(),256);
        check(isolated->setAutomationParameter(1005,.9375),"Offline bridge restart command rejected");
        isolated->render(pcm.data(),256);
        check(isolated->processingSuspendedForRestart() && isolated->restartRenderPrefix()==256,
              "Offline bridge lost audio already due in the restart block");
        std::array<float,512> page{};
        isolated->render(pcm.data(),256);
        check(isolated->restartRenderPrefix()==256 && std::abs(pcm.back())>1e-6,
              "Offline render did not consume queued restart audio");
        check(isolated->copyOutputBus(0,page.data(),256) && std::abs(page.back())>1e-6,
              "Offline render did not publish queued bus audio");
        check(!captureRestartingPluginState(*isolated,true).empty() &&
              isolated->copyOutputBus(0,page.data(),256) && std::abs(page.back())>1e-6,
              "Offline restart snapshot invalidated the render owner's bus extent");
        std::barrier startDrain(2);
        unsigned drained=0;
        std::jthread audio([&]{
            startDrain.arrive_and_wait();
            drained=isolated->takeRestartAudio(pcm.data(),192);
        });
        startDrain.arrive_and_wait();
        const auto snapshot=captureRestartingPluginState(*isolated,true);
        audio.join();
        check(!snapshot.empty() && drained==192 &&
              isolated->copyOutputBus(0,page.data(),192) && std::abs(page[383])>1e-6,
              "Offline drain lost queued bus audio after normal render");
        isolated->render(pcm.data(),256);
        check(isolated->restartRenderPrefix()==64 && isolated->copyOutputBus(0,page.data(),256) &&
              std::abs(page[127])>1e-6 &&
              std::all_of(page.begin()+128,page.end(),[](float sample){return sample==0;}) &&
              std::all_of(pcm.begin()+128,pcm.end(),[](float sample){return sample==0;}),
              "Offline render did not zero the suffix after restart audio ran out");
        check(!isolated->takeRestartAudio(pcm.data(),256) && !isolated->takeProcessingError(),
              "Offline bridge replayed beyond its queued restart audio");
    }
    {
        auto document=demoDocument();
        auto &track=document.channels.front();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,path.parent_path(),48000,true);
        engine->process(pcm.data(),256);
        engine->mainThreadTick();
        check(engine->instrument(0)->processingSuspendedForRestart() &&
              engine->requestSourceQuiescence(0),"Monitoring fixture could not request source quiescence");
        PlaybackCursorEngineTestAccess::setInputOnlyWithoutReset(*engine);
        engine->process(pcm.data(),256);
        check(engine->sourceReadyForRestartCapture(0) && !engine->takePluginProcessingError(),
              "Input-only rendering blocked restart capture waiting for a skipped source");
    }
    {
        auto document=demoDocument();
        auto &track=document.channels.front();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pluginState=state;
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,path.parent_path(),48000,true,worker,1280);
        for(unsigned block=0;block<8;++block)engine->process(pcm.data(),256);
        check(engine->instrument(0)->setAutomationParameter(1005,.9375),
              "Could not trigger DSP restart with queued source audio");
        engine->process(pcm.data(),256);
        engine->mainThreadTick();
        check(engine->requestSourceQuiescence(0),"Could not quiesce the isolated source");
        engine->process(pcm.data(),64);
        auto target=document;
        check(engine->sourceReadyForRestartCapture(0) && engine->queueSourceRestart(document,target,0),
              "Could not queue replacement while old source audio was pending");
        const auto boundary=engine->position();
        const auto generation=engine->playbackGeneration();
        pcm.fill(0.f);
        engine->process(pcm.data(),64);
        check(engine->latencyFrames()==1408 && engine->position()==boundary+64 &&
              engine->playbackGeneration()==generation && !engine->takePluginProcessingError() &&
              std::any_of(pcm.begin(),pcm.begin()+128,[](float sample){return std::abs(sample)>1e-6f;}),
              "Replacement did not adopt while preserving the old source's queued audio");
        engine->stopProcessing();
    }

    for(const bool isolated:{false,true}){
        auto document=demoDocument();
        auto &track=document.channels.front();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pluginState=state;
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,path.parent_path(),48000,false,isolated?worker:std::filesystem::path{},1280);
        const auto generation=engine->playbackGeneration();
        const auto advance=[&]{
            engine->process(pcm.data(),256);
            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(5));
            check(!engine->takePluginProcessingError(),"Callback-owned restart failed during rendering");
        };
        for(unsigned i=0;i<8;++i)advance();
        auto *previous=engine->instrument(0);
        check(!previous->processingSuspendedForRestart(),"Callback-owned restart fixture already suspended");
        check(previous->setAutomationParameter(1005,.9375),"Could not request IO rescan from the DSP");
        // Do not tick the control owner, take the notice or request quiescence
        // until the audio owner has stopped accessing the old DSP.
        for(unsigned i=0;i<6 && !engine->sourceReadyForRestartCapture(0);++i)advance();
        const auto early=engine->sourceReadyForRestartCapture(0);
        std::cout<<"RESTART_EARLY_ACK isolated="<<isolated<<" suspended="
                 <<previous->processingSuspendedForRestart()<<" captureReady="<<early
                 <<" at="<<engine->capturePosition()<<std::endl;
        check(previous->processingSuspendedForRestart() && early,
              "Audio callback did not acknowledge its own restart before control polling");
        engine->mainThreadTick();
        check(engine->takePluginRestartRequests().sources==1 && engine->requestSourceQuiescence(0),
              "The control owner could not claim the previously acknowledged source");
        AudioEngine::SourceRestartTiming timing;
        auto target=document;
        const auto before=engine->capturePosition();
        check(engine->queueSourceRestart(document,target,0,&timing) &&
              timing.requestFrame==timing.quiescedFrame && timing.quiescedFrame==before,
              "Request needed an additional callback before state capture");
        advance();
        check(engine->sourceRestartAdoptedFrame()==before &&
              engine->playbackGeneration()==generation && engine->capturePosition()==before+256,
              "The very next callback could not adopt the prepared source");
        if(isolated)
            check(std::any_of(pcm.begin(),pcm.end(),[](float v){return std::abs(v)>1e-6f;}),
                  "Early restart discarded the old isolation bridge output");
        engine->stopProcessing();
    }
    verifyDirectRestartLateEdit(path);
    verifyRepeatedIsolatedRestart(path,worker,state,2);
    {
        auto document=demoDocument();
        document.patterns.front().notes.clear();
        document.channels.front().asset.clear();
        // Use an unloaded built-in source so only the Insert needs isolation.
        document.channels.front().kind="sampler";
        PluginSlot slot;
        slot.id=newId();
        slot.asset=pathToUtf8(path);
        slot.state=state;
        document.mixer.front().effects.push_back(slot);
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,path.parent_path(),48000,false,worker,1280);
        const auto generation=engine->playbackGeneration();
        const auto advance=[&]{
            engine->process(pcm.data(),256);
            engine->mainThreadTick();
            check(engine->playbackGeneration()==generation && !engine->takePluginProcessingError(),
                  "Insert-only restart interrupted realtime playback");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        };
        for(unsigned i=0;i<8;++i)advance();
        for(unsigned restart=0;restart<2;++restart){
            auto *previous=engine->effect(0,0);
            check(previous->setAutomationParameter(1005,.9375),"Could not trigger isolated Insert restart");
            for(unsigned i=0;i<24 && !previous->processingSuspendedForRestart();++i)advance();
            check(engine->requestEffectQuiescence(0,0),"Could not quiesce isolated Insert");
            for(unsigned i=0;i<24 && !engine->effectReadyForRestartCapture(0,0);++i)advance();
            check(engine->effectReadyForRestartCapture(0,0),"Isolated Insert never drained its wet output");
            slot.state=captureRestartingPluginState(*previous,true);
            check(engine->queueEffectReplacement(0,0,slot),"Could not queue isolated Insert replacement");
            advance();
            check(engine->effect(0,0)==previous,"Isolated Insert discarded a full wet callback before adoption");
            for(unsigned i=0;i<24 && engine->effect(0,0)==previous;++i)advance();
            auto *current=engine->effect(0,0);
            const auto timing=isolatedStartupTiming(*current);
            check(current!=previous && timing.launchMs==0 && timing.pluginMs>0,
                  "Insert-only project consumed a cold worker");
            for(unsigned i=0;i<8;++i)advance();
        }
        engine->stopProcessing();
        std::cout<<"PASS Insert-only project uses replenished standby on two live restarts\n";
    }
    verifyActivationOnlyInsertLatency(path,worker);
    for(const bool isolated:{false,true}){
        auto saturated=isolated?makeRemotePlugin(worker,path,48000,0,state):makePlugin(path,48000,0,state);
        const MidiControlAddress address{77,11};
        check(saturated->noteOnWithMidi(1,440,.8,address),"Restored gate fixture rejected first note");
        check(saturated->restoreMidiNoteState(1,true,false) && !saturated->isNoteHeld(1),
              "An accepted restored Note Off left its key active");
        for(std::uint64_t id=2;id<=511;++id){
            check(saturated->noteOnWithMidi(id,440,.8,address),"Cannot fill Note Off queue fixture");
            saturated->noteOff(id);
        }
        check(saturated->noteOnWithMidi(512,440,.8,address) &&
              saturated->noteOnWithMidi(513,440,.8,address),"Cannot fill final Note Off slots");
        check(!saturated->restoreMidiNoteState(512,true,false) && saturated->isNoteHeld(512),
              "A rejected restored Note Off was reported as successful");
    }
    for(const bool editMapped:{false,true}){
        auto mapped=makeRemotePlugin(worker,path,48000,0,state);
        mapped->setOfflineRender(true);
        mapped->setMidiControlPreparation(false);
        const auto mapping=mapped->midiParameterMap();
        check(mapping && mapping->at(11).at(7).id==1011,"Restart fixture has no mapped project controller");
        const double projectCc=editMapped?.2:mapping->at(11).at(7).value;
        if(editMapped)mapped->setParameter(1011,projectCc);
        check(mapped->controlChange({77,11},7,111),"Restart fixture could not play mapped CC");
        for(unsigned block=0;block<5;++block)mapped->render(pcm.data(),256);
        check(std::abs(mapped->parameters()[11].value-111./127)<1e-12,"Mapped CC was not performed before restart");
        check(mapped->setLiveParameter(1002,.75),"Restart fixture could not change plugin latency");
        bool requested=false;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        do{
            mapped->render(pcm.data(),256);mapped->mainThreadTick();
            requested=mapped->takeRestartRequest();
            if(!requested)std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }while(!requested && std::chrono::steady_clock::now()<deadline);
        check(requested && !mapped->takeProcessingError(),"Mapped fixture did not request a clean restart");
        const auto restartState=captureRestartingPluginState(*mapped);
        auto reopened=makeRemotePlugin(worker,path,48000,0,restartState);
        const auto next=reopened->midiParameterMap();
        check(next && std::abs(next->at(11).at(7).value-projectCc)<1e-12 &&
              std::abs(next->at(2).at(7).value-.75)<1e-12 && reopened->latencyFrames()==576,
              "Restart lost plugin latency or confused project CC and performed CC");
    }
    std::cout<<"PASS isolated VST3 restart retains mapped project defaults and explicit mapped edits across performed CC\n";
    for(const auto &workerPath:{std::filesystem::path{},worker}){
        auto named=workerPath.empty()?makePlugin(path,48000,0,state):makeRemotePlugin(workerPath,path,48000,0,state);
        named->setOfflineRender(true);
        check(named->noteOn(42,431,.8),"VST3 bus rename fixture note rejected");
        for(unsigned block=0;block<4;++block)named->render(pcm.data(),256);
        const auto originalOutputs=named->outputBusInfo();
        const auto originalInputs=named->inputBusInfo();
        const auto latency=named->latencyFrames();
        for(const bool rename:{true,false}){
            check(named->setLiveParameter(1003,rename?.5:0.),"VST3 bus name edit rejected");
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            bool updated=false;
            do{
                named->render(pcm.data(),256);named->mainThreadTick();
                check(!named->takeProcessingError() && !named->takeRestartRequest() && named->latencyFrames()==latency,
                      "VST3 title change requested a rebuild");
                check(std::any_of(pcm.begin(),pcm.end(),[](float sample){return std::abs(sample)>1e-6;}),
                      "VST3 title change interrupted the held note");
                const auto outputs=named->outputBusInfo(),inputs=named->inputBusInfo();
                check(outputs.size()==originalOutputs.size() && inputs.size()==originalInputs.size() &&
                      outputs[1].channels==originalOutputs[1].channels && inputs[1].main==originalInputs[1].main,
                      "VST3 title change changed the published layout");
                updated=outputs[1].name==(rename?pathToUtf8(std::filesystem::path(std::u16string(100,char16_t(0x97f3)))):originalOutputs[1].name) &&
                        inputs[0].name==(rename?"Renamed input":originalInputs[0].name);
                if(!updated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }while(!updated && std::chrono::steady_clock::now()<deadline);
            check(updated,"VST3 bus titles did not reach the host");
        }
        for(const double change:{.875,1.}){
            auto changed=workerPath.empty()?makePlugin(path,48000,0,state):makeRemotePlugin(workerPath,path,48000,0,state);
            changed->setOfflineRender(true);
            check(changed->setLiveParameter(1003,change),"VST3 mislabeled layout change fixture rejected");
            bool layoutRestart=false;
            const auto layoutDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            do{
                changed->render(pcm.data(),256);changed->mainThreadTick();
                layoutRestart=changed->takeRestartRequest();
                if(!layoutRestart)std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }while(!layoutRestart && std::chrono::steady_clock::now()<layoutDeadline);
            check(layoutRestart && changed->inputBusInfo()[1].channels==originalInputs[1].channels &&
                  changed->inputBusInfo()[0].name==originalInputs[0].name &&
                  changed->outputBusInfo()[1].name==originalOutputs[1].name,
                  "VST3 title refresh published a layout change");
        }
        named->stopProcessing();
        auto document=demoDocument();
        document.channels[0].kind="vst3";document.channels[0].asset=pathToUtf8(path);
        document.channels[0].pluginState=state;
        auto insertSource=document.channels[0];
        insertSource.id=newId();insertSource.mixer=2;
        document.channels.push_back(insertSource);
        auto insertNote=document.patterns[0].notes.front();
        insertNote.id=newId();insertNote.channelId=insertSource.id;
        document.patterns[0].notes.push_back(insertNote);
        PluginSlot effect;effect.id=newId();effect.asset=pathToUtf8(path);
        effect.inputRoutes={{1,1,false}};
        document.mixer[2].effects.push_back(effect);
        document.automation.push_back({newId(),effect.id,"plugin:1001",true,false,{{newId(),Beat{},.2}}});
        const auto root=path.parent_path();
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,root,48000,true,workerPath);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        bool notified=false;
        do {
            engine->process(pcm.data(),256);engine->mainThreadTick();
            notified=engine->takePluginRestartRequest();
            if(!notified && !workerPath.empty())std::this_thread::sleep_for(std::chrono::milliseconds(6));
        } while(!notified && std::chrono::steady_clock::now()<deadline);
        check(notified,workerPath.empty()?"Native sidechain restart request missing":"Isolated sidechain restart request missing");
        auto dryReference=std::make_unique<AudioEngine>();
        dryReference->prepare(document,root,48000,true,workerPath);
        auto bypassed=document;
        bypassed.mixer[2].effects[0].enabled=false;
        dryReference->updateMix(bypassed);
        auto rerouted=document;
        rerouted.mixer[2].effects[0].inputRoutes[0].source=3;
        check(engine->queuePlaybackUpdate(document,rerouted),"Could not queue a sidechain edit while the effect was suspended");
        std::array<float,512> dry{};
        while(dryReference->position()<engine->position())dryReference->process(dry.data(),256);
        double dryPeak=0;
        for(unsigned block=0;block<8;++block){
            engine->process(pcm.data(),256);
            dryReference->process(dry.data(),256);
            check(!engine->takePluginProcessingError() && !dryReference->takePluginProcessingError(),
                  "Pending effect restart failed the graph");
            if(block>=3)for(std::size_t i=0;i<pcm.size();++i){
                check(std::abs(pcm[i]-dry[i])<1e-7f,"Pending effect restart muted or misaligned the insert signal");
                dryPeak=std::max(dryPeak,std::abs(double(dry[i])));
            }
        }
        check(dryPeak>1e-5 && engine->position()==dryReference->position(),"Dry restart fixture did not exercise continuous audio");
        engine->mainThreadTick();
        check(!engine->playbackUpdatePending() && engine->queuePlaybackUpdate(rerouted,document),
              "Suspended effect left the first sidechain transition permanently busy");
        engine->process(pcm.data(),256);
        engine->mainThreadTick();
        dryReference->stopProcessing();
        engine->stopProcessing();
        auto invalid=document;
        invalid.mixer[2].effects[0].inputRoutes[0].input=3;
        const auto unchanged=invalid;
        bool refused=false;
        try{engine->captureStates(invalid,true);}
        catch(const std::runtime_error &e){refused=std::string_view(e.what()).find("sidechain layout")!=std::string_view::npos;}
        check(refused && invalid==unchanged,"Missing VST3 sidechain changed project state");
        engine->captureStates(document,true);
        check(document.mixer[2].effects[0].inputRoutes==std::vector<PluginInputRoute>{{2,1,false}},
              "VST3 sidechain did not follow the named port");
        {
            auto replacement=document.mixer[2].effects[0];
            check(!engine->queueEffectReplacement(2,0,replacement),"Changed topology bypassed live replacement validation");
            replacement.inputRoutes={{1,1,false}};
            const auto *outgoing=engine->effect(2,0);
            // Restore the same original layout/latency after the restart
            // notification, exercising the callback/control ownership handoff.
            auto seed=makePlugin(path,48000,0,{});
            seed->setParameter(1002,.75);
            replacement.state=capturePluginState(*seed);
            const auto generation=engine->playbackGeneration(), position=engine->position();
            check(engine->requestEffectQuiescence(2,0) && !engine->effectReadyForRestartCapture(2,0),
                  "Insert was marked safe to capture before the callback boundary");
            check(!engine->queueEffectReplacement(2,0,replacement),"Insert replaced before quiescence was acknowledged");
            engine->process(pcm.data(),256);
            check(engine->effectReadyForRestartCapture(2,0) && engine->position()==position+256,
                  "Quiescing Insert did not acknowledge while transport advanced");
            check(!captureRestartingPluginState(*engine->effect(2,0)).empty(),
                  "Quiesced Insert did not provide its restart state");
            const auto unchangedConfiguration=replacement;
            check(!engine->queueEffectReplacement(2,0,replacement,nullptr,true) &&
                  replacement==unchangedConfiguration && engine->effect(2,0)==outgoing &&
                  !engine->effectReplacementPending(),
                  "A repeat with unchanged delay and ports bypassed the restart guard");
            check(engine->queueEffectReplacement(2,0,replacement),"Compatible Insert replacement was rejected");
            check(engine->effect(2,0)==outgoing,"Replacement published before audio boundary");
            engine->process(pcm.data(),256);
            engine->mainThreadTick();
            check(engine->effect(2,0)!=outgoing && engine->position()==position+512 &&
                  engine->playbackGeneration()==generation && !engine->takePluginProcessingError(),
                  "Insert replacement interrupted transport or did not publish");
            for(unsigned block=0;block<8;++block)engine->process(pcm.data(),256);
            check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequest(),
                  "Compatible Insert replacement did not stay active");
            engine->stopProcessing();
        }
        {
            // A step scheduled inside the handoff moves by the same 64
            // frames as the input of the downstream Insert. Render a second
            // graph with the step disabled, to isolate its audible output
            // from both sidechains and the restarting Insert's dry/wet fade.
            constexpr unsigned adoptAt=4096;
            auto seed=makePlugin(path,48000,0,{});
            seed->setParameter(1002,.75);
            const auto stableState=capturePluginState(*seed);
            auto initial=document;
            initial.bpm=120;
            initial.masterGain=1;
            initial.mixer[2].effects.clear();
            initial.automation.clear();
            initial.mixer[0].effects={
                {newId(),pathToUtf8(path),stableState,0,true,{{1,1,false}}},
                {newId(),pathToUtf8(path),stableState,0,true,{{1,1,false}}}
            };
            const auto upstream=(workerPath.empty()?0u:512u)+128;
            const auto donorDelay=(workerPath.empty()?0u:512u)+64;
            const auto step=adoptAt+32-upstream-donorDelay;
            const auto lane=initial.mixer[0].effects[1].id;
            initial.automation.push_back({newId(),lane,"plugin:1011",true,true,
                {{newId(),Beat{},.1},{newId(),Beat(step,24000),.7}}});
            auto control=initial;
            control.automation[0].points.pop_back();
            const auto create=[&](const Document &project){
                auto result=std::make_unique<AudioEngine>();
                result->prepare(project,root,48000,true,workerPath);
                return result;
            };
            auto actual=create(initial), baseline=create(control);
            const auto prepareSwitch=[&](AudioEngine &graph,const Document &project){
                check(graph.effectInputLatencyFrames(0,1)==upstream+donorDelay,
                      "Unexpected initial downstream Insert delay");
                while(graph.position()<adoptAt-2048)graph.process(pcm.data(),256);
                check(graph.effect(0,0)->setAutomationParameter(1002,.25),
                      "Could not request latency growth during sidechain automation");
                bool acknowledged=false;
                for(unsigned block=0;block<8;++block){
                    graph.process(pcm.data(),256);
                    graph.mainThreadTick();
                    if(graph.takePluginRestartRequest())
                        check(graph.requestEffectQuiescence(0,0),"Automation transition could not quiesce the Insert");
                    acknowledged=graph.effectReadyForRestartCapture(0,0);
                    check(!graph.takePluginProcessingError(),"Automation transition failed before adoption");
                    if(!acknowledged && !workerPath.empty())std::this_thread::sleep_for(std::chrono::milliseconds(8));
                }
                check(acknowledged && graph.position()==adoptAt,"Missed deterministic adoption boundary");
                auto replacement=project.mixer[0].effects[0];
                replacement.state=captureRestartingPluginState(*graph.effect(0,0),true);
                check(graph.queueEffectReplacement(0,0,replacement) &&
                      replacement.inputRoutes==std::vector<PluginInputRoute>{{2,1,false}},
                      "Latency growth failed to preserve the first sidechain");
            };
            prepareSwitch(*actual,initial);
            prepareSwitch(*baseline,control);
            const auto stepAtOutput=adoptAt+32+64+donorDelay;
            std::array<float,128> left{},right{};
            for(unsigned frame=adoptAt;frame<stepAtOutput+128;frame+=64){
                actual->process(left.data(),64);
                baseline->process(right.data(),64);
                for(unsigned i=0;i<64;++i){
                    const auto want=frame+i<stepAtOutput?0.f:.15f;
                    for(unsigned side=0;side<2;++side)
                        check(std::abs(left[2*i+side]-right[2*i+side]-want)<1e-6f,
                              "Downstream automation stepped at the wrong sample during latency growth");
                }
            }
            actual->mainThreadTick();baseline->mainThreadTick();
            check(actual->effectInputLatencyFrames(0,1)==upstream+donorDelay+64 &&
                  !actual->takePluginProcessingError() && !baseline->takePluginProcessingError(),
                  "Downstream Insert latency or audio failed after automation transition");
            actual->stopProcessing();baseline->stopProcessing();
            std::cout<<"PASS downstream VST3 automation step at exact sample "<<stepAtOutput
                     <<" during 64-frame latency growth with two active sidechains\n";
        }
        verifyInsertPaddingLending(path,workerPath,document);
        const auto render=[&](const Document &project){
            auto rebuilt=std::make_unique<AudioEngine>();
            rebuilt->prepare(project,root,48000,true,workerPath);
            std::vector<float> samples(8192);
            for(unsigned i=0;i<16;++i)rebuilt->process(samples.data()+512*i,256);
            check(!rebuilt->takePluginProcessingError(),"Rebuilt sidechain failed to process");
            rebuilt->stopProcessing();
            return samples;
        };
        {
            auto initial=document;
            auto seed=makePlugin(path,48000,0,{});
            seed->setParameter(1002,.75);
            auto &initialEffect=initial.mixer[2].effects[0];
            initialEffect.state=capturePluginState(*seed);
            initialEffect.inputRoutes={{1,1,false}};
            auto online=std::make_unique<AudioEngine>();
            online->prepare(initial,root,48000,true,workerPath);
            check(online->effect(2,0)->setAutomationParameter(1005,.875),"Could not request an online port rescan");
            bool requested=false;
            const auto requestDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while(!requested && std::chrono::steady_clock::now()<requestDeadline){
                online->process(pcm.data(),256);
                online->mainThreadTick();
                requested=online->takePluginRestartRequest();
                if(!requested)std::this_thread::sleep_for(std::chrono::milliseconds(6));
            }
            check(requested,"Online port rescan did not reach the host");
            check(online->requestEffectQuiescence(2,0),"Online port rescan could not request quiescence");
            // Capture may begin before the valid wet audio has drained.
            // Adoption still belongs to an audio boundary after the drain.
            const auto boundary=online->position();
            unsigned drainBlocks=0;
            while(!online->effectReadyForRestartCapture(2,0) && drainBlocks<4){
                online->process(pcm.data(),256);
                ++drainBlocks;
            }
            check(online->effectReadyForRestartCapture(2,0) &&
                  online->position()==boundary+256*drainBlocks &&
                  drainBlocks==1,
                  "Online port rescan did not respect the bridge drain boundary");
            auto target=initial;
            auto &replacement=target.mixer[2].effects[0];
            replacement.state=captureRestartingPluginState(*online->effect(2,0),true);
            check(online->queueEffectReplacement(2,0,replacement) &&
                  replacement.inputRoutes==std::vector<PluginInputRoute>{{2,1,false}},
                  "Online port rescan did not migrate the sidechain");
            const auto expected=render(target);
            target.mixer[2].effects[0].inputRoutes.clear();
            const auto withoutSend=render(target);
            double evidence=0;
            while(online->position()<expected.size()/2){
                const auto offset=2*online->position();
                online->process(pcm.data(),256);
                online->mainThreadTick();
                check(!online->takePluginProcessingError() && !online->takePluginRestartRequest(),
                      "Online port rescan failed after adoption");
                if(offset<4096)continue; // Allow the bridge, dry delay and crossfade to finish.
                for(std::size_t i=0;i<pcm.size();++i){
                    check(std::abs(pcm[i]-expected[offset+i])<1e-6f,"Online port rescan audio differs from rebuilt routing");
                    evidence=std::max(evidence,std::abs(double(pcm[i])-withoutSend[offset+i]));
                }
            }
            check(evidence>1e-4,"Online audio comparison did not exercise an audible sidechain");
            online->stopProcessing();
        }
        const auto remapped=render(document);
        document.mixer[2].effects[0].inputRoutes[0].input=1;
        const auto ordinal=render(document);
        auto disconnected=document;
        disconnected.mixer[2].effects[0].inputRoutes.clear();
        check(ordinal==render(disconnected),"A stale sidechain fed the second main input");
        auto live=std::make_unique<AudioEngine>();
        live->prepare(disconnected,root,48000,true,workerPath);
        const auto ports=live->effect(2,0)->inputBusInfo();
        check(ports.size()==3 && ports[1].main && !ports[2].main,"Role-change fixture did not expose the second main input");
        const auto context=live->playbackCompileContext();
        const auto stale=compilePlaybackChange(disconnected,document,context);
        check(stale && stale->auxiliarySources.size()==1 && stale->auxiliarySources[0].targets.empty(),
              "Live compilation routed the second main input as a sidechain");
        auto connected=document;
        connected.mixer[2].effects[0].inputRoutes[0].input=2;
        const auto valid=compilePlaybackChange(disconnected,connected,context);
        check(valid && valid->auxiliarySources.size()==1 && valid->auxiliarySources[0].targets.size()==1 &&
              valid->auxiliarySources[0].targets[0].input==2,"Live compilation lost the real sidechain after a role change");
        double peak=0;
        for(std::size_t i=0;i<remapped.size();++i)peak=std::max(peak,std::abs(double(remapped[i])-ordinal[i]));
        check(peak>1e-4,"Remapped sidechain produced no audible difference from the stale ordinal");
    }
    for(unsigned mode:{0u,1u,2u,3u})verifyHealthyPreparedReceiver(path,worker,mode);
    std::cout<<"PASS VST3 UI-thread restart, auxiliary input and output reordering, consumed-notification DSP gate, valid silent bus, state restore and 128-sample output latency\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
