// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackCompiler.h"
#include "engine/Sf2PreparedRestore.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
using namespace cw;
namespace {
void check(bool b,const char *s){if(!b)throw std::runtime_error(s);}
std::vector<float> render(AudioEngine &e,unsigned n){std::vector<float> out(n*2);for(unsigned at=0;at<n;){const auto count=std::min(97u,n-at);probe::Allocations trace;probe::enter(&trace);e.process(out.data()+2*at,count);probe::leave();check(!trace.allocations && !trace.deallocations,"Ended-note callback allocated/deleted host objects");at+=count;}return out;}
void equal(const auto &a,const auto &b){double error=0,energy=0;for(std::size_t i=0;i<a.size();++i){error=std::max(error,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}if(error>1e-6)std::cerr<<"Ended-note PCM error="<<error<<'\n';check(error<=1e-6 && energy>1e-12,"Ended note retriggered or damaged a surviving voice");}
Document song(const std::filesystem::path &file,bool mixed,unsigned pedal){
    Document d;d.bpm=120;d.masterGain=1;d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(file);auto c=d.channels[0];c.id=newId();d.channels.push_back(c);
    d.patterns[0].notes={{newId(),Beat(0),Beat(8),{PitchBinding::AbsoluteHz,431},.6,d.channels[0].id},{newId(),Beat(0),Beat(8),{PitchBinding::AbsoluteHz,mixed?660.:439.},.4,d.channels[0].id},{newId(),Beat(0),Beat(8),{PitchBinding::AbsoluteHz,777},.2,d.channels[1].id},{newId(),Beat(3),Beat(1),{PitchBinding::AbsoluteHz,431},.5,d.channels[0].id}};
    if(pedal){for(unsigned i=0;i<2;++i)d.patterns[0].notes[i].duration=Beat(1,3);d.patterns[0].midiControls.push_back({newId(),Beat(1,8),d.channels[0].id,0,pedal==1?64u:66u,127,false});}
    d.patterns[0].midiControls.push_back({newId(),Beat(0),d.channels[0].id,0,7,100,false});d.patterns[0].midiControls.push_back({newId(),Beat(1,2),d.channels[0].id,0,120,0,false});std::stable_sort(d.patterns[0].midiControls.begin(),d.patterns[0].midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});d.clips[0].length=Beat(12);return d;
}
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected mixed ended/looped SF2 fixture");const auto file=std::filesystem::absolute(pathFromUtf8(argv[1]));unsigned cases=0;
    for(unsigned rate:{44100u,48000u,96000u})for(unsigned origin=0;origin<3;++origin)for(bool mixed:{false,true})for(unsigned pedal=0;pedal<3;++pedal){
        auto before=song(file,mixed,pedal),after=before;std::erase_if(after.patterns[0].midiControls,[](const auto &e){return e.controller==120;});
        if(origin==2){before.loopRange=after.loopRange=true;before.loopStart=after.loopStart=Beat(1,16);before.loopEnd=after.loopEnd=Beat(5);}
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),rate,true);reference->prepare(after,file.parent_path(),rate,true);
        if(origin==1){engine->seek(rate/32);reference->seek(rate/32);}if(origin==2){engine->setLoop(true);reference->setLoop(true);render(*engine,rate*5/2);render(*reference,rate*5/2);}
        render(*engine,rate*3/4);render(*reference,rate*3/4);
        PlaybackCompiler compiler;compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());std::unique_ptr<PlaybackCompiler::Result> result;const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(!(result=compiler.take())){check(std::chrono::steady_clock::now()<until,"Ended-note compiler timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        check(result->error.empty() && !result->retryMidi && result->update && result->update->sf2Restore,"Ended-note update was not prepared");const auto frame=result->update->adoptionTime->frame;auto packet=result->update->sf2Restore;
        check(engine->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Ended-note plan was not queued");render(*engine,unsigned(frame-engine->position()));render(*reference,unsigned(frame-reference->position()));equal(render(*engine,2048),render(*reference,2048));
        check(packet->state()==Sf2PreparedRestore::State::Complete,"Naturally exhausted sample rejected the entire controller update");engine->mainThreadTick();check(!engine->takePlanRejection(),"Ended-note plan rejection stopped playback");packet.reset();
        // Include the next fresh one-shot onset, so an empty restore must not
        // consume an ID, voice capacity or corrupt the future control state.
        const auto end=std::uint64_t(rate*7/4);if(engine->position()<end)equal(render(*engine,unsigned(end-engine->position())),render(*reference,unsigned(end-reference->position())));++cases;
    }
    for(unsigned rate:{44100u,48000u,96000u}){
        auto before=song(file,true,0);before.patterns[0].midiControls.insert(before.patterns[0].midiControls.begin()+1,{newId(),Beat(0),before.channels[1].id,0,7,100,false});auto after=before;
        std::erase_if(after.patterns[0].midiControls,[](const auto &e){return e.controller==120;});for(auto &e:after.patterns[0].midiControls)if(e.channelId==after.channels[1].id)e.value=50;
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),rate,true);reference->prepare(before,file.parent_path(),rate,true);render(*engine,rate*3/4);render(*reference,rate*3/4);const auto metadata=engine->playbackCompileContext().midi;
        PlaybackCompiler compiler;compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());std::unique_ptr<PlaybackCompiler::Result> ready;const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(!(ready=compiler.take())){check(std::chrono::steady_clock::now()<until,"Ended rollback compiler timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        check(ready->update && ready->update->sf2Restore && ready->update->sf2Restore->mask()==3,"Ended cross-channel rollback fixture not prepared");bool injected=false;
        for(auto &delta:ready->update->deltas)if(delta.after.on.id && delta.after.on.channel==1){delta.after.on.hz=rate;injected=true;}check(injected,"Ended rollback second-channel gate missing");
        auto packet=ready->update->sf2Restore;const auto at=ready->update->adoptionTime->frame;check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Ended rollback packet not queued");render(*engine,unsigned(at-engine->position()));render(*reference,unsigned(at-reference->position()));
        equal(render(*engine,2048),render(*reference,2048));engine->mainThreadTick();check(packet->state()==Sf2PreparedRestore::State::Rejected && engine->takePlanRejection() && engine->playbackCompileContext().midi==metadata,"Ended rollback exposed partial controls/registry");
        const auto end=std::uint64_t(rate*7/4);equal(render(*engine,unsigned(end-engine->position())),render(*reference,unsigned(end-reference->position())));++cases;
    }
    {
        auto before=song(file,true,0),after=before;std::erase_if(after.patterns[0].midiControls,[](const auto &e){return e.controller==120;});auto engine=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),48000,true);render(*engine,36000);const auto anchor=*engine->playbackCursorSnapshot();const auto at=anchor.frame+anchor.cachedFrames[0]+128;
        const auto plan=compilePlayback(after,48000);std::uint64_t low=0,high=0,future=0;for(const auto &e:plan.events)if(e.channel==0 && e.on && !e.pitch && !e.expression){if(e.frame)future=e.id;else if(e.hz>500)high=e.id;else low=e.id;}
        for(unsigned kind=0;kind<4;++kind){
            const auto sourcePlan=compilePlayback(kind==1?before:after,48000);auto donor=std::make_unique<Sf2HistoryReplay>(sourcePlan,0,std::make_unique<Sf2Instrument>(file,48000),48000);donor->advanceTo(at,{},true);check(donor->instrument().synchronizeNativeBoundary(),"Bad exhausted-proof fixture not synchronized");
            const auto id=kind==0?high:kind==2?future:low;std::vector<Sf2PreparedRestore::Note> notes{{id,0,0,true}};if(kind==3)notes.push_back(notes[0]);
            Sf2PreparedRestore packet(anchor,at,true);bool rejected=false;try{packet.addDonor(0,std::move(donor),notes);}catch(const std::invalid_argument &){rejected=true;}
            check(rejected,"Live/killed/future/duplicate note accepted as naturally exhausted proof");++cases;
        }
    }
    std::cout<<"PASS ended SF2 restore: "<<cases<<" independent PCM/guard cases (54 positive, 3 cross-channel rollbacks, 4 invalid proofs); all-ended/mixed voices, three rates, linear/seek/loop origins, held/sustain/sostenuto, no retrigger, future fresh onset, atomic pool-history rollback and zero host C++ callback allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
