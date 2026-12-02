// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2PreparedRestore.h"
#include "engine/MidiPlayback.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <cmath>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
Document song(const std::filesystem::path &file,unsigned channels){
    Document d;d.bpm=120;d.masterGain=1;d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(file);
    if(channels==2){auto c=d.channels[0];c.id=newId();d.channels.push_back(c);}
    d.patterns[0].notes={{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,431},.6,d.channels[0].id},{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,439},.3,d.channels[0].id}};
    d.patterns[0].notes[0].pitchCurve={{Beat(0),0},{Beat(1,4),32}};
    if(channels==2)d.patterns[0].notes.push_back({newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,777},.2,d.channels[1].id});
    d.clips[0].length=Beat(12);
    for(unsigned ch=0;ch<channels;++ch)d.patterns[0].midiControls.push_back({newId(),Beat(0),d.channels[ch].id,0,7,100,false});
    d.patterns[0].midiControls.push_back({newId(),Beat(1,2),d.channels[0].id,0,120,0,false});return d;
}
Document edited(Document d){std::erase_if(d.patterns[0].midiControls,[](const auto &e){return e.controller==120;});if(d.channels.size()==2)for(auto &e:d.patterns[0].midiControls)if(e.channelId==d.channels[1].id)e.value=50;return d;}
std::vector<float> render(AudioEngine &e,unsigned frames){std::vector<float> pcm(frames*2);unsigned offset=0,i=0;const unsigned sizes[]{1,73,256,97};while(offset<frames){const auto n=std::min(sizes[i++%4],frames-offset);probe::Allocations trace;probe::enter(&trace);e.process(pcm.data()+2*offset,n);probe::leave();check(!trace.allocations && !trace.deallocations,"Engine restore callback allocated/deleted host C++ objects");offset+=n;}return pcm;}
void equal(const std::vector<float> &a,const std::vector<float> &b){double error=0,energy=0;for(std::size_t i=0;i<a.size();++i){error=std::max(error,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}check(energy>1e-12,"Engine restore reference silent");if(error>1e-6){std::cerr<<"Engine restore PCM error="<<error<<'\n';throw std::runtime_error("Engine restoration differs from continuous reference audio");}}
struct Ready {std::unique_ptr<PlaybackPlanUpdate> update;std::shared_ptr<Sf2PreparedRestore> packet;};
Ready prepare(const Document &before,const Document &after,PlaybackCompileContext context,PlaybackCursorSnapshot anchor,std::uint64_t frame,const std::filesystem::path &file,bool consume=true,bool missing=false){
    Ready result;result.update=compilePlaybackChange(before,after,context);check(bool(result.update),"Engine restoration plan did not compile");
    check(result.update->safeUntil==UINT64_MAX && result.update->requiresUnchangedPrefix,"Engine restoration fixture is not a control/gate update");
    result.packet=std::make_shared<Sf2PreparedRestore>(anchor,frame,consume);
    for(std::size_t ch=0;ch<after.channels.size();++ch){
        result.packet->includeChannel(ch);if(missing && !ch)continue;
        auto replay=std::make_unique<Sf2HistoryReplay>(result.update->plan,ch,std::make_unique<Sf2Instrument>(file,context.rate),context.rate);
        replay->advanceTo(frame,{},consume);check(replay->instrument().synchronizeNativeBoundary(),"Prepared engine donor not at a native boundary");
        std::vector<Sf2PreparedRestore::Note> notes;
        for(const auto &d:result.update->deltas)if(d.after.on.id && d.after.on.channel==ch)notes.push_back({d.id,0,0});
        result.packet->addDonor(ch,std::move(replay),notes);
    }
    result.update->adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,frame};result.update->sf2Restore=result.packet;return result;
}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected calibrated and piano SF2");unsigned cases=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned channels:{1u,2u}){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto before=song(file,channels),after=edited(before),oracle=before;
        std::erase_if(oracle.patterns[0].midiControls,[](const auto &e){return e.controller==120;});
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),rate,true);reference->prepare(oracle,file.parent_path(),rate,true);
        render(*engine,rate*3/4);render(*reference,rate*3/4);const auto anchor=*engine->playbackCursorSnapshot();const auto target=anchor.frame+anchor.cachedFrames[0]+128;
        const auto context=engine->playbackCompileContext();
        auto future=std::async(std::launch::async,[&,context]{return prepare(before,after,context,anchor,target,file);});auto ready=future.get();
        check(engine->queueCompiledPlayback(ready.update,engine->playbackGeneration())==PlaybackQueueResult::Queued && !ready.update,"Prepared engine transaction was not published");
        check(ready.packet->state()==Sf2PreparedRestore::State::Queued,"Packet ownership not queued");
        render(*engine,unsigned(target-engine->position()));render(*reference,unsigned(target-reference->position()));
        check(ready.packet->state()==Sf2PreparedRestore::State::Queued,"Packet applied before requested audio frame");
        if(channels==2)check(reference->instrument(1)->controlChange({midiClipContext(before.clips[0].id,0),0},7,50),"Independent surviving voice reference failed");
        equal(render(*engine,2048),render(*reference,2048));check(ready.packet->state()==Sf2PreparedRestore::State::Complete,"Real engine did not commit prepared restoration");
        engine->mainThreadTick();check(!engine->takePlanRejection() && !engine->playbackUpdatePending(),"Real engine rejected/retained restored plan");
        check(!engine->playbackCompileContext().midi->reconstructMask,"Experimental packet changed advertised reconstruction capabilities");
        ready.packet.reset(); // all prepared donors can now be destroyed off the audio thread
        equal(render(*engine,2048),render(*reference,2048));++cases;
    }
    for(unsigned variant=0;variant<5;++variant){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[1]));auto before=song(file,2),after=edited(before);auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        engine->prepare(before,file.parent_path(),48000,true);reference->prepare(before,file.parent_path(),48000,true);render(*engine,36000);render(*reference,36000);
        const auto anchor=*engine->playbackCursorSnapshot();const auto target=anchor.frame+anchor.cachedFrames[0]+128;const auto metadata=engine->playbackCompileContext().midi;
        auto ready=prepare(before,after,engine->playbackCompileContext(),anchor,target,file,variant!=1,variant==0);
        // Fault-inject the compiled second-channel gate after preparing valid
        // donors. The first channel must roll back after its successful stage.
        if(variant==3){bool changed=false;for(auto &delta:ready.update->deltas)if(delta.after.on.id && delta.after.on.channel==1){delta.after.on.hz=48000;changed=true;}check(changed,"Missing second-channel rollback fixture");}
        if(variant==2){ready.update->adoptionTime.reset();check(engine->queueCompiledPlayback(ready.update,engine->playbackGeneration())==PlaybackQueueResult::Unsafe && ready.update,"Untimed donor packet transferred ownership");}
        else {
            check(engine->queueCompiledPlayback(ready.update,engine->playbackGeneration())==PlaybackQueueResult::Queued,"Invalid-packet guard fixture was not queued");
            if(variant==4){engine->seek(0);reference->seek(0);}
            else {render(*engine,unsigned(target-engine->position()));render(*reference,unsigned(target-reference->position()));}
        }
        equal(render(*engine,2048),render(*reference,2048));engine->mainThreadTick();
        if(variant==4)check(!engine->playbackUpdatePending() && ready.packet->state()==Sf2PreparedRestore::State::Rejected && ready.packet->error()==Sf2PreparedRestore::Error::Clock,"Seek did not cancel queued donor ownership");
        else if(variant!=2){check(engine->takePlanRejection() && ready.packet->state()==Sf2PreparedRestore::State::Rejected,"Bad restore did not reject atomically");check(ready.packet->error()==(variant==1?Sf2PreparedRestore::Error::Clock:Sf2PreparedRestore::Error::Import),"Restore rejection diagnostic differs from failure");}
        check(engine->playbackCompileContext().midi==metadata,"Failed restore changed controller metadata");++cases;
    }
    std::cout<<"PASS engine SF2 prepared restore: "<<cases<<" independent continuous PCM/guard cases, two fonts/three rates, same-key microtones and pitch curves, one/two channels, worker-owned donors, exact deadline, preserved surviving voices, GUI retirement, missing/clock/untimed rejection, later-channel rollback, seek cancellation and zero host C++ callback allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
