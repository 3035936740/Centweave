// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginInputState.h"
#include "project/ProjectIO.h"
#include "project/Export.h"
#include "core/PatternClone.h"
#include "core/ChannelEdit.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "project/MidiWireExport.h"
#include "project/MidiInitialProjection.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <fstream>
#include <iostream>
using namespace cw;using Json=nlohmann::json;
static void check(bool good,const char *reason){if(!good)throw std::runtime_error(reason);}
template<class F>static void rejects(F action){bool rejected=false;try{action();}catch(const std::exception &){rejected=true;}check(rejected,"Invalid state or unsupported playback accepted");}
static void zip(const std::filesystem::path &path,const Json &j){
    const auto text=j.dump();mz_zip_archive archive{};check(mz_zip_writer_init_file(&archive,path.string().c_str(),0),"Cannot create test archive");
    const auto good=mz_zip_writer_add_mem(&archive,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&archive);
    mz_zip_writer_end(&archive);check(good,"Cannot write test archive");
}
int main(int argc,char **argv){try{
    check(argc==2,"Output directory required");const auto root=std::filesystem::absolute(argv[1]);std::filesystem::create_directories(root);
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);
    auto &source=d.channels[0];source.kind="vst3";source.asset="fixture.vst3";source.preset=0;
    PluginInputContinuation input{"original\\opaque\nstate",{MidiCCMessage{2,96,0},PluginPresetParameter{0xfffffffe,.12345678901234566},MidiProgramMessage{2,7},PluginPresetParameter{1002,.4},MidiProgramMessage{11,3},MidiCCMessage{11,7,90}}};
    input.inputOrders={11,0,12,0,13,14};input.deviceSession=100;
    auto collapsed=input;collapsed.collapsedDevicePrefix=true;rejects([&]{savePluginInputState(source,collapsed);});
    auto &pattern=d.patterns[0];pattern.pluginInputStates={savePluginInputState(source,input)};
    for(std::size_t i=0;i<pattern.notes.size();++i)pattern.notes[i].midiChannel=i%2?11:2;
    pattern.notes[0].pitch={PitchBinding::AbsoluteHz,431,{}};
    const auto expected=pattern.pluginInputStates[0];const auto file=root/"take.cwv";
    saveProject(d,file);check(loadProject(file)==d,"Archive changed ordered initial history");
    const auto j=Json::parse(documentJson(d));check(j["formatVersion"]==38,"New data did not require format 38");
    const auto loaded=loadPluginInputState(source,loadProject(file).patterns[0].pluginInputStates[0]);
    check(loaded.origin==input.origin && loaded.controls.size()==6 && !loaded.deviceSession && loaded.inputOrders.empty(),"Runtime device provenance entered project state");
    check(std::get<PluginPresetParameter>(loaded.controls[1]).value==.12345678901234566 && std::get<PluginPresetParameter>(loaded.controls[1]).id==0xfffffffe,"Parameter precision or high ID lost");
    auto changedSource=source;changedSource.pluginState="current editable UI state";
    check(loadPluginInputState(changedSource,expected).origin==input.origin,"Saving current UI replaced the take's original root");
    for(unsigned mutation=0;mutation<4;++mutation){auto wrong=source;
        if(mutation==0)wrong.id="other";if(mutation==1)wrong.kind="clap";if(mutation==2)wrong.asset="other.vst3";if(mutation==3)wrong.preset=1;
        rejects([&]{loadPluginInputState(wrong,expected);});}
    const auto before=d;auto clone=pattern;renewPatternIds(clone);check(clone.pluginInputStates==pattern.pluginInputStates,"Copy changed initial controls");
    retargetPattern(clone,"other");check(clone.pluginInputStates[0].channelId=="other" && pattern.pluginInputStates[0]==expected,"Retarget mutated shared history");
    auto target=source;target.id="sampler-track";target.kind="sampler";target.asset.clear();auto moved=pattern;retargetPattern(moved,target);check(moved.pluginInputStates.empty() && moved.notes.size()==pattern.notes.size(),"Cross-instrument move retained a foreign origin or lost notes");
    auto replacement=d;replacement.channels[0].kind="sampler";replacement.channels[0].asset.clear();forgetReplacedPluginInputs(d,replacement);check(replacement.patterns[0].pluginInputStates.empty() && replacement.patterns[0].notes==pattern.notes,"Instrument replacement altered note data");
    clone=pattern;clone.pluginInputStates.push_back(expected);clone.pluginInputStates.back().channelId="other";const auto cloneBefore=clone;
    rejects([&]{retargetPattern(clone,"merged");});check(clone==cloneBefore,"Rejected merge partly retargeted a pattern");
    auto deletion=d;auto extra=source;extra.id="other";deletion.channels.push_back(extra);
    check(removeInstrumentChannel(deletion,source.id) && deletion.patterns[0].pluginInputStates.empty(),"Track deletion retained dangling initial state");validate(deletion);
    for(unsigned mutation=0;mutation<13;++mutation){auto bad=d;auto &states=bad.patterns[0].pluginInputStates;auto &s=states[0];auto &c=s.controls[0];
        if(mutation==0)states.push_back(s);if(mutation==1)s.channelId="missing";if(mutation==2)s.sourceKind="sf2";if(mutation==3)s.sourceAsset.clear();
        if(mutation==4)s.sourceIndex=-1;if(mutation==5)c.channel=16;if(mutation==6)c.number=128;if(mutation==7)c.value=.5;
        if(mutation==8)c.value=std::numeric_limits<double>::quiet_NaN();if(mutation==9)s.controls[1].number=UINT32_MAX;
        if(mutation==10)s.controls[1].channel=1;if(mutation==11)s.controls[2].value=1;if(mutation==12)s.controls.resize(4097);
        rejects([&]{saveProject(bad,file);});check(loadProject(file)==before,"Rejected save overwrote valid project");}
    for(unsigned mutation=0;mutation<10;++mutation){auto bad=j;auto &states=bad["patterns"][0]["pluginInputStates"];auto &c=states[0]["controls"][0];
        if(mutation==0)bad["formatVersion"]=37;if(mutation==1)bad["formatVersion"]=INT_MAX; // Future version, independent of later supported formats.
        if(mutation==2)c["kind"]="sysex";
        if(mutation==3)c["number"]=-1;if(mutation==4)c["number"]=4294967296ull;if(mutation==5)c["number"]=7.5;
        if(mutation==6)c["channel"]=false;if(mutation==7)c["value"]="12";if(mutation==8)states=Json::object();if(mutation==9)states[0]["controls"]=Json::object();
        const auto invalid=root/"invalid.cwv";zip(invalid,bad);rejects([&]{loadProject(invalid);});}
    auto old=d;old.patterns[0].pluginInputStates.clear();check(Json::parse(documentJson(old))["formatVersion"]<38,"Legacy document unnecessarily upgraded");
    check(!compilePlayback(d,48000).pluginProgramReceivers.empty(),"Stored initial state did not create timeline receivers");
    rejects([&]{compileMidiWirePlayback(d,48000);});
    const auto midi=root/("initial-"+newId()+".mid");MidiExportReport report;exportMidi(d,midi,&report);check(report.completed && report.nativePresetsOmitted && std::filesystem::file_size(midi)>20,"Initial MIDI export or native-state omission report missing");
    const auto projected=projectInitialHistoryToMidi(d);check(projected.patterns[0].pluginInputStates.empty() && projected.patterns[0].midiControls.size()==4,"Initial MIDI projection retained native parameters or dropped raw commands");
    check(projected.clips[0].sourceOffset.value()==d.clips[0].sourceOffset.value()+1 && projected.patterns[0].notes[0].start.value()==d.patterns[0].notes[0].start.value()+1,"Initial MIDI projection changed musical note placement");
    auto bytes=[](const std::filesystem::path &path){std::ifstream f(path,std::ios::binary);return std::vector<char>{std::istreambuf_iterator<char>(f),{}};};
    unsigned inactiveCases=0;
    for(bool wire:{false,true})for(unsigned mode=0;mode<4;++mode){
        auto test=demoDocument();test.channels.resize(1);test.patterns.resize(1);test.clips.resize(1);
        const auto activeId=test.channels[0].id;
        // SysEx source-wire export preserves source channels; simultaneous
        // same-key microtones require separate lanes in this supported fixture.
        for(std::size_t i=0;i<test.patterns[0].notes.size();++i)test.patterns[0].notes[i].midiChannel=unsigned(i);
        auto plugin=source;plugin.id="inactive-origin";test.channels.push_back(plugin);
        auto unused=test.patterns[0];renewPatternIds(unused);unused.pluginInputStates={expected};unused.pluginInputStates[0].channelId=plugin.id;
        for(auto &note:unused.notes)note.channelId=plugin.id;
        MidiControlEvent ignored;ignored.id=newId();ignored.channelId=plugin.id;ignored.controller=7;ignored.value=41;unused.midiControls.push_back(ignored);
        ignored.id=newId();ignored.kind=MidiControlKind::ProgramChange;ignored.controller=9;ignored.value=0;unused.midiControls.push_back(ignored);
        const auto unusedId=unused.id;test.patterns.push_back(unused);
        if(mode){auto clip=test.clips[0];clip.id=newId();clip.patternId=unusedId;clip.channelId.clear();clip.start=Beat(16);clip.muted=mode==1;test.clips.push_back(clip);}
        if(mode==2)test.channels[1].muted=true;
        if(mode==3)test.channels[0].solo=true;
        if(wire)test.patterns[0].midiSysEx.push_back({newId(),Beat(),activeId,{0xf0,0x7d,1,0xf7},0,{}});
        const auto saved=test;auto reference=test;reference.patterns[1].pluginInputStates.clear();reference.patterns[1].notes.clear();reference.patterns[1].midiControls.clear();
        const auto actual=root/("inactive-"+newId()+".mid"),ref=root/("inactive-reference-"+newId()+".mid");
        MidiExportReport actualReport,referenceReport;exportMidi(test,actual,&actualReport);exportMidi(reference,ref,&referenceReport);
        check(bytes(actual)==bytes(ref),"Inactive plugin origin changed the exported MIDI bytes");
        check(actualReport.nativePresetsOmitted==referenceReport.nativePresetsOmitted && !actualReport.nativePresetsOmitted,"Inactive plugin origin caused a preset omission warning");
        check(test==saved,"Inactive origin projection changed the source document");++inactiveCases;
    }
    // A muted override must not reject two otherwise independent active origins.
    {
        auto test=d;auto second=source;second.id="second-origin";test.channels.push_back(second);
        auto state=expected;state.channelId=second.id;test.patterns[0].pluginInputStates.push_back(state);
        auto overrideClip=test.clips[0];overrideClip.id=newId();overrideClip.channelId=source.id;overrideClip.muted=true;test.clips.push_back(overrideClip);
        const auto projected=projectInitialHistoryToMidi(test);
        check(projected.patterns[0].pluginInputStates.empty(),"Muted override prevented independent origin projection");
        test.clips.back().muted=false;
        rejects([&]{projectInitialHistoryToMidi(test);});
        // An audible override remains active even when its source is muted.
        test=d;test.channels[0].muted=true;second.muted=false;test.channels.push_back(second);test.clips[0].channelId=second.id;
        bool omitted=false;const auto routed=projectInitialHistoryToMidi(test,&omitted);
        check(omitted && routed.patterns[0].midiControls.size()==4,"Audible override dropped a muted source's initial controls");
        test.channels[1].muted=true;const auto silent=projectInitialHistoryToMidi(test,&omitted);
        check(!omitted && silent.patterns[0].midiControls.empty(),"Muted override projected inactive controls");
    }
    std::cout<<"PASS "<<inactiveCases<<" inactive-origin ordinary/SysEx MIDI byte comparisons, omission reports, source preservation and active override guards\n";
    Json cases=Json::array();
    for(unsigned mode=0;mode<4;++mode){
        auto test=d;if(mode==1){test.clips[0].repeat=true;test.clips[0].loopLength=Beat(4);test.clips[0].length=Beat(8);}
        if(mode==2)test.clips[0].sourceOffset=Beat(1,2);
        if(mode==3){auto &p=test.patterns[0];p.midiCaptureId="ordered-projection";auto &n=p.notes[0];n.midiOrder=1;n.midiOrderAt=n.start;n.midiCaptureId=p.midiCaptureId;
            MidiControlEvent e;e.id=newId();e.at=n.start;e.orderAt=e.at;e.order=2;e.channelId=n.channelId;e.midiChannel=n.midiChannel;e.kind=MidiControlKind::ProgramChange;e.controller=9;p.midiControls.push_back(e);}
        auto reference=test;reference.patterns[0].pluginInputStates.clear();
        const auto actual=root/("projected-"+std::to_string(mode)+"-"+newId()+".mid"),ref=root/("reference-"+std::to_string(mode)+"-"+newId()+".mid");
        exportMidi(test,actual,&report);exportMidi(reference,ref);
        cases.push_back({{"actual",pathToUtf8(actual)},{"reference",pathToUtf8(ref)}});
        if(mode==3)cases.back()["firstProgram"]=7;
    }
    std::ofstream(root/"projection-cases.json")<<cases.dump(2);
    const auto portable=collectProject(d,root/("collected-"+newId()),root);const auto collected=loadProject(portable);
    const auto continued=loadPluginInputState(collected.channels[0],collected.patterns[0].pluginInputStates[0]);
    check(continued.origin==input.origin && std::filesystem::path(collected.channels[0].asset).is_absolute(),"Resource collection broke source identity");
    check(d==before,"Archive and collection changed the source document");
    std::cout<<"PASS format 38 input history: ordered parameters/CC/Program, precision, atomic rejection, identity, copy/delete/retarget, collection, legacy compatibility, timeline binding and explicit MIDI export guard\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
