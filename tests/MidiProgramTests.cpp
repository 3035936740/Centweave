// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiControlInput.h"
#include "core/MidiControlTake.h"
#include "engine/MidiPlayback.h"
#include "engine/MidiProgramTimeline.h"
#include "project/ProjectIO.h"
#include "project/Export.h"
#include "instruments/sampler/SampleAsset.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
using namespace cw;
static void check(bool b,const char *why){if(!b)throw std::runtime_error(why);}
template<class F>static void rejects(F fn){bool failed=false;try{fn();}catch(...){failed=true;}check(failed,"Invalid program data accepted");}
static auto audio(const Document &d,const std::filesystem::path &fixture,int frames=72000,std::uint64_t seek=0,bool loop=false){AudioEngine e;e.prepare(d,fixture,48000,true);e.setLoop(loop);if(seek)e.seek(seek);std::vector<float> out(std::size_t(frames)*2);for(int i=0;i<frames;){const auto n=std::min(127,frames-i);e.process(out.data()+i*2,n);i+=n;}check(!e.takePluginProcessingError(),"Program playback failed");return out;}
static double delta(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"Audio size mismatch");double value=0;for(std::size_t i=0;i<a.size();++i)value=std::max(value,std::abs(double(a[i])-b[i]));return value;}
static void zip(const nlohmann::json &j,const std::filesystem::path &file){const auto data=j.dump();mz_zip_archive a{};check(mz_zip_writer_init_file(&a,file.string().c_str(),0),"ZIP open failed");const bool ok=mz_zip_writer_add_mem(&a,"document.json",data.data(),data.size(),0) && mz_zip_writer_finalize_archive(&a);mz_zip_writer_end(&a);check(ok,"ZIP write failed");}
static void verifyProgramTimeline(Document d,const std::filesystem::path &fixture,const std::filesystem::path &root){
 const auto track=d.channels[0].id;auto &p=d.patterns[0];MidiControlTake take(track,0);
 take.capture({176,0,1},0);const auto oldOrder=take.nextNoteOrder();take.capture({192,1,0},0);
 p.midiControls=take.events();std::reverse(p.midiControls.begin(),p.midiControls.end());p.midiCaptureId=take.captureId();
 p.notes.resize(2);for(unsigned i=0;i<2;++i){auto &n=p.notes[i];n.id=newId();n.channelId=track;n.midiChannel=0;n.start=Beat(i);n.duration=Beat(1);n.velocity=.7;n.pitch={PitchBinding::AbsoluteHz,i?445.:431.,{}};}
 p.notes[0].midiOrder=oldOrder;p.notes[0].midiOrderAt=Beat(0);p.notes[0].midiCaptureId=take.captureId();
 validate(d);MidiProgramTimeline timeline(d,p,d.clips[0]);
 check(timeline.at(track,p.notes[0])==MidiProgramSelection{0,0},"Pending bank changed captured old note");
 check(timeline.at(track,p.notes[1])==MidiProgramSelection{128,1},"New note ignored captured Bank-before-Program order");
 for(const auto *kind:{"clap","vst3"}){auto plugin=d;plugin.channels[0].kind=kind;plugin.channels[0].preset=257;MidiProgramTimeline pluginTimeline(plugin,plugin.patterns[0],plugin.clips[0]);check(!pluginTimeline.eventAt(track,plugin.patterns[0].notes[0]),"Pending plugin bank selected a future receiver");const auto *event=pluginTimeline.eventAt(track,plugin.patterns[0].notes[1]);check(event && event->kind==MidiControlKind::ProgramChange && event->controller==1,"New plugin note lost selected Program receiver");}
 const auto verifyAudio=[&](const Document &actual){auto oldRef=actual,newRef=actual;oldRef.patterns[0].midiControls.clear();newRef.patterns[0].midiControls.clear();oldRef.patterns[0].notes.resize(1);newRef.patterns[0].notes.erase(newRef.patterns[0].notes.begin());newRef.channels[0].bank=128;newRef.channels[0].preset=1;auto expected=audio(oldRef,fixture);const auto later=audio(newRef,fixture);for(std::size_t i=0;i<expected.size();++i)expected[i]+=later[i];check(delta(audio(actual,fixture),expected)<1e-5,"Captured bank order differs from independent SF2 presets");};
 verifyAudio(d);auto crop=d;crop.clips[0].sourceOffset=Beat(1);crop.clips[0].length=Beat(1);verifyAudio(crop);
 saveProject(d,root/"bank-order.cwv");check(loadProject(root/"bank-order.cwv")==d,"Bank-order project roundtrip changed anchors");
 std::filesystem::remove(root/"bank-order.mid");exportMidi(d,root/"bank-order.mid");std::ofstream(root/"bank-order-expected.json")<<nlohmann::json{{"midi","bank-order.mid"},{"notes",{{{"tick",0},{"bank",0},{"program",0},{"hz",431.}},{{"tick",960},{"bank",128},{"program",1},{"hz",445.}}}}}.dump(2)<<'\n';
 // Musical time dominates arrival order; capture anchors only resolve ties.
 MidiControlTake delayed(track,0);delayed.capture({176,0,1},0);delayed.capture({192,1,0},1);const auto earlyOrder=delayed.nextNoteOrder();
 p.midiControls=delayed.events();std::swap(p.midiControls[0].order,p.midiControls[1].order);p.midiCaptureId=delayed.captureId();p.notes[0].start=Beat(1,2);p.notes[0].midiOrder=earlyOrder;p.notes[0].midiOrderAt=p.notes[0].start;p.notes[0].midiCaptureId=delayed.captureId();p.notes[1].start=Beat(3,2);
 validate(d);MidiProgramTimeline delayedTimeline(d,p,d.clips[0]);
 check(delayedTimeline.at(track,p.notes[0])==MidiProgramSelection{0,0},"Future program applied to earlier captured note");
 check(delayedTimeline.at(track,p.notes[1])==MidiProgramSelection{128,1},"Arrival order overrode musical Bank/Program time");
 verifyAudio(d);
}
int main(int argc,char **argv){try{
 check(argc==3,"SF2 fixture and output directory required");const auto fixture=pathFromUtf8(argv[1]),root=pathFromUtf8(argv[2]);std::filesystem::create_directories(root);
 for(unsigned channel=0;channel<16;++channel)for(unsigned program=0;program<128;++program){const auto m=decodeMidi((192|channel)|(program<<8)|(255u<<16));check(m && m->status==(192|channel) && m->key==program && m->value==0,"Two-byte Program Change decode failed");}
 check(!decodeMidi(192|(128u<<8)),"Invalid program number accepted");
 MidiControlInput input;input.consume({176,0,1});input.consume({176,32,0});input.consume({192,1,0});input.consume({176,0,0});input.consume({176,32,2});input.consume({176,7,43});input.resetControllers();
 const auto &history=input.history();check(history.size()==5 && history[0].message.key==0 && history[0].message.value==1 && history[1].message.key==32 && history[2].message.status==192 && history[2].message.key==1 && history[3].message.key==0 && history[3].message.value==0 && history[4].message.value==2,"Panic lost selected program or later pending bank");
 input.resetControllers();check(input.history().size()==5 && input.hasRaw(),"Repeated Panic changed program chase");
 {
    MidiControlInput requests;for(const auto &m:std::vector<MidiMessage>{{176,0,1},{176,32,0},{192,1,0},{192,127,0}})requests.consume(m);
    requests.resetControllers();requests.resetControllers();
    check(requests.history().size()==4,"Panic dropped sound candidates");
    Sf2Instrument actual(fixture,48000),reference(fixture,48000,128,1);const MidiControlAddress address{0,0};
    for(const auto &e:requests.history()){const auto &m=e.message;if((m.status&240)==192){if(actual.hasMidiProgram(address,m.key))check(actual.programChange(address,m.key),"Valid historical program rejected");}else check(actual.controlChange(address,m.key,m.value),"Historical bank rejected");}
    check(actual.noteOnWithMidi(1,431,.7,address) && reference.noteOn(1,431,.7),"Panic audio reference failed");std::vector<float> x(24000),y(24000);actual.render(x.data(),12000);reference.render(y.data(),12000);check(delta(x,y)<1e-5 && !actual.takeProcessingError(),"Panic lost last valid program after unavailable request");
 }
 auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();d.clips[0].start=Beat(0);d.clips[0].sourceOffset=Beat(0);d.clips[0].length=Beat(4);d.clips[0].repeat=false;d.bpm=120;d.markers.clear();
 verifyProgramTimeline(d,fixture,root);
 const auto track=d.channels[0].id;MidiControlTake take(track,0);
 take.capture({176,0,0},0);take.capture({176,32,0},0);take.capture({192,1,255},0);
 take.capture({176,0,1},1);take.capture({176,32,0},1);take.capture({192,1,0},1);
 p.midiControls=take.events();for(int i=0;i<2;++i){Note n;n.id=newId();n.channelId=track;n.start=Beat(i);n.duration=Beat(1);n.velocity=.7;n.pitch={PitchBinding::AbsoluteHz,i?445.:431.,{}};n.midiChannel=0;p.notes.push_back(n);}
 validate(d);check(p.midiControls[2].kind==MidiControlKind::ProgramChange && p.midiControls[2].value==0,"Program type or normalized byte lost in take");
 const auto payload=nlohmann::json::parse(documentJson(d));check(payload["formatVersion"]==33,"Program project format not gated");saveProject(d,root/"program.cwv");check(loadProject(root/"program.cwv")==d,"Program project roundtrip lost type/order");
 for(auto kind:{std::string("old"),std::string("unknown")}){auto invalid=payload;if(kind=="old")invalid["formatVersion"]=32;else invalid["patterns"][0]["midiControls"][2]["kind"]="unknown";zip(invalid,root/"invalid.cwv");rejects([&]{loadProject(root/"invalid.cwv");});}
 auto invalid=d;invalid.patterns[0].midiControls[2].value=1;rejects([&]{validate(invalid);});invalid=d;invalid.patterns[0].midiControls[2].consumed=true;rejects([&]{validate(invalid);});
 const auto folded=foldMidiControls(take.events(),0,0,2,2);check(folded==take.events(),"Program loop folding reordered Bank Select");
 const auto rendered=audio(d,fixture);auto first=d,second=d;first.patterns[0].midiControls.clear();second.patterns[0].midiControls.clear();first.patterns[0].notes.resize(1);second.patterns[0].notes.erase(second.patterns[0].notes.begin());first.channels[0].preset=1;second.channels[0].bank=128;second.channels[0].preset=1;
 auto expected=audio(first,fixture);const auto add=audio(second,fixture);for(std::size_t i=0;i<expected.size();++i)expected[i]+=add[i];check(delta(rendered,expected)<1e-5,"Timed program selection differs from independently preset-selected notes");
 auto cropped=d;cropped.clips[0].sourceOffset=Beat(1);cropped.clips[0].length=Beat(1);const auto croppedAudio=audio(cropped,fixture,24000);auto cropRef=second;cropRef.clips[0].sourceOffset=Beat(1);cropRef.clips[0].length=Beat(1);check(delta(croppedAudio,audio(cropRef,fixture,24000))<1e-5,"Trim chase lost prior bank/program");
 auto prefix=d;prefix.clips[0].sourceOffset=Beat(1,2);prefix.clips[0].length=Beat(1,2);auto prefixRef=first;prefixRef.clips[0]=prefix.clips[0];check(delta(audio(prefix,fixture,12000),audio(prefixRef,fixture,12000))<1e-5,"Pre-trim Program Change not chased");
 check(delta(audio(d,fixture,12000,12000),audio(first,fixture,12000,12000))<1e-5,"Seek lost first program");check(delta(audio(d,fixture,12000,36000),audio(second,fixture,12000,36000))<1e-5,"Seek lost later bank/program");
 auto looped=d;looped.loopRange=true;looped.loopStart=Beat(1);looped.loopEnd=Beat(2);const auto loops=audio(looped,fixture,72000,24000,true),loopReference=audio(second,fixture,24000,24000);for(unsigned cycle=0;cycle<3;++cycle)for(unsigned frame=3000;frame<15000;++frame)for(unsigned channel=0;channel<2;++channel)check(std::abs(loops[2*(cycle*24000+frame)+channel]-loopReference[2*frame+channel])<1e-5,"Transport loop restarted with wrong program");
 auto held=d;held.patterns[0].notes[0].duration=Beat(2);auto heldFirst=first;heldFirst.patterns[0].notes[0].duration=Beat(2);auto heldExpected=audio(heldFirst,fixture,12000,36000);const auto heldLater=audio(second,fixture,12000,36000);for(std::size_t i=0;i<heldExpected.size();++i)heldExpected[i]+=heldLater[i];check(delta(audio(held,fixture,12000,36000),heldExpected)<1e-5,"Seek assigned current program to an older held note");
 auto heldCrop=held;heldCrop.clips[0].sourceOffset=Beat(3,2);heldCrop.clips[0].length=Beat(1,2);auto oldCrop=heldFirst,newCrop=second;oldCrop.clips[0]=heldCrop.clips[0];newCrop.clips[0]=heldCrop.clips[0];auto cropExpected=audio(oldCrop,fixture,12000);const auto cropLater=audio(newCrop,fixture,12000);for(std::size_t i=0;i<cropExpected.size();++i)cropExpected[i]+=cropLater[i];check(delta(audio(heldCrop,fixture,12000),cropExpected)<1e-5,"Cropped held notes lost original per-note presets");
 std::filesystem::remove(root/"held-program.mid");exportMidi(heldCrop,root/"held-program.mid");nlohmann::json heldManifest={{"midi","held-program.mid"},{"notes",{{{"tick",0},{"bank",0},{"program",1},{"hz",431.}},{{"tick",0},{"bank",128},{"program",1},{"hz",445.}}}}};std::ofstream(root/"held-expected.json")<<heldManifest.dump(2)<<'\n';
 auto tied=d;MidiControlTake ordered(track,0);ordered.capture({176,0,0},0);ordered.capture({176,32,0},0);const auto firstOrder=ordered.nextNoteOrder();ordered.capture({192,1,0},0);const auto secondOrder=ordered.nextNoteOrder();auto &tiedPattern=tied.patterns[0];tiedPattern.midiControls=ordered.events();tiedPattern.midiCaptureId=ordered.captureId();for(unsigned i=0;i<2;++i){auto &n=tiedPattern.notes[i];n.start=Beat(0);n.midiOrder=i?secondOrder:firstOrder;n.midiOrderAt=n.start;n.midiCaptureId=ordered.captureId();}auto normalRef=tied,softRef=tied;normalRef.patterns[0].midiControls.clear();softRef.patterns[0].midiControls.clear();normalRef.patterns[0].notes.resize(1);softRef.patterns[0].notes.erase(softRef.patterns[0].notes.begin());softRef.channels[0].preset=1;auto tiedExpected=audio(normalRef,fixture,24000);const auto tiedLater=audio(softRef,fixture,24000);for(std::size_t i=0;i<tiedExpected.size();++i)tiedExpected[i]+=tiedLater[i];check(delta(audio(tied,fixture,24000),tiedExpected)<1e-5,"Same-sample NoteOn/ProgramChange arrival order lost");saveProject(tied,root/"tied.cwv");check(loadProject(root/"tied.cwv")==tied,"Capture order lost on reopen");
 auto moved=tied;moved.patterns[0].notes[0].start=Beat(1,4);const auto movedPlan=compilePlayback(moved,48000);check(std::any_of(movedPlan.events.begin(),movedPlan.events.end(),[](const auto &e){return e.on && !e.pitch && !e.expression && e.hz==431 && e.frame==6000 && e.midiProgram==MidiProgramSelection{0,1};}),"Moved note retained stale capture program");auto movedProgram=tied;movedProgram.patterns[0].midiControls[2].at=Beat(1,4);const auto movedProgramPlan=compilePlayback(movedProgram,48000);check(std::all_of(movedProgramPlan.events.begin(),movedProgramPlan.events.end(),[](const auto &e){return !e.on || e.pitch || e.expression || e.midiProgram==MidiProgramSelection{0,0};}),"Edited Program Change ignored score time");
 std::filesystem::remove(root/"tied-program.mid");exportMidi(tied,root/"tied-program.mid");std::ofstream(root/"tied-expected.json")<<nlohmann::json{{"midi","tied-program.mid"},{"notes",{{{"tick",0},{"bank",0},{"program",0},{"hz",431.}},{{"tick",0},{"bank",0},{"program",1},{"hz",445.}}}}}.dump(2)<<'\n';
 auto legacy=d;legacy.patterns[0].midiControls.clear();legacy.patterns[0].midiControls.push_back({newId(),Beat(0),track,0,7,100,false});check(nlohmann::json::parse(documentJson(legacy))["formatVersion"]==28,"Legacy unordered CC unnecessarily upgraded");saveProject(legacy,root/"legacy-cc.cwv");check(loadProject(root/"legacy-cc.cwv")==legacy,"Legacy CC project lost compatibility");
 auto invalidVersion=payload;invalidVersion["formatVersion"]=33.5;zip(invalidVersion,root/"invalid-version.cwv");rejects([&]{loadProject(root/"invalid-version.cwv");});
 auto typeProbe=d;typeProbe.patterns[0].notes.resize(1);typeProbe.patterns[0].notes[0].duration=Beat(1,4);typeProbe.patterns[0].midiControls={{newId(),Beat(0),track,0,64,0,false,MidiControlKind::ProgramChange}};typeProbe.clips[0].sourceOffset=Beat(1);check(midiClipNotes(typeProbe.clips[0],typeProbe.patterns[0]).empty(),"Program 64 interpreted as sustain pedal");
 for(unsigned mode:{124u,125u,126u,127u})for(unsigned pedal:{0u,64u,66u}){
     auto crop=d;auto &pattern=crop.patterns[0];pattern.notes.clear();pattern.midiControls.clear();crop.clips[0].sourceOffset=Beat(2);crop.clips[0].length=Beat(1);
     for(unsigned channel:{2u,11u}){Note note;note.id="prefix-mode-"+std::to_string(channel);note.channelId=track;note.start=Beat{};note.duration=Beat(4);note.midiChannel=channel;note.velocity=1;pattern.notes.push_back(note);}
     if(pedal)pattern.midiControls.push_back({newId(),Beat(1,2),track,2,pedal,127,false});
     pattern.midiControls.push_back({newId(),Beat(1),track,2,mode,mode==126?4u:0u,false});
     const auto held=midiClipNotes(crop.clips[0],pattern);check(held.size()==(pedal?2u:1u),"Prefix mode lost pedal voice or resurrected released key");
     for(const auto &note:held)if(note.note->midiChannel==2)check(note.midiReleased && note.midiSostenuto==(pedal==66),"Prefix mode lost released/latched gate state");
     if(pedal){pattern.midiControls.push_back({newId(),Beat(3,2),track,2,pedal,0,false});const auto released=midiClipNotes(crop.clips[0],pattern);check(released.size()==1 && released[0].note->midiChannel==11,"Prefix pedal release failed or affected another source");}
     pattern.midiControls.clear();pattern.midiControls.push_back({newId(),Beat(1),track,2,mode,0,false,MidiControlKind::ProgramChange});check(midiClipNotes(crop.clips[0],pattern).size()==2,"Program number interpreted as channel mode");
     pattern.midiControls[0].kind=MidiControlKind::Controller;pattern.midiControls[0].consumed=true;check(midiClipNotes(crop.clips[0],pattern).size()==2,"Consumed controller affected prefix mode gates");
 }
 std::filesystem::remove(root/"program.mid");std::filesystem::remove(root/"program.wav");
 exportMidi(d,root/"program.mid");nlohmann::json manifest={{"midi","program.mid"},{"notes",{{{"tick",0},{"bank",0},{"program",1},{"hz",431.}},{{"tick",960},{"bank",128},{"program",1},{"hz",445.}}}}};std::ofstream(root/"expected.json")<<manifest.dump(2)<<'\n';
 auto dense=d;dense.patterns[0].notes.clear();nlohmann::json denseExpected=nlohmann::json::array();for(unsigned stage=0;stage<2;++stage)for(unsigned i=0;i<80;++i){auto note=d.patterns[0].notes[stage];note.id=newId();note.pitch.value+=i*.25;denseExpected.push_back({{"tick",stage*960},{"bank",stage?128:0},{"program",1},{"hz",note.pitch.value}});dense.patterns[0].notes.push_back(std::move(note));}std::filesystem::remove(root/"poly-program.mid");exportMidi(dense,root/"poly-program.mid");std::ofstream(root/"poly-expected.json")<<nlohmann::json{{"midi","poly-program.mid"},{"notes",denseExpected}}.dump(2)<<'\n';
 ExportOptions options;options.tailSeconds=0;exportProject(d,root,root/"program.wav",nullptr,options);auto wav=SampleAsset::load(root/"program.wav");check(wav.sampleRate==48000 && wav.stereo.size()>=rendered.size(),"Program WAV incomplete");wav.stereo.resize(rendered.size());check(delta(wav.stereo,rendered)<1e-6,"Program WAV and realtime timeline differ");
 std::cout<<"PASS Program Change: decoder, Panic, ordered capture/fold, format33, timed SF2 audio, crop and WAV/MIDI export\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
