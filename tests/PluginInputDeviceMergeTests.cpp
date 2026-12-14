// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginInputState.h"
#include "plugins/PluginInputHistory.h"
#include "plugins/PluginInputSessionCache.h"
#include "plugins/PluginHost.h"
#include "engine/AudioEngine.h"
#include "core/MidiControlInput.h"
#include "core/MidiInputDispatch.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
#include <cstring>
#include <fstream>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
static bool sameControls(const std::vector<PluginPresetControl> &a,const std::vector<PluginPresetControl> &b){
    return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),[](const auto &x,const auto &y){
        return std::visit([](const auto &v,const auto &w){using V=std::decay_t<decltype(v)>;using W=std::decay_t<decltype(w)>;
            if constexpr(!std::is_same_v<V,W>)return false;else if constexpr(std::is_same_v<V,MidiCCMessage> || std::is_same_v<V,MidiProgramMessage>)return v.packed()==w.packed();else return v==w;},x,y);
    });
}
static void units(){
    PluginInputContinuation saved{"root",{MidiCCMessage{2,96,0},PluginPresetParameter{0,.4},MidiProgramMessage{11,2}},false,{10,0,12},9};
    std::vector<PluginInputDeviceControl> complete{{10,MidiCCMessage{2,96,0}},{10,MidiCCMessage{3,96,0}},{12,MidiProgramMessage{11,2}},{11,MidiCCMessage{2,97,0}}};
    const auto merged=mergePluginInputDeviceHistory(saved,9,complete);check(merged.inputOrders==std::vector<std::uint64_t>{10,0,12,10,11} && merged.controls.size()==5,"Merge reordered host edits, sorted IDs as timestamps or missed fanout targets");
    check(mergePluginInputDeviceHistory(merged,9,complete).controls.size()==5 && saved.controls.size()==3,"Merging twice reapplied a device event or changed the original snapshot");
    auto refused=saved;refused.rejectedDeviceControls.push_back({13,MidiProgramMessage{2,127}});auto observed=complete;observed.push_back(refused.rejectedDeviceControls.front());
    const auto refusedMerged=mergePluginInputDeviceHistory(refused,9,observed);
    check(refusedMerged.controls.size()==5 && refusedMerged.rejectedDeviceControls.size()==1,"Rejected device request was replayed as a new command");
    auto rejects=[&](const PluginInputContinuation &snapshot,std::uint64_t generation,const std::vector<PluginInputDeviceControl> &events){try{(void)mergePluginInputDeviceHistory(snapshot,generation,events);return false;}catch(const std::invalid_argument &){return true;}};
    check(rejects(saved,10,complete) && rejects(saved,0,complete),"Wrong or unknown device session accepted");
    check(rejects(refused,9,complete),"Rejected receipt disappeared from complete device history");
    auto inherited=rebindPluginInputDeviceSession(refused,10);
    check(inherited.inheritedControls==saved.controls.size() && sameControls(inherited.controls,saved.controls) && inherited.inputOrders==std::vector<std::uint64_t>(3,0) && inherited.rejectedDeviceControls.empty() && refused.deviceSession==9,"Device replacement lost accepted history, retained old receipts or mutated its input");
    const std::vector<PluginInputDeviceControl> newDevice{{10,MidiCCMessage{2,7,51}}}; // Reuse old ID with a different payload.
    const auto afterReconnect=mergePluginInputDeviceHistory(inherited,10,newDevice);
    check(afterReconnect.controls.size()==4 && afterReconnect.inheritedControls==3 && afterReconnect.inputOrders.back()==10 && mergePluginInputDeviceHistory(afterReconnect,10,newDevice).controls.size()==4,"A new device ID was mistaken for a prior receipt or replayed twice");
    const auto twice=rebindPluginInputDeviceSession(afterReconnect,11);
    check(twice.inheritedControls==4 && sameControls(mergePluginInputDeviceHistory(twice,11,{}).controls,afterReconnect.controls),"Repeated device changes lost inherited controls");
    auto badPrefix=inherited;badPrefix.inheritedControls=4;check(rejects(badPrefix,10,{}),"Excessive inherited prefix accepted");
    badPrefix=inherited;badPrefix.inputOrders[0]=1;check(rejects(badPrefix,10,{}),"Inherited prefix carried a receipt from the previous device");
    badPrefix=inherited;badPrefix.inheritedControls=0;check(rejects(badPrefix,10,{}),"Untracked raw history was accepted without an explicit inherited prefix");
    bool sameSession=false;try{(void)rebindPluginInputDeviceSession(saved,9);}catch(const std::invalid_argument &){sameSession=true;}check(sameSession,"Device replacement reused the previous generation");
    auto conflicting=refused;conflicting.rejectedDeviceControls.push_back({10,MidiCCMessage{2,96,0}});check(rejects(conflicting,9,observed),"An event was recorded as both accepted and rejected");
    conflicting=refused;conflicting.rejectedDeviceControls[0].control=MidiProgramMessage{2,126};check(rejects(conflicting,9,observed),"Rejected device payload conflict was accepted");
    conflicting=refused;conflicting.rejectedDeviceControls[0].inputOrder=0;check(rejects(conflicting,9,observed),"Unidentified rejection receipt was accepted");
    Channel receiptSource;receiptSource.id="receipt-source";receiptSource.kind="clap";receiptSource.asset="receipt.clap";
    const auto composition=loadPluginInputState(receiptSource,savePluginInputState(receiptSource,refusedMerged));
    check(composition.controls.size()==5 && composition.rejectedDeviceControls.empty() && composition.inputOrders.empty() && !composition.deviceSession,"Device rejection receipts leaked into composition data");
    auto bad=complete;bad.back().inputOrder=0;check(rejects(saved,9,bad),"Unidentified device event accepted");bad=complete;bad.push_back(bad.front());check(rejects(saved,9,bad),"Duplicate target accepted");bad=complete;bad[1].control=MidiCCMessage{3,96,1};check(rejects(saved,9,bad),"One input identity accepted conflicting fanout payloads");bad=complete;bad.erase(bad.begin()+2);check(rejects(saved,9,bad),"Truncated complete history accepted");
    auto folded=saved;folded.collapsedDevicePrefix=true;check(rejects(folded,9,complete),"Collapsed legacy root was silently replayed");
    auto unknown=saved;unknown.inputOrders.clear();check(rejects(unknown,9,complete),"Legacy untracked raw history was silently replayed");unknown=saved;unknown.inputOrders.pop_back();check(rejects(unknown,9,complete),"Partial provenance accepted");unknown=saved;unknown.inputOrders[1]=1;check(rejects(unknown,9,complete),"Host parameter accepted device provenance");
    PluginInputContinuation empty;empty.deviceSession=9;std::vector<PluginInputDeviceControl> boundary;for(unsigned i=1;i<=4096;++i)boundary.push_back({i,MidiCCMessage{2,96,0}});check(mergePluginInputDeviceHistory(empty,9,boundary).controls.size()==4096,"Exact merged history capacity rejected");boundary.push_back({4097,MidiCCMessage{2,96,0}});check(rejects(empty,9,boundary),"Excessive merged device history accepted");
    PluginInputContinuation full;full.deviceSession=9;full.controls.assign(4096,PluginPresetParameter{0,.5});check(rejects(full,9,{{1,MidiCCMessage{2,96,0}}}),"Host edits did not count toward merged history capacity");
    full.controls.pop_back();full.rejectedDeviceControls.push_back({1,MidiProgramMessage{2,127}});
    const std::vector<PluginInputDeviceControl> fullObserved{{1,MidiProgramMessage{2,127}}};
    check(mergePluginInputDeviceHistory(full,9,fullObserved).controls.size()==4095,"Exact capacity with a rejected receipt was refused");
    check(rejects(full,9,{{1,MidiProgramMessage{2,127}},{2,MidiCCMessage{2,96,0}}}),"Rejected receipts did not count toward the bounded history capacity");
    MidiControlInput input;input.consume({176,101,0},1);input.consume({176,100,6},2);input.consume({176,6,2},3);input.consume({176,7,80},4);auto expanded=pluginInputDeviceHistory(input);unsigned mask=0;for(const auto &event:expanded)if(event.inputOrder==4)mask|=1u<<std::get<MidiCCMessage>(event.control).channel;check(mask==7,"MPE expansion lost original driver identity or target channels");
    input.consume({192,2,0},5);const auto oldGeneration=input.generation();input.resetControllers();check(input.generation()!=oldGeneration,"Panic retained a stale device history generation");expanded=pluginInputDeviceHistory(input);unsigned sounds=0;for(const auto &event:expanded)if(std::holds_alternative<MidiProgramMessage>(event.control)){check(event.inputOrder==5,"Panic rewrote retained Program identity");++sounds;}check(sounds==3,"Panic lost frozen Program targets");
    const auto panicGeneration=input.generation();input.reset();check(input.generation()!=panicGeneration && input.history().empty(),"Reconnect/reset retained old device history identity");input.consume({192,2,0});const auto synthetic=input.history()[0].inputOrder;input.resetControllers();input.consume({178,7,10});check(synthetic && input.history().back().inputOrder && synthetic!=input.history().back().inputOrder,"Legacy GUI fallback reused a synthetic identity");
}
static void cacheUnits(){
    MidiControlInput beforePanic;beforePanic.consume({194,2,0},1,"1:A");const auto afterPanic=beforePanic.panicHistory("1:*");
    check(beforePanic.history().size()==1 && afterPanic.history().size()==113 && afterPanic.generation()==beforePanic.generation(),"Panic erased or relabeled the original device receipt ledger");
    check(pluginInputDeviceHistory(afterPanic,"1:A").size()==113 && pluginInputDeviceHistory(afterPanic,"1:B").size()==112 && pluginInputDeviceHistory(afterPanic,"2:A").empty(),"Panic did not cover this project's tracks or leaked into another project");
    auto native=afterPanic.nativeProjection();check(native.history().size()==1 && native.history()[0].message.status==194 && afterPanic.history().size()==113,"Native Panic projection duplicated resets, lost the Program or changed the receipt ledger");
    MidiControlInput pedals;for(const auto &m:std::vector<MidiMessage>{{176,101,0},{176,100,6},{176,6,3},{177,64,127}})pedals.consume(m);
    auto clearedPedals=pedals.panicHistory("1:*");clearedPedals.consume({177,66,127},0,"1:A");const auto pedalProjection=clearedPedals.nativeProjection();
    check(pedalProjection.lowerZoneMembers()==3 && pedalProjection.history().size()==6 && pedalProjection.history().back().message.key==66 && std::none_of(pedalProjection.history().begin(),pedalProjection.history().end(),[](const auto &e){return e.message.key==64;}),"Panic projection restored an old held pedal, lost MPE setup or dropped later controls");
    for(std::size_t i=1;i<afterPanic.history().size();++i)check(afterPanic.history()[i].targets==(1u<<(afterPanic.history()[i].message.status&15)),"Panic reset expanded a manager command a second time");
    MidiControlInput projects;projects.consume({178,7,0},1,"1:piano");projects.consume({178,7,80},2,"2:piano");projects.consume({194,1,0},3,"1:piano");projects.consume({194,2,0},4,"2:piano");
    const auto oldProject=pluginInputDeviceHistory(projects,"1:piano"),newProject=pluginInputDeviceHistory(projects,"2:piano");
    check(oldProject.size()==2 && newProject.size()==2 && std::get<MidiCCMessage>(oldProject[0].control).value==0 && std::get<MidiCCMessage>(newProject[0].control).value==80,"Identical track IDs in different projects shared input controls");
    projects.resetControllers();check(std::get<MidiProgramMessage>(pluginInputDeviceHistory(projects,"1:piano")[0].control).program==1 && std::get<MidiProgramMessage>(pluginInputDeviceHistory(projects,"2:piano")[0].control).program==2,"Panic discarded the project ownership of retained programs");
    MidiControlInput owners;owners.consume({178,7,40},1);owners.consume({194,1,0},2,"A");owners.consume({194,2,0},3,"B");
    owners.consume({176,101,0},4,"A");owners.consume({176,100,6},5,"A");owners.consume({176,6,2},6,"A");owners.consume({176,7,80},7,"B");
    const auto aHistory=pluginInputDeviceHistory(owners,"A"),bHistory=pluginInputDeviceHistory(owners,"B");
    unsigned bTargets=0;for(const auto &e:bHistory){check(e.inputOrder!=2 && e.inputOrder!=4 && e.inputOrder!=5,"Another track's controls entered the target history");if(e.inputOrder==7)bTargets|=1u<<std::get<MidiCCMessage>(e.control).channel;}
    check(bTargets==7 && aHistory.size()==4,"Filtering tracks lost the global MPE zone state or isolated setup history");
    owners.resetControllers();check(pluginInputDeviceHistory(owners,"A").size()==1 && pluginInputDeviceHistory(owners,"B").size()==1 && owners.history().back().track=="B","Panic lost the original track ownership of sound requests");
    const auto root=std::filesystem::temp_directory_path()/pathFromUtf8("cwv-input-cache-"+newId());check(std::filesystem::create_directory(root),"Cache fixture directory creation failed");
    const auto file=root/"module.clap";
    struct Clean {std::filesystem::path file,root;~Clean(){std::error_code e;std::filesystem::remove(file,e);std::filesystem::remove(root,e);}}clean{file,root};
    {std::ofstream out(file,std::ios::binary);out<<"module";check(bool(out),"Cache module fixture write failed");}
    Channel a;a.id="A";a.kind="clap";a.asset=pathToUtf8(file);auto b=a;b.id="B";auto c=a;c.id="C";
    PluginInputContinuation input{"root",{MidiCCMessage{2,7,80},PluginPresetParameter{0,.4}},false,{10,0},9};input.rejectedDeviceControls.push_back({11,MidiProgramMessage{2,127}});
    PluginInputSessionCache cache(1024*1024,2);check(cache.put(a,root,input).stored && cache.put(b,root,input).stored,"Cache rejected valid identified histories");
    auto got=cache.get(a,root,9);check(got && got->rejectedDeviceControls.size()==1 && got->inputOrders==input.inputOrders && cache.hits()==1,"Cache lost provenance or refused requests");
    auto staged=cache.rebound(9,10);check(staged->get(a,root,10)->inheritedControls==2 && cache.get(a,root,9)->inheritedControls==0,"Staging a device replacement mutated the active cache");
    cache.swapHistories(*staged);check(cache.get(a,root,10)->rejectedDeviceControls.empty(),"Device replacement kept rejected old requests");
    cache.swapHistories(*staged);check(cache.get(a,root,9)->rejectedDeviceControls.size()==1,"Rolling back device setup lost old receipts");
    const auto beforeFailedStage=cache.size();bool stageFailed=false;try{(void)cache.rebound(8,11);}catch(const std::invalid_argument &){stageFailed=true;}check(stageFailed && cache.size()==beforeFailedStage && cache.get(a,root,9).has_value(),"Failed device staging changed active track histories");
    check(cache.put(c,root,input).evicted==1 && !cache.get(b,root,9) && cache.get(a,root,9).has_value() && cache.size()==2 && cache.payloadBytes()<=1024*1024,"Bounded LRU evicted the wrong track or exceeded its budget");
    check(!cache.get(a,root,10) && cache.size()==1,"Cache reused a different device generation");
    {std::ofstream out(file,std::ios::binary|std::ios::trunc);out<<"changed module binary";}
    check(!cache.get(c,root,9) && cache.invalidations()==2,"Source binary update did not invalidate input history");
    check(cache.put(a,root,input).stored && cache.put(b,root,input).stored,"Cache repopulation failed");
    Document before;before.channels={a,b};auto after=before;after.channels[0].pluginState="new explicit preset";after.channels.pop_back();cache.prune(before,after);
    check(cache.size()==0,"Explicit preset replacement or track deletion retained stale input history");
    PluginInputSessionCache disabled(0,0);check(!disabled.put(a,root,input).stored && !disabled.size(),"Disabled cache retained an entry");
    bool wrongOwner=false;std::thread foreign([&]{try{(void)cache.size();}catch(const std::logic_error &){wrongOwner=true;}});foreign.join();check(wrongOwner,"Cache allowed access from a foreign owner");
}
int main(int argc,char **argv){try{
    check(argc==4,"Application, incremental voice CLAP and VST3 required");units();cacheUnits();
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
        const bool clap=kind==0;const unsigned id=clap?0:1002;const auto path=std::filesystem::absolute(argv[kind+2]),worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto source=makePlugin(path,48000,0,{});check(source->sendMidiCC({2,7,40}),"Root volume setup failed");std::thread seed([&]{std::array<float,2> out{};source->render(out.data(),1);source->stopProcessing();});seed.join();const auto origin=capturePluginState(*source);
        auto document=demoDocument();document.patterns[0].notes.clear();document.patterns[0].midiControls.clear();document.automation.clear();document.masterGain=1;document.mixer.assign(2,MixerStrip{});auto &track=document.channels[0];track.kind=clap?"clap":"vst3";track.asset=pathToUtf8(path);track.pluginState=origin;track.mixer=0;
        AudioEngine engine;engine.prepare(document,path.parent_path(),48000,true,worker);engine.setAuditionOnly(true);std::array<double,128> keys{};keys[69]=431;engine.configureMidiInput(0,keys,MidiPerformance{},0);
        const auto stamp=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());auto ns=[&](std::uint64_t frame){return stamp+std::uint64_t(std::llround(frame*1e9/48000.));};
        auto packet=[](unsigned status,unsigned a,unsigned b=0){return status|(a<<8)|(b<<16);};MidiInputDispatch driver;driver.setSink([](void *target,const MidiStampedMessage &m)noexcept{return static_cast<AudioEngine*>(target)->enqueueMidiInput(m);},&engine,13);
        check(driver.deliver({packet(178,clap?96:7,clap?0:60),0,ns(0)}) && driver.deliver({packet(178,clap?96:7,clap?0:70),0,ns(64)}) && driver.deliver({packet(203,2),0,ns(128)}) && driver.deliver({packet(178,clap?96:7,clap?0:80),0,ns(172800000)}),"Driver controls rejected");
        check(engine.previewPluginInputParameter(0,id,.4,engine.pluginInputParameterEpoch(0),ns(96)),"Interleaved host parameter rejected");std::uint64_t cursor=0;probe::Allocations trace;
        auto advance=[&](unsigned count){std::exception_ptr failure;std::thread audio([&]{try{std::array<float,128> out{};while(count){const auto n=std::min(count,64u);{probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;engine.processInputAt(nullptr,0,out.data(),n,ns(cursor));}cursor+=n;count-=n;}engine.stopProcessing();}catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);};
        advance(256);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);for(;;){engine.mainThreadTick();const auto state=engine.liveProgramInputStatus();check(state && !state->failed,"Driver provenance session failed");if(state->active>=2 && !state->preparing)break;advance(64);check(std::chrono::steady_clock::now()<deadline,"Program preparation timed out");}
        driver.setSink(nullptr,nullptr);MidiControlInput device;while(auto raw=driver.pop()){const auto message=decodeMidi(raw->packed);check(bool(message),"Raw device copy corrupt");device.consume(*message,raw->inputOrder);}check(device.history().size()==4,"GUI raw recording copies missing");
        auto captured=engine.capturePluginInputContinuation(0);check(captured.inputOrders==std::vector<std::uint64_t>{1,2,0,3},"Audio timestamp scheduling lost raw order IDs or stamped host edits");captured.deviceSession=device.generation();
        check(driver.deliver({packet(178,clap?96:7,clap?0:90),0,ns(172800064)}),"Inactive device event rejected");while(auto raw=driver.pop()){const auto message=decodeMidi(raw->packed);device.consume(*message,raw->inputOrder);}
        const auto complete=pluginInputDeviceHistory(device);const auto merged=mergePluginInputDeviceHistory(captured,device.generation(),complete);check(merged.inputOrders==std::vector<std::uint64_t>{1,2,0,3,4,5} && merged.controls.size()==6,"Device suffix merge repeated prior events or omitted pending/inactive controls");check(mergePluginInputDeviceHistory(merged,device.generation(),complete).controls.size()==6,"Repeated chase duplicated controls");
        engine.primePluginInputContinuation(0,merged);engine.configureMidiInput(0,keys,MidiPerformance{},0);advance(2048);check(engine.previewNote(400,0,431,1,true,2),"Merged receiver note rejected");
        std::vector<float> audio(4096);std::exception_ptr failure;std::thread render([&]{try{for(unsigned at=0;at<2048;at+=64){probe::enter(&trace);{struct Leave{~Leave(){probe::leave();}}leave;engine.processInputAt(nullptr,0,audio.data()+at*2,64,ns(172800128+at));}}engine.stopProcessing();}catch(...){failure=std::current_exception();}});render.join();if(failure)std::rethrow_exception(failure);
        const auto latency=engine.latencyFrames();double maximum=0;
        for(unsigned at=latency+64;at<2048;++at){const double expected=Note::velocityPlaybackGain*(clap?.02*(44./127)*.4*std::sin(2*3.14159265358979323846*(1-(44./127)*.4)+2*3.14159265358979323846*431*(at-latency)/48000.):.1*40/127.+.21*90/127.+.012*2/7.);for(unsigned ch=0;ch<2;++ch)maximum=std::max(maximum,std::abs(double(audio[at*2+ch])-expected));}
        if(maximum>=4e-6){std::cerr<<"MERGE_DETAIL kind="<<kind<<" isolated="<<isolated<<" error="<<maximum<<" latency="<<latency<<std::endl;
            if(clap){const auto plan=planPluginInputContinuation(merged).front();auto prepared=preparePluginProgramHistory(path,48000,0,merged.origin,pluginInputReceiverHistory(merged,plan),worker);auto inspect=makePlugin(path,48000,0,prepared.state);const auto bytes=inspect->saveState();std::array<double,33> values{};if(bytes.size()==sizeof(values)){std::memcpy(values.data(),bytes.data(),bytes.size());std::cerr<<"STATE volume="<<values[2]<<" gain="<<values[32]<<std::endl;}}
            for(unsigned i=latency+64;i<latency+72;++i)std::cerr<<"SAMPLE frame="<<i<<" actual="<<audio[i*2]<<" expected="<<Note::velocityPlaybackGain*(.02*(44./127)*.4*std::sin(2*3.14159265358979323846*(1-(44./127)*.4)+2*3.14159265358979323846*431*(i-latency)/48000.))<<std::endl;
        }
        check(maximum<4e-6 && !engine.takeMidiInputFailure() && !engine.takePluginProcessingError() && !trace.allocations && !trace.deallocations,"Merged history changed independent waveform or replayed a cancelled queued packet");
        const auto round=engine.capturePluginInputContinuation(0);check(round.deviceSession==device.generation() && round.inputOrders==merged.inputOrders,"Runtime resume discarded merge provenance");auto saved=document;engine.captureStates(saved);check(saved==document,"Device suffix merge changed editable project state");
        const std::array<PluginPresetControl,1> legacy{{MidiCCMessage{2,7,20}}};engine.primePluginInputHistory(0,legacy);auto collapsed=engine.capturePluginInputContinuation(0);collapsed.deviceSession=device.generation();bool refused=false;try{(void)mergePluginInputDeviceHistory(collapsed,device.generation(),complete);}catch(const std::invalid_argument &){refused=true;}check(collapsed.collapsedDevicePrefix && refused,"Engine legacy chase did not mark its folded device prefix");
        engine.primePluginInputContinuation(0,merged);check(!engine.capturePluginInputContinuation(0).collapsedDevicePrefix,"Exact resume retained a stale folded-prefix marker");
        const std::vector<PluginInputDeviceControl> observedPrefix{{101,MidiCCMessage{2,clap?96u:7u,clap?0u:60u}},{102,MidiProgramMessage{2,clap?2u:127u}},{103,MidiCCMessage{2,126,91}},{104,MidiCCMessage{2,clap?96u:7u,clap?0u:70u}}};
        const auto skipped=engine.primePluginInputDeviceHistory(0,observedPrefix,77);
        auto identified=engine.capturePluginInputContinuation(0);
        // CLAP declares raw MIDI transport, including CC126. VST3 declares
        // only mapped CC7 and rejects the unavailable Program 127 as well.
        check(skipped==(clap?0u:2u) && identified.rejectedDeviceControls.size()==skipped && identified.controls.size()==4-skipped && identified.deviceSession==77 && !identified.collapsedDevicePrefix,"Identified history lost accepted/rejected device receipts");
        identified.controls.emplace_back(PluginPresetParameter{id,.4});identified.inputOrders.push_back(0);
        engine.primePluginInputContinuation(0,identified);
        auto later=observedPrefix;later.push_back({105,MidiCCMessage{2,clap?96u:7u,clap?0u:90u}});
        const auto extended=mergePluginInputDeviceHistory(engine.capturePluginInputContinuation(0),77,later);
        check(extended.controls.size()==identified.controls.size()+1 && std::get<PluginPresetParameter>(extended.controls[identified.controls.size()-1]).value==.4 && extended.inputOrders.back()==105 && extended.rejectedDeviceControls.size()==skipped,"Late controls duplicated the prefix, resurrected refused commands or moved host edits");
        check(mergePluginInputDeviceHistory(extended,77,later).controls.size()==extended.controls.size(),"Rejected requests reappeared during repeated chase");
        engine.primePluginInputContinuation(0,extended);const auto identifiedRound=engine.capturePluginInputContinuation(0);
        check(identifiedRound.rejectedDeviceControls.size()==skipped && identifiedRound.inputOrders==extended.inputOrders && identifiedRound.deviceSession==77,"SDK candidate transfer discarded runtime rejection receipts");
        engine.configureMidiInput(0,keys,MidiPerformance{},0);cursor=172900000;advance(2048);
        check(engine.previewNote(501,0,431,1,true,2),"Identified receiver note rejected");std::vector<float> identifiedAudio(4096);
        failure=nullptr;std::thread identifiedRender([&]{try{for(unsigned at=0;at<2048;at+=64){probe::enter(&trace);{struct Leave{~Leave(){probe::leave();}}leave;engine.processInputAt(nullptr,0,identifiedAudio.data()+at*2,64,ns(cursor+at));}}engine.stopProcessing();}catch(...){failure=std::current_exception();}});identifiedRender.join();if(failure)std::rethrow_exception(failure);
        double receiptError=0;for(unsigned at=latency+64;at<2048;++at){
            const double expected=clap?.02*(43./127)*.4*(1+4./127)*std::sin(2*3.14159265358979323846*(1-(43./127)*.4)+2*3.14159265358979323846*431*(at-latency)/48000.):.1*40/127.+.11*90/127.;
            for(unsigned ch=0;ch<2;++ch)receiptError=std::max(receiptError,std::abs(double(identifiedAudio[at*2+ch])-expected*Note::velocityPlaybackGain));
        }
        if(receiptError>=4e-6)std::cerr<<"RECEIPT_DETAIL kind="<<kind<<" isolated="<<isolated<<" error="<<receiptError<<'\n';
        check(receiptError<4e-6 && !engine.takeMidiInputFailure() && !engine.takePluginProcessingError() && !trace.allocations && !trace.deallocations,"Device receipt preparation or late merge changed the independent audio formula");
        std::cout<<"DEVICE_RECEIPTS kind="<<kind<<" isolated="<<isolated<<" rejected="<<skipped<<" hostPositionRetained=1 lateOnce=1 repeatedMergeStable=1 maxError="<<receiptError<<" hotNewDelete=0\n";
        const auto nextCohort=rebindPluginInputDeviceSession(identifiedRound,88);
        const std::array<PluginInputDeviceControl,1> newReceipt{{{101,MidiCCMessage{2,clap?96u:7u,clap?0u:92u}}}};
        const auto reconnected=mergePluginInputDeviceHistory(nextCohort,88,newReceipt);
        engine.primePluginInputContinuation(0,reconnected);const auto reconnectRound=engine.capturePluginInputContinuation(0);
        check(reconnectRound.inheritedControls==identifiedRound.controls.size() && reconnectRound.deviceSession==88 && reconnectRound.rejectedDeviceControls.empty() && reconnectRound.inputOrders.back()==101,"SDK transfer lost inherited history or reused old device receipts");
        check(mergePluginInputDeviceHistory(reconnectRound,88,newReceipt).controls.size()==reconnected.controls.size(),"New device chase reapplied an incremental controller");
        const auto storedReconnect=savePluginInputState(track,reconnectRound);
        check(sameControls(loadPluginInputState(track,storedReconnect).controls,reconnected.controls),"Inherited effective history did not survive composition serialization");
        engine.configureMidiInput(0,keys,MidiPerformance{},0);cursor=173000000;advance(2048);
        check(engine.previewNote(601,0,431,1,true,2),"Reconnected receiver note rejected");std::vector<float> reconnectAudio(4096);
        failure=nullptr;std::thread reconnectRender([&]{try{for(unsigned at=0;at<2048;at+=64){probe::enter(&trace);{struct Leave{~Leave(){probe::leave();}}leave;engine.processInputAt(nullptr,0,reconnectAudio.data()+at*2,64,ns(cursor+at));}}engine.stopProcessing();}catch(...){failure=std::current_exception();}});reconnectRender.join();if(failure)std::rethrow_exception(failure);
        double reconnectError=0;for(unsigned at=latency+64;at<2048;++at){
            const double expected=clap?.02*(44./127)*.4*(1+4./127)*std::sin(2*3.14159265358979323846*(1-(44./127)*.4)+2*3.14159265358979323846*431*(at-latency)/48000.):.1*40/127.+.11*92/127.;
            for(unsigned ch=0;ch<2;++ch)reconnectError=std::max(reconnectError,std::abs(double(reconnectAudio[at*2+ch])-expected*Note::velocityPlaybackGain));
        }
        if(reconnectError>=4e-6)std::cerr<<"RECONNECT_DETAIL kind="<<kind<<" isolated="<<isolated<<" error="<<reconnectError<<'\n';
        check(reconnectError<4e-6 && !engine.takeMidiInputFailure() && !engine.takePluginProcessingError() && !trace.allocations && !trace.deallocations,"Reconnecting lost private gain/Program state, reused a receipt or allocated in render");
        std::cout<<"DEVICE_RECONNECT kind="<<kind<<" isolated="<<isolated<<" oldReceiptsRetired=1 idReused=1 maxError="<<reconnectError<<" hotNewDelete=0\n";
        const auto panicInput=MidiControlInput{}.panicHistory();auto panicObserved=std::vector<PluginInputDeviceControl>(newReceipt.begin(),newReceipt.end());
        const auto resetEvents=pluginInputDeviceHistory(panicInput);panicObserved.insert(panicObserved.end(),resetEvents.begin(),resetEvents.end());
        const auto panic=appendPluginInputDeviceHistory(reconnectRound,panicObserved,path,48000,0,worker);
        if(!clap){auto unavailable=reconnectRound;unavailable.controls.push_back(MidiProgramMessage{2,127});unavailable.inputOrders.push_back(999);auto observations=panicObserved;observations.push_back({999,MidiProgramMessage{2,127}});
            bool oldControlRejected=false;try{(void)appendPluginInputDeviceHistory(unavailable,observations,path,48000,0,worker);}catch(const std::runtime_error &e){oldControlRejected=std::string_view(e.what())=="Previously accepted plugin input control became unavailable";}
            check(oldControlRejected,"Panic silently dropped a previously accepted Program instead of rejecting the transaction");}
        check(panic.controls.size()+panic.rejectedDeviceControls.size()==reconnectRound.controls.size()+112 && panic.deviceSession==88 && panic.inheritedControls==reconnectRound.inheritedControls,"Panic dropped history or misidentified the device session");
        check(appendPluginInputDeviceHistory(panic,panicObserved,path,48000,0,worker).controls.size()==panic.controls.size(),"Panic replay repeated the accepted reset suffix");
        engine.primePluginInputContinuation(0,panic);engine.configureMidiInput(0,keys,MidiPerformance{},0);cursor=173100000;advance(2048);
        check(engine.previewNote(701,0,431,1,true,2),"Panic receiver rejected a new note");std::vector<float> panicAudio(4096);
        failure=nullptr;std::thread panicRender([&]{try{for(unsigned at=0;at<2048;at+=64){probe::enter(&trace);{struct Leave{~Leave(){probe::leave();}}leave;engine.processInputAt(nullptr,0,panicAudio.data()+at*2,64,ns(cursor+at));}}engine.stopProcessing();}catch(...){failure=std::current_exception();}});panicRender.join();if(failure)std::rethrow_exception(failure);
        double panicError=0;for(unsigned at=latency+64;at<2048;++at){
            const double expected=clap?.02*(100./127)*.4*(1+4./127)*std::sin(2*3.14159265358979323846*(1-(100./127)*.4)+2*3.14159265358979323846*431*(at-latency)/48000.):.1*40/127.+.31*100/127.;
            for(unsigned ch=0;ch<2;++ch)panicError=std::max(panicError,std::abs(double(panicAudio[at*2+ch])-expected*Note::velocityPlaybackGain));
        }
        if(panicError>=4e-6)std::cerr<<"PANIC_DETAIL kind="<<kind<<" isolated="<<isolated<<" error="<<panicError<<'\n';
        check(panicError<4e-6 && !engine.takeMidiInputFailure() && !engine.takePluginProcessingError() && !trace.allocations && !trace.deallocations,"Panic reset lost private state, reapplied Programs or changed the independent waveform");
        std::cout<<"DEVICE_PANIC kind="<<kind<<" isolated="<<isolated<<" priorProgramsOnce=1 resetSuffix=112 maxError="<<panicError<<" hotNewDelete=0\n";
        std::cout<<"DEVICE_HISTORY_MERGE kind="<<kind<<" isolated="<<isolated<<" controls=6 rawCopies=5 hostOrder=0 maxError="<<maximum<<" queuedPendingOnce=1 inactiveOnce=1 repeatedMergeStable=1 hotNewDelete=0 rootUnchanged=1\n";
    }
    std::cout<<"PASS device provenance, target-aware incremental merge, MPE expansion, epoch/conflict/capacity rejection and four SDK audio cases\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
