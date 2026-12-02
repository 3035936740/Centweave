// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/PlaybackCompiler.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <chrono>
#include <thread>
#include <iostream>
#include <numbers>
#include <algorithm>
#include <cmath>
using namespace cw;
namespace {
void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
std::vector<float> render(AudioEngine &engine,unsigned frames,probe::Allocations *trace=nullptr){
    std::vector<float> pcm(frames*2);unsigned at=0,index=0;constexpr unsigned blocks[]{1,73,256,97};
    while(at<frames){const auto n=std::min(blocks[index++%4],frames-at);if(trace)probe::enter(trace);engine.process(pcm.data()+at*2,n);if(trace)probe::leave();at+=n;}
    check(!engine.takePluginProcessingError(),"Controller engine failed");return pcm;
}
void equal(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"Audio length changed");double error=0;for(std::size_t i=0;i<a.size();++i)error=std::max(error,std::abs(double(a[i])-b[i]));if(error>1e-6){std::cerr<<"peak difference "<<error<<'\n';throw std::runtime_error("CC note publication interrupted or changed the audio");}}
Document song(std::string kind,const std::filesystem::path &asset,bool crop){
    Document d;d.bpm=120;d.masterGain=1;d.channels[0].kind=kind;d.channels[0].asset=pathToUtf8(asset);d.channels[0].sampler.loop=true;
    d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;
    d.patterns[0].notes={{newId(),Beat(0),Beat(1,4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id},{newId(),Beat(4),Beat(1),{PitchBinding::AbsoluteHz,440},.6,d.channels[0].id}};
    for(auto &n:d.patterns[0].notes)n.midiChannel=2;
    auto cc=[&](Beat at,unsigned number,unsigned value){d.patterns[0].midiControls.push_back({newId(),at,d.channels[0].id,2,number,value,false});};
    cc(Beat(0),7,110);cc(Beat(1),7,70);cc(Beat(5),7,90);
    if(kind!="vst3"){cc(Beat(0),64,127);cc(Beat(1,8),66,127);cc(Beat(2),64,0);cc(Beat(3),66,0);}
    std::stable_sort(d.patterns[0].midiControls.begin(),d.patterns[0].midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
    d.clips[0].length=Beat(8);d.clips[0].sourceOffset=crop?Beat(1,4):Beat(0);d.clips[0].repeat=crop;d.clips[0].loopLength=Beat(4);
    d.loopRange=true;d.loopStart=Beat(1,2);d.loopEnd=Beat(7);validate(d);return d;
}
std::unique_ptr<PlaybackCompiler::Result> compile(PlaybackCompiler &worker,const Document &before,const Document &after,PlaybackCompileContext context){
    const auto ticket=worker.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),context);const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    for(;;){if(auto r=worker.take();r && r->ticket==ticket){check(r->error.empty() && r->update,"Worker rejected a compatible MIDI note plan");check(r->compilerThread!=std::this_thread::get_id(),"Plan compiled on GUI owner");return r;}check(std::chrono::steady_clock::now()<end,"Worker timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
}
}
int main(int argc,char **argv){try{
    check(argc==4 || argc==5,"Expected source root, VST3 fixture, output and optional worker");const auto source=std::filesystem::absolute(argv[1]),plugin=std::filesystem::absolute(argv[2]),out=std::filesystem::absolute(argv[3]);const auto workerPath=argc==5?std::filesystem::absolute(argv[4]):std::filesystem::path{};std::filesystem::create_directories(out);
    const auto sample=out/"update-source.wav";SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);check(file,"Cannot create update sample");std::vector<float> wave(48000);for(unsigned i=0;i<wave.size();++i)wave[i]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));check(sf_writef_float(file,wave.data(),wave.size())==wave.size(),"Sample write failed");sf_close(file);
    unsigned cases=0;
    for(const auto &kind:workerPath.empty()?std::vector<std::string>{"sampler","sf2","vst3"}:std::vector<std::string>{"vst3"})for(unsigned rate:{44100u,48000u,96000u})for(bool crop:{false,true})for(bool loop:{false,true}){
        const auto caseStart=std::chrono::steady_clock::now();
        const auto asset=kind=="sampler"?sample:kind=="sf2"?source/"tests/fixtures/calibrated-sine.sf2":plugin;const auto before=song(kind,asset,crop);auto after=before;
        after.patterns[0].notes[1].pitch.value=564.707394928;after.patterns[0].notes[1].velocity=.9;after.patterns[0].notes.push_back({newId(),Beat(6),Beat(1,2),{PitchBinding::AbsoluteHz,339.286381590},.5,after.channels[0].id});after.patterns[0].notes.back().midiChannel=2;
        auto changed=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();changed->prepare(before,asset.parent_path(),rate,true,workerPath);reference->prepare(after,asset.parent_path(),rate,true,workerPath);changed->setLoop(loop);reference->setLoop(loop);
        auto *receiver=changed->instrument(0);const auto generation=changed->playbackGeneration();equal(render(*changed,rate/4),render(*reference,rate/4));
        PlaybackCompiler compiler;auto context=changed->playbackCompileContext();check(context.midi && !context.midi->initial.empty(),"Prepared control snapshots not published");auto result=compile(compiler,before,after,context);check(result->update->requiresUnchangedPrefix && result->update->sources.empty(),"Controlled update did not retain its receiver");
        auto missing=context;missing.midi.reset();check(!compilePlaybackChange(before,after,missing),"Unprepared control snapshots accepted");auto altered=after;altered.patterns[0].midiControls[0].value=1;if(kind=="sampler" || kind=="sf2"){auto controls=compilePlaybackChange(before,altered,context);check(compatiblePlaybackDocuments(before,altered) && controls && controls->midiControlMask,"Native control history not compiled for state retarget");}else {auto controls=compilePlaybackChange(before,altered,context);check(!controls || (controls->safeUntil<=changed->position() && changed->queueCompiledPlayback(controls,generation)==PlaybackQueueResult::Unsafe),"Already-played plugin CC history was accepted for publication");}
        auto routed=after;routed.clips[0].channelId="piano";routed.clips[0].sourceOffset=Beat(1,2);check(!compilePlaybackChange(before,routed,context),"Changed control Clip timing accepted");
        check(changed->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"Future MIDI note edit not queued");probe::Allocations allocations;equal(render(*changed,rate*5,&allocations),render(*reference,rate*5));check(allocations.allocations.load()==0 && allocations.deallocations.load()==0,"CC plan adoption/process allocated or destroyed host C++ objects");changed->mainThreadTick();
        check(changed->instrument(0)==receiver && changed->playbackGeneration()==generation && !changed->takePlanRejection() && !changed->playbackUpdatePending(),"Future note update reset its receiver or playback");
        // The prepared snapshots must remain usable after adoption, seek and loops.
        changed->seek(rate/2);reference->seek(rate/2);equal(render(*changed,rate*2),render(*reference,rate*2));changed->stopProcessing();reference->stopProcessing();++cases;std::cout<<"case "<<cases<<" "<<kind<<" rate="<<rate<<" crop="<<crop<<" loop="<<loop<<" seconds="<<std::chrono::duration<double>(std::chrono::steady_clock::now()-caseStart).count()<<std::endl;
    }
    // Native samplers now support live velocity edits (MidiGateTests). Keep
    // the deadline protection on sources without that capability, including
    // both local and isolated plugin processing; SF2 layer reselection is not
    // implemented by scaling an already-started voice.
    for(const auto &kind:workerPath.empty()?std::vector<std::string>{"sf2","vst3"}:std::vector<std::string>{"vst3"}){
        const auto asset=kind=="sf2"?source/"tests/fixtures/calibrated-sine.sf2":plugin;
        auto before=song(kind,asset,false),after=before;after.patterns[0].notes[1].velocity=.3;
        auto engine=std::make_unique<AudioEngine>(),original=std::make_unique<AudioEngine>();engine->prepare(before,asset.parent_path(),48000,true,workerPath);original->prepare(before,asset.parent_path(),48000,true,workerPath);
        auto context=engine->playbackCompileContext();auto late=compilePlaybackChange(before,after,context);check(bool(late),"Late-edit plan not compiled");render(*engine,100000);render(*original,100000);
        check(engine->queueCompiledPlayback(late,context.generation)==PlaybackQueueResult::Unsafe && late,"Unsupported late edit was adopted after its changed note began");equal(render(*engine,10000),render(*original,10000));
    }
    std::cout<<"PASS unchanged-controller future-note updates: "<<cases<<" actual audio comparisons, 3 rates, crop/repeat, loops, seek, stable receiver/generation, host allocation checks and unsafe-history rejection\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
