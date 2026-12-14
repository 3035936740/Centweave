// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/Export.h"
#include "project/ProjectIO.h"
#include "engine/AudioEngine.h"
#include "engine/MidiPlayback.h"
#include "core/PedalAutomation.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <chrono>
#include <unordered_set>
using namespace cw;
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
    check(argc==2,"Output directory required");const auto root=std::filesystem::path(argv[1]);std::filesystem::create_directories(root);
    {
        RenderPlan opening;
        opening.events={{0,31,261.626,.75,true},{0,7,320.244,.75,true},{0,19,391.995,.75,true}};
        auto volume=opening.events[1];
        volume.on=false;volume.expression=3;volume.expressionValue=.4;
        opening.events.push_back(volume);
        check(chaseMidiPlayback(opening,0,false).notes.empty(),"Exclusive chase included opening notes");
        const auto chord=chaseMidiPlayback(opening,0,true).notes;
        check(chord.size()==3 && chord[0].id==31 && chord[1].id==7 && chord[2].id==19 &&
              chord[1].volume==volume.expressionValue,"Opening chord chase changed render order or expression");
    }
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.patterns[0].notes.clear();
    d.channels[0].name="Brass";
    auto second=d.channels[0];second.id=newId();second.name="Strings";second.bank=129;second.preset=48;d.channels.push_back(second);d.clips[0].channelId.clear();d.clips[0].length=Beat(8);
    d.tempo={{newId(),Beat(0),120,true},{newId(),Beat(4),150,false}};
    for(int batch=0;batch<2;++batch)for(int i=0;i<96;++i){
        Note n{newId(),Beat(batch*4),Beat(4),{PitchBinding::AbsoluteHz,220*std::exp2((batch*12+i*.07)/12),{}},.5,d.channels[i%2].id};
        if(i%8==0)n.pitchCurve={{Beat{},0},{Beat(1),-2400},{Beat(2),2400},{Beat(3),0}};
        if(i==0)n.pitchCurve={{Beat{},0},{Beat(1),-9600},{Beat(2),9600},{Beat(3),0}};
        if(batch==0 && i<2){n.pressureCurve={{Beat{},.25+i*.5},{Beat(2),.5+i*.25}};n.brightnessCurve={{Beat{},.2+i*.6},{Beat(2),.4+i*.2}};}
        d.patterns[0].notes.push_back(n);
    }
    // Zero velocity means silence, not a quiet velocity-1 MIDI note.
    auto silent=d.patterns[0].notes.front();silent.id=newId();silent.velocity=0;d.patterns[0].notes.push_back(silent);
    const auto original=d;const auto run=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto midi=root/(run+"-polyphony.mid");MidiExportReport report;
    std::atomic<float> progress{};
    exportMidi(d,midi,&report,nullptr,false,&progress);
    check(progress.load()==1.f,"Successful MIDI export did not complete its progress");
    auto rack=d;
    auto piano=rack.channels[0];piano.id=newId();piano.name="Piano";rack.channels.push_back(piano);
    auto &rackNotes=rack.patterns[0].notes;
    rackNotes.clear();
    for(int i=0;i<3;++i)
        rackNotes.push_back({newId(),Beat(i*2),Beat(1),{PitchBinding::AbsoluteHz,standardHz(60+i),{}},.7,rack.channels[i].id});
    const auto rackMidi=run+"-rack-tracks.mid";
    exportMidi(rack,root/rackMidi);
    check(d==original,"Export modified document");check(report.completed && report.ports==7 && report.peakVoices==96 && report.notes==192,"Multi-port voice report wrong");
    check(report.maximumPitchErrorCents<.8,"Adaptive pitch encoding error too large");
    nlohmann::json expected={{"midi",midi.filename().string()},{"rackMidi",rackMidi},{"capacityMidi",run+"-full-capacity.mid"},{"ports",report.ports},{"maximumPitchErrorCents",report.maximumPitchErrorCents},{"events",nlohmann::json::array()}};
    const auto plan=compilePlayback(d,48000);std::unordered_set<std::uint64_t> silentIds;
    for(const auto &e:plan.events)if(e.on && !e.pitch && !e.expression && e.velocity<=0)silentIds.insert(e.id);
    for(const auto &e:plan.events){
        if(silentIds.contains(e.id))continue;
        const auto tick=std::llround(plan.tempo.beatAt(double(e.frame)/48000)*960);
        std::string kind=e.expression?(e.expression==1?"pressure":"brightness"):e.pitch?"pitch":e.on?"on":"off";
        expected["events"].push_back({{"tick",tick},{"id",std::to_string(e.id)},{"kind",kind},{"hz",e.hz},{"value",e.expressionValue},{"bank",d.channels[e.channel].bank},{"preset",d.channels[e.channel].preset},{"rack",d.channels[e.channel].name}});
    }
    const auto manifest=root/"expected.json";{std::ofstream out(manifest);out<<expected.dump(2);}
    // File bytes are stable across repeated exports; IDs and temporary names are not serialized.
    const auto repeat=root/(run+"-repeat.mid");exportMidi(d,repeat);auto bytes=[](const auto &p){std::ifstream in(p,std::ios::binary);return std::string(std::istreambuf_iterator<char>(in),{});};check(bytes(midi)==bytes(repeat),"MIDI export nondeterministic");
    bool rejected=false;try{exportMidi(d,midi);}catch(const std::runtime_error &){rejected=true;}check(rejected,"Existing MIDI overwritten");
    std::atomic<bool> cancel{true};const auto cancelled=root/(run+"-cancel.mid");report.completed=true;
    rejected=false;try{exportMidi(d,cancelled,&report,&cancel);}catch(const std::runtime_error &){rejected=true;}
    check(rejected && !report.completed && !std::filesystem::exists(cancelled) && !std::filesystem::exists(cancelled.string()+".tmp"),"Cancelled MIDI published output or stale report");
    auto invalid=d;invalid.patterns[0].notes.resize(1);invalid.patterns[0].notes[0].pitchCurve={{Beat{},-25600},{Beat(1),25600}};
    const auto outside=root/(run+"-unrepresentable.mid");rejected=false;try{exportMidi(invalid,outside);}catch(const std::runtime_error &e){rejected=std::string(e.what()).find("trajectory exceeds")!=std::string::npos;}
    check(rejected && !std::filesystem::exists(outside),"Unrepresentable pitch was clamped or produced partial output");
    auto edge=d;edge.patterns[0].notes.resize(1);auto &n=edge.patterns[0].notes[0];n.pitchCurve.clear();n.pitch.value=standardHz(-3);MidiExportReport edgeReport;
    exportMidi(edge,root/(run+"-below-midi.mid"),&edgeReport);check(edgeReport.completed && edgeReport.maximumPitchErrorCents<.04,"Below-MIDI pitch not represented accurately");
    n.pitch.value=standardHz(141);exportMidi(edge,root/(run+"-above-midi.mid"),&edgeReport);check(edgeReport.maximumPitchErrorCents<.1,"Above-MIDI pitch not represented accurately");
    auto capacity=edge;capacity.patterns[0].notes.clear();
    for(int i=0;i<3841;++i){auto copy=n;copy.id=newId();copy.pitch.value=440;copy.duration=Beat(1);copy.pressureCurve.clear();copy.brightnessCurve.clear();capacity.patterns[0].notes.push_back(std::move(copy));}
    const auto overflow=root/(run+"-capacity.mid");rejected=false;try{exportMidi(capacity,overflow);}catch(const std::runtime_error &e){rejected=std::string(e.what()).find("256 ports")!=std::string::npos;}
    check(rejected && !std::filesystem::exists(overflow),"Port capacity overflow was silently mixed or published");
    capacity.patterns[0].notes.pop_back();MidiExportReport fullReport;exportMidi(capacity,root/(run+"-full-capacity.mid"),&fullReport);
    check(fullReport.completed && fullReport.ports==256 && fullReport.peakVoices==3840,"Maximum advertised capacity failed");
    auto badProgram=edge;badProgram.channels[0].bank=16384;const auto bad=root/(run+"-bad-program.mid");rejected=false;
    try{exportMidi(badProgram,bad);}catch(const std::runtime_error &e){rejected=std::string(e.what()).find("bank/preset")!=std::string::npos;}check(rejected && !std::filesystem::exists(bad),"Unrepresentable bank silently changed");
    // Raw CC: clipped-prefix chase, repeated clips, private same-source voices, channel reuse,
    // sustain/sostenuto, reset/mode events, and a controller-only second input channel.
    auto raw=demoDocument();raw.channels.resize(1);raw.patterns.resize(1);raw.clips.resize(1);
    auto &rp=raw.patterns[0];rp.notes.clear();rp.midiControls.clear();auto &clip=raw.clips[0];
    clip.channelId.clear();clip.start=Beat(0);clip.length=Beat(8);clip.sourceOffset=Beat(1);clip.repeat=true;clip.loopLength=Beat(4);
    auto addNote=[&](double at,double duration,int key){Note note{newId(),Beat::fromDouble(at),Beat::fromDouble(duration),{PitchBinding::AbsoluteHz,standardHz(key),{}},.7,raw.channels[0].id};note.midiChannel=3;rp.notes.push_back(note);};
    addNote(1,1,60);addNote(2.25,.5,61);addNote(3.25,.25,62);addNote(3.5,.25,63);addNote(4,.5,64);addNote(4.5,.4,65);addNote(4.9,.05,66);
    auto addControl=[&](double at,unsigned channel,unsigned controller,unsigned value,bool consumed=false){rp.midiControls.push_back({newId(),Beat::fromDouble(at),raw.channels[0].id,channel,controller,value,consumed});};
    addControl(.5,3,7,80);addControl(.5,3,10,20);addControl(.5,3,74,30);addControl(.75,3,1,97,true);
    addControl(1.5,3,64,127);addControl(1.75,3,1,49);addControl(2.5,4,11,51);addControl(3,3,64,0);
    addControl(3.375,3,66,127);addControl(4,3,66,0);addControl(4.25,3,123,0);addControl(4.75,3,120,0);
    addControl(4.8,3,121,0);
    MidiExportReport rawReport;exportMidi(raw,root/(run+"-controllers.mid"),&rawReport);
    check(rawReport.completed && rawReport.notes==14 && rawReport.peakVoices==2,"CC sustain/sostenuto lifetime report wrong");
    expected["controllerMidi"]=run+"-controllers.mid";
    // Consecutive RPN/NRPN operations must keep selection and tuning on each newly assigned voice.
    auto parameter=raw;parameter.clips[0].sourceOffset=Beat{};parameter.clips[0].length=Beat(4);parameter.clips[0].repeat=false;
    parameter.patterns[0].notes.resize(1);auto &pn=parameter.patterns[0].notes[0];pn.start=Beat(1);pn.duration=Beat(2);pn.pitch.value=564.707394928;
    parameter.patterns[0].midiControls.clear();
    auto control=[&](double at,unsigned cc,unsigned value){parameter.patterns[0].midiControls.push_back({newId(),Beat::fromDouble(at),parameter.channels[0].id,3,cc,value,false});};
    control(0,101,0);control(0,100,1);control(0,6,70);control(0,38,23);
    control(0,100,2);control(0,6,65);control(.5,99,1);control(.5,98,8);control(.5,6,11);
    control(1.25,38,9);control(1.5,101,0);control(1.5,100,0);control(1.5,6,48);control(1.5,38,50);
    control(2,101,0);control(2,100,1);control(2,6,71);control(2,38,12);
    exportMidi(parameter,root/(run+"-controller-parameters.mid"));expected["parameterMidi"]=run+"-controller-parameters.mid";
    // Entire CC-only clips are retained as output events even with no sounding notes.
    auto only=raw;only.patterns[0].notes.clear();MidiExportReport onlyReport;
    exportMidi(only,root/(run+"-controllers-only.mid"),&onlyReport);check(onlyReport.completed && onlyReport.notes==0,"CC-only export failed");expected["controllerOnlyMidi"]=run+"-controllers-only.mid";
    auto cropped=raw;cropped.clips[0].repeat=false;cropped.clips[0].sourceOffset=Beat(2);cropped.clips[0].length=Beat(2);
    cropped.patterns[0].notes.clear();cropped.patterns[0].midiControls.clear();
    for(auto spec:{std::array<double,3>{0,1,60},std::array<double,3>{1.5,1,61},std::array<double,3>{2.25,.5,62}}){
        Note note{newId(),Beat::fromDouble(spec[0]),Beat::fromDouble(spec[1]),{PitchBinding::AbsoluteHz,standardHz(spec[2]),{}},.7,cropped.channels[0].id};note.midiChannel=3;cropped.patterns[0].notes.push_back(note);
    }
    auto cropCc=[&](double at,unsigned cc,unsigned value){cropped.patterns[0].midiControls.push_back({newId(),Beat::fromDouble(at),cropped.channels[0].id,3,cc,value,false});};
    cropCc(.5,66,127);cropCc(2.2,66,127);cropCc(2.6,64,127);cropCc(3,66,0);cropCc(3.5,64,0);
    MidiExportReport cropReport;exportMidi(cropped,root/(run+"-controller-crop.mid"),&cropReport);
    check(cropReport.completed && cropReport.notes==3,"Pedal-held notes before crop were lost");expected["controllerCropMidi"]=run+"-controller-crop.mid";
    auto master=parameter;
    auto &take=master.patterns[0];
    const auto source=master.channels[0].id;
    take.midiCaptureId=newId();
    auto &voice=take.notes[0];
    voice.start=Beat{};voice.duration=Beat(3);voice.pitch.value=440;
    voice.midiCaptureId=take.midiCaptureId;voice.midiOrder=2;
    voice.midiKeyRelease=NoteKeyRelease{Beat(1),Beat{},3,37,false,Beat(3)};
    take.midiControls={{newId(),Beat{},source,3,64,127,true},
                       {newId(),Beat(3),source,3,64,0,true}};
    take.masterPitch={{newId(),Beat{},source,3,100},{newId(),Beat(2),source,3,-50}};
    voice.pressureCurve={{Beat{},31./127,true}};
    voice.brightnessCurve={{Beat{},46./127,true}};
    take.masterExpression={{newId(),Beat{},source,3,72./127,false},{newId(),Beat{},source,3,100./127,true},
                           {newId(),Beat(2),source,3,96./127,false},{newId(),Beat(2),source,3,33./127,true}};
    const auto masterFile=run+"-master-tail.mid";
    MidiExportReport masterReport;
    exportMidi(master,root/masterFile,&masterReport);
    check(masterReport.completed && masterReport.notes==1,"Master tail MIDI export failed");
    expected["masterTailMidi"]=masterFile;
    auto modes=raw;
    modes.clips[0].sourceOffset=Beat{};modes.clips[0].repeat=false;modes.clips[0].length=Beat(3);
    auto &modePattern=modes.patterns[0];
    modePattern.notes.resize(2);
    for(unsigned i=0;i<2;++i){
        auto &note=modePattern.notes[i];
        note.start=Beat{};note.duration=Beat(2);note.midiChannel=3+i;
    }
    modePattern.midiControls.clear();
    const std::array<unsigned,6> controllers{122,124,125,126,127,122};
    const std::array<unsigned,6> values{0,0,0,2,0,127};
    for(unsigned i=0;i<controllers.size();++i)
        modePattern.midiControls.push_back({newId(),Beat(i+2,4),modes.channels[0].id,3,controllers[i],values[i],false});
    const auto beforeModes=modes;
    const auto modeFile=run+"-channel-modes.mid";
    MidiExportReport modeReport;
    exportMidi(modes,root/modeFile,&modeReport);
    check(modeReport.completed && modeReport.sourceChannelsPreserved && modeReport.ports==1 &&
          modeReport.notes==2 && modes==beforeModes,"Channel Mode export lost source channels or modified the project");
    expected["channelModeMidi"]=modeFile;
    auto inactiveModes=modes;
    for(auto &cc:inactiveModes.patterns[0].midiControls)cc.consumed=true;
    exportMidi(inactiveModes,root/(run+"-consumed-channel-modes.mid"),&modeReport);
    check(modeReport.completed && !modeReport.sourceChannelsPreserved,"Consumed mode commands changed the MIDI routing");
    {
        auto fractional=modes;
        auto &clip=fractional.clips[0];clip.sourceOffset=Beat(1,10);clip.length=Beat(1,5);
        auto &pattern=fractional.patterns[0];pattern.notes.resize(1);
        pattern.notes[0].start=Beat(1,5);pattern.notes[0].duration=Beat(1,20);
        pattern.midiControls.resize(1);
        auto &mode=pattern.midiControls[0];mode.controller=124;mode.at=Beat(3,10);
        const auto endpoint=root/(run+"-fractional-endpoint-cc.mid");
        exportMidi(fractional,endpoint,&modeReport);
        check(modeReport.completed && modeReport.notes==1 && !modeReport.sourceChannelsPreserved,
              "Excluded endpoint CC selected original-channel MIDI export");
        const auto endpointEvent=mode;
        pattern.midiControls.clear();
        const auto reference=root/(run+"-fractional-endpoint-reference.mid");
        exportMidi(fractional,reference,&modeReport);
        auto bytes=[](const auto &file){std::ifstream input(file,std::ios::binary);return std::vector<char>{std::istreambuf_iterator<char>(input),{}};};
        check(bytes(endpoint)==bytes(reference),"Excluded endpoint CC changed MIDI bytes");
        clip.repeat=true;clip.loopLength=Beat(1,5);clip.length=Beat(1,2);
        auto tailEvent=endpointEvent;tailEvent.id=newId();tailEvent.at=Beat(1,5);tailEvent.controller=125;
        auto inRange=endpointEvent;inRange.id=newId();inRange.at=Beat(299999,1000000);inRange.controller=127;
        pattern.midiControls={tailEvent,inRange,endpointEvent};
        const auto plan=compilePlayback(fractional,48000);
        std::array<unsigned,128> count{};
        for(const auto &event:plan.midiEvents)if(event.kind==0)++count[event.controller];
        check(!count[124] && count[125]==2 && count[127]==2,
              "MIDI scheduling did not respect full and partial fractional endpoints");
    }
    modes.patterns[0].notes[1].midiChannel=3;
    modes.patterns[0].notes[1].pitch.value*=1.012;
    const auto unsafe=root/(run+"-unsafe-mode.mid");rejected=false;
    try{exportMidi(modes,unsafe);}catch(const std::runtime_error &e){rejected=std::string(e.what()).find("compatible pitch")!=std::string::npos;}
    check(rejected && !std::filesystem::exists(unsafe),"Incompatible source-channel pitch was silently exported");
    auto pedals=demoDocument();
    pedals.patterns[0].notes.resize(1);
    auto &first=pedals.patterns[0].notes.front();
    first.start=Beat(0);first.duration=Beat(1);
    pedals.clips[0].length=Beat(2);
    auto secondClip=pedals.clips[0];
    secondClip.id=newId();secondClip.start=Beat(2);
    pedals.clips.push_back(secondClip);
    const auto lane=[&](std::size_t index,bool step,std::initializer_list<AutomationPoint> points) {
        return AutomationLane{newId(),pedals.channels[0].id,std::string(pianoPedals[index].key),true,step,points};
    };
    pedals.automation={
        lane(0,true,{{newId(),Beat(0),0},{newId(),Beat(1,2),1},{newId(),Beat(7,2),0}}),
        lane(1,true,{{newId(),Beat(0),0},{newId(),Beat(3,4),1},{newId(),Beat(3),0}}),
        lane(2,false,{{newId(),Beat(0),0},{newId(),Beat(4),1}}),
    };
    const auto pedalProject=root/(run+"-pedals.cwv");
    saveProject(pedals,pedalProject);
    check(loadProject(pedalProject)==pedals,"Pedal curves did not survive the project round trip");
    const auto pedalPlan=compilePlayback(pedals,48000);
    const auto at=[&](double beat){return std::uint64_t(std::llround(pedalPlan.tempo.secondsAt(beat)*48000));};
    check(std::ranges::count(pedalPlan.midiEvents,1u,&RenderPlan::MidiEvent::kind)==1,
          "Arrangement pedals did not keep a common rack context across clip boundaries");
    const auto chased=chaseMidiPlayback(pedalPlan,at(2.25),true);
    check(chased.notes.size()==2 && std::ranges::any_of(chased.notes,[](const PlaybackEvent &event){
        return event.midiReleased && event.midiSostenuto;
    }),"Seek past the clip seam lost the released, pedal-held note");
    check(chaseMidiPlayback(pedalPlan,at(3.5),true).notes.empty(),"Releasing both pedals left notes held");
    check(std::ranges::any_of(pedalPlan.midiEvents,[](const RenderPlan::MidiEvent &event){
        return event.kind==0 && event.controller==67 && event.value==64;
    }),"Soft pedal curve lost its intermediate MIDI value");
    auto sostenutoOnly=pedals;
    sostenutoOnly.automation[0].enabled=false;
    sostenutoOnly.automation[1].points.back().at=Beat(7,2);
    const auto sost=compilePlayback(sostenutoOnly,48000);
    const auto sostHeld=chaseMidiPlayback(sost,at(3.25),true).notes;
    check(sostHeld.size()==1 && sostHeld.front().midiSostenuto && sostHeld.front().frame==0,
          "Sostenuto captured a note played after the pedal went down");
    for(const auto kind:{"sampler","raster","additive","clap","vst2","vst3","sf2"}) {
        auto rack=pedals;
        auto &channel=rack.channels[0];
        channel.kind=kind;
        if(channel.kind=="additive"){channel.asset.clear();channel.bank=0;channel.preset=0;}
        const auto plan=compilePlayback(rack,48000);
        for(const auto &pedal:pianoPedals)
            check(std::ranges::any_of(plan.midiEvents,[&](const auto &event){
                return event.pedalAutomation && event.kind==0 && event.controller==pedal.controller;
            }),"Pedal curve was ignored for a rack instrument");
    }
    {
        auto raw=pedals;
        raw.channels[0].kind="vst2";
        raw.automation.clear();
        raw.clips.resize(1);
        auto &controls=raw.patterns[0].midiControls;
        for(const auto &pedal:pianoPedals){
            controls={{newId(),Beat(1,2),raw.channels[0].id,0,pedal.controller,127},
                      {newId(),Beat(3,2),raw.channels[0].id,0,pedal.controller,0}};
            auto compiled=compilePlayback(raw,48000);
            applyPedalPlaybackFallback(compiled,{1,1,1});
            check(compiled.midiEvents.empty(),"VST2 retained unsupported pedal scope");
            if(pedal.controller==67){
                check(compiled.automation[0][2].valueAt(at(.75),1.)<.8,"Raw soft pedal missing");
            }else{
                check(chaseMidiPlayback(compiled,at(1.25),true).notes.size()==1 &&
                      chaseMidiPlayback(compiled,at(1.75),true).notes.empty(),"Raw pedal gate or release missing");
            }
        }
        controls={{newId(),Beat(1,2),raw.channels[0].id,0,67,127}};
        auto openSoft=compilePlayback(raw,48000);
        applyPedalPlaybackFallback(openSoft,{1,1,1});
        check(openSoft.automation[0][2].valueAt(at(1.5),1.)<.8 &&
              openSoft.automation[0][2].valueAt(at(2.25),1.)==1.,"VST2 soft pedal leaked beyond its clip");
        auto overlap=raw;
        overlap.clips.push_back(secondClip);
        overlap.clips.back().start=Beat(1);
        auto heldSoft=compilePlayback(overlap,48000);
        applyPedalPlaybackFallback(heldSoft,{1,1,1});
        check(heldSoft.automation[0][2].valueAt(at(2.25),1.)<.8 &&
              heldSoft.automation[0][2].valueAt(at(3.25),1.)==1.,"Overlapping soft pedal scopes released incorrectly");
        controls.push_back({newId(),Beat(7,4),raw.channels[0].id,0,11,80});
        auto mixed=compilePlayback(raw,48000);
        applyPedalPlaybackFallback(mixed,{1,1,1});
        check(std::ranges::any_of(mixed.midiEvents,[](const auto &e){return !e.kind && e.controller==11;}),
              "Pedal fallback swallowed unrelated controllers");
    }
    auto fallback=pedalPlan;
    applyPedalPlaybackFallback(fallback,{1,1,1});
    check(fallback.midiEvents.empty(),"Fallback sent unsupported MIDI controllers");
    const auto held=chaseMidiPlayback(fallback,at(3.25),true).notes;
    check(held.size()==2 && chaseMidiPlayback(fallback,at(3.5),true).notes.empty(),
          "Fallback sustain did not extend both note gates until release");
    check(std::ranges::any_of(held,[&](const auto &note){
        return note.frame==at(2) && note.velocity<first.velocity && note.velocity>first.velocity*.8;
    }),"Fallback soft pedal did not reduce the next strike velocity");
    auto captured=sost;
    applyPedalPlaybackFallback(captured,{1,1,1});
    const auto selective=chaseMidiPlayback(captured,at(3.25),true).notes;
    check(selective.size()==1 && selective.front().frame==0,
          "Fallback sostenuto did not distinguish already held keys from later notes");
    auto partial=pedalPlan;
    applyPedalPlaybackFallback(partial,{0,0,1});
    check(std::ranges::none_of(partial.midiEvents,[](const auto &event){return event.kind==0 && event.controller==67;}) &&
          chaseMidiPlayback(partial,at(3.25),true).notes.size()==2,
          "Fallback soft pedal disrupted native hold pedals");
    const auto pedalMidi=run+"-pedals.mid";
    exportMidi(pedals,root/pedalMidi);
    expected["pedalMidi"]=pedalMidi;
    {std::ofstream out(manifest);out<<expected.dump(2);}
    std::cout<<"PASS adaptive MIDI: 96 simultaneous voices / 7 ports, independent ranges, expressions, reset, deterministic bytes, silent notes, cancellation and MIDI-edge pitches\n"<<manifest.string()<<'\n';return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
