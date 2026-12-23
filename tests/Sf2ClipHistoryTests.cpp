// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2ClipHistory.h"
#include "engine/Sf2HistoryReplay.h"
#include "engine/MidiPlayback.h"
#include "core/Paths.h"
#include "Sf2ExpressionTestAccess.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <stdexcept>
using namespace cw;
namespace {
void check(bool value,const char *text){if(!value)throw std::runtime_error(text);}
template<class F>void fails(F &&f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid Clip history accepted");}
Document song(const std::filesystem::path &file,bool ramp,bool controls=true,bool curves=false){
    Document d;d.bpm=120;d.masterGain=1;d.channels[0].asset=pathToUtf8(file);d.channels[0].kind="sf2";
    if(ramp)d.tempo={{newId(),Beat(0),120,true},{newId(),Beat(4),180,false}};
    d.clips[0].sourceOffset=Beat(1);d.clips[0].length=Beat(5);d.clips[0].repeat=true;d.clips[0].loopLength=Beat(2);
    d.patterns[0].notes={{"a",Beat(0),Beat(6),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id},{"b",Beat(1,4),Beat(1,4),{PitchBinding::AbsoluteHz,439},.5,d.channels[0].id},{"c",Beat(3,2),Beat(1,4),{PitchBinding::AbsoluteHz,457},.4,d.channels[0].id}};
    d.patterns[0].notes[0].pressureCurve={{Beat(0),.6}};d.patterns[0].notes[0].brightnessCurve={{Beat(0),.4}};
    if(curves){d.patterns[0].notes[0].pitchCurve={{Beat(0),0},{Beat(2),100}};d.patterns[0].notes[0].pressureCurve.push_back({Beat(2),.8});d.patterns[0].notes[0].brightnessCurve.push_back({Beat(2),.2});}
    if(controls)d.patterns[0].midiControls={{newId(),Beat(0),d.channels[0].id,0,0,0,false,MidiControlKind::ProgramChange},{newId(),Beat(0),d.channels[0].id,0,64,127,false},{newId(),Beat(1,4),d.channels[0].id,0,7,80,false},{newId(),Beat(1,2),d.channels[0].id,0,11,70,false},{newId(),Beat(3,4),d.channels[0].id,0,10,20,false},{newId(),Beat(5,4),d.channels[0].id,0,64,0,false}};
    auto other=d.channels[0];other.id="other";d.channels.push_back(other);d.patterns[0].notes.push_back({"ghost",Beat(0),Beat(6),{PitchBinding::AbsoluteHz,777},.6,other.id});
    if(controls){d.patterns[0].midiControls.push_back({newId(),Beat(1,2),other.id,0,7,0,false});std::stable_sort(d.patterns[0].midiControls.begin(),d.patterns[0].midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});}
    return d;
}
std::vector<float> render(Sf2Instrument &source,unsigned frames){std::vector<float> pcm(frames*2);unsigned at=0,i=0;constexpr unsigned blocks[]{1,73,256,97};while(at<frames){auto n=std::min(blocks[i++%4],frames-at);source.render(pcm.data()+2*at,n);at+=n;}check(!source.takeProcessingError(),"Clip history processing failed");return pcm;}
void equal(const std::vector<float> &a,const std::vector<float> &b){double peak=0,energy=0;for(std::size_t i=0;i<a.size();++i){peak=std::max(peak,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}check(energy>1e-10,"Clip reference unexpectedly silent");if(peak>1e-6){std::cerr<<"Clip PCM peak="<<peak<<'\n';throw std::runtime_error("Clip replay differs from independent original-onset audio");}}
void reference(Sf2Instrument &s,const Document &d,unsigned cycle,unsigned rate,std::uint64_t target,std::int64_t bias,bool inclusive){
    const auto &clip=d.clips[0];const double base=cycle*2.,origin=base-clip.sourceOffset.value(),window=std::min(2.,5.-base);const TempoMap tempo(d);
    auto frame=[&](double beat){return std::uint64_t(std::llround(tempo.secondsAt(beat)*rate)+bias);};
    const auto context=d.patterns[0].midiControls.empty()?UINT64_MAX:midiClipContext(clip.id,cycle);const MidiControlAddress address{context,0};
    auto id=[&](unsigned n){return midiRuntimeId(clip,{&d.patterns[0].notes[n],0,0,0,cycle});};
    struct Action{std::uint64_t at;unsigned order;std::function<void()> apply;};std::vector<Action> actions;
    if(!d.patterns[0].midiControls.empty()){
        actions.push_back({frame(origin),0,[&]{check(s.beginMidiControls(address) && s.programChange(address,0) && s.controlChangeAt(address,64,127,std::int64_t(frame(origin))),"Reference initial controls failed");}});
        for(auto [beat,cc,value]:{std::tuple{.25,7u,80u},std::tuple{.5,11u,70u},std::tuple{.75,10u,20u},std::tuple{1.25,64u,0u}})if(beat<clip.sourceOffset.value()+window)actions.push_back({frame(origin+beat),0,[&,cc,value,beat]{check(s.controlChangeAt(address,cc,value,std::int64_t(frame(origin+beat))),"Reference controller failed");}});
        actions.push_back({frame(base+window),0,[&]{s.endMidiControls(address);}});
    }
    for(unsigned n=0;n<3;++n){const auto &note=d.patterns[0].notes[n];if(note.start.value()>=clip.sourceOffset.value()+window)continue;
        actions.push_back({frame(origin+note.start.value()),2,[&,n]{const auto &x=d.patterns[0].notes[n];check(s.noteOnWithMidi(id(n),x.pitch.value,x.velocity,address),"Reference note failed");}});
        actions.push_back({frame(std::min(origin+note.start.value()+note.duration.value(),base+window)),1,[&,n]{s.noteOff(id(n));}});
        if(n==0)actions.push_back({frame(origin),3,[&]{s.setPlaybackExpression(id(0),1,.6,std::int64_t(frame(origin)));s.setPlaybackExpression(id(0),2,.4,std::int64_t(frame(origin)));}});
    }
    if(!d.patterns[0].notes[0].pitchCurve.empty()){
        const auto on=std::llround(tempo.secondsAt(origin)*rate),cut=std::llround(tempo.secondsAt(base)*rate),last=std::int64_t(target)-bias;
        auto age=[&](std::int64_t raw){return tempo.beatAt(double(raw)/rate)-origin;};
        auto pitch=[&](std::int64_t raw,double elapsed){actions.push_back({std::uint64_t(raw+bias),3,[&,elapsed]{s.setPitch(id(0),431*std::exp2(50*elapsed/1200));}});};
        auto expression=[&](std::int64_t raw,double elapsed){actions.push_back({std::uint64_t(raw+bias),4,[&,raw,elapsed]{s.setPlaybackExpression(id(0),1,.6+.1*elapsed,raw+bias);s.setPlaybackExpression(id(0),2,.4-.1*elapsed,raw+bias);}});};
        for(auto raw=on+64;raw<=last;raw+=64){pitch(raw,age(raw));if(raw<cut)expression(raw,age(raw));}
        pitch(cut,clip.sourceOffset.value());expression(cut,clip.sourceOffset.value());
        for(auto raw=cut+64;raw<=last;raw+=64)expression(raw,age(raw));
    }
    std::stable_sort(actions.begin(),actions.end(),[](const auto &a,const auto &b){return a.at<b.at || (a.at==b.at && a.order<b.order);});
    std::uint64_t at=0;for(auto &action:actions){if(action.at>target || (action.at==target && !inclusive))break;if(action.at>at)render(s,unsigned(action.at-at));at=action.at;action.apply();}if(target>at)render(s,unsigned(target-at));
}
}
static void masterExpressionCases(const std::filesystem::path &asset){
 constexpr double rate=48000;const MidiControlAddress a{9,2},b{9,3},c{10,2};Sf2Instrument source(asset,rate),reference(asset,rate);
 for(auto address:{a,b,c})check(source.beginMidiControls(address) && reference.beginMidiControls(address),"SF2 manager context setup failed");
 probe::Allocations trace;auto master=[&](double value,bool brightness){probe::enter(&trace);const auto okay=source.setPlaybackMasterExpression(a,value,brightness);probe::leave();check(okay,"SF2 manager expression rejected");};
 auto render=[&](IInstrument &instrument,unsigned frames=4096){std::vector<float> audio(frames*2);for(unsigned at=0;at<frames;at+=256){probe::enter(&trace);instrument.render(audio.data()+at*2,std::min(256u,frames-at));probe::leave();check(!instrument.takeProcessingError(),"SF2 master render failed");}return audio;};
 auto equal=[&](const auto &x,const auto &y){check(x.size()==y.size(),"SF2 master PCM length mismatch");for(std::size_t i=0;i<x.size();++i)check(std::abs(x[i]-y[i])<1e-6,"SF2 master PCM differs from independent explicit-expression reference");};
 auto q=[](double value){return int(std::lround(value*127));};
 auto read=[&](IInstrument &instrument,std::uint64_t id,unsigned pressure,unsigned brightness){const auto actual=Sf2ExpressionTestAccess::read(instrument,id);if(actual!=std::array<unsigned,2>{pressure,brightness})std::cerr<<"SF2_MASTER id="<<id<<" actual="<<actual[0]<<","<<actual[1]<<" expected="<<pressure<<","<<brightness<<" font="<<pathToUtf8(asset.filename())<<"\n";check(actual==std::array<unsigned,2>{pressure,brightness},"SF2 native pressure/brightness differs from expected manager/member result");};
 master(.5,false);master(.7,true);
 // Native shadow setup is the independent onset oracle: no manager metadata.
 check(fluid_synth_channel_pressure(Sf2ExpressionTestAccess::native(reference),128,q(.5))==FLUID_OK && fluid_synth_cc(Sf2ExpressionTestAccess::native(reference),128,74,q(.7))==FLUID_OK,"Reference shadow setup failed");
 for(auto *s:std::array<Sf2Instrument *,2>{&source,&reference})check(s->noteOnWithMidi(1,431,1,a) && s->noteOnWithMidi(3,660,1,b) && s->noteOnWithMidi(4,880,1,c),"SF2 master baseline notes failed");
 check(source.setPressure(1,.25) && source.setBrightness(1,.2) && reference.setPressure(1,64./127) && reference.setBrightness(1,50./127),"SF2 member expression failed");read(source,1,64,50);const auto nativeB=Sf2ExpressionTestAccess::read(reference,3),nativeC=Sf2ExpressionTestAccess::read(reference,4);read(source,3,nativeB[0],nativeB[1]);read(source,4,nativeC[0],nativeC[1]);equal(render(source),render(reference));
 const auto unchanged=source.midiControlState(a);for(double bad:{-.1,1.1,std::numeric_limits<double>::quiet_NaN()})check(!source.setPlaybackMasterExpression(a,bad,false),"Invalid SF2 master accepted");check(source.midiControlState(a)==unchanged,"Invalid SF2 master changed context");
 for(auto *s:std::array<Sf2Instrument *,2>{&source,&reference}){check(s->controlChange(a,64,127),"SF2 master pedal setup failed");s->noteOff(1);}
 master(1,false);master(.1,true);check(reference.setPressure(1,1) && reference.setBrightness(1,0),"SF2 released reference rejected");read(source,1,127,0);read(source,3,nativeB[0],nativeB[1]);read(source,4,nativeC[0],nativeC[1]);equal(render(source),render(reference));
 const auto snapshot=source.midiControlState(a);check(snapshot[4]==2 && snapshot[5]==128 && snapshot[9]==14,"SF2 v2 master snapshot missing");
 Sf2Instrument restored(asset,rate),fresh(asset,rate);check(restored.restoreMidiControlState(a,snapshot) && restored.midiControlState(a)==snapshot,"SF2 v2 snapshot did not roundtrip");check(fresh.beginMidiControls(a),"SF2 restored reference init failed");
 check(fluid_synth_channel_pressure(Sf2ExpressionTestAccess::native(fresh),128,127)==FLUID_OK && fluid_synth_cc(Sf2ExpressionTestAccess::native(fresh),128,74,13)==FLUID_OK,"SF2 restored reference shadow failed");
 check(restored.noteOnWithMidi(5,445,1,a) && fresh.noteOnWithMidi(5,445,1,a),"SF2 restored note failed");read(restored,5,127,13);equal(render(restored),render(fresh));
 auto edited=snapshot;edited[5]=26;edited[9]=115;const MidiControlEdit change{a,edited};check(restored.prepareMidiControlEdits({&change,1}),"SF2 v2 retarget preflight failed");restored.applyMidiControlEdits({&change,1});check(fresh.setPressure(5,25./127) && fresh.setBrightness(5,114./127),"SF2 retarget reference failed");read(restored,5,25,114);equal(render(restored),render(fresh));
 const auto beforeInvalid=restored.midiControlState(a);check(beforeInvalid[4]==2 && beforeInvalid[5]==26 && beforeInvalid[9]==115,"SF2 live edit did not retain manager metadata");auto malformed=edited;malformed[5]=129;const MidiControlEdit bad{a,malformed};check(!restored.prepareMidiControlEdits({&bad,1}) && restored.midiControlState(a)==beforeInvalid,"Invalid SF2 v2 header mutated state");
 const auto legacy=source.midiControlState(b);check(legacy[4]==1 && !legacy[5] && !legacy[9],"Unused SF2 master upgraded legacy snapshot");check(restored.restoreMidiControlState(a,legacy),"Legacy SF2 snapshot restore failed");const auto restoredLegacy=restored.midiControlState(a);check(restoredLegacy[4]==1 && !restoredLegacy[5] && !restoredLegacy[9] && restoredLegacy[6]==legacy[6] && restoredLegacy[7]==legacy[7] && restoredLegacy[8]==legacy[8] && restoredLegacy[10]==legacy[10] && restoredLegacy[11]==legacy[11],"Legacy SF2 snapshot retained manager/preset state");check(restored.noteOnWithMidi(6,445,1,a),"Legacy SF2 restored note failed");read(restored,6,legacy[12+128],legacy[12+74]);
 check(restored.setPressure(6,.25) && restored.setBrightness(6,.2) && restored.setPlaybackMasterExpression(a,.5,false) && restored.setPlaybackMasterExpression(a,.7,true),"SF2 reset setup failed");read(restored,6,64,50);
 probe::enter(&trace);const auto reset=restored.controlChange(a,121,0);probe::leave();check(reset,"SF2 master reset rejected");read(restored,6,0,25);const auto resetState=restored.midiControlState(a);check(resetState[5]==1 && resetState[9]==65,"SF2 reset did not retain neutral master values");
 check(restored.setPlaybackMasterExpression(a,1,false) && restored.setPlaybackMasterExpression(a,1,true),"SF2 post-reset master rejected");read(restored,6,127,88);
 check(!trace.allocations && !trace.deallocations,"SF2 master command/render allocated/reclaimed C++ objects");

 Document d;d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(asset);d.channels[0].gain=1;d.channels[0].mixer=0;d.masterGain=1;d.mixer[0].gain=1;d.bpm=120;d.tempo.clear();auto &pattern=d.patterns[0];const auto id=d.channels[0].id;pattern.notes.clear();d.clips[0].length=Beat(4);
 Note old{newId(),Beat{},Beat(1,2),{PitchBinding::AbsoluteHz,431},1,id};old.midiChannel=2;old.pressureCurve={{Beat{},.25,true}};old.brightnessCurve={{Beat{},.2,true}};
 Note next{newId(),Beat(3,4),Beat(3,4),{PitchBinding::AbsoluteHz,445},1,id};next.midiChannel=2;next.pressureCurve={{Beat{},.75,true}};next.brightnessCurve={{Beat{},.8,true}};pattern.notes={old,next};
 pattern.midiControls={{newId(),Beat{},id,2,64,127,false},{newId(),Beat(3),id,2,64,0,false}};
 pattern.masterExpression={{newId(),Beat{},id,2,.5,false},{newId(),Beat{},id,2,.7,true},{newId(),Beat(1),id,2,.8,false},{newId(),Beat(1),id,2,.3,true},{newId(),Beat(2),id,2,1,false},{newId(),Beat(2),id,2,1,true}};
 const auto oldId=midiRuntimeId(d.clips[0],{&pattern.notes[0],0,0,0,0}),nextId=midiRuntimeId(d.clips[0],{&pattern.notes[1],0,0,0,0});
 auto engine=std::make_unique<AudioEngine>();engine->prepare(d,asset.parent_path(),rate,true);
 auto engineRender=[&](unsigned frames){std::array<float,512> block{};for(unsigned at=0;at<frames;at+=256){engine->process(block.data(),std::min(256u,frames-at));check(!engine->takePluginProcessingError(),"SF2 master project failed");}};
 engineRender(30000);read(*engine->instrument(0),oldId,102,0);read(*engine->instrument(0),nextId,102,76);
 engine->seek(61000);read(*engine->instrument(0),oldId,127,88);read(*engine->instrument(0),nextId,127,127);
 auto loop=d;loop.loopRange=true;loop.loopStart=Beat(3,2);loop.loopEnd=Beat(3);engine->stopProcessing();engine->setLoop(true);engine->prepare(loop,asset.parent_path(),rate,true);engine->seek(36000);
 for(unsigned pass=0;pass<3;++pass){engineRender(1);read(*engine->instrument(0),oldId,102,0);read(*engine->instrument(0),nextId,102,76);engineRender(25000);read(*engine->instrument(0),oldId,127,88);read(*engine->instrument(0),nextId,127,127);engineRender(10999);}engine->stopProcessing();
 auto trimmed=d;trimmed.clips[0].sourceOffset=Beat(7,4);trimmed.clips[0].length=Beat(2);const auto history=compileSf2ClipHistory(trimmed,trimmed.clips[0].id,0,0,rate);Sf2HistoryReplay replay(history,0,std::make_unique<Sf2Instrument>(asset,rate),rate);replay.advanceTo(history.toReplay(history.audibleStart),{},true);read(replay.instrument(),oldId,102,0);read(replay.instrument(),nextId,102,76);
 std::cout<<"PASS SF2 master expression "<<pathToUtf8(asset.filename())<<": native state + independent PCM, released pedal tail, source isolation, v1/v2 snapshots/retarget, seek/three loops/source crop; measured standalone command/render C++ allocations=0\n";
}
int main(int argc,char **argv){try{
    if(argc==4 && std::string_view(argv[3])=="--master"){masterExpressionCases(pathFromUtf8(argv[1]));masterExpressionCases(pathFromUtf8(argv[2]));return 0;}
    check(argc==3,"Expected calibrated and default piano SF2");unsigned cases=0;
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(bool ramp:{false,true})for(unsigned cycle:{0u,1u,2u})for(bool inclusive:{false,true})for(bool curves:{false,true}){
        const auto asset=pathFromUtf8(argv[font]);auto d=song(asset,ramp,true,curves);const auto saved=d;auto history=compileSf2ClipHistory(d,d.clips[0].id,cycle,0,rate);
        check(d==saved,"History compilation modified the project");check(history.frameBias%64==0,"History moved the quantum grid");
        const TempoMap tempo(d);const auto original=std::llround(tempo.secondsAt(cycle*2.-1)*rate);const auto expected=midiRuntimeId(d.clips[0],{&d.patterns[0].notes[0],0,0,0,cycle});
        unsigned onsets=0;for(const auto &e:history.plan.events)if(e.id==expected && e.on && !e.pitch && !e.expression){++onsets;check(history.toProject(e.frame)==original && e.playback.originFrame==original && e.playback.scope==midiClipContext(d.clips[0].id,cycle),"Original onset/identity lost");const auto age=e.historyAt(e.frame,rate);check(age.seconds==0 && age.frequencySeconds==0,"Original onset is a fake seek");}
        check(onsets==1,"Crop retriggered the original note");
        const auto target=history.toReplay(std::llround(tempo.secondsAt(cycle*2.+.25)*rate));Sf2HistoryReplay worker(history,0,std::make_unique<Sf2Instrument>(asset,rate),rate);worker.advanceTo(target,{},inclusive);Sf2Instrument ref(asset,rate);reference(ref,d,cycle,rate,target,history.frameBias,inclusive);check(Sf2ExpressionTestAccess::read(worker.instrument(),expected)==Sf2ExpressionTestAccess::read(ref,expected),"Clip history native pressure/brightness differs");equal(render(worker.instrument(),2048),render(ref,2048));++cases;
    }
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u}){
        const auto asset=pathFromUtf8(argv[font]);auto d=song(asset,false,false);auto history=compileSf2ClipHistory(d,d.clips[0].id,0,0,rate);const auto target=history.toReplay(0);Sf2HistoryReplay worker(history,0,std::make_unique<Sf2Instrument>(asset,rate),rate);worker.advanceTo(target,{},true);Sf2Instrument ref(asset,rate);reference(ref,d,0,rate,target,history.frameBias,true);equal(render(worker.instrument(),2048),render(ref,2048));++cases;
        d.clips[0].sourceOffset=Beat(1,rate);history=compileSf2ClipHistory(d,d.clips[0].id,0,0,rate);const auto raw=std::llround(TempoMap(d).secondsAt(-d.clips[0].sourceOffset.value())*rate);check(raw==-1 && history.frameBias==64,"Negative half-frame setup incorrect");bool found=false;for(const auto &e:history.plan.events)if(e.on && !e.pitch && !e.expression && e.playback.sourceBeat==0){check(e.frame==63 && history.toProject(e.frame)==-1,"Frame rounded after origin translation");found=true;}check(found,"Negative half-frame onset missing");++cases;
        d=song(asset,false,true);d.clips[0].channelId=d.channels[0].id;const auto bound=compileSf2ClipHistory(d,d.clips[0].id,0,0,rate);auto remapped=d;remapped.clips[0].channelId.clear();for(auto &n:remapped.patterns[0].notes)n.channelId=d.channels[0].id;for(auto &e:remapped.patterns[0].midiControls)e.channelId=d.channels[0].id;const auto expected=compileSf2ClipHistory(remapped,remapped.clips[0].id,0,0,rate);check(bound.plan.events==expected.plan.events && bound.plan.midiEvents==expected.plan.midiEvents,"Clip instrument override changed source history");
        d.clips[0].sourceOffset=Beat(0);const auto untrimmed=compileSf2ClipHistory(d,d.clips[0].id,0,0,rate);const auto canonical=compilePlayback(d,rate);std::vector<PlaybackEvent> canonicalNotes;std::vector<RenderPlan::MidiEvent> canonicalControls;
        for(const auto &e:canonical.events){bool matches=false;for(const auto &n:d.patterns[0].notes)matches|=e.id==midiRuntimeId(d.clips[0],{&n,0,0,0,0});if(matches)canonicalNotes.push_back(e);}
        for(const auto &e:canonical.midiEvents)if(e.address.context==midiClipContext(d.clips[0].id,0))canonicalControls.push_back(e);
        const bool notesMatch=std::ranges::equal(untrimmed.plan.events,canonicalNotes);
        if(!notesMatch || untrimmed.plan.midiEvents!=canonicalControls){
            std::cerr<<"ZERO_HISTORY notes="<<untrimmed.plan.events.size()<<"/"<<canonicalNotes.size()<<" equal="<<notesMatch<<" midi="<<untrimmed.plan.midiEvents.size()<<"/"<<canonicalControls.size()<<" rate="<<rate<<"\n";
            for(std::size_t i=0;i<std::min(untrimmed.plan.midiEvents.size(),canonicalControls.size());++i)if(untrimmed.plan.midiEvents[i]!=canonicalControls[i]){const auto &x=untrimmed.plan.midiEvents[i],&y=canonicalControls[i];std::cerr<<"MIDI index="<<i<<" frame="<<x.frame<<"/"<<y.frame<<" kind="<<x.kind<<"/"<<y.kind<<" source="<<x.sourceBeat<<"/"<<y.sourceBeat<<" sourceIndex="<<x.sourceIndex<<"/"<<y.sourceIndex<<"\n";break;}
        }
        check(notesMatch && untrimmed.plan.midiEvents==canonicalControls,"Zero-offset history differs from canonical playback");++cases;
    }
    auto d=song(pathFromUtf8(argv[1]),false);fails([&]{compileSf2ClipHistory(d,"missing",0,0,48000);});fails([&]{compileSf2ClipHistory(d,d.clips[0].id,3,0,48000);});fails([&]{compileSf2ClipHistory(d,d.clips[0].id,0,d.channels.size(),48000);});
    auto h=compileSf2ClipHistory(d,d.clips[0].id,0,0,48000);fails([&]{h.toReplay(-h.frameBias-1);});fails([&]{h.toProject(UINT64_MAX);});
    std::atomic<std::uint64_t> revision{2};fails([&]{compileSf2ClipHistory(d,d.clips[0].id,0,0,48000,{&revision,1});});
    std::cout<<"PASS SF2 Clip history: "<<cases<<" PCM/clock cases, original onset/pedals/expressions, negative frames, tempo ramp, repeat and partial cycle, no-control path, preserved project/IDs and cancellation\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
