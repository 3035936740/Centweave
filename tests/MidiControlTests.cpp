// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiControlTake.h"
#include "core/MidiTakeRecorder.h"
#include "core/MidiLoopRecording.h"
#include "core/NotePitchCurve.h"
#include "core/ChannelEdit.h"
#include "core/PatternClone.h"
#include "project/ProjectIO.h"
#include "engine/AudioEngine.h"
#include "engine/MidiPlayback.h"
#include "engine/Sf2ClipHistory.h"
#include "project/MidiInitialProjection.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <iostream>
using namespace cw;
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
template<class F>void rejects(F &&fn){bool rejected=false;try{fn();}catch(const std::exception &){rejected=true;}check(rejected,"Invalid controller operation accepted");}
// Preparation must retain the source MIDI channel even for a trimmed prefix.
class ChannelStateProbe final:public IInstrument {
public:
    unsigned prepared=0,entered=0,exited=0;
    void setMidiControlPreparation(bool enabled) override {if(enabled)++entered;else ++exited;}
    bool noteOn(std::uint64_t,double,double) override{return true;}
    void noteOff(std::uint64_t) override{}
    void releaseAllNotes(std::uint64_t) override{}
    void silence() override{}
    void render(float *out,int frames) override{std::fill_n(out,frames*2,0.f);}
    std::size_t logicalVoices() const override{return 0;}
    bool supportsMidiController(unsigned cc) const override{return cc==7;}
    bool beginMidiControls(MidiControlAddress address) override{if(address.channel>=16)return false;prepared|=1u<<address.channel;return true;}
    bool controlChange(MidiControlAddress address,unsigned cc,unsigned value) override{return address.channel<16 && cc==7 && value<128;}
    std::vector<std::uint8_t> midiControlState(MidiControlAddress address) const override{return {std::uint8_t(address.channel)};}
    bool restoreMidiControlState(MidiControlAddress address,std::span<const std::uint8_t> state) override{return state.size()==1 && state[0]==address.channel;}
};
void prefixSourceChannel(){
    auto document=demoDocument();document.patterns[0].notes.clear();document.patterns[0].midiControls.clear();document.clips.resize(1);
    document.clips[0].sourceOffset=Beat(1);document.clips[0].length=Beat(1);document.clips[0].repeat=false;
    for(unsigned source:{2u,11u})document.patterns[0].midiControls.push_back({newId(),Beat(0),document.channels[0].id,source,7,source+40,false});
    auto plan=compilePlayback(document,48000);std::vector<std::unique_ptr<IInstrument>> instruments;
    auto probe=std::make_unique<ChannelStateProbe>();auto *observed=probe.get();instruments.push_back(std::move(probe));
    auto idle=std::make_unique<ChannelStateProbe>();auto *unrelated=idle.get();instruments.push_back(std::move(idle));
    RenderPlan plain;
    prepareMidiPlayback(plain,instruments);
    check(!observed->entered && !unrelated->entered,"Empty plan refreshed an idle plugin's MIDI map");
    prepareMidiPlayback(plan,instruments);
    check(observed->entered==1 && observed->exited==1 && !unrelated->entered && !unrelated->exited,
          "MIDI preparation reached an unrelated receiver or failed to leave preparation");
    check(plan.midiInitial.size()==2 && observed->prepared==((1u<<2)|(1u<<11)),"Prefix state prepared on the wrong source MIDI channel");
    for(const auto &initial:plan.midiInitial)check(initial.state.size()==1 && initial.state[0]==initial.midiChannel,"Prefix snapshot lost its source channel");
}
void masterExpressionData(const std::filesystem::path &root){
    auto d=demoDocument();d.patterns.resize(1);d.clips.resize(1);d.channels.resize(1);auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();const auto channel=d.channels[0].id;
    MidiTakeRecorder take(channel,4);MidiPerformance performance;
    auto send=[&](double at,unsigned status,unsigned key,unsigned value=0){performance.dispatch({status,key,value},[&](MidiAction event){take.capture(event,at,event.on?std::optional<double>(440):std::nullopt);},[&](MidiExpression event){if(!event.pitch)take.captureExpression(event,at,true);},{},{},[&](unsigned source,double amount,bool brightness){take.captureMasterExpression(source,amount,brightness,at);});};
    send(4,176,101,0);send(4,176,100,6);send(4,176,6,7);send(4,208,40);send(4,176,74,71);
    send(4,145,69,127);send(4.125,209,32);send(4.125,177,74,25);send(4.25,176,64,127);send(4.5,208,96);send(4.5,176,74,100);
    send(4.75,129,69);send(4.75,145,70,127);send(5,209,12);send(5,177,74,10);send(5,176,74,50);send(5.25,208,127);send(5.5,129,70);send(6,176,64,0);
    p.notes=take.finish(6);p.masterExpression=take.masterExpression();d.clips[0].length=Beat(2);
    check(p.notes.size()==2 && p.notes[0].pressureCurve.back().value==32./127 && p.notes[0].brightnessCurve.back().value==25./127 && p.notes[1].pressureCurve.back().value==12./127,"Master capture overwrote independent/frozen member data");
    check(p.notes[0].pressureCurve.size()<=2 && p.notes[0].brightnessCurve.size()<=2,"Manager-only changes bloated raw member curves");
    check(std::any_of(p.masterExpression.begin(),p.masterExpression.end(),[](const auto &event){return event.midiChannel==1 && !event.brightness && event.at==Beat(5,4) && event.value==1;}),"Independent manager gesture missing");
    const auto prefix=take.masterExpressionSnapshot(5);for(const auto &e:prefix)check(e.at.value()<1,"Snapshot included next-pass boundary manager event");
    check(prefix.size()<p.masterExpression.size(),"Master snapshot included future gestures");
    validate(d);const auto json=nlohmann::json::parse(documentJson(d));check(json["formatVersion"]==47,"Master expression did not request format 47");
    const auto file=root/"master-expression.cwv";saveProject(d,file);check(loadProject(file)==d,"Master/member expression roundtrip lost data");
    // SF2 compiles independent events; unsupported instruments retain explicit gates.
    const auto expressionPlan=compilePlayback(d,48000);check(std::any_of(expressionPlan.midiEvents.begin(),expressionPlan.midiEvents.end(),[](const auto &e){return e.kind==4 || e.kind==5;}),"SF2 master expression timeline missing");
    auto old=d;old.patterns[0].masterExpression.clear();check(nlohmann::json::parse(documentJson(old))["formatVersion"]!=47,"Empty master expression upgraded legacy project");
    auto writeInvalid=[&](nlohmann::json value){const auto bytes=value.dump();const auto invalid=root/"invalid-master-expression.cwv";mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,invalid.string().c_str(),0),"Expression ZIP init failed");check(mz_zip_writer_add_mem(&zip,"document.json",bytes.data(),bytes.size(),0) && mz_zip_writer_finalize_archive(&zip),"Expression ZIP write failed");mz_zip_writer_end(&zip);rejects([&]{loadProject(invalid);});};
    for(auto version:{46,std::numeric_limits<int>::max()}){auto invalid=json;invalid["formatVersion"]=version;writeInvalid(invalid);}
    for(const auto &bad:nlohmann::json::array({-1,16,2.5,"2"})){auto invalid=json;invalid["patterns"][0]["masterExpression"][0]["midiChannel"]=bad;writeInvalid(invalid);}
    for(const auto &bad:nlohmann::json::array({0,1,"true",nullptr})){auto invalid=json;invalid["patterns"][0]["masterExpression"][0]["brightness"]=bad;writeInvalid(invalid);}
    for(unsigned which=0;which<8;++which){auto invalid=d;auto &e=invalid.patterns[0].masterExpression[0];switch(which){case 0:e.value=-.1;break;case 1:e.value=1.1;break;case 2:e.value=std::numeric_limits<double>::infinity();break;case 3:e.at=Beat(-1);break;case 4:e.channelId="missing";break;case 5:e.midiChannel=16;break;case 6:e.id=p.notes[0].id;break;case 7:invalid.patterns[0].masterExpression[1].at=Beat(-1);break;}rejects([&]{validate(invalid);});}
    History history;auto changed=d;changed.patterns[0].masterExpression[0].value=0;auto current=d;history.commit(current,changed);current=changed;check(history.undo(current) && current==d && history.redo(current) && current==changed,"Expression undo/redo lost state");
    // Include the pre-existing master pitch field: both copied control types
    // must get new identities and follow the destination instrument.
    auto cloned=d;cloned.patterns[0].masterPitch={{newId(),Beat{},channel,1,25}};auto copy=cloned.patterns[0];renewPatternIds(copy);check(copy.masterExpression[0].id!=p.masterExpression[0].id && copy.masterPitch[0].id!=cloned.patterns[0].masterPitch[0].id,"Pattern copy reused master event identity");
    auto other=cloned.channels[0];other.id=newId();cloned.channels.push_back(other);retargetPattern(copy,other.id);check(copy.masterExpression[0].channelId==other.id && copy.masterPitch[0].channelId==other.id,"Retarget left master controls on the old instrument");cloned.patterns.push_back(copy);validate(cloned);
    check(removeInstrumentChannel(cloned,other.id) && cloned.patterns.back().masterExpression.empty() && cloned.patterns.back().masterPitch.empty(),"Delete left copied master controls");validate(cloned);
    auto projected=d;projected.patterns[0].pluginInputStates={{channel,"clap","fixture.clap",0,"",{{Pattern::PluginInputControl::Kind::Controller,1,7,127}}}};const auto shifted=projectInitialHistoryToMidi(projected);check(shifted.patterns[0].masterExpression[0].at==Beat(1),"Initial MIDI projection failed to shift master expressions");
    MidiTakeRecorder coalesced(channel,0);coalesced.captureMasterExpression(1,0,false,0);const auto identity=coalesced.masterExpression()[0].id;coalesced.captureMasterExpression(2,.3,false,0);coalesced.captureMasterExpression(1,.4,true,0);coalesced.captureMasterExpression(1,.8,false,0);check(coalesced.masterExpression().size()==3 && coalesced.masterExpression()[0].id==identity && coalesced.masterExpression()[0].value==.8,"Interleaved equal-time expressions did not coalesce by source/type");
    const auto before=coalesced.masterExpression();rejects([&]{coalesced.captureMasterExpression(16,.5,false,1);});rejects([&]{coalesced.captureMasterExpression(1,std::numeric_limits<double>::quiet_NaN(),false,1);});rejects([&]{coalesced.captureMasterExpression(1,.5,false,-1);});check(coalesced.masterExpression()==before && coalesced.latestBeat()==0,"Rejected capture changed recording state/time");
    MidiTakeRecorder bounded(channel,0);for(unsigned i=0;i<65536;++i)bounded.captureMasterExpression(1,i%2,false,double(i)/65536);const auto last=bounded.latestBeat();rejects([&]{bounded.captureMasterExpression(1,0,false,1);});check(bounded.masterExpression().size()==65536 && bounded.latestBeat()==last,"Expression overflow mutated time/data");
    std::cout<<"PASS manager-expression data: format47/legacy rejection, member-only capture/frozen reuse, exclusive loop boundary, coalescing/capacity, save/reopen, undo, clone/retarget/delete, MIDI prefix shift; SF2 playback events compiled\n";
}
void masterPitchData(const std::filesystem::path &root){
    auto d=demoDocument();d.patterns.resize(1);d.clips.resize(1);d.channels.resize(1);d.bpm=120;d.tempo.clear();
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();d.clips[0].length=Beat(4);
    const auto source=d.channels[0].id;auto other=d.channels[0];other.id=newId();d.channels.push_back(other);
    for(const auto &[channel,midi]:std::array<std::pair<std::string,unsigned>,3>{{{source,2},{source,11},{other.id,2}}}){
        Note n{newId(),Beat{},Beat(4),Pitch{PitchBinding::AbsoluteHz,440},.5,channel};n.midiChannel=midi;
        if(channel==source && midi==2)n.pitchCurve={{Beat{},0,true},{Beat(3,2),25,true}};p.notes.push_back(n);
    }
    constexpr double precise=12.3456789012345;
    p.masterPitch={{newId(),Beat{},source,2,precise},{newId(),Beat(1),source,2,100},{newId(),Beat(1),source,2,120},{newId(),Beat(1),source,11,-200},{newId(),Beat(3),source,2,0}};
    validate(d);const auto json=nlohmann::json::parse(documentJson(d));check(json["formatVersion"]==46,"Independent master pitch did not upgrade the schema");
    const auto file=root/"master-pitch.cwv";saveProject(d,file);const auto loaded=loadProject(file);check(loaded==d && loaded.patterns[0].masterPitch[0].cents==precise,"Master pitch lost its independent precise representation");
    History undo;auto current=d;auto changed=d;changed.patterns[0].masterPitch[0].cents=0;undo.commit(current,changed);current=changed;check(undo.undo(current) && current==d && undo.redo(current) && current==changed,"Master pitch undo/redo lost data");
    auto writeJson=[&](nlohmann::json value){const auto bytes=value.dump();const auto invalid=root/"invalid-master-pitch.cwv";mz_zip_archive zip{};check(mz_zip_writer_init_file(&zip,invalid.string().c_str(),0),"Master ZIP init failed");check(mz_zip_writer_add_mem(&zip,"document.json",bytes.data(),bytes.size(),0) && mz_zip_writer_finalize_archive(&zip),"Master ZIP write failed");mz_zip_writer_end(&zip);rejects([&]{loadProject(invalid);});};
    auto invalid=json;invalid["formatVersion"]=45;writeJson(invalid);
    for(const auto &bad:nlohmann::json::array({-1,16,2.5,"2"})){invalid=json;invalid["patterns"][0]["masterPitch"][0]["midiChannel"]=bad;writeJson(invalid);}
    for(unsigned which=0;which<7;++which){auto bad=d;auto &e=bad.patterns[0].masterPitch[0];switch(which){case 0:e.cents=std::numeric_limits<double>::infinity();break;case 1:e.cents=12801;break;case 2:e.at=Beat(-1);break;case 3:e.channelId="missing";break;case 4:e.midiChannel=16;break;case 5:e.id=p.notes[0].id;break;case 6:bad.patterns[0].masterPitch[1].at=Beat(5);break;}rejects([&]{validate(bad);});}
    auto plan=compilePlayback(loaded,48000);check(plan.events.size()<40,"Master steps expanded into periodic events");
    auto onset=[&](const RenderPlan &r,std::size_t channel,unsigned midi){const auto it=std::find_if(r.events.begin(),r.events.end(),[&](const auto &e){return e.on && !e.pitch && !e.expression && e.channel==channel && e.midi.channel==midi;});check(it!=r.events.end(),"Master pitch test onset missing");return *it;};
    const auto voice=onset(plan,0,2),independent=onset(plan,0,11),foreign=onset(plan,1,2);
    auto centsAt=[&](std::uint64_t id,std::uint64_t frame){double hz=0;for(const auto &e:plan.events)if(e.id==id && (e.on || e.pitch) && e.frame<=frame)hz=e.hz;return 1200*std::log2(hz/440);};
    check(std::abs(centsAt(voice.id,0)-precise)<1e-9 && std::abs(centsAt(voice.id,23999)-precise)<1e-9 && std::abs(centsAt(voice.id,24000)-120)<1e-9 && std::abs(centsAt(voice.id,36000)-145)<1e-9 && std::abs(centsAt(voice.id,72000)-25)<1e-9,"Master/member steps or equal-sample order changed");
    check(std::abs(centsAt(independent.id,36000)+200)<1e-9 && std::abs(centsAt(foreign.id,36000))<1e-9,"Master pitch leaked across source or instrument channels");
    auto coincident=loaded;
    auto &member=coincident.patterns[0].notes[0];
    member.pitchCurve[1].at=Beat(100001,100000); // 24000.24 frames, rounds to the master step at 24000.
    const auto collisionPlan=compilePlayback(coincident,48000);
    const auto collisionVoice=onset(collisionPlan,0,2);
    const auto step=std::find_if(collisionPlan.events.begin(),collisionPlan.events.end(),[&](const auto &event){
        return event.id==collisionVoice.id && event.pitch && event.frame==24000;
    });
    check(step!=collisionPlan.events.end() && std::abs(1200*std::log2(step->hz/440)-145)<1e-9,
          "Master step at the same sample erased the exact member bend");
    auto crop=loaded;crop.clips[0].sourceOffset=Beat(2);crop.clips[0].length=Beat(1);const auto trimmed=compilePlayback(crop,48000);const auto cut=onset(trimmed,0,2);
    const auto hz=[](double cents){return 440*std::exp2(cents/1200);};const auto integral=.5*hz(precise)+.25*hz(120)+.25*hz(145);
    check(std::abs(cut.hz-hz(145))<1e-9 && std::abs(cut.frequencySeconds-integral)<1e-8,"Master pitch crop lost pre-trim integral");
    const auto history=compileSf2ClipHistory(crop,crop.clips[0].id,0,0,48000);check(!history.plan.events.empty(),"Master SF2 prefix missing");
    const PlaybackEvent *last=nullptr;for(const auto &e:history.plan.events)if(e.id==cut.id && (e.on || e.pitch) && e.frame<=history.toReplay(history.audibleStart))last=&e;
    check(last && std::abs(last->hz-hz(145))<1e-9,"SF2 prefix replay omitted independent master pitch");
    auto repeat=loaded;repeat.clips[0].repeat=true;repeat.clips[0].loopLength=Beat(4);repeat.clips[0].length=Beat(8);const auto repeated=compilePlayback(repeat,48000);unsigned restarts=0;
    for(const auto &e:repeated.events)if(e.on && !e.pitch && !e.expression && e.channel==0 && e.midi.channel==2){++restarts;check(std::abs(e.hz-hz(precise))<1e-9,"Master pitch state leaked into next loop");}check(restarts==2,"Repeated master Clip lost an onset");
    auto removed=loaded;check(removeInstrumentChannel(removed,source) && removed.patterns[0].masterPitch.empty(),"Track deletion left master pitch references");validate(removed);
    auto shifted=loaded;Pattern::PluginInputState initial{source,"clap","placeholder.clap",0,"",{{Pattern::PluginInputControl::Kind::Controller,2,7,100}}};shifted.patterns[0].pluginInputStates.push_back(initial);const auto projected=projectInitialHistoryToMidi(shifted);
    check(projected.patterns[0].masterPitch[0].at==Beat(1) && projected.patterns[0].masterPitch[1].at==Beat(2),"MIDI initial pre-roll did not shift master events");
    auto audible=loaded;audible.patterns[0].notes.resize(1);audible.channels.resize(1);audible.patterns[0].masterPitch.erase(audible.patterns[0].masterPitch.begin()+3);
    const auto sine=std::filesystem::path(__FILE__).parent_path()/"fixtures/calibrated-sine.sf2";audible.channels[0].asset=sine.string();auto engine=std::make_unique<AudioEngine>();engine->prepare(audible,sine,48000,true);
    std::vector<float> audio(96000*2);for(unsigned at=0;at<96000;at+=256)engine->process(audio.data()+at*2,std::min(256u,96000-at));check(!engine->takePluginProcessingError(),"Master SF2 rendering failed");
    auto frequency=[&](unsigned first,unsigned end){double begin=0,last=0;unsigned count=0;for(unsigned i=first+1;i<end;++i){const double a=audio[(i-1)*2],b=audio[i*2];if(a<=0 && b>0){const auto crossing=double(i-1)-a/(b-a);if(!count)begin=crossing;last=crossing;++count;}}check(count>20,"Master audio has too few crossings");return 48000*(count-1)/(last-begin);};
    for(const auto &region:std::array<std::array<double,3>,4>{{{4000,12000,hz(precise)},{28000,35000,hz(120)},{44000,54000,hz(145)},{80000,90000,hz(25)}}}){const auto observed=frequency(unsigned(region[0]),unsigned(region[1]));std::cout<<"MASTER_AUDIO observed="<<observed<<" expected="<<region[2]<<"\n";check(std::abs(1200*std::log2(observed/region[2]))<.1,"Independent master/member SF2 pitch inaccurate");}engine->stopProcessing();
    std::cout<<"PASS independent master pitch: schema, source isolation, steps, crop/integral, prefix, loop, deletion and SF2 audio\n";
}
void masterPitchRecording(const std::filesystem::path &root){
    for(bool upper:{false,true}){
        auto d=demoDocument();d.patterns.resize(1);d.clips.resize(1);d.patterns[0].notes.clear();d.bpm=120;d.tempo.clear();d.clips[0].length=Beat(1);
        MidiPerformance performance;std::unique_ptr<MidiTakeRecorder> take;const unsigned manager=upper?15:0,member=upper?14:1,second=upper?13:2;
        auto send=[&](double at,unsigned channel,unsigned type,unsigned key,unsigned value=0){performance.dispatch({type|channel,key,value},[&](MidiAction a){if(take){if(a.on)take->captureMasterPitch(a.sourceChannel,performance.masterPitchCents(a.sourceChannel),at);take->capture(a,at,a.on?std::optional<double>(440):std::nullopt);}},[&](MidiExpression e){if(take){if(e.pitch)take->capturePitch(e.id,e.pitchCents,at);else take->captureExpression(e,at);}}, {},[&](unsigned channel,double cents){if(take)take->captureMasterPitch(channel,cents,at);});};
        auto rpn=[&](unsigned c,unsigned parameter,unsigned value){send(0,c,176,101,0);send(0,c,176,100,parameter);send(0,c,176,6,value);};
        rpn(manager,6,2);rpn(member,0,12);send(0,manager,224,0,96);send(0,member,224,0,96);
        take=std::make_unique<MidiTakeRecorder>(d.channels[0].id,4);for(unsigned c=0;c<16;++c)take->captureMasterPitch(c,performance.masterPitchCents(c),4);
        send(4,member,144,69,100);send(4,second,144,69,100);send(4,7,144,69,100);
        send(4.25,manager,224,0,32);send(4.5,manager,176,64,127);send(4.5,member,128,69);send(4.5,member,224,0,0);send(4.5,member,144,69,100);
        send(4.75,manager,224,0,64);send(5,manager,176,64,0);send(5,member,128,69);send(5,second,128,69);send(5,7,128,69);
        const auto notes=take->finish(5);check(notes.size()==4 && notes[0].duration==Beat(1),"Recorded MPE master input lost a pedal-held logical voice");
        check(notes[0].pitchCurve.size()==1 && notes[0].pitchCurve[0].cents==600 && notes[1].pitchCurve.empty() && notes[2].pitchCurve.empty() && notes[3].pitchCurve.size()==1 && notes[3].pitchCurve[0].cents==-1200,"Recorded master component was duplicated into member curves");
        check(take->masterPitch().size()==9 && take->masterPitchSnapshot(4.1).size()==3,"Master recording lost initial state or snapshot included future changes");
        d.patterns[0].notes=notes;d.patterns[0].masterPitch=take->masterPitch();const auto file=root/(upper?"recorded-upper-master.cwv":"recorded-lower-master.cwv");saveProject(d,file);check(loadProject(file)==d,"Independent recorded master/member data did not roundtrip");const auto plan=compilePlayback(loadProject(file),48000);
        for(std::size_t i=0;i<notes.size();++i){const auto id=midiRuntimeId(d.clips[0],{&notes[i],0,0,0,0});double observed=0;for(const auto &e:plan.events)if(e.id==id && (e.on || e.pitch) && e.frame<=19000)observed=e.hz;const double cents=i==0?600:i==3?-1200:0;check(std::abs(observed-440*std::exp2(cents/1200))<1e-9,"Recorded source/manager routing changed after recompile");}
    }
    MidiTakeRecorder cancellation("piano",0);cancellation.captureMasterPitch(1,100,0);cancellation.capture({1,69,1,true,1,0},0,440);check(cancellation.snapshot(1)[0].pitchCurve.front().cents==-100,"Zero aggregate pitch lost its cancelling initial member bend");
    cancellation.captureMasterPitch(2,40,0);const auto identity=cancellation.masterPitch()[0].id;cancellation.captureMasterPitch(1,110,0);check(cancellation.masterPitch().size()==2 && cancellation.masterPitch()[0].id==identity && cancellation.masterPitch()[0].cents==110,"Interleaved equal-time master changes duplicated or lost identity");
    const auto before=cancellation.masterPitch();rejects([&]{cancellation.captureMasterPitch(16,0,1);});rejects([&]{cancellation.captureMasterPitch(1,std::numeric_limits<double>::quiet_NaN(),1);});rejects([&]{cancellation.captureMasterPitch(1,12801,1);});check(cancellation.masterPitch()==before && cancellation.latestBeat()==0,"Invalid master input changed recording state");
    MidiTakeRecorder bounded("piano",0);for(unsigned i=0;i<65536;++i)bounded.captureMasterPitch(1,i%2?0:1,double(i)/65536);const auto count=bounded.masterPitch().size();rejects([&]{bounded.captureMasterPitch(1,1,1);});check(count==65536 && bounded.masterPitch().size()==count && bounded.masterPitch().back().cents==0,"Master recorder overflow mutated accepted events");
    std::cout<<"PASS recorded MPE master/member split: both zones, initial state, pedal reuse, source isolation, roundtrip, cancellation, snapshots and capacity\n";
}
void checkLoopExpressionBoundary(){
    auto d=demoDocument();d.loopRange=true;d.loopStart=Beat{};d.loopEnd=Beat(1);
    MidiLoopRecording loop(d,48000);
    MidiTakeRecorder take(d.channels[0].id,0);
    take.capture({1,69,1,true},0,440);
    const auto initial=take.snapshot(1);
    take.capturePitch(1,100,1);
    take.captureExpression({1,69,.75,false},1);
    take.captureExpression({1,69,.5,true},1);
    take.capturePitch(1,200,1.25);
    const auto snapshot=take.snapshot(1);
    check(snapshot.size()==1 && snapshot==initial,
          "Completed source window retained member expression from the next pass");
    const auto prior=loop.fold(snapshot,0,1);
    const auto all=loop.fold(take.finish(1.5),0,1.5);
    check(prior.size()==1 && all.size()==2 && prior[0]==all[0],"Completed loop pass changed after next-pass capture");
    check(notePitchCurveAt(all[0],1)==0 && notePitchCurveAt(all[1],0)==100 &&
          noteExpressionCurveAt(all[0].pressureCurve,1,0)==0 &&
          noteExpressionCurveAt(all[1].pressureCurve,0,0)==.75 &&
          noteExpressionCurveAt(all[0].brightnessCurve,1,64./127)==64./127 &&
          noteExpressionCurveAt(all[1].brightnessCurve,0,64./127)==.5,
          "Stepped expression leaked across the exclusive loop boundary");
    auto manual=all[0];
    manual.duration=Beat(2);
    manual.pitchCurve={{Beat{},0,false},{Beat(2),200,false}};
    const auto linear=loop.fold({manual},0,2);
    check(linear.size()==2 && notePitchCurveAt(linear[0],1)==100 && notePitchCurveAt(linear[1],0)==100,
          "Loop slice lost an interpolated endpoint");

    MidiControlTake controls(d.channels[0].id,4);
    controls.capture({176,64,127},4.5);
    controls.capture({176,64,0},5);
    controls.capture({192,7,0},5);
    MidiTakeRecorder manager(d.channels[0].id,4,true);
    manager.captureMasterPitch(1,100,4.5);
    manager.captureMasterPitch(1,-100,5);
    manager.captureMasterExpression(1,.75,false,5);
    check(controls.snapshot(5,false).size()==1 && manager.masterPitchSnapshot(5,false).size()==1 &&
          manager.masterExpressionSnapshot(5).empty(),"At-seam control leaked into the completed pass");
    const auto next=controls.snapshot(6,false);
    check(next.size()==3 && next[1].controller==64 && next[2].kind==MidiControlKind::ProgramChange &&
          next[1].order<next[2].order && manager.masterPitchSnapshot(6,false).size()==2 &&
          manager.masterExpressionSnapshot(6).size()==1,"Next pass lost its at-seam control order");
}
void checkLoopSnapshotGates(){
    MidiTakeRecorder take("piano",4);
    take.capture({1,69,1,true},4.5,440,1,"capture");
    take.capturePhysicalRelease({1,69,.5,false},5.25,2,"capture",false);
    take.capture({1,69,0,false},5.25,{},2,"capture");
    take.capture({2,70,1,true},5.5,450,3,"capture");
    const auto early=take.snapshot(5);
    check(early.size()==1 && early[0].duration==Beat(1,2) && !early[0].midiKeyRelease &&
          !early[0].midiOffOrder,"Completed pass snapshot retained future note gates");
    const auto full=take.finish(6);
    check(full.size()==2 && full[0].duration==Beat(3,4) && full[0].midiKeyRelease &&
          full[0].midiOffOrder==2,"Completed pass snapshot mutated the recorded gates");
    const auto atRelease=take.snapshot(5.25);
    check(atRelease.size()==1 && atRelease.front().duration==Beat(3,4) &&
          !atRelease.front().midiKeyRelease && !atRelease.front().midiOffOrder,
          "Completed pass retained release order from the next pass");
}
int main(int argc,char **argv){try{
    if(argc==3 && std::string_view(argv[2])=="--master-expression"){const auto root=std::filesystem::path(argv[1]);std::filesystem::create_directories(root);masterExpressionData(root);return 0;}
    prefixSourceChannel();
    checkLoopExpressionBoundary();
    checkLoopSnapshotGates();
    check(argc==2,"Output path required");const auto root=std::filesystem::path(argv[1]);std::filesystem::create_directories(root);
    masterPitchData(root);
    masterPitchRecording(root);
    auto d=demoDocument();const auto original=d;
    {
        auto longTake=d;longTake.patterns[0].notes.clear();longTake.clips[0].length=Beat(1200);longTake.bpm=120;longTake.tempo.clear();
        for(unsigned i=0;i<128;++i){Note n{newId(),Beat{},Beat(1200),Pitch{PitchBinding::AbsoluteHz,440},.5,d.channels[0].id};n.pitchCurve={{Beat{},0,true},{Beat(600),100,true}};n.pressureCurve={{Beat{},0,true},{Beat(600),.75,true}};n.brightnessCurve={{Beat{},64./127,true},{Beat(600),.2,true}};longTake.patterns[0].notes.push_back(std::move(n));}
        const auto plan=compilePlayback(longTake,48000);check(plan.events.size()<1024,"Constant recorded spans expanded into periodic events");
        const auto bend=440*std::exp2(100./1200),integral=300*440+300*bend;
        unsigned ends=0;for(const auto &e:plan.events)if(!e.on && !e.pitch && !e.expression){++ends;check(std::abs(e.historyAt(e.frame,48000).frequencySeconds-integral)<1e-6,"Sparse pitch history lost its frequency integral");}check(ends==128,"Long recording lost note ends");
        auto crop=longTake;crop.clips[0].sourceOffset=Beat(900);crop.clips[0].length=Beat(2);const auto trimmed=compilePlayback(crop,48000);for(const auto &e:trimmed.events)if(e.on && !e.pitch && !e.expression)check(std::abs(e.hz-bend)<1e-9 && std::abs(e.historyAt(e.frame,48000).frequencySeconds-(300*440+150*bend))<1e-6,"Sparse trimmed history lost the pre-trim bend");
        auto smooth=longTake;smooth.patterns[0].notes.resize(1);smooth.patterns[0].notes[0].duration=Beat(2);smooth.patterns[0].notes[0].pitchCurve={{Beat{},0,false},{Beat(1),100,false}};smooth.patterns[0].notes[0].pressureCurve.clear();smooth.patterns[0].notes[0].brightnessCurve.clear();smooth.clips[0].length=Beat(2);check(compilePlayback(smooth,48000).events.size()>100,"Linear pitch interpolation was removed");
    }
    {
        MidiTakeRecorder take(d.channels[0].id,0);take.capture({91,69,1,true},0,440);
        take.capturePitch(91,100,1);take.captureExpression({91,69,.75,false},1);take.captureExpression({91,69,.2,true},1);
        take.capturePitch(91,200,2);take.capturePitch(91,220,2);take.capture({91,69,0,false},3);
        const auto note=take.finish(3).front();
        check(notePitchCurveAt(note,.5)==0 && notePitchCurveAt(note,1)==100 && notePitchCurveAt(note,1.5)==100 && notePitchCurveAt(note,2)==220,"Recorded pitch anticipated or smoothed MIDI changes");
        check(noteExpressionCurveAt(note.pressureCurve,.5,0)==0 && noteExpressionCurveAt(note.brightnessCurve,.5,64./127)==64./127 && noteExpressionCurveAt(note.pressureCurve,1,0)==.75,"Recorded expression changed before its first message");
        auto saved=d;saved.patterns[0].notes={note};saved.clips[0].length=Beat(3);const auto file=root/"recorded-expression-steps.cwv";saveProject(saved,file);check(loadProject(file)==saved,"Recorded step anchors changed on reopen");
        auto crop=saved;crop.clips[0].sourceOffset=Beat(3,2);crop.clips[0].length=Beat(1);const auto plan=compilePlayback(crop,48000);const auto on=std::find_if(plan.events.begin(),plan.events.end(),[](const auto &e){return e.on && !e.pitch && !e.expression;});check(on!=plan.events.end() && std::abs(on->hz-440*std::exp2(100./1200))<1e-9,"Trimmed recording interpolated a future bend");
        auto manual=note;manual.pitchCurve={{Beat{},0,false},{Beat(1),100,false}};check(notePitchCurveAt(manual,.5)==50,"Manual linear pitch curve changed");
        const auto sine=std::filesystem::path(__FILE__).parent_path()/"fixtures/calibrated-sine.sf2";
        auto audible=loadProject(file);audible.patterns[0].notes[0].pressureCurve.clear();audible.patterns[0].notes[0].brightnessCurve.clear();audible.bpm=120;audible.tempo.clear();audible.channels[0].asset=sine.string();auto engine=std::make_unique<AudioEngine>();engine->prepare(audible,sine,48000,true);
        std::vector<float> audio(72000*2);for(unsigned at=0;at<72000;at+=256)engine->process(audio.data()+at*2,std::min(256u,72000-at));check(!engine->takePluginProcessingError(),"Recorded step SF2 rendering failed");
        auto frequency=[&](unsigned first,unsigned end){double begin=0,last=0;unsigned count=0;for(unsigned i=first+1;i<end;++i){const double a=audio[(i-1)*2],b=audio[i*2];if(a<=0 && b>0){const auto crossing=double(i-1)-a/(b-a);if(!count)begin=crossing;last=crossing;++count;}}check(count>20,"Recorded step audio has too few crossings");return 48000*(count-1)/(last-begin);};
        for(const auto &region:std::array<std::array<double,3>,3>{{{4000,12000,440},{30000,40000,440*std::exp2(100./1200)},{54000,64000,440*std::exp2(220./1200)}}}){const auto observed=frequency(unsigned(region[0]),unsigned(region[1]));std::cout<<"STEP_AUDIO from="<<region[0]<<" observed="<<observed<<" expected="<<region[2]<<"\n";check(std::abs(1200*std::log2(observed/region[2]))<.1,"Recorded SF2 anticipated a MIDI pitch change");}
        engine->stopProcessing();
    }
    {
        Document slide;
        slide.bpm = 120;
        const auto channel = slide.channels.front().id;
        slide.clips.front().length = Beat(7);
        auto &notes = slide.patterns.front().notes;
        notes = {
            {"slide-a",Beat(0),Beat(1),{PitchBinding::AbsoluteHz,440},.8,channel},
            {"slide-b",Beat(3),Beat(1),{PitchBinding::AbsoluteHz,392},.8,channel},
            {"slide-c",Beat(5),Beat(2),{PitchBinding::AbsoluteHz,466},.8,channel}
        };
        notes[0].slide = NoteSlide{"slide-b"};
        notes[1].slide = NoteSlide{"slide-c",AutomationShape::Linear};
        notes[0].pan = -.25;
        notes[0].volumeCurve = {{Beat{}, .5}};
        notes[1].volumeCurve = {{Beat{}, .75}};
        const auto projected = projectClipPlayback(slide);
        check(projected.has_value(), "Linked slide did not reach playback");
        const auto &voice = projected->patterns.front().notes.front();
        const auto firstDelta = 1200. * std::log2(392. / 440.);
        check(voice.duration == Beat(7) && std::abs(notePitchCurveAt(voice, 1.5) - firstDelta * .15625) < 1e-8 &&
            std::abs(notePitchCurveAt(voice, 3.) - firstDelta) < 1e-8 &&
            std::abs(notePitchCurveAt(voice, 6.) - 1200. * std::log2(466. / 440.)) < 1e-8,
            "Linked slide did not preserve its smooth segment, targets, or final note length");
        check(voice.pan == -.25 && std::abs(noteExpressionCurveAt(voice.volumeCurve, 2., 1.) - .625) < 1e-8 &&
            std::abs(noteExpressionCurveAt(voice.volumeCurve, 3.5, 1.) - .75) < 1e-8,
            "The sustained slide voice did not keep its shared pan and connected volume");
        const auto plan = compilePlayback(slide, 48000);
        const auto onset = [](const auto &event) {return event.on && !event.pitch && !event.expression;};
        const auto release = [](const auto &event) {return !event.on && !event.pitch && !event.expression;};
        check(std::ranges::count_if(plan.events,onset) == 1 && std::ranges::count_if(plan.events,release) == 1,
            "Slide targets retriggered the sustained voice");
        auto silentSlide = slide;
        silentSlide.patterns.front().notes.front().velocity = 0.;
        check(std::ranges::none_of(compilePlayback(silentSlide, 48000).events, onset),
            "A zero-velocity slide head allowed its continuation notes to retrigger");
        const auto file = root / "linked-note-slide.cwv";
        saveProject(slide, file);
        check(loadProject(file).patterns.front().notes == notes, "Linked slide changed on reopen");
    }
    MidiControlTake take(d.channels[0].id,4);
    for(unsigned ch=0;ch<16;++ch)for(unsigned cc=0;cc<128;++cc)take.capture({176|ch,cc,(cc+ch)%128},4.25,cc==74);
    const auto events=take.snapshot(4.25);check(events.size()==2048 && take.snapshot(4).empty(),"All-controller snapshot lost data or included future messages");
    const auto before=take.events();rejects([&]{take.capture({176,128,0},5);});rejects([&]{take.capture({144,60,127},5);});rejects([&]{take.capture({176,1,127},4);});check(take.events()==before,"Invalid controller append changed take");
    take.capture({176,101,0},4.25);take.capture({176,100,0},4.25);take.capture({176,6,48},4.25);check(take.events()[2048].controller==101 && take.events()[2050].controller==6,"Equal-time RPN sequence coalesced");
    d.patterns[0].midiControls=take.events();d.patterns[0].notes[0].midiChannel=15;
    check(nlohmann::json::parse(documentJson(original))["formatVersion"]==27,"Ordinary project unnecessarily upgraded");
    check(nlohmann::json::parse(documentJson(d))["formatVersion"]==33,"Ordered controller project version not upgraded");
    const auto path=root/"controllers.cwv";saveProject(d,path);check(loadProject(path)==d,"Controller bytes/order/source channel did not roundtrip");
    auto legacy=nlohmann::json::parse(documentJson(d));legacy["formatVersion"]=27;const auto payload=legacy.dump();const auto old=root/"invalid-legacy.cwv";
    mz_zip_archive archive{};check(mz_zip_writer_init_file(&archive,old.string().c_str(),0),"ZIP init failed");check(mz_zip_writer_add_mem(&archive,"document.json",payload.data(),payload.size(),0) && mz_zip_writer_finalize_archive(&archive),"ZIP write failed");mz_zip_writer_end(&archive);
    bool versionRejected=false;try{loadProject(old);}catch(const std::exception &e){versionRejected=std::string(e.what())=="MIDI controller events require project format 28";}check(versionRejected,"Old format silently accepted new controller data");
    auto bad=d;bad.patterns[0].midiControls[1].id=bad.patterns[0].midiControls[0].id;rejects([&]{validate(bad);});
    bad=d;bad.patterns[0].midiControls[0].value=128;rejects([&]{validate(bad);});bad=d;bad.patterns[0].midiControls[0].channelId="missing";rejects([&]{validate(bad);});
    History history;auto edit=d;history.commit(original,edit);check(history.undo(edit) && edit==original && history.redo(edit) && edit==d,"Controller undo/redo lost data");
    auto removed=d;auto extra=removed.channels[0];extra.id=newId();removed.channels.push_back(extra);
    check(removeInstrumentChannel(removed,d.channels[0].id) && removed.patterns[0].midiControls.empty(),"Track deletion left controller references");validate(removed);
    MidiControlTake loop(d.channels[0].id,4);loop.capture({176,101,0},4);loop.capture({176,100,0},4);loop.capture({176,6,12},4);loop.capture({176,6,48},6);
    const auto folded=foldMidiControls(loop.events(),4,4,2,8);check(folded.size()==4 && folded[0].controller==101 && folded[1].controller==100 && folded[2].value==12 && folded[3].value==48,"Loop folding lost equal-time source order");
    check(foldMidiControls(loop.events(),4,4,2,6).size()==3,"Loop finish included next pass boundary");
    MidiTakeRecorder notes(d.channels[0].id,0);notes.capture({1,69,.5,true,15},0,431);check(notes.snapshot(1)[0].midiChannel==15,"Recorded note source channel lost");
    MidiTakeRecorder shortTake(d.channels[0].id,0);shortTake.capture({2,69,1,true,2},0,431);
    check(std::abs(shortTake.snapshot(10./24000)[0].duration.value()-10./24000)<1e-6,"Short held snapshot was quantized to an editing cell");
    shortTake.capture({2,69,0,false,2},10./24000);check(std::abs(shortTake.finish(1)[0].duration.value()-10./24000)<1e-6,"Recorded 10-sample note was lengthened");
    check(!compilePlayback(d,48000).midiEvents.empty(),"Raw controllers not compiled for playback");
    MidiControlTake bounded(d.channels[0].id,0);for(unsigned i=0;i<65536;++i)bounded.capture({176,1,i%128},0);
    rejects([&]{bounded.capture({176,1,0},0);});check(bounded.events().size()==65536,"Overflow mutated controller take");
    std::cout<<"PASS controller foundation: all 128 CC / 16 channels, stable equal-time bytes, versioned roundtrip, loop bounds, undo, invalid data and capacity\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
