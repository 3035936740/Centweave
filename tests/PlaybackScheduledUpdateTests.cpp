// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <future>
#include "PlaybackCursorEngineTestAccess.h"
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
Document song(const std::filesystem::path &file,bool sf2){
    Document d;d.bpm=120;d.masterGain=1;
    d.channels[0].kind=sf2?"sf2":"raster";d.channels[0].asset=sf2?pathToUtf8(file):"";
    d.patterns[0].notes={{newId(),Beat(0),Beat(8),{PitchBinding::AbsoluteHz,431},.7,d.channels[0].id}};
    d.clips[0].length=Beat(12);
    if(sf2)d.patterns[0].midiControls.push_back({newId(),Beat(0),d.channels[0].id,0,7,100,false});
    return d;
}
void process(AudioEngine &e,float *pcm,unsigned n){
    probe::Allocations allocations;probe::enter(&allocations);e.process(pcm,n);probe::leave();
    check(!allocations.allocations && !allocations.deallocations,"Timed callback allocated/deleted host objects");
}
void warm(AudioEngine &e,unsigned n=128){std::vector<float> pcm(n*2);process(e,pcm.data(),n);}
std::unique_ptr<PlaybackPlanUpdate> compile(AudioEngine &e,const Document &a,const Document &b){
    auto result=compilePlaybackChange(a,b,e.playbackCompileContext());check(bool(result),"Timed fixture did not compile");return result;
}
void queue(AudioEngine &e,std::unique_ptr<PlaybackPlanUpdate> &p){check(e.queueCompiledPlayback(p,e.playbackGeneration())==PlaybackQueueResult::Queued && !p,"Timed publication failed");}
void equal(const std::vector<float> &a,const std::vector<float> &b){
    check(a.size()==b.size(),"PCM size differs");double error=0;
    for(std::size_t i=0;i<a.size();++i)error=std::max(error,std::abs(double(a[i])-b[i]));
    if(error>1e-6){std::cerr<<"PCM error="<<error<<'\n';throw std::runtime_error("Scheduled PCM differs from independently split immediate update");}
}
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected SF2 fixture");const auto file=std::filesystem::absolute(pathFromUtf8(argv[1]));unsigned cases=0;
    for(unsigned rate:{44100u,48000u,96000u})for(bool sf2:{false,true})for(unsigned delay:{0u,1u,17u,63u,64u,127u,255u,256u,257u,511u})for(bool cc:{false,true})for(bool boundaryNote:{false,true}){
        if(cc && !sf2)continue;
        auto before=song(file,sf2);const std::uint64_t at=128+delay;
        // A real note onset at the adoption frame checks boundary dispatch,
        // including a previously consumed cursor when delay is zero.
        auto second=before.patterns[0].notes[0];second.id=newId();second.start=Beat(at*2,rate);second.pitch.value=777;
        if(boundaryNote)before.patterns[0].notes.push_back(second);auto after=before;
        if(cc)after.patterns[0].midiControls[0].value=40;else after.patterns[0].notes[0].pitch.value=457;
        auto timed=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        timed->prepare(before,file.parent_path(),rate,true);reference->prepare(before,file.parent_path(),rate,true);warm(*timed);warm(*reference);
        const auto context=timed->playbackCompileContext();
        auto job=std::async(std::launch::async,[&]{
            auto update=compilePlaybackChange(before,after,context);check(bool(update),"Worker compilation failed");
            const auto anchor=context.renderCursor->read();check(anchor && anchor->accepting,"Worker lost active cursor");
            update->adoptionTime=PlaybackPlanUpdate::AdoptionTime{*anchor,at};return update;
        });
        auto update=job.get();queue(*timed,update);
        std::vector<float> actual(2048),expected(2048);unsigned offset=0;bool applied=false;
        for(unsigned block:{73u,256u,31u,512u,152u}){
            process(*timed,actual.data()+2*offset,block);
            auto *out=expected.data()+2*offset;const auto start=reference->position();
            unsigned prefix=0;if(!applied)prefix=unsigned(std::min<std::uint64_t>(block,at-start));
            if(prefix)process(*reference,out,prefix);
            if(prefix<block){
                if(!applied){auto direct=compile(*reference,before,after);queue(*reference,direct);applied=true;}
                process(*reference,out+2*prefix,block-prefix);
            }
            const auto cursor=timed->playbackCursorSnapshot();check(cursor && cursor->callbackFrames==block && cursor->frame==128+offset+block,"Split lost full callback clock");
            offset+=block;
        }
        equal(actual,expected);check(applied && timed->position()==reference->position(),"Scheduled update moved transport");
        timed->mainThreadTick();check(!timed->takePlanRejection() && !timed->playbackUpdatePending(),"Valid timed result rejected or retained");++cases;
    }
    // Publication-time refusal must preserve caller ownership and old audio.
    for(unsigned variant=0;variant<7;++variant){
        auto before=song(file,true),after=before;after.patterns[0].notes[0].pitch.value=457;
        auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,file.parent_path(),48000,true);ref->prepare(before,file.parent_path(),48000,true);warm(*e);warm(*ref);
        auto update=compile(*e,before,after);auto anchor=*e->playbackCursorSnapshot();auto target=anchor.frame+64;
        if(variant==0)++anchor.epoch;if(variant==1)++anchor.generation;if(variant==2)++anchor.transportIteration;
        if(variant==3)anchor.sampleRate=44100;if(variant==4)anchor.accepting=false;
        if(variant==5){warm(*e,65);warm(*ref,65);}if(variant==6){e->seek(128);ref->seek(128);}
        update->adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,target};
        check(e->queueCompiledPlayback(update,e->playbackGeneration())==PlaybackQueueResult::Stale && update,"Stale timed publication consumed ownership");
        std::vector<float>a(512),b(512);process(*e,a.data(),256);process(*ref,b.data(),256);equal(a,b);++cases;
    }
    // Changes after publication are rechecked by the audio owner. Old audio
    // continues, while the rejected object's destruction waits for the GUI.
    for(unsigned variant=0;variant<3;++variant){
        auto before=song(file,true),after=before;after.patterns[0].notes[0].pitch.value=457;
        auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,file.parent_path(),48000,true);ref->prepare(before,file.parent_path(),48000,true);warm(*e);warm(*ref);
        auto update=compile(*e,before,after);const auto anchor=*e->playbackCursorSnapshot();update->adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,anchor.frame+17};queue(*e,update);
        if(variant==0){PlaybackCursorEngineTestAccess::setInputOnlyWithoutReset(*e);PlaybackCursorEngineTestAccess::setInputOnlyWithoutReset(*ref);}if(variant==1){e->setAuditionOnly(true);ref->setAuditionOnly(true);}if(variant==2){e->setLoop(true);ref->setLoop(true);}
        std::vector<float>a(512),b(512);process(*e,a.data(),256);process(*ref,b.data(),256);equal(a,b);
        check(e->takePlanRejection(),"Ineligible mode retained scheduled result");e->mainThreadTick();check(!e->playbackUpdatePending(),"Rejected timed storage not reclaimed");++cases;
    }
    {
        auto before=song(file,true);before.loopRange=true;before.loopStart=Beat(0);before.loopEnd=Beat(1,100);auto after=before;after.patterns[0].notes[0].pitch.value=457;
        auto e=std::make_unique<AudioEngine>();e->prepare(before,file.parent_path(),48000,true);e->setLoop(true);warm(*e);
        const auto anchor=*e->playbackCursorSnapshot();auto tooLate=compile(*e,before,after);
        tooLate->adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,anchor.loopEnd};
        check(e->queueCompiledPlayback(tooLate,e->playbackGeneration())==PlaybackQueueResult::Unsafe && tooLate,"Cross-iteration deadline accepted");
        auto first=compile(*e,before,after);first->adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,anchor.frame+17};queue(*e,first);
        auto competing=compile(*e,before,after);competing->adoptionTime=PlaybackPlanUpdate::AdoptionTime{anchor,anchor.frame+18};
        check(e->queueCompiledPlayback(competing,e->playbackGeneration())==PlaybackQueueResult::Busy && competing,"Busy deadline consumed competing owner");
        // Seek owns a stopped device and clears queued storage; a retained
        // worker anchor from before the seek must not be republished.
        e->seek(128);check(!e->playbackUpdatePending(),"Seek retained scheduled request");
        check(e->queueCompiledPlayback(competing,e->playbackGeneration())==PlaybackQueueResult::Stale && competing,"Seek accepted retained timed work");++cases;
    }
    std::cout<<"PASS scheduled playback updates: "<<cases<<" independent PCM/guard cases; worker publication, exact-frame splits, boundary notes/CC, stale ownership, mode invalidation and zero host C++ callback allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
