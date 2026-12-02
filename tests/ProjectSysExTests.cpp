// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiControlTake.h"
#include "core/MidiTakeRecorder.h"
#include "core/ChannelEdit.h"
#include "core/PatternClone.h"
#include "core/MidiSysExProject.h"
#include "platform/MidiInputPort.h"
#include "project/ProjectIO.h"
#include "project/MidiSysExCodec.h"
#include "project/Export.h"
#include "engine/AudioEngine.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <iostream>
#include <atomic>
#include <thread>
#include <chrono>
using namespace cw;using Json=nlohmann::json;
namespace {
void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
template<class F>void rejects(F f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid SysEx project accepted");}
void zip(const std::filesystem::path &path,const Json &j){const auto text=j.dump();mz_zip_archive z{};check(mz_zip_writer_init_file(&z,path.string().c_str(),0),"ZIP create failed");const auto ok=mz_zip_writer_add_mem(&z,"document.json",text.data(),text.size(),0) && mz_zip_writer_finalize_archive(&z);mz_zip_writer_end(&z);check(ok,"ZIP write failed");}
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected output folder");const std::filesystem::path root=argv[1];std::filesystem::create_directories(root);
    const std::vector<std::uint8_t> bytes{0xf0,0x00,0x21,0x45,1,127,0xf7};
    std::size_t budget=bytes.size();check(decodeSysEx(encodeSysEx(bytes),budget)==bytes && budget==0,"SysEx codec changed bytes/budget");
    for(const auto &text:{"f07df","f00001f7","f07d80f7","f07dxxf7"}){budget=maxProjectSysExBytes;rejects([&]{decodeSysEx(text,budget);});check(budget==maxProjectSysExBytes,"Bad hex consumed byte budget");}
    budget=bytes.size()-1;rejects([&]{decodeSysEx(encodeSysEx(bytes),budget);});
    auto port=MidiInputPort::createLoopback();
    check(port->inject({0x005007b0,0,1000}),"Short input failed");
    check(port->injectSysEx(bytes,0,1000),"SysEx input failed");
    check(port->inject({0x00644590,0,1000}),"Note input failed");
    check(port->injectSysEx(bytes,0,1000),"Second SysEx input failed");
    auto cc=port->popStamped();auto note=port->popStamped();auto x=port->popSysEx();auto y=port->popSysEx();
    check(cc && note && x && y && cc->inputOrder==1 && x->inputOrder==2 && note->inputOrder==3 && y->inputOrder==4,"Shared input sequence was lost between queues");
    port->injectSysEx(std::span(bytes).first(4),0,1000);
    port->injectSysEx(std::span(bytes).subspan(4),0,2000,false,9000);auto timed=port->popSysEx();
    check(timed && timed->timestampNs==1000 && timed->completedAtNs==9000,"SysEx first-fragment and completion clocks were conflated");
    {
        auto concurrent=MidiInputPort::createLoopback();
        concurrent->injectSysEx(std::span(bytes).first(4),0,1000);
        struct Gate {std::atomic<bool> entered{false},release{false};std::atomic<unsigned> emergency{0};} gate;
        concurrent->setAudioSink([](void *p,const MidiStampedMessage &m)noexcept{
            auto &g=*static_cast<Gate*>(p);if(!m.timestampNs){++g.emergency;return true;}
            g.entered.store(true);while(!g.release.load())std::this_thread::yield();return true;
        },&gate);
        std::atomic<bool> accepted{false};
        std::jthread sender([&]{accepted=concurrent->inject({0x00644590,0,1000});});
        struct Release {Gate &g;~Release(){g.release=true;}} release{gate};
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!gate.entered && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
        check(gate.entered,"Concurrent input did not reach sink");
        check(!concurrent->injectSysEx(std::span(bytes).subspan(4),0,1000) && !gate.release && gate.emergency==1,"Contended SysEx waited or missed emergency cancellation");
        gate.release=true;sender.join();check(accepted && concurrent->takeFailure(),"Contended input did not preserve accepted short message/report failure");
        concurrent->injectSysEx(std::span(bytes).subspan(4),0,1000);check(!concurrent->popSysEx(),"Dropped fragment was silently joined into complete SysEx");
        check(concurrent->takeSysExErrors()!=0,"Contended SysEx error was not reported");
        concurrent->injectSysEx(bytes,0,1000);auto before=concurrent->popStamped();auto after=concurrent->popSysEx();
        check(before && after && before->inputOrder<after->inputOrder,"Input sequence did not recover after contention");
        concurrent->setAudioSink(nullptr,nullptr);
    }
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.patterns[0].notes.clear();d.patterns[0].midiControls.clear();
    const auto track=d.channels[0].id;MidiControlTake controls(track,0);MidiTakeRecorder notes(track,0);
    controls.capture({176,7,80},.25);controls.captureSysEx(bytes,.25);
    notes.capture({7,69,1,true},.25,431,controls.nextNoteOrder(),controls.captureId());
    controls.captureSysEx(bytes,.25);notes.capture({7,69,0,false},.5);
    d.patterns[0].midiControls=controls.events();d.patterns[0].midiSysEx=controls.sysExEvents();d.patterns[0].midiCaptureId=controls.captureId();d.patterns[0].notes=notes.finish(1);
    check(d.patterns[0].midiControls[0].order==1 && d.patterns[0].midiSysEx[0].order==2 && d.patterns[0].notes[0].midiOrder==3 && d.patterns[0].midiSysEx[1].order==4,"Capture order not shared across CC/SysEx/notes");
    validate(d);check(controls.hasRaw(),"SysEx was not treated as raw history");
    check(remainingProjectSysExBytes(d)==maxProjectSysExBytes-bytes.size()*2,"Existing project bytes did not reduce take budget");
    MidiControlTake limited(track,0,bytes.size());limited.captureSysEx(bytes,0);rejects([&]{limited.captureSysEx(bytes,0);});check(limited.sysExEvents().size()==1,"Failed capture changed accepted SysEx take");
    auto j=Json::parse(documentJson(d));check(j["formatVersion"]==37,"SysEx project did not select format 37");
    saveProject(d,root/"saved.cwv");check(loadProject(root/"saved.cwv")==d,"SysEx save/reopen changed data");
    auto cloned=d.patterns[0];renewPatternIds(cloned);auto copied=d;copied.patterns.push_back(cloned);validate(copied);
    check(cloned.midiSysEx[0].id!=d.patterns[0].midiSysEx[0].id && cloned.midiSysEx[0].bytes==bytes && cloned.midiSysEx[0].order==2,"Pattern cloning lost SysEx or reused event identity");
    auto routed=d;auto target=d.channels[0];target.id="moved-target";routed.channels.push_back(target);
    retargetPattern(cloned,target.id);routed.patterns.push_back(cloned);auto moved=d.clips[0];moved.id=newId();moved.patternId=cloned.id;moved.channelId=target.id;routed.clips.push_back(moved);
    check(removeInstrumentChannel(routed,track),"Old source track removal failed");validate(routed);
    check(routed.patterns.back().midiSysEx.size()==2 && routed.patterns.back().midiSysEx[0].channelId==target.id && routed.patterns.back().notes.size()==1 && routed.patterns.back().midiControls.size()==1,"Moving part then deleting old track lost SysEx/CC/notes");
    auto broken=d;broken.patterns[0].midiSysEx[0].order=3;rejects([&]{validate(broken);});
    broken=d;broken.patterns[0].midiSysEx[0].bytes.back()=0;rejects([&]{validate(broken);});
    broken=d;broken.patterns[0].midiSysEx[0].channelId="missing";rejects([&]{validate(broken);});
    broken=d;broken.patterns[0].midiSysEx[1].at=Beat{};rejects([&]{validate(broken);});
    auto forged=j;forged["formatVersion"]=36;zip(root/"forged.cwv",forged);rejects([&]{loadProject(root/"forged.cwv");});
    forged=j;forged["patterns"][0]["midiSysEx"][0]["bytes"]="f07d80f7";zip(root/"bad.cwv",forged);rejects([&]{loadProject(root/"bad.cwv");});
    forged=j;forged["patterns"][0]["midiSysEx"][0]["order"]=-1;zip(root/"bad-order.cwv",forged);rejects([&]{loadProject(root/"bad-order.cwv");});
    auto dataOnly=d;dataOnly.patterns[0].notes.clear();dataOnly.patterns[0].midiControls.clear();check(hasScheduledSysEx(dataOnly),"SysEx-only part was lost");
    rejects([&]{compilePlayback(dataOnly,48000);});
    const auto output=root/"sysex.mid";std::filesystem::remove(output);MidiExportReport midiReport;exportMidi(dataOnly,output,&midiReport);check(midiReport.completed && midiReport.sourceChannelsPreserved && std::filesystem::exists(output),"SysEx-only MIDI export failed");
    dataOnly.clips[0].muted=true;check(!hasScheduledSysEx(dataOnly),"Muted SysEx part blocked unrelated playback");compilePlayback(dataOnly,48000);
    dataOnly.clips[0].muted=false;dataOnly.clips[0].length=Beat(1,8);check(!hasScheduledSysEx(dataOnly),"Out-of-window SysEx blocked playback");
    auto second=d.channels[0];second.id="other";d.channels.push_back(second);check(removeInstrumentChannel(d,track),"Track deletion rejected");check(d.patterns[0].midiSysEx.empty(),"Deleted track left orphan SysEx");validate(d);
    auto legacy=demoDocument();check(Json::parse(documentJson(legacy))["formatVersion"]!=37,"Ordinary projects unnecessarily upgraded");
    std::cout<<"PASS SysEx format 37, bounded hex, shared driver/capture order, save/reopen, validation, channel deletion, source-channel MIDI export and unsupported instrument playback protection\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
