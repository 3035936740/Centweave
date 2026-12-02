// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "engine/PluginProgramPreparation.h"
#include "engine/PluginControlHistory.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PreparedProgramInstrument.h"
#include <iostream>
#include <array>
using namespace cw;
namespace {
void check(bool v,const char *why){if(!v)throw std::runtime_error(why);}
template<class F>void rejects(F f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid or unsupported SysEx preset request accepted");}
template<class F>void rejectsWith(const char *expected,F f){bool failed=false;try{f();}catch(const std::exception &e){failed=std::string(e.what()).find(expected)!=std::string::npos;}check(failed,"History failed for the wrong reason or was accepted");}
double advanceHash(unsigned &state,std::span<const std::uint8_t> bytes,unsigned cc=0,unsigned program=0){unsigned sum=0;for(unsigned i=1;i+1<bytes.size();++i)sum=(33*sum+bytes[i])%16384;sum=(sum+cc*13+program*37)%16384;state=(state*17+sum)%16384;return state/16384.*.05;}
void audio(IInstrument &source,double expected){
    std::array<float,512> output{};const auto latency=source.latencyFrames();
    for(unsigned block=0;block*256<latency+512;++block){source.render(output.data(),256);check(!source.takeProcessingError(),"Restored SysEx preset processing failed");
        for(unsigned f=0;f<256;++f){const auto value=block*256+f<latency?0:expected;check(std::abs(output[2*f]-value)<3e-7 && output[2*f]==output[2*f+1],"SysEx/CC/Program history or restored accumulator changed actual audio");}}
}
Document historyDocument(const std::string &path,const std::string &kind){
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);
    auto &c=d.channels[0];c.kind=kind;c.asset=path;c.pluginState.clear();c.preset=0;
    const auto sourceId=c.id;auto other=c;other.id="other-instrument";d.channels.push_back(other);
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiSysEx.clear();p.midiCaptureId="capture";
    p.midiSysEx={{"prefix",Beat(),sourceId,{0xf0,0x7d,1,4,0xf7},1,Beat()},
        {"foreign",Beat(1,8),other.id,{0xf0,0x7d,63,0xf7},7,Beat(1,8)},
        {"sysex-end",Beat(1,4),sourceId,{0xf0,0x7d,7,9,0xf7},4,Beat(1,4)},
        {"future",Beat(1,2),sourceId,{0xf0,0x7d,99,0xf7},6,Beat(1,2)}};
    MidiControlEvent cc;cc.id="volume";cc.at=Beat(1,4);cc.channelId=sourceId;cc.midiChannel=2;cc.controller=7;cc.value=91;cc.order=2;cc.orderAt=cc.at;p.midiControls.push_back(cc);
    cc.id="program";cc.kind=MidiControlKind::ProgramChange;cc.controller=5;cc.value=0;cc.order=3;p.midiControls.push_back(cc);
    cc.id="other-channel";cc.kind=MidiControlKind::Controller;cc.midiChannel=11;cc.controller=7;cc.value=81;cc.order=5;p.midiControls.push_back(cc);
    auto &clip=d.clips[0];clip.channelId.clear();clip.sourceOffset=Beat(1,4);clip.length=Beat(9,4);clip.loopLength=Beat(1);clip.repeat=true;
    return d;
}
void compiledHistories(){
    auto d=historyDocument("sounds/../state.clap","clap");const auto id=d.channels[0].id,clip=d.clips[0].id;
    const PluginControlBoundary end{Beat(1,4),true,"other-channel"};
    auto compile=[&](const Document &v,const PluginControlBoundary &b,unsigned cycle=0){return compilePluginControlHistory(v,clip,cycle,id,b,"assets",48000);};
    auto all=compile(d,end);check(all.eventIds==std::vector<std::string>{"prefix","volume","program","sysex-end","other-channel"},"Document controls lost global instrument scope, source prefix, or shared order");
    check(all.preset.key==0 && all.preset.plugin==std::filesystem::path("assets/state.clap"),"Source content compiler fabricated binding or lost asset root");
    check(std::get<MidiCCMessage>(all.preset.controls.back()).channel==11,"SysEx history was wrongly reduced to one MIDI channel");
    check(compile(d,{Beat(1,4),false,{}}).eventIds==std::vector<std::string>{"prefix"},"Exclusive beat boundary included same-beat controls");
    check(compile(d,{Beat(1,4),true,"program"}).eventIds==std::vector<std::string>{"prefix","volume","program"},"Program boundary included a future same-beat SysEx");
    check(compile(d,{Beat(1,4),false,"program"}).eventIds==std::vector<std::string>{"prefix","volume"},"Exclusive event boundary consumed target Program");
    check(compile(d,{Beat(1,4),true,"sysex-end"}).eventIds.size()==4,"SysEx boundary included future other-channel control");
    auto last=compile(d,end,2);check(last.preset.samePresetInput(all.preset),"Repeated Clip source content confused with receiver lifetime");
    rejectsWith("boundary event missing",[&]{compile(d,{Beat(1,2),true,"future"},2);});
    rejectsWith("repetition outside Clip",[&]{compile(d,end,3);});
    rejectsWith("boundary outside source window",[&]{compile(d,{Beat(2),true,{}});});
    rejectsWith("boundary event missing",[&]{compile(d,{Beat(1,8),true,"sysex-end"});});
    auto edited=d;edited.patterns[0].midiControls[0].order=0;edited.patterns[0].midiControls[0].orderAt=Beat();
    rejectsWith("Ambiguous mixed plugin control order",[&]{compile(edited,end);});
    edited=d;edited.patterns[0].midiSysEx[2].orderAt=Beat(1,8);rejectsWith("Ambiguous mixed plugin control order",[&]{compile(edited,end);});
    edited=d;edited.patterns[0].midiControls.clear();check(compile(edited,{Beat(1,4),true,{}}).eventIds==std::vector<std::string>{"prefix","sysex-end"},"Single-kind source history was needlessly rejected");
    edited=d;edited.patterns[0].midiControls[2].consumed=true;rejectsWith("boundary event missing",[&]{compile(edited,end);});
    check(compile(edited,{Beat(1,4),true,{}}).eventIds.size()==4,"Consumed controller leaked into history");
    auto override=d;override.clips[0].channelId="other-instrument";rejectsWith("override mismatch",[&]{compile(override,end);});
    auto merged=compilePluginControlHistory(override,clip,0,"other-instrument",end,{},48000);
    check(merged.eventIds.size()==6 && merged.eventIds[1]=="foreign","Clip override lost originally separate lane history");
    edited=d;edited.patterns[0].midiSysEx[0].bytes[2]=33;auto changed=compile(edited,end);check(!all.preset.samePresetInput(changed.preset),"Changed document SysEx reused stale prepared input");
    d=Document{};check(std::get<PluginPresetSysEx>(all.preset.controls.front()).bytes[2]==1,"Prepared document history borrows mutable source bytes");
    auto huge=historyDocument("state.clap","clap");auto &p=huge.patterns[0];p.midiSysEx.clear();p.midiControls.clear();
    for(unsigned i=0;i<4097;++i){MidiControlEvent e;e.id="cc-"+std::to_string(i);e.at=Beat(i,10000);e.channelId=id;e.controller=7;e.value=unsigned(i%128);p.midiControls.push_back(e);}
    rejectsWith("command capacity",[&]{compile(huge,{Beat(1),true,{}});});
    std::atomic<std::uint64_t> revision=1;rejectsWith("Playback compilation cancelled",[&]{compilePluginControlHistory(huge,clip,0,id,end,{},48000,{},512,{&revision,2});});
}
void scopedSdkAudio(const std::filesystem::path &app,const std::filesystem::path &path,unsigned programs){
    const std::vector<std::uint8_t> first{0xf0,0x7d,11,3,0xf7},second{0xf0,0x7d,8,7,0xf7};
    const std::vector<PluginPresetControl> futureHistory{PluginPresetSysEx{first},MidiProgramMessage{2,7}};
    unsigned initialState=0;const auto initial=advanceHash(initialState,first);
    unsigned oldState=initialState,newState=initialState;const auto afterOld=advanceHash(oldState,second),afterNew=advanceHash(newState,second,0,7);
    const double futureProgram=7./(programs-1)*3*.001;
    for(bool remote:{false,true}){
        auto future=preparePluginProgramHistory(path,48000,0,{},futureHistory,remote?app:std::filesystem::path{});
        std::vector<PreparedProgramInstrument::Receiver> receivers;
        for(unsigned i=0;i<4;++i){
            const auto state=i==3?future.state:std::string{};
            auto instrument=remote?makeRemotePlugin(app,path,48000,0,state):makePlugin(path,48000,0,state);
            receivers.push_back({i+1,{i==2?200u:100u,i==1?11u:2u},i==3?std::optional<unsigned>(7):std::nullopt,UINT64_MAX,std::move(instrument)});
        }
        PreparedProgramInstrument source(std::move(receivers));source.setOfflineRender(true);
        check(source.restoreMidiProgramReceiverState({100,2},{},1) && source.restoreMidiProgramReceiverState({100,11},{},2) && source.restoreMidiProgramReceiverState({200,2},{},3),"SDK scoped context activation failed");
        std::uint64_t frame=0;std::array<float,512> output{};
        auto steady=[&](double expected){
            for(unsigned i=0;i<6;++i){source.setEventProjectFrame(frame);source.render(output.data(),256);frame+=256;check(!source.takeProcessingError(),"Scoped SDK processing failed");}
            for(float v:output)check(std::abs(v-expected)<1e-6,"Context-wide SysEx reached future/other Clip or lost active receiver history");
        };
        const MidiSysExView a{first},b{second};
        check(source.sendContextSysExBatch(100,{&a,1}),"SDK context-wide first command rejected");steady(initial*2);
        // The future receiver already owns the correct prepared prefix. It must
        // not receive that same live command again while still inactive.
        check(source.selectMidiProgramReceiver({100,2},4,7),"SDK prepared future selection failed");steady(initial*3+futureProgram);
        check(source.sendContextSysExBatch(100,{&b,1}),"SDK current/old context command rejected");steady(afterOld*2+afterNew+futureProgram);
    }
}
}
int main(int argc,char **argv){try{
    check(argc==5,"Expected application, state CLAP/VST3 and unsupported CLAP");
    compiledHistories();
    const std::vector<std::uint8_t> first{0xf0,0x7d,1,4,0xf7},second{0xf0,0x7d,7,9,0xf7},next{0xf0,0x7d,3,17,0xf7};
    std::vector<PluginPresetControl> history{PluginPresetSysEx{first},MidiCCMessage{2,7,91},MidiProgramMessage{2,5},PluginPresetSysEx{second}};
    PluginProgramPreparation job;job.controls=history;auto equal=job;check(job.samePresetInput(equal),"Owned SysEx history copy compares unequal");
    std::get<PluginPresetSysEx>(equal.controls[0]).bytes[2]=2;check(!job.samePresetInput(equal),"Changed SysEx payload reused a stale prepared preset");
    equal=job;std::swap(equal.controls[0],equal.controls[3]);check(!job.samePresetInput(equal),"Changed SysEx order reused a stale prepared preset");
    unsigned comparisons=0;
    for(unsigned kind=0;kind<2;++kind){const std::filesystem::path path=argv[kind+2];
        auto seed=makePlugin(path,48000,0,{});const auto origin=capturePluginState(*seed);
        for(bool isolated:{false,true}){
            auto document=historyDocument(path.string(),kind?"vst3":"clap");document.channels[0].pluginState=origin;
            auto snapshot=compilePluginControlHistory(document,document.clips[0].id,0,document.channels[0].id,{Beat(1,4),true,"other-channel"},{},48000,isolated?std::filesystem::path(argv[1]):std::filesystem::path{});
            document=Document{};const auto prepared=snapshot.preset.prepare();
            unsigned oracle=0;advanceHash(oracle,first);const double signal=advanceHash(oracle,second,91,5);
            const double controls=91./127*.1+81./127*.2+5./(kind?7:127)*3*.001;
            for(bool remote:{false,true}){
                auto reopened=remote?makeRemotePlugin(argv[1],path,48000,0,prepared.state):makePlugin(path,48000,0,prepared.state);
                reopened->setOfflineRender(true);audio(*reopened,controls+signal);
                const MidiSysExView continuation{next};check(reopened->sendMidiSysExBatch({&continuation,1}),"Restored SysEx receiver rejected continuation");
                unsigned continued=oracle;const auto expected=controls+advanceHash(continued,next,91,5);
                // Drain the existing bridge/latency before checking the new steady state.
                std::array<float,512> discarded{};for(unsigned i=0;i<5;++i)reopened->render(discarded.data(),256);
                std::array<float,512> output{};reopened->render(output.data(),256);check(!reopened->takeProcessingError(),"Continuation processing failed");
                for(float v:output)check(std::abs(v-expected)<3e-7,"State saved only output value, lost ordered command accumulator");
                ++comparisons;
            }
            check(capturePluginState(*seed)==origin,"Private history preparation modified editable origin");
        }
        scopedSdkAudio(argv[1],path,kind?8:128);
    }
    const PluginPresetControl bad=PluginPresetSysEx{{0xf0,0x7d,0x90,0xf7}};
    rejectsWith("Invalid plugin program history message",[&]{preparePluginProgramHistory("missing.clap",48000,0,{}, {&bad,1});});
    std::vector<PluginPresetControl> overBudget;std::vector<std::uint8_t> large(16384,1);large.front()=0xf0;large.back()=0xf7;
    for(unsigned i=0;i<1025;++i)overBudget.emplace_back(PluginPresetSysEx{large});
    rejectsWith("Plugin preset SysEx history exceeds byte capacity",[&]{preparePluginProgramHistory("missing.clap",48000,0,{},overBudget);});
    for(bool remote:{false,true})rejectsWith("Plugin rejected preset SysEx history",[&]{preparePluginProgramHistory(argv[4],48000,0,{},std::span(history).first(1),remote?std::filesystem::path(argv[1]):std::filesystem::path{});});
    std::stop_source cancelled;cancelled.request_stop();rejectsWith("Plugin preset preparation cancelled",[&]{preparePluginProgramHistory(argv[2],48000,0,{},history,{},512,cancelled.get_token());});
    std::cout<<"PASS "<<comparisons<<" document-compiled state reopen/continuation comparisons and 4 prepared SDK context groups (12 steady audio phases); native/isolated CLAP/VST3, global MIDI scope, current/old/future/other Clip isolation, trim/repeat boundaries, owned payload identity, ambiguous/invalid/unsupported/capacity/cancellation rejection\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
