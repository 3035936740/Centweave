// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackCompiler.h"
#include <chrono>
#include <thread>
#include "core/Paths.h"
#include "core/PatternClone.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>
using namespace cw;
namespace {
void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
std::vector<float> render(AudioEngine &e,unsigned frames,probe::Allocations *alloc=nullptr){std::vector<float> a(frames*2);unsigned at=0,k=0;constexpr unsigned sizes[]{1,73,256,97};while(at<frames){const auto n=std::min(sizes[k++%4],frames-at);if(alloc)probe::enter(alloc);e.process(a.data()+2*at,n);if(alloc)probe::leave();at+=n;}check(!e.takePluginProcessingError(),"Control update source failed");return a;}
void equal(const std::vector<float> &a,const std::vector<float> &b,unsigned skip=0){check(a.size()==b.size(),"Control audio length differs");double error=0;std::size_t peak=0;for(std::size_t i=2*skip;i<a.size();++i)if(const auto delta=std::abs(double(a[i])-b[i]);delta>error){error=delta;peak=i;}if(error>1e-6){std::cerr<<"control peak="<<error<<" frame="<<peak/2<<" actual="<<a[peak]<<" expected="<<b[peak]<<'\n';throw std::runtime_error("Controller history publication differs from independent audio");}}
void cc(Document &d,Beat at,unsigned number,unsigned value){d.patterns[0].midiControls.push_back({newId(),at,d.channels[0].id,0,number,value,false});}
void sort(Document &d){auto &v=d.patterns[0].midiControls;std::stable_sort(v.begin(),v.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});}
void erase(Document &d,unsigned number){std::erase_if(d.patterns[0].midiControls,[&](const auto &e){return e.controller==number;});}
Document song(const std::filesystem::path &path,unsigned quality){Document d;d.masterGain=1;d.bpm=120;d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(path);d.channels[0].sampler.loop=true;d.channels[0].sampler.attack=d.channels[0].sampler.decay=0;d.channels[0].sampler.release=.04;d.channels[0].sampler.resamplingQuality=quality;auto other=d.channels[0];other.id=newId();other.name="Untouched";d.channels.push_back(other);
    d.patterns[0].notes={{newId(),Beat(0),Beat(1,4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id},{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,439},.3,d.channels[0].id},{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,777},.25,d.channels[1].id}};d.patterns[0].notes[1].midiChannel=1;
    cc(d,Beat(0),7,100);cc(d,Beat(0),64,127);cc(d,Beat(1,8),66,127);cc(d,Beat(1),11,111);cc(d,Beat(8),64,0);cc(d,Beat(10),66,0);sort(d);d.clips[0].length=Beat(12);return d;
}
void queue(AudioEngine &e,const Document &before,const Document &after){const auto c=e.playbackCompileContext();auto u=compilePlaybackChange(before,after,c);check(u && u->midiControlMask && u->replacementMidi,"Sampler control plan not compiled");check(e.queueCompiledPlayback(u,c.generation)==PlaybackQueueResult::Queued,"Control update not queued");}
void settled(AudioEngine &e,IInstrument *receiver,std::uint64_t generation){e.mainThreadTick();check(!e.takePlanRejection() && !e.playbackUpdatePending() && e.instrument(0)==receiver && e.playbackGeneration()==generation,"Control update reset, replaced or rejected its receiver");}
void noAlloc(const probe::Allocations &a){check(a.allocations==0 && a.deallocations==0,"Control publication allocated/deleted host C++ objects");}
void mixed(const std::filesystem::path &sample,const std::filesystem::path &plugin,const std::filesystem::path &worker){auto before=song(sample,0);before.patterns[0].notes[0].duration=Beat(4);before.patterns[0].midiControls.clear();before.channels[1].kind="vst3";before.channels[1].asset=pathToUtf8(plugin);before.patterns[0].midiControls.push_back({newId(),Beat(0),before.channels[1].id,0,7,90,false});auto after=before;cc(after,Beat(0),7,50);sort(after);auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,sample.parent_path(),48000,true,worker);ref->prepare(after,sample.parent_path(),48000,true,worker);render(*e,36000);render(*ref,36000);auto *pluginReceiver=e->instrument(1);auto old=std::make_unique<AudioEngine>();old->prepare(before,sample.parent_path(),48000,true,worker);render(*old,36000);queue(*e,before,after);const auto actual=render(*e,48000);auto expected=render(*ref,48000);const auto buffered=render(*old,48000);const auto latency=std::min(48000u,e->latencyFrames());std::copy_n(buffered.begin(),latency*2,expected.begin());equal(actual,expected);e->mainThreadTick();check(!e->takePlanRejection() && e->instrument(1)==pluginReceiver,"Mixed control update reset the unchanged plugin");}
}
int main(int argc,char **argv){try{
    check(argc==4 || argc==5,"Expected source root, VST3 fixture, output and optional worker");const auto root=std::filesystem::absolute(argv[1]),plugin=std::filesystem::absolute(argv[2]),out=std::filesystem::absolute(argv[3]);std::filesystem::create_directories(out);const auto sample=out/"control-source.wav";SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);check(file,"Cannot create control sample");std::vector<float> wave(48000);for(unsigned i=0;i<wave.size();++i)wave[i]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));check(sf_writef_float(file,wave.data(),wave.size())==wave.size(),"Control sample incomplete");sf_close(file);
    if(argc==5){mixed(sample,plugin,std::filesystem::absolute(argv[4]));std::cout<<"PASS isolated VST3 receiver/state retained beside native control history update\n";return 0;}
    if(const auto *focus=std::getenv("CENTWEAVE_CONTROL_FOCUS");focus && std::string_view(focus)=="mixed"){mixed(sample,plugin,{});return 0;}
    if(const auto *focus=std::getenv("CENTWEAVE_CONTROL_FOCUS");focus && std::string_view(focus)=="loop-clip-structure"){
        for(unsigned quality:{0u,1u})for(unsigned operation=0;operation<6;++operation){
            auto before=song(sample,quality);
            for(auto &channel:before.channels)channel.sampler.release=0;
            before.channels[0].pan=-.6;before.channels[1].pan=.6;
            before.loopRange=true;before.loopStart=Beat(1,4);before.loopEnd=Beat(2);
            auto after=before;
            if(operation==0)after.clips[0].start=Beat(3,4);
            if(operation==1)after.clips[0].muted=true;
            if(operation==2)after.clips.clear();
            if(operation==3){after.clips[0].repeat=true;after.clips[0].loopLength=Beat(1);}
            // Keep an independent channel audible in all variants and make
            // the removed part's audio distinguishable from that reference.
            auto held=before.patterns[0];held.id=newId();held.midiControls.clear();
            held.notes={held.notes.back()};held.notes[0].id=newId();
            before.patterns[0].notes.pop_back();after.patterns[0].notes.pop_back();
            if(operation>=4){
                after.clips[0].channelId=after.channels[1].id;
                if(operation==5){
                    auto clone=after.patterns[0];renewPatternIds(clone);
                    after.clips[0].patternId=clone.id;after.patterns.push_back(std::move(clone));
                }
                retargetPattern(operation==5?after.patterns.back():after.patterns[0],after.channels[1]);
            }
            auto independent=before.clips[0];independent.id=newId();independent.patternId=held.id;
            for(auto *d:{&before,&after}){d->patterns.push_back(held);d->clips.push_back(independent);}
            auto live=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),next=std::make_unique<AudioEngine>();
            for(auto *e:{live.get(),old.get(),next.get()})e->setLoop(true);
            live->prepare(before,out,48000,true);old->prepare(before,out,48000,true);next->prepare(after,out,48000,true);
            for(auto *e:{live.get(),old.get(),next.get()})e->setMidiLoopRecording(true);
            const auto generation=live->playbackGeneration();auto *receiver=live->instrument(0);
            equal(render(*live,24000),render(*old,24000));render(*next,48000);
            check(live->queuePlaybackUpdate(before,after,true),"CC structure was rejected at loop boundary");
            equal(render(*live,24000),render(*old,24000));
            probe::Allocations allocations;
            const auto actual=render(*live,42000,&allocations),expected=render(*next,42000),prior=render(*old,42000);
            equal(actual,expected);noAlloc(allocations);settled(*live,receiver,generation);
            double contrast=0;for(std::size_t i=0;i<actual.size();++i)contrast=std::max(contrast,std::abs(double(actual[i])-prior[i]));
            check(contrast>1e-3 && live->position()==next->position(),"Loop structure update was inaudible or reset transport");
        }
        std::cout<<"PASS twelve CC clip structure updates at loop boundary match independent audio\n";
        return 0;
    }
    if(const auto *focus=std::getenv("CENTWEAVE_CONTROL_FOCUS");focus && std::string_view(focus)=="clip-move-active"){
        for(unsigned quality:{0u,1u})for(unsigned operation=0;operation<5;++operation){
            auto before=song(sample,quality);
            auto held=before.patterns[0];held.id=newId();held.midiControls.clear();
            held.notes={held.notes.back()};held.notes[0].id=newId();held.notes[0].channelId=before.channels[0].id;
            before.patterns[0].notes.pop_back();before.patterns.push_back(held);
            auto heldClip=before.clips[0];heldClip.id=newId();heldClip.patternId=held.id;
            before.clips.push_back(heldClip);
            auto after=before;
            if(operation==0)before.clips[0].start=Beat(1,2);
            if(operation==1)after.clips[0].start=Beat(1,2);
            if(operation==2){
                after.clips[0].start=Beat(1,8);after.clips[0].sourceOffset=Beat(1,8);after.clips[0].length=Beat(95,8);
            }
            if(operation==3)after.clips[0].start=Beat(2);
            if(operation==4)before.clips[0].start=Beat(2);
            auto oracle=after;
            if(operation==3){
                auto ended=before.clips[0];ended.length=Beat(3,2);
                oracle.clips[0].id=newId();oracle.clips.push_back(ended);
            }
            auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            live->prepare(before,out,48000,true);reference->prepare(oracle,out,48000,true);
            const auto generation=live->playbackGeneration();auto *receiver=live->instrument(0);
            render(*live,36000);render(*reference,36000);queue(*live,before,after);
            probe::Allocations allocations;
            equal(render(*live,64000,&allocations),render(*reference,64000),operation==3?0u:64u);
            noAlloc(allocations);settled(*live,receiver,generation);
        }
        std::cout<<"PASS ten sampler active clip moves and left trims match independent audio\n";
        return 0;
    }
    if(const auto *focus=std::getenv("CENTWEAVE_CONTROL_FOCUS");focus && std::string_view(focus)=="clip-remove-active"){
        for(unsigned quality:{0u,1u})for(bool mute:{false,true}){
            auto before=song(sample,quality);
            auto held=before.patterns[0];held.id=newId();held.midiControls.clear();
            held.notes={held.notes.back()};held.notes[0].id=newId();held.notes[0].channelId=before.channels[0].id;
            before.patterns[0].notes.pop_back();before.patterns.push_back(held);
            auto heldClip=before.clips[0];heldClip.id=newId();heldClip.patternId=held.id;
            before.clips.push_back(heldClip);
            auto after=before;
            if(mute)after.clips[0].muted=true;else after.clips.erase(after.clips.begin());
            auto shortened=before;shortened.clips[0].length=Beat(3,2);
            auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
            live->prepare(before,out,48000,true);reference->prepare(shortened,out,48000,true);
            auto *receiver=live->instrument(0);const auto generation=live->playbackGeneration();
            equal(render(*live,36000),render(*reference,36000));
            queue(*live,before,after);
            probe::Allocations allocations;
            equal(render(*live,64000,&allocations),render(*reference,64000));
            noAlloc(allocations);settled(*live,receiver,generation);
            check(live->position()==reference->position(),"Active clip removal reset the cursor");

            live->prepare(after,out,48000,true);reference->prepare(before,out,48000,true);
            const auto restoreGeneration=live->playbackGeneration();
            receiver=live->instrument(0);
            auto silent=std::make_unique<AudioEngine>();silent->prepare(after,out,48000,true);
            render(*live,36000);render(*reference,36000);render(*silent,36000);
            queue(*live,after,before);
            probe::Allocations restoreAllocations;
            const auto restored=render(*live,64000,&restoreAllocations),full=render(*reference,64000),heldOnly=render(*silent,64000);
            equal(restored,full,64u);
            check(std::abs(restored[0]-heldOnly[0])<std::abs(full[0]-heldOnly[0]) &&
                std::abs(full[0]-heldOnly[0])>1e-3,"Restored sampler note did not fade in from the held-only audio");
            noAlloc(restoreAllocations);settled(*live,receiver,restoreGeneration);
        }
        std::cout<<"PASS eight active CC clip deletions, mutes and restores match independent audio\n";
        return 0;
    }
    if(const auto *focus=std::getenv("CENTWEAVE_CONTROL_FOCUS");focus && std::string_view(focus)=="clip-right-edge"){
        for(unsigned quality:{0u,1u})for(bool shorten:{false,true})for(bool repeat:{false,true}){
            auto before=song(sample,quality);
            before.clips[0].length=Beat(shorten?4:2);
            before.clips[0].repeat=repeat;
            before.clips[0].loopLength=Beat(3);
            cc(before,Beat(199999,100000),7,18); // Rounds to the exclusive edge.
            sort(before);
            auto after=before;after.clips[0].length=Beat(shorten?2:4);
            auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>(),late=std::make_unique<AudioEngine>();
            live->prepare(before,out,48000,true);reference->prepare(after,out,48000,true);late->prepare(before,out,48000,true);
            const auto generation=live->playbackGeneration();
            const auto *other=live->instrument(1);
            auto *original=live->instrument(0);
            equal(render(*live,36000),render(*reference,36000));render(*late,36000);
            const auto context=late->playbackCompileContext();auto stale=compilePlaybackChange(before,after,context);
            check(stale && stale->safeUntil==47999,"Right edge did not reserve the clamped final CC sample");
            render(*late,11999);
            check(late->queueCompiledPlayback(stale,context.generation)==PlaybackQueueResult::Unsafe,"Late right-edge edit was accepted");
            queue(*live,before,after);
            probe::Allocations allocations;
            equal(render(*live,84000,&allocations),render(*reference,84000));
            noAlloc(allocations);settled(*live,original,generation);
            check(live->instrument(1)==other && live->position()==reference->position(),"Right-edge edit disturbed the running track");
        }
        {
            auto before=song(sample,0);before.clips[0].length=Beat(4);
            cc(before,Beat(199999,100000),7,18);sort(before);
            auto future=before.clips[0];future.id=newId();future.start=Beat(3);before.clips.push_back(future);
            auto after=before;after.clips[0].length=Beat(2);after.clips[1].start=Beat(199999,100000);
            auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>(),late=std::make_unique<AudioEngine>();
            live->prepare(before,out,48000,true);reference->prepare(after,out,48000,true);late->prepare(before,out,48000,true);
            equal(render(*live,36000),render(*reference,36000));render(*late,36000);
            const auto context=late->playbackCompileContext();auto stale=compilePlaybackChange(before,after,context);
            check(stale && stale->safeUntil==47999,"Rounded clip onset hid an earlier final CC sample");
            render(*late,11999);
            check(late->queueCompiledPlayback(stale,context.generation)==PlaybackQueueResult::Unsafe,"Mixed clip edit was queued after its first affected sample");
            auto *receiver=live->instrument(0);const auto generation=live->playbackGeneration();
            queue(*live,before,after);
            equal(render(*live,96000),render(*reference,96000));settled(*live,receiver,generation);
        }
        std::cout<<"PASS nine active CC clip edge and combined edits match independent audio\n";
        return 0;
    }
    if(const auto *focus=std::getenv("CENTWEAVE_CONTROL_FOCUS");focus && std::string_view(focus)=="move-clip"){
        for(unsigned quality:{0u,1u})for(unsigned edit=0;edit<10;++edit){
            auto before=song(sample,quality);
            auto held=before.patterns[0];held.id=newId();held.midiControls.clear();
            held.notes={held.notes.back()};held.notes[0].id=newId();held.notes[0].duration=Beat(7);
            before.patterns[0].notes.pop_back();before.patterns.push_back(held);
            auto heldClip=before.clips[0];heldClip.id=newId();heldClip.patternId=held.id;heldClip.length=Beat(7);
            before.clips[0].start=Beat(edit==0?3:2);before.clips.push_back(heldClip);
            auto after=before;
            if(edit<2)after.clips[0].start=Beat(edit==0?2:3);
            if(edit==2){after.clips[0].sourceOffset=Beat(1,4);after.clips[0].length=Beat(3);}
            if(edit==3)after.clips.erase(after.clips.begin());
            if(edit==4)before.clips.erase(before.clips.begin()); // Undo a removal.
            if(edit==5){after.clips[0].repeat=true;after.clips[0].loopLength=Beat(2);}
            if(edit==6)after.clips[0].muted=true;
            if(edit==7)before.clips[0].muted=true;
            if(edit==8 || edit==9){
                after.clips[0].channelId=after.channels[1].id;
                if(edit==9){
                    auto copy=after.patterns[0];renewPatternIds(copy);
                    after.clips[0].patternId=copy.id;after.patterns.push_back(std::move(copy));
                }
                retargetPattern(edit==9?after.patterns.back():after.patterns[0],after.channels[1]);
            }
            auto live=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>(),late=std::make_unique<AudioEngine>();
            live->prepare(before,out,48000,true);reference->prepare(after,out,48000,true);late->prepare(before,out,48000,true);
            const auto original=live->instrument(0),untouched=live->instrument(1);
            const auto generation=live->playbackGeneration();
            equal(render(*live,12000),render(*reference,12000));render(*late,12000);
            const auto old=late->playbackCompileContext();auto stale=compilePlaybackChange(before,after,old);
            check(stale && stale->safeUntil==48000,"Edited control clip did not establish the first possible onset deadline");
            render(*late,36000);
            check(late->queueCompiledPlayback(stale,old.generation)==PlaybackQueueResult::Unsafe,"Late clip edit was not rejected");
            queue(*live,before,after);
            probe::Allocations allocations;
            equal(render(*live,240000,&allocations),render(*reference,240000));
            noAlloc(allocations);settled(*live,original,generation);
            check(live->instrument(1)==untouched && live->position()==reference->position(),"Edited clip disturbed the other track");
        }
        std::cout<<"PASS twenty future CC clip edits match independent playback, including deadline and allocation checks\n";
        return 0;
    }
    unsigned cases=0;
    if(!std::getenv("CENTWEAVE_CONTROL_FOCUS"))for(unsigned quality:{0u,1u})for(unsigned rate:{44100u,48000u,96000u})for(unsigned variant=0;variant<11;++variant){
        std::cout<<"control quality="<<quality<<" rate="<<rate<<" variant="<<variant<<std::endl;auto before=song(sample,quality);
        if(variant>=4)before.patterns[0].notes[0].duration=Beat(4);
        if(variant==4)before.patterns[0].midiControls.clear();
        if(variant==5)before.patterns[0].midiControls[0].value=50;
        if(variant==6)cc(before,Beat(1),120,0);
        if(variant==7 || variant==10){erase(before,64);erase(before,66);}
        if(variant==7)cc(before,Beat(1),123,0);
        sort(before);auto after=before;
        if(variant==0)after.patterns[0].midiControls[0].value=50;
        if(variant==1)cc(after,Beat(1),10,0);
        if(variant==2)for(auto &c:after.patterns[0].midiControls)if(c.controller==11)c.value=54;
        if(variant==3){erase(after,66);erase(after,64);cc(after,Beat(1),64,0);}
        if(variant==4)cc(after,Beat(0),7,50);
        if(variant==5)after.patterns[0].midiControls.clear();
        if(variant==6)erase(after,120);
        if(variant==7)erase(after,123);
        if(variant==8)cc(after,Beat(1),120,0);
        if(variant==9)cc(after,Beat(1),121,0);
        if(variant==10)cc(after,Beat(1),123,0);
        sort(after);
        auto primary=(variant==3 || variant>=8)?before:after,unrelated=before;primary.patterns[0].notes.resize(1);unrelated.patterns[0].notes.erase(unrelated.patterns[0].notes.begin());
        auto e=std::make_unique<AudioEngine>(),target=std::make_unique<AudioEngine>(),other=std::make_unique<AudioEngine>();e->prepare(before,out,rate,true);target->prepare(primary,out,rate,true);other->prepare(unrelated,out,rate,true);const auto at=rate*3/4;render(*e,at);render(*other,at);if(variant==6 || variant==7)target->seek(at);else render(*target,at);
        const auto address=MidiControlAddress{midiClipContext(before.clips[0].id,0),0};
        if(variant==3)check(target->instrument(0)->controlChange(address,64,0) && target->instrument(0)->controlChange(address,66,0),"Independent pedal release failed");
        if(variant>=8)check(target->instrument(0)->controlChange(address,variant==8?120:variant==9?121:123,0),"Independent channel-mode control failed");
        auto *receiver=e->instrument(0);const auto generation=e->playbackGeneration();const auto previousMidi=e->playbackCompileContext().midi;queue(*e,before,after);
        const auto count=rate/2;auto expected=render(*target,count),untouched=render(*other,count);for(unsigned i=0;i<count;++i)for(unsigned ch=0;ch<2;++ch){if(variant==6 || variant==7)expected[2*i+ch]*=float(std::min(1.,double(i+1)/64));expected[2*i+ch]+=untouched[2*i+ch];}
        probe::Allocations allocation;equal(render(*e,count,&allocation),expected);noAlloc(allocation);settled(*e,receiver,generation);check(e->playbackCompileContext().midi!=previousMidi,"Acknowledged controller metadata not replaced");
        // The replacement metadata must support undo and redo, not only one swap.
        queue(*e,after,before);auto undo=std::make_unique<AudioEngine>();undo->prepare(before,out,rate,true);undo->seek(e->position());probe::Allocations undoAlloc;const auto tail=unsigned(std::ceil(rate*.04));equal(render(*e,tail+512,&undoAlloc),render(*undo,tail+512),tail+128);noAlloc(undoAlloc);settled(*e,receiver,generation);
        queue(*e,before,after);auto redo=std::make_unique<AudioEngine>();redo->prepare(after,out,rate,true);redo->seek(e->position());probe::Allocations redoAlloc;equal(render(*e,rate*5,&redoAlloc),render(*redo,rate*5),tail+128);noAlloc(redoAlloc);settled(*e,receiver,generation);
        // Seek after publication uses the new initial/loop controller snapshots.
        e->seek(rate/4);redo->seek(rate/4);equal(render(*e,4096),render(*redo,4096));++cases;
    }
    std::cout<<"section boundaries"<<std::endl;
    for(unsigned rate:{44100u,48000u,96000u})for(bool seek:{false,true})for(bool later:{false,true}){std::cout<<"boundary rate="<<rate<<" seek="<<seek<<" later="<<later<<std::endl;auto before=song(sample,0),after=before;if(later){for(auto &c:after.patterns[0].midiControls)if(c.controller==11)c.value=42;}else after.patterns[0].midiControls[0].value=50;auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,rate,true);ref->prepare(after,out,rate,true);const auto at=later?rate/2:0;if(seek){e->seek(at);ref->seek(at);}else{render(*e,at);render(*ref,at);}queue(*e,before,after);equal(render(*e,4096),render(*ref,4096));check(!e->takePlanRejection(),"Boundary controller publication rejected");++cases;}
    std::cout<<"section capacity"<<std::endl;
    {auto before=song(sample,0);before.channels.resize(1);before.patterns[0].notes.resize(1);before.patterns[0].notes[0].duration=Beat(4);before.patterns[0].notes[0].velocity=.0001;before.patterns[0].midiControls.clear();const auto seed=before.clips[0];before.clips.clear();for(unsigned i=0;i<96;++i){auto clip=seed;clip.id=newId();before.clips.push_back(clip);}auto after=before;cc(after,Beat(0),7,25);auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(before,out,48000,true);for(unsigned i=1;i<=33;++i){check(e->instrument(0)->beginMidiControls({i,0}) && ref->instrument(0)->beginMidiControls({i,0}),"Cannot reserve live controller slots");}render(*e,36000);render(*ref,36000);const auto metadata=e->playbackCompileContext().midi;queue(*e,before,after);probe::Allocations a;equal(render(*e,4096,&a),render(*ref,4096));noAlloc(a);e->mainThreadTick();check(e->takePlanRejection() && e->playbackCompileContext().midi==metadata,"Controller capacity rejection modified state or metadata");++cases;}
    std::cout<<"section unsupported"<<std::endl;
    {auto before=song(sample,0),after=before;cc(after,Beat(0),74,30);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);bool failed=false;try{compilePlaybackChange(before,after,e->playbackCompileContext());}catch(const std::exception &){failed=true;}check(failed,"Unsupported sampler CC history accepted");++cases;}
    std::cout<<"section loops"<<std::endl;
    for(unsigned quality:{0u,1u}){auto before=song(sample,quality);before.loopRange=true;before.loopStart=Beat(2);before.loopEnd=Beat(6);auto after=before;after.patterns[0].midiControls[0].value=50;auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(after,out,48000,true);e->setLoop(true);ref->setLoop(true);render(*e,36000);render(*ref,36000);queue(*e,before,after);equal(render(*e,48000*6),render(*ref,48000*6));check(!e->takePlanRejection(),"Retargeted loop snapshots rejected");++cases;}
    {auto before=song(sample,0),first=before;first.patterns[0].midiControls[0].value=50;auto second=first;second.patterns[0].midiControls[0].value=25;auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);render(*e,36000);const auto stale=e->playbackCompileContext();queue(*e,before,first);PlaybackCompiler worker;const auto ticket=worker.submit(std::make_shared<const Document>(first),std::make_shared<const Document>(second),stale);const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);for(;;){if(auto r=worker.take();r && r->ticket==ticket){check(r->retryMidi && r->error.empty() && !r->update,"Stale control compile not marked retryable");break;}check(std::chrono::steady_clock::now()<end,"Stale controller worker timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}render(*e,32);e->mainThreadTick();queue(*e,first,second);auto ref=std::make_unique<AudioEngine>();ref->prepare(second,out,48000,true);ref->seek(e->position());equal(render(*e,4096),render(*ref,4096));check(!e->takePlanRejection(),"Rebased controller update rejected");++cases;}
    {auto before=song(sample,0);before.channels.resize(1);before.patterns[0].notes.resize(1);before.patterns[0].notes[0].duration=Beat(4);before.patterns[0].midiControls.clear();before.channels[0].kind="sf2";before.channels[0].asset=pathToUtf8(root/"tests/fixtures/calibrated-sine.sf2");auto sampler=before;sampler.channels[0].kind="sampler";sampler.channels[0].asset=pathToUtf8(sample);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);render(*e,36000);auto c=e->playbackCompileContext();auto change=compilePlaybackChange(before,sampler,c);check(change && e->queueCompiledPlayback(change,c.generation)==PlaybackQueueResult::Queued,"SF2 to sampler source update not queued");render(*e,2048);e->mainThreadTick();check((e->playbackCompileContext().midi->controlRetargetMask&1)!=0,"Sampler capabilities not adopted with its source");auto after=sampler;cc(after,Beat(0),7,50);queue(*e,sampler,after);render(*e,4096);e->mainThreadTick();check(!e->takePlanRejection(),"Control retarget after source replacement failed");c=e->playbackCompileContext();auto unsupported=before;unsupported.channels[0].kind="raster";unsupported.channels[0].asset.clear();change=compilePlaybackChange(after,unsupported,c);check(!change,"Controlled replacement accepted a source without history replay");queue(*e,after,sampler);render(*e,4096);e->mainThreadTick();c=e->playbackCompileContext();change=compilePlaybackChange(sampler,before,c);check(change && e->queueCompiledPlayback(change,c.generation)==PlaybackQueueResult::Queued,"Sampler to SF2 source update not queued");render(*e,4096);e->mainThreadTick();check((e->playbackCompileContext().midi->controlRetargetMask&1)!=0,"SF2 retarget capability not adopted");auto raster=before;raster.channels[0].kind="raster";raster.channels[0].asset.clear();c=e->playbackCompileContext();change=compilePlaybackChange(before,raster,c);check(change && e->queueCompiledPlayback(change,c.generation)==PlaybackQueueResult::Queued,"SF2 to Raster source update not queued");render(*e,4096);e->mainThreadTick();check((e->playbackCompileContext().midi->controlRetargetMask&1)==0,"Outgoing native retarget capability leaked into Raster");++cases;}
    {auto before=song(sample,1);before.patterns[0].notes[0].duration=Beat(4);auto pattern=before.patterns[0];pattern.id=newId();pattern.name="Independent Clip";pattern.notes.resize(1);pattern.notes[0].id=newId();pattern.notes[0].pitch.value=439;pattern.midiControls[0].value=25;for(auto &v:pattern.midiControls)v.id=newId();auto clip=before.clips[0];clip.id=newId();clip.patternId=pattern.id;before.patterns.push_back(pattern);before.clips.push_back(clip);auto after=before;after.patterns[0].midiControls[0].value=50;auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(after,out,48000,true);render(*e,36000);render(*ref,36000);queue(*e,before,after);equal(render(*e,48000),render(*ref,48000));check(!e->takePlanRejection(),"Independent Clip control update rejected");++cases;}
    {auto before=song(sample,0);before.patterns[0].notes.clear();auto after=before;after.patterns[0].midiControls[0].value=50;auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);render(*e,36000);queue(*e,before,after);const auto silence=render(*e,32);check(std::all_of(silence.begin(),silence.end(),[](auto x){return x==0;}),"Control-only update made audio");e->mainThreadTick();check(e->instrument(0)->midiControlState({midiClipContext(before.clips[0].id,0),0})[4]==50,"Control-only plan state not adopted");auto next=after;next.patterns[0].notes={{newId(),Beat(2),Beat(1),{PitchBinding::AbsoluteHz,431},.8,next.channels[0].id}};const auto c=e->playbackCompileContext();auto update=compilePlaybackChange(after,next,c);check(update && e->queueCompiledPlayback(update,c.generation)==PlaybackQueueResult::Queued,"Note after control-only update not queued");auto ref=std::make_unique<AudioEngine>();ref->prepare(next,out,48000,true);render(*ref,unsigned(e->position()));equal(render(*e,48000),render(*ref,48000));check(!e->takePlanRejection(),"Control-only metadata lost next note update");++cases;}
    for(unsigned controller:{7u,66u}){auto before=song(sample,0);if(controller==7)before.patterns[0].midiControls[0].value=25;auto after=before;for(auto &v:after.patterns[0].midiControls)if(v.controller==controller && v.value>0)v.at=Beat(4);sort(after);auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(after,out,48000,true);render(*e,36000);render(*ref,36000);queue(*e,before,after);equal(render(*e,48000*5),render(*ref,48000*5));check(!e->takePlanRejection(),"Moved MIDI event lost its future schedule or capture");++cases;}
    for(unsigned quality:{0u,1u}){auto before=song(sample,quality);before.clips[0].sourceOffset=Beat(1);auto after=before;after.patterns[0].midiControls[0].value=50;auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(after,out,48000,true);render(*e,36000);render(*ref,36000);const auto old=e->playbackCompileContext();queue(*e,before,after);equal(render(*e,4096),render(*ref,4096));e->mainThreadTick();auto next=after;next.patterns[0].midiControls[0].value=25;bool stale=false;try{compilePlaybackChange(after,next,old);}catch(const PlaybackCompileStale &){stale=true;}check(stale,"Prefix-only snapshot change not detected as stale");queue(*e,after,next);auto nextRef=std::make_unique<AudioEngine>();nextRef->prepare(next,out,48000,true);render(*nextRef,unsigned(e->position()));equal(render(*e,4096),render(*nextRef,4096));check(!e->takePlanRejection(),"Trimmed MIDI prefix did not retarget");++cases;}
    for(unsigned quality:{0u,1u})for(bool afterOn:{false,true}){auto before=song(sample,quality);before.clips[0].sourceOffset=Beat(1);if(!afterOn)before.patterns[0].notes[0].start=Beat(1,2);auto after=before;cc(after,afterOn?Beat(1,2):Beat(1,4),120,0);sort(after);auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);ref->prepare(after,out,48000,true);render(*e,36000);render(*ref,36000);queue(*e,before,after);equal(render(*e,4096),render(*ref,4096));check(!e->takePlanRejection(),"Trimmed All Sound Off history rejected");++cases;}
    {auto before=song(sample,1);before.clips[0].sourceOffset=Beat(1);before.channels[0].sampler.release=.5;auto released=before;cc(released,Beat(1,2),121,0);sort(released);auto killed=released;cc(killed,Beat(3,4),120,0);sort(killed);auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);render(*e,36000);queue(*e,before,released);render(*e,256);e->mainThreadTick();auto ref=std::make_unique<AudioEngine>();ref->prepare(killed,out,48000,true);render(*ref,unsigned(e->position()));const auto tail=render(*e,128),silence=render(*ref,128);double difference=0;for(std::size_t i=0;i<tail.size();++i)difference=std::max(difference,std::abs(double(tail[i])-silence[i]));check(difference>1e-4,"Prefix release tail fixture was not audible");queue(*e,released,killed);equal(render(*e,4096),render(*ref,4096));check(!e->takePlanRejection(),"Prefix kill did not clear an omitted-onset physical tail");++cases;}
    std::cout<<"section mixed"<<std::endl;mixed(sample,plugin,{});++cases;
    std::cout<<"PASS sampler control history: "<<cases<<" audio/atomic cases, context migration, CC7/10/11/64/66/120/121/123, same-key independent notes, other source, undo/redo/seek/future events, frame boundaries, capacity and unsupported rejection, stable receiver and zero host allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
