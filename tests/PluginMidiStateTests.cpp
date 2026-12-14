// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/MidiParameterState.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <iostream>
#include <memory>
#include <chrono>
#include <thread>
using namespace cw;
namespace {
void check(bool ok,const char *why){if(!ok)throw std::runtime_error(why);}
void near(double actual,double expected){if(std::abs(actual-expected)>1e-7){std::cerr<<"actual="<<actual<<" expected="<<expected<<'\n';throw std::runtime_error("Mapped CC waveform mismatch");}}
void model(){
    MidiParameterState::Map map{};map[2][7]=map[2][11]={10,1./3};map[11][7]={20,.8};map[3][74]={10,1./3};
    MidiParameterState state;state.configure(map);const MidiControlAddress a{123,2},b{456,11},collision{789,3};
    std::vector<MidiParameterValue> written;auto write=[&](auto values){written.assign(values.begin(),values.end());return true;};
    check(state.begin(a) && state.begin(b),"Independent parameter channels unavailable");check(!state.begin(collision) && !state.begin({999,2}),"Conflicting parameter contexts shared a receiver");
    const auto initial=state.capture(a);check(initial.size()==1053,"Parameter snapshot size changed");
    check(state.change(a,7,64,write) && written.size()==1 && written[0].id==10,"Mapped parameter not written");near(written[0].value,64./127);const auto changed=state.capture(a);
    auto mismatched=map;mismatched[3][74].value=.5;
    bool inconsistent=false;try{state.configure(mismatched);}catch(const std::exception &){inconsistent=true;}
    bool sameMap=true;for(unsigned channel=0;channel<16;++channel)for(unsigned cc=0;cc<128;++cc)
        sameMap&=state.mapping()[channel][cc].id==map[channel][cc].id && state.mapping()[channel][cc].value==map[channel][cc].value;
    check(inconsistent && sameMap && state.capture(a)==changed && state.active(b) &&
          state.aliases(2,3) && state.aliases(3,2) && !state.available(collision),
          "Cross-channel baseline conflict was accepted or partially replaced live state");
    std::vector<MidiParameterValue> preservedBaseline;state.projectBaseline([&](auto value){preservedBaseline.push_back(value);});
    check(preservedBaseline.size()==2 && std::all_of(preservedBaseline.begin(),preservedBaseline.end(),[](auto v){return v.id==10 && v.value==1./3;}),
          "Rejected mapping discarded the performed-controller baseline");
    // Equal cross-channel aliases remain valid, with exact non-7-bit values;
    // independent parameters and snapshots must still survive the rejection.
    check(state.capture(b).size()==1053 && state.change(b,7,32,write) && state.capture(a)==changed,
          "Rejected mapping corrupted an independent MIDI channel");
    auto reject=[](auto){return false;};check(!state.change(a,11,127,reject) && state.capture(a)==changed,"Failed parameter queue changed state");
    check(!state.change(a,128,0,write) && !state.change(a,7,128,write) && state.capture(a)==changed,"Invalid CC changed state");
    for(unsigned at:{0u,3u,4u,5u,13u}){auto bad=changed;bad[at]^=255;check(!state.restore(a,bad,write) && state.capture(a)==changed,"Invalid snapshot changed state");}
    auto invalid=changed;invalid.resize(20);check(!state.restore(a,invalid,write),"Truncated state accepted");
    auto legacy=changed;legacy[3]=1;check(!state.restore(a,legacy,write),"Legacy runtime state without touched-controller mask accepted");
    auto aliasMask=changed;aliasMask[1037]^=1u<<7;check(!state.restore(a,aliasMask,write) && state.capture(a)==changed,"Inconsistent alias controller mask accepted");
    check(!state.restore(a,initial,reject) && state.capture(a)==changed,"Rejected snapshot partially restored");
    check(state.restore(a,initial,write) && written.size()==1,"Baseline snapshot failed");check(written[0].value==1./3,"Preset baseline was quantized to 7-bit CC");
    check(!state.end(a,reject) && state.active(a),"Failed end lost context");check(state.end(a,write) && !state.active(a) && state.begin(collision),"Released alias receiver could not be reused");
    state.preparation(true);written.clear();check(state.begin(a),"Preparation lease failed");for(unsigned i=0;i<20000;++i)check(state.change(a,7,i%128,write),"Long preparation history rejected");check(written.empty(),"Preparation enqueued SDK parameters");
    const auto longState=state.capture(a);state.preparation(false);check(!state.active(a) && state.restore(a,longState,write),"Long-history snapshot restore failed");near(written[0].value,19999%128/127.);
    auto different=map;different[2][7].id=different[2][11].id=99;MidiParameterState other;other.configure(different);check(!other.restore(a,longState,write),"Snapshot accepted by another mapping");
    different=map;different[2][7].value=.5;bool rejected=false;try{other.configure(different);}catch(const std::exception &){rejected=true;}check(rejected,"Inconsistent aliased baseline accepted");
    {
        MidiParameterState::Map fullMap{};for(unsigned cc=0;cc<128;++cc)fullMap[0][cc]={10000+cc,0};
        MidiParameterState full;full.configure(fullMap);const MidiControlAddress address{91,0};check(full.begin(address),"Full CC map lease failed");const auto origin=full.capture(address);
        written.clear();check(full.restore(address,origin,write) && written.empty(),"Untouched mapped CC restore emitted commands, including reset/all-notes-off");
        std::vector<std::uint32_t> baselineIds;full.projectBaseline([&](auto v){baselineIds.push_back(v.id);});check(baselineIds.empty(),"Untouched controls polluted the project snapshot");
        check(full.change(address,7,127,write),"Full CC volume setup failed");const auto loud=full.capture(address);
        check(full.restore(address,origin,write) && written.size()==1 && written[0].id==10007 && written[0].value==0,"Baseline restoration changed unrelated mapped controllers");
        check(full.end(address,write) && written.empty(),"Already restored context emitted unrelated end commands");
        check(full.restore(address,loud,write) && written.size()==1 && written[0].id==10007 && written[0].value==1,"Fresh context restore emitted unrelated mapped controllers");
        check(full.end(address,write) && written.size()==1 && written[0].id==10007 && written[0].value==0,"Context end failed to restore only changed volume");
        check(full.change(address,7,0,write),"Explicit baseline-valued CC setup failed");const auto muted=full.capture(address);check(full.end(address,write),"Explicit mute end failed");
        check(full.restore(address,muted,write) && written.size()==1 && written[0].id==10007 && written[0].value==0,"Explicit zero-valued CC was lost as an untouched default");
        baselineIds.clear();full.projectBaseline([&](auto v){baselineIds.push_back(v.id);});check(baselineIds==std::vector<std::uint32_t>{10007},"Performance capture restored unrelated command parameters");
    }
    {
        MidiParameterState::Map dense{};
        for(unsigned channel=0;channel<16;++channel)for(unsigned cc=0;cc<128;++cc)
            dense[channel][cc]={10000+(channel%3)*128+cc,double(cc)/127};
        const MidiControlAddress address{71,15};
        MidiParameterState full;full.configure(dense);
        for(unsigned a=0;a<16;++a)for(unsigned b=0;b<16;++b)
            check(full.aliases(a,b)==(a%3==b%3),"Dense mapping changed channel conflict groups");
        check(full.begin(address),"Dense MIDI mapping lease failed");
        const auto baseline=full.capture(address);
        check(full.change(address,7,90,write),"Dense MIDI control failed");
        full.configure(dense);
        check(!full.active(address),"Identical MIDI configuration kept a stale lease");
        unsigned performed=0;full.projectBaseline([&](auto){++performed;});
        check(!performed && full.begin(address) && full.capture(address)==baseline,
              "Identical MIDI configuration changed the snapshot or retained a performed parameter");
        dense[15][0].value=-0.;
        full.configure(dense);
        check(full.aliases(0,15) && full.begin(address) && full.capture(address)!=baseline &&
              !full.restore(address,baseline,write),"Signed zero baseline lost its exact snapshot identity");
    }
    std::cout<<"PASS mapped parameter state: sparse and dense aliases, identical resets, exact baselines, atomic rejection and 20000-event dry preparation\n";
}
std::vector<float> render(AudioEngine &engine,unsigned frames){std::vector<float> audio(frames*2);unsigned cursor=0,index=0;constexpr unsigned counts[]{1,73,256,97};while(cursor<frames){const auto count=std::min(counts[index++%4],frames-cursor);engine.process(audio.data()+cursor*2,count);cursor+=count;}check(!engine.takePluginProcessingError(),"Mapped CC engine failed");return audio;}
void at(const std::vector<float> &audio,unsigned frame,double expected){expected*=Note::velocityPlaybackGain;for(unsigned i=frame;i<frame+128;++i){near(audio[i*2],expected);near(audio[i*2+1],expected);}}
void add(Document &d,double beat,unsigned channel,unsigned value){d.patterns[0].midiControls.push_back({newId(),Beat::fromDouble(beat),d.channels[0].id,channel,7,value,false});}
}
int main(int argc,char **argv){try{
    check(argc==3 || argc==4,"Usage: test vst3 output [worker]");const auto worker=argc==4?std::filesystem::absolute(argv[3]):std::filesystem::path{};model();const auto plugin=std::filesystem::absolute(argv[1]);const auto output=std::filesystem::absolute(argv[2]);std::filesystem::create_directories(output);
    if(plugin.extension()==".clap"){
        Document d;d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(plugin);d.clips[0].length=Beat(2);
        d.patterns[0].notes.clear();d.patterns[0].midiControls.clear();
        for(unsigned ch:{2u,11u}){Note n{newId(),Beat(0),Beat(2),Pitch{PitchBinding::AbsoluteHz,440},1,d.channels[0].id};n.midiChannel=ch;d.patterns[0].notes.push_back(n);}
        add(d,0,2,127);add(d,0,11,64);add(d,.25,2,0);add(d,.5,11,127);add(d,.75,2,64);
        check(d.patterns[0].pluginInputStates.empty() && d.clips[0].sourceOffset==Beat{},"CC regression must have no captured input or crop");
        const double both=.11+64./127*.22,later=.22+64./127*.11;
        auto eStorage=std::make_unique<AudioEngine>();auto &e=*eStorage;e.prepare(d,plugin.parent_path(),48000,true,worker);const auto latency=e.latencyFrames();const auto audio=render(e,50064);
        at(audio,1000,both);at(audio,7000,64./127*.22);at(audio,14000,.22);at(audio,20000,later);
        // The calibration plugin emits a DC controller carrier even after its
        // notes end; only the .01/.02 note contribution must disappear.
        at(audio,49000,.2+64./127*.1);
        e.seek(15000);at(render(e,3000),1000,.22);e.seek(4000);at(render(e,3000),1500,both);e.stopProcessing();
        saveProject(d,output/"clap-cc.cwv");const auto saved=loadProject(output/"clap-cc.cwv");check(saved.patterns[0].midiControls==d.patterns[0].midiControls,"CLAP CC project changed raw messages");
        auto reopenedStorage=std::make_unique<AudioEngine>();auto &reopened=*reopenedStorage;reopened.prepare(saved,plugin.parent_path(),48000,true,worker);const auto again=render(reopened,50064);check(again==audio,"CLAP CC reopened audio changed");reopened.stopProcessing();
        const auto wav=output/"clap-cc.wav";std::error_code error;std::filesystem::remove(wav,error);
        exportWav(saved,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);
        const auto decoded=SampleAsset::load(wav);check(decoded.frames()==48000,"CLAP CC export length mismatch");
        check(decoded.stereo.size()+latency*2<=audio.size(),"CLAP latency exceeds captured comparison audio");
        double delta=0;std::size_t worst=0;for(std::size_t i=0;i<decoded.stereo.size();++i){const double difference=std::abs(double(decoded.stereo[i])-audio[i+latency*2]);if(difference>delta){delta=difference;worst=i;}}
        if(delta>1e-6)std::cerr<<"CLAP WAV delta="<<delta<<" sample="<<worst<<" exported="<<decoded.stereo[worst]<<" realtime="<<audio[worst+latency*2]<<'\n';
        check(delta<=1e-6,"CLAP CC WAV differs from playback");
        std::cout<<"PASS ordinary CLAP CC timeline: two channels, variable blocks, seek both ways, raw save/reopen, exact audio and WAV; no Program Change, crop or captured input state\n";return 0;
    }
    {
        auto live=makePlugin(plugin,48000,0,{});check(live->controlChange({9,2},7,127),"Capture regression CC setup failed");std::array<float,512> block{};live->render(block.data(),256);
        const auto saved=capturePluginState(*live);auto restored=makePlugin(plugin,48000,0,saved);restored->render(block.data(),256);for(unsigned i=128;i<block.size();++i)near(block[i],0);
        live->render(block.data(),256);for(float value:block)near(value,.1);check(!live->takeProcessingError(),"Project capture changed live receiver");
        live->setParameter(1002,.2);live->render(block.data(),256);check(live->controlChange({9,2},7,64),"Post-GUI performance CC rejected");live->render(block.data(),256);
        const auto edited=capturePluginState(*live);auto userRestored=makePlugin(plugin,48000,0,edited);userRestored->render(block.data(),256);for(unsigned i=128;i<block.size();++i)near(block[i],.02);
        live->render(block.data(),256);for(float value:block)near(value,64./127*.1);
        std::cout<<"PASS project CC capture: initial preset and explicit GUI edits retained; live audio unchanged\n";
    }
    {
        Document delayed;delayed.masterGain=1;delayed.channels[0].kind="vst3";delayed.channels[0].asset=pathToUtf8(plugin);delayed.clips[0].length=Beat(2);
        Note note{newId(),Beat(0),Beat(2),Pitch{PitchBinding::AbsoluteHz,440},1,delayed.channels[0].id};note.midiChannel=2;delayed.patterns[0].notes.push_back(note);add(delayed,.5,2,127);
        auto liveStorage=std::make_unique<AudioEngine>();auto &live=*liveStorage;live.prepare(delayed,plugin.parent_path(),48000,true,worker);const auto reference=render(live,20000);auto captured=delayed;live.captureStates(captured);saveProject(captured,output/"delayed-first-cc.cwv");captured=loadProject(output/"delayed-first-cc.cwv");
        auto reopenedStorage=std::make_unique<AudioEngine>();auto &reopened=*reopenedStorage;reopened.prepare(captured,plugin.parent_path(),48000,true,worker);const auto restored=render(reopened,20000);check(restored==reference,"Project capture applied a late CC before its recorded position");at(render(live,2000),1000,.11);live.stopProcessing();reopened.stopProcessing();
        std::cout<<"PASS delayed-first-CC project capture/save/reopen: original origin audio and continuing playback retained\n";
    }
    {
        auto receiver=makePlugin(plugin,48000,0,{});const MidiControlAddress a{17,2};check(receiver->beginMidiControls(a),"Native parameter context unavailable");const auto before=receiver->midiControlState(a);
        for(unsigned i=0;i<128;++i)check(receiver->setAutomationParameter(2000+i,.3),"Native parameter queue setup failed");
        const std::array<MidiParameterValue,2> invalid{{{1002,1},{UINT32_MAX,0}}};
        check(!receiver->sendMidiParameterBatch(invalid) && receiver->midiControlState(a)==before,
              "Invalid normalized batch partially changed CC state");
        std::array<float,512> block{};receiver->render(block.data(),256);
        check(!receiver->takeProcessingError(),"Invalid batch poisoned next SDK block");
        for(float value:block)near(value,0);
        for(unsigned i=0;i<128;++i)check(receiver->setAutomationParameter(2000+i,.3),"Native parameter queue setup failed");
        check(receiver->controlChange(a,7,127),"Mapped CC rejected with 128 other parameters pending");
        receiver->render(block.data(),256);receiver->endMidiControls(a);receiver->render(block.data(),256);
        receiver->setParameter(1002,1./3);capturePluginState(*receiver);receiver->setMidiControlPreparation(true);receiver->setMidiControlPreparation(false);
        check(receiver->controlChange(a,7,127),"Exact-baseline controller setup failed");receiver->render(block.data(),256);receiver->endMidiControls(a);receiver->render(block.data(),256);for(unsigned i=128;i<block.size();++i)near(block[i],.1/3);
        check(!receiver->takeProcessingError(),"Exact preset baseline restoration failed");std::cout<<"PASS native VST3 CC with 128 pending parameters, invalid batch rejection and non-7-bit preset baseline\n";
    }
    if(!worker.empty()){
        auto receiver=makeRemotePlugin(worker,plugin,48000,0);receiver->setOfflineRender(true);receiver->setParameter(1002,1./3);capturePluginState(*receiver);receiver->setMidiControlPreparation(true);receiver->setMidiControlPreparation(false);
        const MidiControlAddress owner{77,2};check(receiver->controlChange(owner,7,127),"Isolated mapped CC unavailable");
        std::array<float,512> block{};for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);for(float value:block)near(value,.1);
        receiver->endMidiControls(owner);for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);for(float value:block)near(value,.1/3);
        check(receiver->controlChange(owner,7,64),"Isolated performance after end failed");for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);
        const auto saved=capturePluginState(*receiver);auto reopened=makeRemotePlugin(worker,plugin,48000,0,saved);reopened->setOfflineRender(true);for(unsigned i=0;i<5;++i)reopened->render(block.data(),256);for(float value:block)near(value,.1/3);
        const auto before=receiver->midiControlState(owner);std::array<MidiParameterValue,2> invalid{{{1002,0},{UINT32_MAX,1}}};check(!receiver->sendMidiParameterBatch(invalid) && receiver->midiControlState(owner)==before,"Isolated invalid normalized batch partially committed");for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);for(float value:block)near(value,64./127*.1);check(reopened->midiParameterMap()->at(2).at(7).value==1./3,"Restored isolated mapping lost exact preset baseline");
        receiver->setParameter(1002,.2);check(receiver->controlChange(owner,7,127),"Isolated CC after explicit edit failed");for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);
        auto explicitEdit=makeRemotePlugin(worker,plugin,48000,0,capturePluginState(*receiver));explicitEdit->setOfflineRender(true);for(unsigned i=0;i<5;++i)explicitEdit->render(block.data(),256);for(float value:block)near(value,.02);
        for(unsigned i=0;i<5;++i)receiver->render(block.data(),256);for(float value:block)near(value,.1);
        std::cout<<"PASS isolated exact 1/3 baseline, end/restore, project capture and atomic invalid normalized batch\n";
        auto realtime=makeRemotePlugin(worker,plugin,48000,0);check(realtime->controlChange(owner,7,127) && realtime->noteOnWithMidi(1,440,1,owner),"Realtime isolated context unavailable");
        auto pump=[&](double expected){for(unsigned i=0;i<32;++i){realtime->render(block.data(),256);check(!realtime->takeProcessingError(),"Realtime isolated mapped pipeline failed");if(i>=24)for(float value:block)near(value,expected);std::this_thread::sleep_for(std::chrono::milliseconds(6));}};
        pump(.11);check(realtime->controlChange(owner,7,0),"Realtime mapped CC mute failed");pump(0);realtime->endMidiControls(owner);pump(0);
        std::cout<<"PASS realtime isolated context: note/channel, mapped unmute/mute/end and stable asynchronous bridge audio\n";

    }
    Document document;document.masterGain=1;document.channels[0].kind="vst3";document.channels[0].asset=pathToUtf8(plugin);document.clips[0].length=Beat(2);
    auto &notes=document.patterns[0].notes;notes={{newId(),Beat(0),Beat(2),Pitch{PitchBinding::AbsoluteHz,440},1,document.channels[0].id},{newId(),Beat(0),Beat(2),Pitch{PitchBinding::AbsoluteHz,440},1,document.channels[0].id}};notes[0].midiChannel=2;notes[1].midiChannel=11;
    add(document,0,2,127);add(document,0,11,64);add(document,.25,2,0);add(document,.5,11,127);add(document,.75,2,64);
    const double both=.11+64./127*.22,second=64./127*.22,later=.22+64./127*.11;
    auto engineStorage=std::make_unique<AudioEngine>();auto &engine=*engineStorage;engine.prepare(document,plugin.parent_path(),48000,true,worker);auto audio=render(engine,50064);at(audio,1000,both);at(audio,7000,second);at(audio,14000,.22);at(audio,20000,later);at(audio,49000,0);std::cout<<"PASS mapped playback origin\n";
    engine.seek(15000);at(render(engine,3000),1000,.22);engine.seek(4000);at(render(engine,1000),worker.empty()?500:800,both);engine.stopProcessing();std::cout<<"PASS mapped seek\n";
    saveProject(document,output/"mapped-controllers.cwv");auto saved=loadProject(output/"mapped-controllers.cwv");check(saved.patterns[0].midiControls==document.patterns[0].midiControls,"CC project roundtrip changed raw bytes");
    const auto wav=output/"mapped-controllers.wav";std::error_code error;std::filesystem::remove(wav,error);exportWav(saved,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);const auto decoded=SampleAsset::load(wav);check(decoded.frames()==48000,"Mapped CC export length mismatch");double delta=0;for(std::size_t i=0;i<decoded.stereo.size();++i)delta=std::max(delta,std::abs(double(decoded.stereo[i])-audio[i+128+(worker.empty()?0:1024)]));check(delta<=1e-6,"Mapped CC export differs from variable-block playback");std::cout<<"PASS mapped export\n";
    auto cropped=document;cropped.clips[0].sourceOffset=Beat(1,8);cropped.clips[0].length=Beat(3,2);cropped.clips[0].repeat=true;cropped.clips[0].loopLength=Beat(1,2);auto repeatsStorage=std::make_unique<AudioEngine>();auto &repeats=*repeatsStorage;repeats.prepare(cropped,plugin.parent_path(),48000,true,worker);auto repeated=render(repeats,36000);for(unsigned base:{0u,12000u,24000u}){at(repeated,base+1000,both);at(repeated,base+5000,second);at(repeated,base+10500,.22);}repeats.stopProcessing();std::cout<<"PASS mapped repeats\n";
    auto loop=document;loop.loopRange=true;loop.loopStart=Beat(1,2);loop.loopEnd=Beat(1);auto loopingStorage=std::make_unique<AudioEngine>();auto &looping=*loopingStorage;looping.prepare(loop,plugin.parent_path(),48000,true,worker);looping.setLoop(true);looping.seek(12000);auto loopAudio=render(looping,49000);for(unsigned base:{0u,12000u,24000u,36000u}){at(loopAudio,base+1000,.22);at(loopAudio,base+8000,later);}looping.stopProcessing();
    auto overlapping=document;auto clip=overlapping.clips[0];clip.id=newId();overlapping.clips.push_back(clip);bool rejected=false;try{auto badStorage=std::make_unique<AudioEngine>();auto &bad=*badStorage;bad.prepare(overlapping,plugin.parent_path(),48000,true,worker);}catch(const std::exception &){rejected=true;}check(rejected,"Unsupported same-receiver overlap silently shared CC state");
    auto longHistory=document;for(unsigned i=0;i<12000;++i)add(longHistory,double(i)/120000,2,i%128);std::stable_sort(longHistory.patterns[0].midiControls.begin(),longHistory.patterns[0].midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});auto preparedStorage=std::make_unique<AudioEngine>();auto &prepared=*preparedStorage;prepared.prepare(longHistory,plugin.parent_path(),48000,true,worker);std::array<float,512> before{};prepared.instrument(0)->render(before.data(),256);for(float value:before)near(value,0);check(!prepared.takePluginProcessingError(),"Long control validation poisoned SDK queue");prepared.stopProcessing();
    std::cout<<"PASS local VST3 mapped CC: two source channels, actual audio, crop/repeat/seek/loop, exact WAV, save/reopen, conflict detection and long-history preparation; overlapping-instance routing remains pending\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
