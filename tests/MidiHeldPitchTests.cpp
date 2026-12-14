// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/MidiPlayback.h"
#include "instruments/BuiltinFactory.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <chrono>
#include <thread>
using namespace cw;
namespace {
void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
void equal(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"Length mismatch");double error=0;for(std::size_t i=0;i<a.size();++i)error=std::max(error,std::abs(double(a[i])-b[i]));if(error>1e-6){std::cerr<<"peak error="<<error<<'\n';throw std::runtime_error("Held-pitch publication changed phase, envelope or an unrelated note");}}
std::vector<float> render(AudioEngine &e,unsigned frames,probe::Allocations *trace=nullptr){std::vector<float> pcm(frames*2);unsigned at=0,i=0;constexpr unsigned blocks[]{1,73,256,97};while(at<frames){const auto n=std::min(blocks[i++%4],frames-at);if(trace)probe::enter(trace);e.process(pcm.data()+at*2,n);if(trace)probe::leave();at+=n;}check(!e.takePluginProcessingError(),"Held-pitch source failed");return pcm;}
double frequency(const std::vector<float> &pcm,unsigned rate){std::vector<double> crossings;for(unsigned i=rate/10+1;i<rate/3;++i){const auto a=pcm[(i-1)*2],b=pcm[i*2];if(a<0 && b>=0)crossings.push_back(i-1-double(a)/(b-a));}check(crossings.size()>10,"No pitched output");return (crossings.size()-1)*rate/(crossings.back()-crossings.front());}
Document song(const std::filesystem::path &asset,bool sf2,unsigned quality,unsigned pedal,bool other){
    Document d;d.masterGain=1;d.bpm=120;d.channels[0].kind=sf2?"sf2":"sampler";d.channels[0].asset=pathToUtf8(asset);auto &s=d.channels[0].sampler;s.loop=true;s.attack=.025;s.decay=.15;s.sustain=.7;s.release=.04;s.resamplingQuality=quality;
    d.patterns[0].notes={{newId(),Beat(0),pedal?Beat(1,4):Beat(4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id}};
    if(other)d.patterns[0].notes.push_back({newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,777},.3,d.channels[0].id});
    auto cc=[&](Beat at,unsigned number,unsigned value){d.patterns[0].midiControls.push_back({newId(),at,d.channels[0].id,0,number,value,false});};cc(Beat(0),7,93);cc(Beat(1),11,111);
    if(pedal==1){cc(Beat(0),64,127);cc(Beat(4),64,0);}if(pedal==2){cc(Beat(1,8),66,127);cc(Beat(4),66,0);}
    std::stable_sort(d.patterns[0].midiControls.begin(),d.patterns[0].midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});d.clips[0].length=Beat(6);validate(d);return d;
}
// Independent schedule driver: direct builtin receiver, no AudioEngine update,
// interval lookup, retarget capability query or publication reconciliation.
std::vector<float> oracle(const Document &before,const Document &after,const std::filesystem::path &root,unsigned rate,unsigned adoption,unsigned frames){
    auto old=compilePlayback(before,rate),next=compilePlayback(after,rate);std::vector<std::unique_ptr<IInstrument>> sources;sources.push_back(makeBuiltinInstrument(before.channels[0],root,rate,true));prepareMidiPlayback(old,sources);next.midiInitial=old.midiInitial;
    auto &instrument=*sources[0];const auto id=old.events.front().id;auto *plan=&old;std::size_t event=0,midi=0;unsigned cursor=0;std::vector<float> pcm(frames*2);
    while(cursor<frames){
        if(cursor==adoption){double hz=0;for(const auto &e:next.events)if(e.id==id && e.frame<=cursor && (e.on || e.pitch))hz=e.hz;check(hz>0,"Oracle pitch missing");instrument.setPitch(id,hz);plan=&next;event=std::lower_bound(plan->events.begin(),plan->events.end(),cursor,[](const auto &e,auto at){return e.frame<at;})-plan->events.begin();}
        while(midi<plan->midiEvents.size() && plan->midiEvents[midi].frame<=cursor)check(dispatchMidiPlayback(instrument,*plan,plan->midiEvents[midi++]),"Oracle controller failed");
        while(event<plan->events.size() && plan->events[event].frame<=cursor){const auto &e=plan->events[event++];if(e.pitch)instrument.setPitch(e.id,e.hz);else if(e.expression){if(e.expression==3)instrument.setNoteVolume(e.id,e.expressionValue);}else if(e.on){if(e.elapsedSeconds)instrument.seekNoteWithMidi(e.id,e.hz,e.velocity,e.historyAt(cursor,rate),e.midi);else instrument.noteOnWithMidi(e.id,e.hz,e.velocity,e.midi);}else instrument.noteOff(e.id);}
        auto count=std::min(256u,frames-cursor);if(cursor<adoption)count=std::min(count,adoption-cursor);if(event<plan->events.size())count=std::min<std::uint64_t>(count,plan->events[event].frame-cursor);if(midi<plan->midiEvents.size())count=std::min<std::uint64_t>(count,plan->midiEvents[midi].frame-cursor);check(count,"Oracle did not advance");instrument.render(pcm.data()+cursor*2,int(count));cursor+=count;
    }if(before.channels[0].kind!="sampler")for(auto &x:pcm)x*=Note::velocityPlaybackGain;return pcm;
}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected source and output directories");const auto root=std::filesystem::absolute(argv[1]),out=std::filesystem::absolute(argv[2]);std::filesystem::create_directories(out);const auto sample=out/"held.wav";
    SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);check(file,"Source open failed");std::vector<float> wave(48000);for(unsigned i=0;i<wave.size();++i)wave[i]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));check(sf_writef_float(file,wave.data(),wave.size())==wave.size(),"Source write failed");sf_close(file);
    unsigned cases=0;
    for(unsigned backend:{0u,1u,2u})for(unsigned rate:{44100u,48000u,96000u})for(unsigned pedal:{0u,1u,2u})for(bool curve:{false,true})for(bool other:{false,true}){
        const auto asset=backend==2?root/"tests/fixtures/calibrated-sine.sf2":sample;auto before=song(asset,backend==2,backend==1?1:0,pedal,other),after=before;after.patterns[0].notes[0].pitch.value=564.707394928;
        if(curve)after.patterns[0].notes[0].pitchCurve={{Beat(0),0},{Beat(1,8),23},{Beat(1),-17},{Beat(2),32},{Beat(3),9}};
        const unsigned adoption=rate*3/4,frames=rate*3;auto engine=std::make_unique<AudioEngine>();engine->prepare(before,asset.parent_path(),rate,true);auto *receiver=engine->instrument(0);const auto generation=engine->playbackGeneration();auto prefix=render(*engine,adoption);
        const auto context=engine->playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && update->hasMidiPitchRetarget && update->safeUntil==UINT64_MAX,"Held pitch-only change not classified for native retarget");
        check(engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Already-started pitch update rejected");probe::Allocations trace;auto tail=render(*engine,frames-adoption,&trace);check(trace.allocations==0 && trace.deallocations==0,"Held pitch publication allocated/deleted host objects");prefix.insert(prefix.end(),tail.begin(),tail.end());equal(prefix,oracle(before,after,asset.parent_path(),rate,adoption,frames));
        if(!curve && !other)check(std::abs(1200*std::log2(frequency(tail,rate)/564.707394928))<.1,"Retarget did not actually change sounding frequency");engine->mainThreadTick();check(engine->instrument(0)==receiver && engine->playbackGeneration()==generation && !engine->takePlanRejection(),"Held pitch update replaced/reset its source");++cases;
    }
    // Both cursor conventions: normal playback has not consumed events at frame 0;
    // seek(0) already has. Do not drop or duplicate that Note On on publication.
    for(bool seek:{false,true}){auto before=song(sample,false,0,1,false),after=before;after.patterns[0].notes[0].pitch.value=564.707394928;auto e=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);reference->prepare(seek?before:after,out,48000,true);const auto id=compilePlayback(before,48000).events.front().id;if(seek){e->seek(0);reference->seek(0);reference->instrument(0)->setPitch(id,564.707394928);}auto context=e->playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && e->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Cursor update rejected");equal(render(*e,4800),render(*reference,4800));check(e->instrument(0)->logicalVoices()==1,"Cursor retarget dropped/duplicated a voice");equal(render(*e,19200),render(*reference,19200));}
    // A receiver range failure must reject the entire batch before changing a
    // different valid voice. The old plan remains playable and unchanged.
    {auto before=song(sample,false,1,1,true);before.channels[0].sampler.rootHz=.2;before.patterns[0].notes[0].pitch.value=3;before.patterns[0].notes[1].pitch.value=4.3;auto after=before;const auto identity=compilePlayback(before,48000);std::uint64_t firstId=0,secondId=0;for(const auto &event:identity.events)if(event.on){if(event.hz==3)firstId=event.id;if(event.hz==4.3)secondId=event.id;}check(firstId && secondId,"Range identities missing");after.patterns[0].notes[0].pitch.value=firstId<secondId?5:100;after.patterns[0].notes[1].pitch.value=firstId<secondId?100:5;auto e=std::make_unique<AudioEngine>(),ref=std::make_unique<AudioEngine>();for(auto *p:{e.get(),ref.get()})p->prepare(before,out,48000,true);equal(render(*e,36000),render(*ref,36000));auto context=e->playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && update->hasMidiPitchRetarget && e->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Range test not queued");equal(render(*e,12000),render(*ref,12000));check(e->takePlanRejection(),"Unsupported active SRC ratio was not rejected atomically");}
    {auto before=song(sample,false,0,0,false);before.patterns[0].notes[0].duration=Beat(1,4);auto after=before;after.patterns[0].notes[0].pitch.value=564.707394928;auto e=std::make_unique<AudioEngine>();e->prepare(before,out,48000,true);render(*e,36000);check(e->instrument(0)->logicalVoices()==0,"Inactive test still sounding");auto context=e->playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && e->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Inactive score edit rejected");const auto pcm=render(*e,12000);check(std::all_of(pcm.begin(),pcm.end(),[](float x){return x==0;}) && e->instrument(0)->logicalVoices()==0,"Pitch edit resurrected a finished voice");}
    const auto longSample=out/"stream-held.wav";{SF_INFO format{};format.samplerate=48000;format.channels=1;format.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *f=sf_wchar_open(longSample.c_str(),SFM_WRITE,&format);check(f,"Long source open failed");std::array<float,8192> block{};for(unsigned offset=0;offset<4000000;){const auto n=std::min(8192u,4000000-offset);for(unsigned i=0;i<n;++i)block[i]=float(.2*std::sin(2*std::numbers::pi*440*(offset+i)/48000));check(sf_writef_float(f,block.data(),n)==n,"Long source incomplete");offset+=n;}sf_close(f);}
    for(unsigned quality:{0u,1u}){
        auto before=song(longSample,false,quality,1,false);before.patterns[0].notes[0].pitch.value=110;before.patterns[0].midiControls.back().at=Beat(512);before.clips[0].length=Beat(1024);auto after=before;after.patterns[0].notes[0].pitch.value=11000;
        auto e=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();constexpr unsigned adoption=4000000;const NotePlaybackHistory history{double(adoption)/48000,110*double(adoption)/48000};
        for(auto *p:{e.get(),reference.get()}){p->prepare(before,out,48000,false);check(p->instrument(0)->usesStreaming(),"Long source was not streamed");p->instrument(0)->prefetchNoteWithHistory(110,history,true);p->seek(adoption);}
        reference->instrument(0)->prefetchNoteWithHistory(11000,history,true);const auto identity=compilePlayback(before,48000).events.front().id;auto context=e->playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && update->hasMidiPitchRetarget && e->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,"Streaming retarget rejected");
        bool adopted=false;unsigned pendingBlocks=0;probe::Allocations allocations;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!adopted){auto actual=render(*e,32,&allocations);e->mainThreadTick();check(!e->takePlanRejection(),"Streaming retarget failed instead of waiting for its cache");adopted=!e->playbackUpdatePending();if(adopted)reference->instrument(0)->setPitch(identity,11000);else ++pendingBlocks;equal(actual,render(*reference,32));check(std::chrono::steady_clock::now()<deadline,"Streaming retarget cache wait timed out");if(!adopted)std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        equal(render(*e,2048,&allocations),render(*reference,2048));check(allocations.allocations==0 && allocations.deallocations==0,"Streaming readiness allocated on the audio owner");std::cout<<"Streaming quality "<<quality<<" pending blocks "<<pendingBlocks<<std::endl;
    }
    std::cout<<"PASS held-pitch: "<<cases<<" independent schedule/audio oracles; native linear/sinc/SF2, 3 rates, key/sustain/sostenuto, curve cursor, unrelated voices, atomic range rejection, frame-zero/seek, inactive preservation and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
