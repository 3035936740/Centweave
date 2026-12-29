// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "engine/PluginProgramPosition.h"
#include "plugins/PluginLoadBatch.h"
#include "plugins/PluginHost.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <new>
#include <numbers>
#include <thread>
using namespace cw;
static void check(bool b,const char *m){if(!b)throw std::runtime_error(m);}
static void verifyBatchCancellation(){
    using namespace std::chrono;
    std::atomic<bool> external{true};
    unsigned started=0;
    loadIsolatedBatch(1,&external,[&](std::size_t,const auto &){++started;});
    check(!started,"Cancelled load launched a child");
    external=false;
    if(isolatedLoadWidth()<2)return;
    for(bool withExternal:{false,true}){
        std::atomic<bool> entered{false},stopped{false};
        std::string error;
        const auto limit=steady_clock::now()+seconds(3);
        try{
            loadIsolatedBatch(2,withExternal?&external:nullptr,[&](std::size_t i,const PluginLoadStop &stop){
                if(i){
                    while(!entered && steady_clock::now()<limit)std::this_thread::yield();
                    throw std::runtime_error("sample initialization failure");
                }
                entered=true;
                while(!stop.load() && steady_clock::now()<limit)std::this_thread::sleep_for(milliseconds(1));
                stopped=stop.load();
                throw std::runtime_error("Plugin loading cancelled");
            });
        }catch(const std::runtime_error &e){error=e.what();}
        check(stopped && !external && error=="sample initialization failure",
              "Load batch timed out, changed caller cancellation or masked the first error");
    }
}
using Job=PluginProgramPositionJob;
static void finish(Job &job){const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(job.status().phase==Job::Phase::Replaying){check(std::chrono::steady_clock::now()<until,"Position job did not finish within test deadline");job.pump();std::this_thread::sleep_for(std::chrono::milliseconds(1));}}
static void verifyLaunchFailure(Job &job,auto start){
    // All receivers are already constructed. Fail the control owner's first
    // allocation for the new std::thread, without affecting DSP or callbacks.
    probe::Allocations fault;
    fault.failAt=0;
    bool threw=false;
    probe::enter(&fault);
    try{start();}
    catch(const std::bad_alloc &){threw=true;}
    catch(...){probe::leave();throw;}
    probe::leave();
    check(threw && fault.allocations>0,"Replay thread allocation failure was not exercised");
    job.pump();
    const auto status=job.status();
    check(status.phase==Job::Phase::Failed && !status.error.empty() && job.finished() &&
          !job.take(status.generation) && !job.extend(1024),"Failed launch left a pending or claimable replay");
}
static void verifyReplayLifecycle(const std::shared_ptr<const RenderPlan> &plan,const Channel &channel){
    auto deferred=[&](std::stop_token cancel){
        return Job(plan,0,channel,{},48000,512,31,{},512,cancel,false,false,nullptr,{},std::nullopt,nullptr,
                   false,false,{},std::nullopt,0,nullptr,UINT64_MAX,std::nullopt,true);
    };
    for(bool confirm:{false,true}){
        std::stop_source stop;
        auto job=deferred(stop.get_token());
        check(job.status().phase==Job::Phase::AwaitingManualConfirmation && !job.finished(),"Replay started before confirmation");
        stop.request_stop();
        if(confirm)job.startWithConfirmedManualBefore(0);
        else job.pump();
        check(job.status().phase==Job::Phase::Cancelled && job.finished() && !job.take(31),
              "Cancelled manual confirmation has no worker to finish it");
    }
    {
        auto job=deferred({});
        verifyLaunchFailure(job,[&]{job.startWithConfirmedManualBefore(0);});
    }
    for(bool resume:{false,true}){
        Job job(plan,0,channel,{},48000,0,32);
        finish(job);
        check(job.status().phase==Job::Phase::Ready,"Replay launch failure baseline failed");
        if(resume){
            auto position=job.take(32);
            auto *original=position.get();
            verifyLaunchFailure(job,[&]{job.resume(position,512);});
            check(position && position.get()==original,"Failed resume lost the caller's receiver");
        }else verifyLaunchFailure(job,[&]{job.extend(512);});
    }
    Job initial(plan,0,channel,{},48000,0,33);
    finish(initial);
    Job parked(initial.take(33),512,34,false,nullptr,std::nullopt,UINT64_MAX,true);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(parked.status().frame<512){
        check(parked.status().phase==Job::Phase::Replaying && std::chrono::steady_clock::now()<deadline,
              "Private replay did not reach the confirmation boundary");
        parked.pump();
        std::this_thread::yield();
    }
    check(!parked.finished() && !parked.take(34),"Private checkpoint was published");
    std::jthread cancel([&]{parked.cancel();});
    finish(parked);
    check(parked.finished() && parked.status().phase==Job::Phase::Cancelled && !parked.take(34),
          "Cancellation did not release the parked replay");
}
static Document document(const std::filesystem::path &path){
    auto seed=makePlugin(path,48000,0,{});check(seed->sendMidiCC({2,7,127}),"Job seed CC failed");
    std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.automation.clear();d.loopRange=false;
    auto &c=d.channels[0];c.kind="clap";c.asset=pathToUtf8(path);c.preset=0;c.pluginState=capturePluginState(*seed);
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
    for(unsigned i=0;i<2;++i){Note n;n.id="job-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;n.pitch.value=i?442:440;n.start=Beat(i?2000:0,24000);n.duration=Beat(10000,24000);p.notes.push_back(n);}
    MidiControlEvent e;e.id="job-program";e.channelId=c.id;e.midiChannel=2;e.at=Beat(2000,24000);e.kind=MidiControlKind::ProgramChange;e.controller=127;p.midiControls.push_back(e);
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(2);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;return d;
}
static void verifyDeferredLoopAudio(const Document &source,const std::filesystem::path &worker){
    constexpr unsigned loopStart=768,loopEnd=8192,request=4096;
    constexpr unsigned capture=loopEnd-loopStart+3072;
    for(bool isolated:{false,true}){
        const auto workerPath=isolated?worker:std::filesystem::path{};
        auto render=[&](bool askForRestart){
            auto d=source;
            d.masterGain=1;
            d.loopRange=true;d.loopStart=Beat(loopStart,24000);d.loopEnd=Beat(loopEnd,24000);
            auto &pattern=d.patterns.front();
            const auto &channel=d.channels.front();
            pattern.midiControls.push_back({"loop-restart-request",Beat(request,24000),channel.id,2,1,askForRestart?110u:109u,false});
            pattern.midiControls.push_back({"loop-restart-held-cc",Beat(5120,24000),channel.id,2,7,96,false});
            AudioEngine engine;engine.prepare(d,std::filesystem::current_path(),48000,false,workerPath,2048);
            engine.setLoop(true);engine.seek(loopStart);
            auto *receiver=engine.renderInstrument(0);
            const auto generation=engine.playbackGeneration();
            const auto latency=engine.latencyFrames();
            check(engine.hasPreparedProgramSource(0) && latency>0 && latency<2500,
                  "Loop restart probe requires a prepared receiver with latency");
            std::vector<float> audio(2*capture);
            unsigned position=0;
            bool pending=false,wrapped=false;
            while(position<capture){
                const unsigned count=std::min(256u,capture-position);
                engine.process(audio.data()+2*position,count);
                if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(7));
                engine.mainThreadTick();
                check(!engine.takePluginProcessingError() && !engine.takePluginRestartRequests() &&
                      engine.playbackGeneration()==generation,"Deferred CLAP loop restart stopped playback");
                const bool restarting=receiver->processingSuspendedForRestart();
                pending|=restarting;
                if(engine.position()<loopStart+position+count){
                    wrapped=true;
                    check(!restarting,"Deferred CLAP restart was not adopted at the wrap");
                }
                position+=count;
            }
            engine.stopProcessing();
            check(wrapped && pending==askForRestart,"CLAP loop probe did not exercise its selected restart path");
            return std::pair{audio,latency};
        };
        const auto [expected,latency]=render(false);
        const auto [actual,restartLatency]=render(true);
        check(latency==restartLatency,"Deferred CLAP restart unexpectedly changed latency");
        const auto boundary=loopEnd-loopStart+latency;
        unsigned hot=0;
        for(unsigned f=0;f<capture;++f){
            // The restart smooths the change from the old musical end to
            // the loop start. The old latency prefix must be exact.
            if(f>=boundary && f<boundary+64)continue;
            for(unsigned c=0;c<2;++c)
                if(std::abs(actual[2*f+c]-expected[2*f+c])>2e-6f){
                    std::cerr<<"CLAP loop isolated="<<isolated<<" frame="<<f
                             <<" latency="<<latency<<" expected="<<expected[2*f+c]
                             <<" got="<<actual[2*f+c]<<'\n';
                    throw std::runtime_error("Deferred CLAP restart interrupted audio outside the wrap crossfade");
                }
            if(f>request-loopStart+latency && f<boundary && std::abs(expected[2*f])>.01f)++hot;
        }
        check(hot>200,"Deferred restart probe did not verify audible outgoing frames and held CC");
        std::cout<<"PASS deferred CLAP loop has uninterrupted outgoing audio, isolated="<<isolated
                 <<" latency="<<latency<<" audibleFrames="<<hot<<'\n';
    }
}
static void verifySharedModeRestart(const Document &source,const std::filesystem::path &application){
    constexpr unsigned rate=48000,block=256,trigger=2048,first=3072,end=4352;
    constexpr unsigned omniOff=2949,programAt=2993,omniOn=3111,memberAfter=3191,managerAfter=3211;
    struct PersistentMode {
        PersistentMode(){check(SetEnvironmentVariableW(L"CENTWEAVE_TEST_CLAP_PERSISTENT_MODES",L"1"),"Could not enable the shared-mode fixture");}
        ~PersistentMode(){SetEnvironmentVariableW(L"CENTWEAVE_TEST_CLAP_PERSISTENT_MODES",nullptr);}
    } persistentMode;

    auto project=source;
    const auto &channel=project.channels.front();
    auto &modePattern=project.patterns.front();
    modePattern.notes.clear();
    modePattern.midiControls.clear();
    const auto note=[&](unsigned midi,unsigned frame,double hz){
        Note event{newId(),Beat(frame,24000),Beat(4800-frame,24000),{PitchBinding::AbsoluteHz,hz},.8,channel.id};
        event.midiChannel=midi;
        return event;
    };
    const auto control=[&](unsigned frame,unsigned midi,unsigned cc,unsigned value,
                           MidiControlKind kind=MidiControlKind::Controller){
        return MidiControlEvent{newId(),Beat(frame,24000),channel.id,midi,cc,value,false,kind};
    };
    modePattern.notes={note(2,120,431),note(11,171,466.16),note(11,memberAfter,523.25),note(2,managerAfter,442)};
    modePattern.midiControls={control(0,2,125,0),control(0,11,7,96),control(omniOff,2,124,0),
        control(programAt,11,113,0,MidiControlKind::ProgramChange),control(omniOn,2,125,0),control(3293,11,7,45)};

    Pattern independent;
    independent.id=newId();
    independent.notes={note(2,231,391.995)};
    independent.midiControls={control(0,2,7,91),control(3253,2,7,39),
        control(4679,2,5,0,MidiControlKind::ProgramChange)};
    auto clip=project.clips.front();
    clip.id=newId();clip.patternId=independent.id;
    project.clips.push_back(clip);
    project.patterns.push_back(std::move(independent));

    auto plan=std::make_shared<const RenderPlan>(compilePlayback(project,rate));
    constexpr auto sharedMask=(1u<<2)|(1u<<11);
    const auto shared=std::find_if(plan->pluginProgramReceivers.begin(),plan->pluginProgramReceivers.end(),
        [](const auto &r){return r.modeChannels==sharedMask && r.modePrograms;});
    check(shared!=plan->pluginProgramReceivers.end(),"Channel mode did not merge both MIDI channels into one processor");
    const auto other=std::find_if(plan->pluginProgramReceivers.begin(),plan->pluginProgramReceivers.end(),
        [&](const auto &r){return !r.modeChannels && r.event==SIZE_MAX && r.address.context!=shared->address.context;});
    check(other!=plan->pluginProgramReceivers.end(),"Shared-mode fixture did not compile a separate processor");
    const auto sharedProgram=std::find_if(plan->midiEvents.begin(),plan->midiEvents.end(),[&](const auto &e){
        return e.frame==programAt && e.messageKind==MidiControlKind::ProgramChange &&
               e.pluginProgramReceiver==shared->key && e.address.channel==11;
    });
    check(sharedProgram!=plan->midiEvents.end(),"Member Program Change left the shared processor");
    const auto member=std::find_if(plan->events.begin(),plan->events.end(),[&](const auto &e){
        return e.frame==memberAfter && e.on && !e.pitch && !e.expression &&
               e.midi.channel==11 && e.pluginProgramReceiver==shared->key;
    });
    check(member!=plan->events.end(),"Member note did not use the same shared processor as the channel-mode command");

    for(const auto &worker:{std::filesystem::path{},application})for(bool failShared:{false,true}){
        auto healthyProject=project;
        healthyProject.clips.erase(healthyProject.clips.begin()+(failShared?0:1));
        auto healthyPlan=std::make_shared<const RenderPlan>(compilePlayback(healthyProject,rate));
        const auto &failed=failShared?*shared:*other;
        const auto &healthy=failShared?*other:*shared;
        auto actual=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
        auto cover=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
        auto full=preparePluginProgramPosition(plan,0,channel,{},rate,0,worker,512);
        auto reference=preparePluginProgramPosition(healthyPlan,0,channel,{},rate,0,worker,512);
        actual->setLoopTransport(true);
        auto &bank=actual->instrument();
        std::array<float,block*2> output{},supplement{},expected{},referencePcm{};
        unsigned contributing=0,continuous=0;
        float healthyError=0,mixError=0;
        bool notified=false;
        for(unsigned at=0;at<end;at+=block){
            if(at==trigger){
                check(bank.logicalVoices()==3 && !bank.processingSuspendedForRestart(),
                      "Fixture did not activate two member voices and one independent voice");
                check(bank.controlChange(failed.address,1,110),"Targeted CLAP restart signal rejected");
            }
            const bool suspended=bank.processingSuspendedForRestart();
            const auto kept=suspended?actual->drainRestartAudio(output.data(),block,at,true):
                actual->render(output.data(),block,{},true)?actual->restartRenderPrefix():0;
            if(kept!=block)
                std::cerr<<"SHARED_MODE_GAP isolated="<<!worker.empty()<<" failedShared="<<failShared
                         <<" at="<<at<<" suspended="<<suspended<<" kept="<<kept<<" frame="<<actual->frame()
                         <<" failedMissing="<<actual->restartMissingFrame(failed.key,at)
                         <<" healthyMissing="<<actual->restartMissingFrame(healthy.key,at)
                         <<" error="<<(bank.processingErrorReason()?bank.processingErrorReason():"")<<'\n';
            check(kept==block,"Prepared bank lost healthy audio");

            check(full->render(expected.data(),block) && reference->render(referencePcm.data(),block) &&
                  cover->renderMissingReceiverAudio(supplement.data(),block,*actual),
                  "Shared-mode reference or replacement render failed");
            if(at>=first)for(unsigned i=0;i<block*2;++i){
                healthyError=std::max(healthyError,std::abs(output[i]-referencePcm[i]));
                mixError=std::max(mixError,std::abs(output[i]+supplement[i]-expected[i]));
                if((i&1)==0){
                    if(std::abs(output[i])>1e-3)++continuous;
                    if(std::abs(supplement[i])>1e-3)++contributing;
                }
            }
            // The callback fixture sleeps per SDK process call. Several
            // MIDI boundaries can split one bridge block into many calls.
            if(!worker.empty())std::this_thread::sleep_for(std::chrono::milliseconds(120));
            for(auto *position:{actual.get(),cover.get(),full.get(),reference.get()})
                position->instrument().mainThreadTick();
            notified|=bank.takeRestartRequest();
        }
        const auto missing=actual->restartMissingFrame(failed.key,first);
        std::cout<<"SHARED_MODE_RESTART isolated="<<!worker.empty()<<" failedShared="<<failShared
                 <<" frames="<<end-first<<" missing="<<missing<<" healthyError="<<healthyError
                 <<" mixError="<<mixError<<" audible="<<continuous<<" replaced="<<contributing<<std::endl;
        check(notified && bank.processingSuspendedForRestart() && missing<=first &&
              actual->restartMissingFrame(healthy.key,first)==UINT64_MAX,
              "Restart did not isolate the affected processor");
        check(continuous>200 && contributing>200 && healthyError<1e-6f && mixError<1e-6f,
              "Shared MIDI mode restart changed healthy audio or doubled replacement output");
        for(auto *position:{actual.get(),cover.get(),full.get(),reference.get()})position->stopProcessing();
    }
}
int main(int argc,char **argv){try{
    verifyBatchCancellation();
    if(argc==4 && std::string_view(argv[3])=="shared-mode-restart"){
        verifySharedModeRestart(document(std::filesystem::absolute(pathFromUtf8(argv[2]))),
                                std::filesystem::absolute(pathFromUtf8(argv[1])));
        return 0;
    }
    check(argc==3,"Application and callback CLAP fixture required");const std::filesystem::path fixture=argv[2];
    struct Module {HMODULE handle;~Module(){if(handle)FreeLibrary(handle);}} module{LoadLibraryW(fixture.c_str())};check(bool(module.handle),"Callback fixture load failed");
    const auto counter=reinterpret_cast<unsigned(*)(unsigned)>(GetProcAddress(module.handle,"cw_test_program_callbacks"));check(bool(counter),"Callback fixture counters missing");unsigned checked=0;
    auto d=document(fixture);const auto original=d;auto plan=std::make_shared<const RenderPlan>(compilePlayback(d,48000));
    verifyReplayLifecycle(plan,d.channels[0]);
    check(counter(3)==0,"Replay lifecycle tests left a native processing owner running");
    for(bool isolated:{false,true}){
        counter(3);const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        Job job(plan,0,d.channels[0],{},48000,3001,13,worker,1024);
        check(!job.take(13),"Incomplete preparation published a source");bool wrong=false;
        std::thread other([&]{try{job.pump();}catch(const std::logic_error &){wrong=true;}});other.join();check(wrong,"Wrong-thread pump touched SDK state");
        check(job.extend(3901),"In-flight replay could not extend its target");
        finish(job);
        auto candidate=job.take(13);
        check(candidate && candidate->frame()==3901,"Extended replay published its old target");
        const auto *originalReceiver=&candidate->instrument();
        check(job.resume(candidate,4301) && !candidate,"Missed handoff could not resume the same receiver");
        finish(job);const auto ready=job.status();check(ready.phase==Job::Phase::Ready && ready.frame==4301 && ready.target==4301 && ready.generation==13,"Position job ready state or progress changed");
        if(!isolated)check(counter(0)>0 && counter(1)>0,"GUI callbacks were deferred until DSP replay had already finished");
        auto result=job.take(13);check(result && job.status().phase==Job::Phase::Consumed && !job.take(13),"Ready source was not transferred exactly once");
        check(&result->instrument()==originalReceiver,"Retry loaded a new receiver instead of retaining replay state");
        check(result->frame()==4301 && result->instrument().logicalVoices()==2,"Position handoff lost held voices");const auto latency=result->latencyFrames();std::exception_ptr error;
        std::thread audio([&]{try{
            unsigned offset=0;std::array<float,512> out{};
            while(offset<512){const auto count=std::min(73u,512-offset);check(result->render(out.data(),int(count)),"Position job continuation failed");
                for(unsigned f=0;f<count;++f){const int t=int(4301+offset+f)-int(latency);const double expected=.02*std::sin(2*std::numbers::pi*440*t/48000.)+.06*std::sin(2*std::numbers::pi*442*(t-2000)/48000.);
                    check(std::abs(out[2*f]-expected)<2e-6 && out[2*f]==out[2*f+1],"Position job changed phase, preset, held voice or bridge history");++checked;}
                offset+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }result->stopProcessing();
        }catch(...){error=std::current_exception();result->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
        {
            std::atomic<std::uint64_t> audioFrame{3000};
            constexpr std::uint64_t deadline=12000,lead=512;
            Job follow(plan,0,d.channels[0],{},48000,deadline,14,worker,1024,{},false,false,nullptr,{},std::nullopt,nullptr,false,false,{},
                       Job::RestartCursor{&audioFrame,0,lead,true});
            finish(follow);
            auto first=follow.take(14);
            check(first && first->frame()>=audioFrame.load()+lead && first->frame()<audioFrame.load()+lead+256,
                  "Long replay waited past its first valid handoff position");
            const auto *receiver=&first->instrument();
            audioFrame.store(first->frame());
            check(follow.resume(first,deadline),"Long replay could not continue after missing an early handoff");
            finish(follow);
            auto next=follow.take(14);
            check(next && &next->instrument()==receiver && next->instrument().logicalVoices()==2 &&
                  next->frame()==audioFrame.load()+lead,
                  "Retried long replay waited for the deadline or lost its receiver");
        }
        {
            std::stop_source external;Job cancelled(plan,0,d.channels[0],{},48000,20000,14,worker,1024,external.get_token());
            while(cancelled.status().frame<512 && cancelled.status().phase==Job::Phase::Replaying){cancelled.pump();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            external.request_stop();finish(cancelled);check(cancelled.status().phase==Job::Phase::Cancelled && !cancelled.take(14),"External cancellation published replay state");
        }
        {
            Job stale(plan,0,d.channels[0],{},48000,20000,15,worker,1024);check(!stale.take(16),"Wrong generation published an incomplete job");finish(stale);
            check(stale.status().phase==Job::Phase::Cancelled && stale.status().error=="Stale plugin program position request" && !stale.take(15),"Stale pending request was reused");
        }
        {
            Job stale(plan,0,d.channels[0],{},48000,0,20,worker,1024);finish(stale);check(stale.status().phase==Job::Phase::Ready,"Zero-position job did not prepare");
            check(!stale.take(21) && stale.status().phase==Job::Phase::Cancelled && !stale.take(20),"Stale completed request was reused");
        }
        {
            Job abandoned(plan,0,d.channels[0],{},48000,40000,22,worker,1024);
            while(abandoned.status().frame<512 && abandoned.status().phase==Job::Phase::Replaying){abandoned.pump();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        }
        check(d==original,"Preparation job mutated the project");
    }
    counter(3);
    {
        Job changed(plan,0,d.channels[0],{},48000,20000,30);counter(4);finish(changed);
        check(changed.status().phase==Job::Phase::Failed && changed.status().error=="Plugin metadata changed during position preparation" && !changed.take(30),"Callback metadata restart published obsolete preparation");
    }
    check(counter(3)==0,"Job destruction left a native processing owner running");
    {
        auto loop=d;loop.loopRange=true;loop.loopStart=Beat(100,24000);loop.loopEnd=Beat(1);
        AudioEngine engine;engine.prepare(loop,std::filesystem::current_path(),48000);engine.setLoop(true);engine.reset();counter(3);
        for(unsigned i=0;i<20;++i){engine.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        check(counter(2)==0,"Stopped program engine restarted background loop DSP preparation");
    }
    verifyDeferredLoopAudio(d,argv[1]);
    verifySharedModeRestart(d,std::filesystem::absolute(pathFromUtf8(argv[1])));
    for(bool ready:{false,true}){
        counter(3);
        AudioEngine engine;
        engine.prepare(d,std::filesystem::current_path(),48000);
        engine.seek(2048);
        check(engine.hasPreparedProgramSource(0),"Deferred escalation did not prepare a private receiver");
        counter(4);
        std::array<float,512> output{};
        engine.process(output.data(),256);
        engine.mainThreadTick();
        check(engine.linearRestartNeedsService(),"Deferred callback did not start a linear restart");
        check(!engine.observePluginRestartRequests(),"Soft request immediately escalated to engine rebuild");
        if(ready){
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while(engine.linearRestartNeedsService() && std::chrono::steady_clock::now()<deadline){
                engine.mainThreadTick();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            check(!engine.linearRestartNeedsService() && !engine.observePluginRestartRequests(),
                  "Replacement did not publish before the hard follow-up");
        }
        check(counter(5)==1,"Deferred restart did not identify the outgoing instance");
        engine.mainThreadTick();
        check(engine.takePluginRestartRequests().replaySources==1 && !engine.linearRestartNeedsService(),
              ready?"Hard callback did not withdraw the published receiver":
                    "Hard callback did not cancel the receiver in preparation");
        engine.stopProcessing();
    }
    std::stop_source stopped;stopped.request_stop();auto missing=d.channels[0];missing.asset="no-plugin-should-load.clap";bool cancelled=false;
    try{Job job(plan,0,missing,{},48000,0,0,{},1024,stopped.get_token());}catch(const PluginPresetPreparationCancelled &){cancelled=true;}check(cancelled,"Pre-cancelled job loaded a plugin");
    std::cout<<"PASS position preparation jobs: "<<checked<<" independently calibrated stereo frames; native/isolated held voice handoff, live owner callbacks, deferred restart escalation, cancellation, stale generations, metadata restart, wrong owner and abandon/join\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
