// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/MidiGateTimeline.h"
#include "engine/MidiPlayback.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
using namespace cw;
namespace {
void check(bool ok,const char *text){if(!ok)throw std::runtime_error(text);}
void equal(const std::vector<float> &a,const std::vector<float> &b){double error=0;check(a.size()==b.size(),"Gate audio length differs");for(std::size_t i=0;i<a.size();++i)error=std::max(error,std::abs(double(a[i])-b[i]));if(error>1e-6){std::size_t first=0,peak=0;for(std::size_t i=0;i<a.size();++i){if(std::abs(double(a[i])-b[i])>1e-6 && first==0)first=i; if(std::abs(double(a[i])-b[i])>std::abs(double(a[peak])-b[peak]))peak=i;}std::cerr<<"gate peak difference "<<error<<" first frame="<<first/2<<" peak frame="<<peak/2<<" actual="<<a[peak]<<" expected="<<b[peak]<<'\n';throw std::runtime_error("Gate update differs from independent per-instrument audio");}}
std::vector<float> render(AudioEngine &e,unsigned frames,probe::Allocations *trace=nullptr){std::vector<float> pcm(frames*2);unsigned at=0,i=0;constexpr unsigned sizes[]{1,73,256,97};while(at<frames){const auto n=std::min(sizes[i++%4],frames-at);if(trace)probe::enter(trace);e.process(pcm.data()+at*2,n);if(trace)probe::leave();at+=n;}check(!e.takePluginProcessingError(),"Gate source processing failed");return pcm;}
Document song(const std::filesystem::path &asset,bool sf2,unsigned quality=0){Document d;d.masterGain=1;d.bpm=120;d.channels[0].kind=sf2?"sf2":"sampler";d.channels[0].asset=pathToUtf8(asset);auto &s=d.channels[0].sampler;s.loop=true;s.attack=.025;s.decay=.15;s.sustain=.7;s.release=.04;s.resamplingQuality=quality;
    d.patterns[0].notes={{newId(),Beat(0),Beat(1,4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id},{newId(),Beat(0),Beat(1,4),{PitchBinding::AbsoluteHz,439},.3,d.channels[0].id}};
    auto cc=[&](Beat at,unsigned number,unsigned value){d.patterns[0].midiControls.push_back({newId(),at,d.channels[0].id,0,number,value,false});};cc(Beat(0),7,93);cc(Beat(0),64,127);cc(Beat(1,8),66,127);cc(Beat(1),11,111);cc(Beat(8),64,0);cc(Beat(10),66,0);d.clips[0].length=Beat(12);return d;}
void off(AudioEngine &e,const Document &d){const MidiControlAddress address{midiClipContext(d.clips[0].id,0),0};check(e.instrument(0)->controlChange(address,64,0) && e.instrument(0)->controlChange(address,66,0),"Independent pedal release failed");}
void model(const Document &d,unsigned rate){const auto plan=compilePlayback(d,rate);std::vector<std::uint64_t> ids,frames{0,1};for(const auto &e:plan.events){if(e.on && !e.pitch && !e.expression)ids.push_back(e.id);frames.push_back(e.frame);if(e.frame)frames.push_back(e.frame-1);frames.push_back(e.frame+1);}for(const auto &e:plan.midiEvents){frames.push_back(e.frame);if(e.frame)frames.push_back(e.frame-1);frames.push_back(e.frame+1);}const auto gates=compileMidiGateTimelines(plan,ids);for(const auto at:frames)for(bool inclusive:{false,true}){const auto chase=chaseMidiPlayback(plan,at,inclusive);for(const auto id:ids){const auto f=gates.find(id);const auto state=f==gates.end()?MidiGateState{}:midiGateAt(f->second,at,inclusive);const auto n=std::find_if(chase.notes.begin(),chase.notes.end(),[&](const auto &e){return e.id==id;});if(state.active!=(n!=chase.notes.end())){std::cerr<<"gate mismatch rate="<<rate<<" frame="<<at<<" inclusive="<<inclusive<<" id="<<id<<" indexed="<<state.active<<" chased="<<(n!=chase.notes.end())<<" offset="<<d.clips[0].sourceOffset.value()<<" controls="<<d.patterns[0].midiControls.size()<<"\n";for(const auto &x:plan.midiEvents)if(x.frame<=at)std::cerr<<"CC "<<x.frame<<" kind="<<x.kind<<" ch="<<x.channel<<" ctx="<<x.address.context<<" midi="<<x.address.channel<<" cc="<<x.controller<<" v="<<x.value<<"\n";for(const auto &x:plan.events)if(x.frame<=at && !x.pitch && !x.expression)std::cerr<<"N "<<x.frame<<" on="<<x.on<<" id="<<x.id<<" ch="<<x.channel<<" ctx="<<x.midi.context<<" midi="<<x.midi.channel<<"\n";throw std::runtime_error("Gate timeline differs from independent chase activity");}if(state.active)check(state.released==n->midiReleased && state.sostenuto==n->midiSostenuto,"Gate timeline lost pedal capture or key release");}}}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected source/output roots");const auto root=std::filesystem::absolute(argv[1]),out=std::filesystem::absolute(argv[2]);std::filesystem::create_directories(out);const auto sample=out/"gate.wav";SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *f=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);check(f,"Gate sample open");std::vector<float> wave(48000);for(unsigned i=0;i<wave.size();++i)wave[i]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));check(sf_writef_float(f,wave.data(),wave.size())==wave.size(),"Gate sample write");sf_close(f);
    unsigned cases=0;
    for(unsigned grid=0;grid<3;++grid)for(unsigned scenario=0;scenario<5;++scenario){
        auto d=song(sample,false);
        auto &clip=d.clips[0];clip.sourceOffset=Beat(1,4);clip.length=Beat(1);
        auto &pattern=d.patterns[0];pattern.notes.resize(1);pattern.midiControls.clear();
        auto &note=pattern.notes.front();
        if(grid==1){note.start=Beat(1,10);note.duration=Beat(1,5);clip.sourceOffset=Beat(3,10);}
        if(grid==2){note.start=Beat(1,6);note.duration=Beat(2,3);clip.sourceOffset=Beat(5,6);}
        const auto add=[&](Beat at,unsigned cc,unsigned value){
            pattern.midiControls.push_back({newId(),at,d.channels[0].id,0,cc,value,false});
        };
        add(Beat{},7,127);
        if(scenario==1)add(clip.sourceOffset,64,127);
        if(scenario==2)add(clip.sourceOffset,66,127);
        if(scenario==3){add(Beat{},64,127);add(clip.sourceOffset,64,0);}
        if(scenario==4){
            add(clip.sourceOffset,64,127);
            pattern.midiCaptureId="trim-off-order";
            note.midiCaptureId=pattern.midiCaptureId;note.midiOffOrder=1;note.midiOffOrderAt=clip.sourceOffset;
            auto &pedal=pattern.midiControls.back();pedal.order=2;pedal.orderAt=pedal.at;
        }
        const bool retained=scenario==1 || scenario==2;
        const auto plan=compilePlayback(d,48000);
        check(std::count_if(plan.events.begin(),plan.events.end(),[](const auto &event){return event.on;})<=1,
              "A fractional endpoint produced duplicate restored notes");
        const auto onset=std::find_if(plan.events.begin(),plan.events.end(),[](const auto &event){return event.on;});
        check((onset!=plan.events.end())==retained,"A key ending at the trim did not follow pedal order");
        if(retained)check(onset->midiReleased && onset->midiSostenuto==(scenario==2),"Trim lost released key or sostenuto state");
        auto engine=std::make_unique<AudioEngine>();engine->prepare(d,out,48000,true);
        const auto rendered=render(*engine,4096);
        check(std::any_of(rendered.begin(),rendered.end(),[](float value){return std::abs(value)>1e-5;})==retained,
              "Boundary pedal state did not match audible sampler output");
    }
    for(unsigned rate:{44100u,48000u,96000u}){
        auto trimmed=song(sample,false);
        auto &clip=trimmed.clips[0];clip.sourceOffset=Beat(1,4*rate);clip.length=Beat(1);
        auto &pattern=trimmed.patterns[0];pattern.midiControls.clear();
        pattern.midiControls.push_back({newId(),clip.sourceOffset,trimmed.channels[0].id,0,120,0,false});
        pattern.notes[1].midiChannel=1;
        auto fresh=pattern.notes[0];fresh.id=newId();fresh.start=clip.sourceOffset;fresh.pitch.value=523.25;
        pattern.notes.push_back(fresh);
        const auto plan=compilePlayback(trimmed,rate);
        const auto oldId=midiRuntimeId(clip,{&pattern.notes[0],0,0,0,0});
        check(std::none_of(plan.events.begin(),plan.events.end(),[&](const auto &event){return event.id==oldId;}),
              "CC120 at the trim resurrected a note from the preceding fraction of a sample");
        auto reference=trimmed;
        reference.patterns[0].notes.erase(reference.patterns[0].notes.begin());
        auto actualEngine=std::make_unique<AudioEngine>(),referenceEngine=std::make_unique<AudioEngine>();
        actualEngine->prepare(trimmed,out,rate,true);
        referenceEngine->prepare(reference,out,rate,true);
        const auto expected=render(*referenceEngine,2048);
        check(std::any_of(expected.begin(),expected.end(),[](float value){return std::abs(value)>1e-4;}),
              "Fresh or unrelated note reference was silent");
        equal(render(*actualEngine,2048),expected);
    }
    for(unsigned rate:{44100u,48000u,96000u})for(bool crop:{false,true})for(unsigned variant:{0u,1u,2u,3u}){auto d=song(sample,false);if(crop){d.clips[0].sourceOffset=Beat(1,4);d.clips[0].repeat=true;d.clips[0].loopLength=Beat(3);}
        if(variant){d.patterns[0].midiControls.push_back({newId(),Beat(1,2),d.channels[0].id,0,variant==1?120u:variant==2?121u:123u,0,false});std::stable_sort(d.patterns[0].midiControls.begin(),d.patterns[0].midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});}model(d,rate);}
    for(unsigned backend:{0u,1u,2u})for(unsigned rate:{44100u,48000u,96000u})for(unsigned operation:{0u,1u,2u,3u,4u}){
        const auto asset=backend==2?root/"tests/fixtures/calibrated-sine.sf2":sample;auto before=song(asset,backend==2,backend==1?1:0),after=before;const auto original=before.patterns[0].notes[0];std::cout<<"case backend="<<backend<<" rate="<<rate<<" operation="<<operation<<std::endl;
        if(operation==0)after.patterns[0].notes.erase(after.patterns[0].notes.begin());else if(operation==1)after.patterns[0].notes[0].start=Beat(4);else if(operation==2){if(backend==2)continue;after.patterns[0].notes[0].velocity=.4;}else after.patterns[0].notes[0].duration=operation==3?Beat(4):Beat(1,16);
        auto only=operation>=3?after:before,other=before;only.patterns[0].notes.resize(1);other.patterns[0].notes.erase(other.patterns[0].notes.begin());auto e=std::make_unique<AudioEngine>(),target=std::make_unique<AudioEngine>(),unrelated=std::make_unique<AudioEngine>();for(auto [p,d]:{std::pair{e.get(),&before},std::pair{target.get(),&only},std::pair{unrelated.get(),&other}})p->prepare(*d,asset.parent_path(),rate,true);
        const auto at=rate*3/4;auto prefix=render(*e,at),a=render(*target,at),b=render(*unrelated,at);for(std::size_t i=0;i<a.size();++i)a[i]+=b[i];equal(prefix,a);
        auto *receiver=e->instrument(0);const auto generation=e->playbackGeneration();auto context=e->playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && update->hasMidiGateEdits,"Native gate edit did not compile");check(e->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Already-started gate edit not queued");
        if(operation<2)off(*target,only);const auto count=rate*4;std::vector<float> expected;
        if(operation==1 && backend==2){
            // Keep this independent SF2 receiver's original render history. A fresh
            // synth has a different internal 64-frame voice clock after idle audio.
            auto &source=*target->instrument(0);const MidiControlAddress address{midiClipContext(only.clips[0].id,0),0};
            check(source.controlChange(address,64,127) && source.controlChange(address,66,127),"Reference pedals not restored");
            const auto plan=compilePlayback(after,rate);const auto onset=std::find_if(plan.events.begin(),plan.events.end(),[&](const auto &v){return v.on && !v.pitch && !v.expression && v.hz==431;});check(onset!=plan.events.end(),"Missing moved reference onset");
            const auto stop=std::find_if(plan.events.begin(),plan.events.end(),[&](const auto &v){return !v.on && !v.pitch && !v.expression && v.id==onset->id;});check(stop!=plan.events.end(),"Missing moved reference offset");
            expected=render(*target,unsigned(onset->frame-at));check(source.noteOnWithMidi(onset->id,onset->hz,onset->velocity,address),"Independent moved Note On failed");
            auto middle=render(*target,unsigned(stop->frame-onset->frame));expected.insert(expected.end(),middle.begin(),middle.end());source.noteOff(onset->id);
            auto tail=render(*target,count-unsigned(stop->frame-at));expected.insert(expected.end(),tail.begin(),tail.end());
        }else expected=render(*target,count);
        auto untouched=render(*unrelated,count);
        if(operation==1 && backend!=2){auto later=after;later.patterns[0].notes.resize(1);auto newVoice=std::make_unique<AudioEngine>();newVoice->prepare(later,asset.parent_path(),rate,true);render(*newVoice,at);const auto fresh=render(*newVoice,count);for(std::size_t i=0;i<expected.size();++i)expected[i]+=fresh[i];}
        if(operation==2)for(unsigned i=0;i<count;++i){const auto gain=i<64?1-.5*double(i+1)/64:.5;expected[i*2]*=float(gain);expected[i*2+1]*=float(gain);}
        for(std::size_t i=0;i<expected.size();++i)expected[i]+=untouched[i];probe::Allocations allocations;equal(render(*e,count,&allocations),expected);check(allocations.allocations==0 && allocations.deallocations==0,"Gate publication allocated/deleted C++ objects");e->mainThreadTick();check(e->instrument(0)==receiver && e->playbackGeneration()==generation && !e->takePlanRejection(),"Gate publication reset or rejected its source");++cases;
    }
    // Moving a sounding sampler note backwards reconstructs its integrated
    // sample phase and envelope; only this note receives a 64-sample crossfade.
    for(unsigned quality:{0u,1u})for(unsigned rate:{44100u,48000u,96000u})for(bool withVolume:{false,true}){
        auto before=song(sample,false,quality);before.patterns[0].notes[0].start=Beat(3,2);
        if(withVolume)before.patterns[0].notes[0].volumeCurve={{Beat{},.75,true},{Beat(1,8),.375,true}};
        auto after=before;after.patterns[0].notes[0].start=Beat(0);
        auto oldOnly=before,newOnly=after,other=before;oldOnly.patterns[0].notes.resize(1);newOnly.patterns[0].notes.resize(1);other.patterns[0].notes.erase(other.patterns[0].notes.begin());
        auto engine=std::make_unique<AudioEngine>(),old=std::make_unique<AudioEngine>(),next=std::make_unique<AudioEngine>(),untouched=std::make_unique<AudioEngine>();
        for(auto [e,d]:{std::pair{engine.get(),&before},std::pair{old.get(),&oldOnly},std::pair{next.get(),&newOnly},std::pair{untouched.get(),&other}})e->prepare(*d,sample.parent_path(),rate,true);
        const auto at=rate*3/2;render(*engine,at);render(*old,at);render(*untouched,at);next->seek(at);
        auto context=engine->playbackCompileContext();auto change=compilePlaybackChange(before,after,context);check(change && change->hasMidiGateEdits && engine->queueCompiledPlayback(change,context.generation)==PlaybackQueueResult::Queued,"Backward gate edit not queued");
        const auto count=rate*3;auto a=render(*old,count),b=render(*next,count),c=render(*untouched,count);for(unsigned i=0;i<count;++i)for(unsigned ch=0;ch<2;++ch){const auto t=std::min(1.,double(i+1)/64);a[2*i+ch]=float(a[2*i+ch]*(1-t)+b[2*i+ch]*t)+c[2*i+ch];}
        probe::Allocations allocations;equal(render(*engine,count,&allocations),a);check(!engine->takePlanRejection() && allocations.allocations==0 && allocations.deallocations==0,"Backward reconstruction rejected or allocated");++cases;
    }
    // At frame zero normal playback has unconsumed events, whereas seek(0)
    // has already restored them. Both must publish exactly once.
    for(bool sought:{false,true}){auto before=song(sample,false),after=before;after.patterns[0].notes.erase(after.patterns[0].notes.begin());auto e=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);reference->prepare(after,out,48000,true);if(sought){e->seek(0);reference->seek(0);}auto c=e->playbackCompileContext();auto change=compilePlaybackChange(before,after,c);check(e->queueCompiledPlayback(change,c.generation)==PlaybackQueueResult::Queued,"Frame-zero gate edit not queued");equal(render(*e,24000),render(*reference,24000));check(!e->takePlanRejection(),"Frame-zero gate edit rejected");++cases;}
    // Reject a whole batch before changing an existing velocity if the new
    // reconstructed voice would steal any of the 128 live physical voices.
    {auto before=song(sample,false);const auto seed=before.patterns[0].notes[0];before.patterns[0].notes.clear();for(unsigned i=0;i<128;++i){auto n=seed;n.id=newId();n.velocity=.005;n.pitch.value=220+i;before.patterns[0].notes.push_back(n);}auto after=before;after.patterns[0].notes[0].velocity=.002;auto added=seed;added.id=newId();after.patterns[0].notes.push_back(added);auto e=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);reference->prepare(before,out,48000,true);equal(render(*e,36000),render(*reference,36000));auto c=e->playbackCompileContext();auto change=compilePlaybackChange(before,after,c);check(e->queueCompiledPlayback(change,c.generation)==PlaybackQueueResult::Queued,"Capacity gate batch not queued");probe::Allocations allocations;equal(render(*e,4096,&allocations),render(*reference,4096));check(e->takePlanRejection() && allocations.allocations==0 && allocations.deallocations==0,"Capacity rejection was not atomic/allocation free");++cases;}
    std::cout<<"PASS MIDI gate index and "<<cases<<" independent audio edits: dual pedal deletion, forward move, velocity ramp, unrelated same-key microtones, duration changes, backwards reconstruction, frame-zero/seek, capacity rejection, three rates, native linear/sinc/SF2, stable receiver and zero host allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
