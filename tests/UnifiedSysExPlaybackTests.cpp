// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/CompiledPluginSysEx.h"
#include "engine/PluginProgramSchedule.h"
#include "engine/PluginProgramPosition.h"
#include "engine/PluginProgramDispatch.h"
#include "engine/ProgramClipReplayPlan.h"
#include "engine/PluginProgramPresetCache.h"
#include "engine/PlaybackCompiler.h"
#include "core/Paths.h"
#include "plugins/PluginHost.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include "instruments/sampler/SampleAsset.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <numbers>
#include <thread>
using namespace cw;
namespace {
void check(bool v,const char *why){if(!v)throw std::runtime_error(why);}
template<class F>void rejects(const char *message,F f){bool ok=false;try{f();}catch(const std::exception &e){ok=std::string(e.what()).find(message)!=std::string::npos;}check(ok,"Expected rejection missing or wrong diagnostic");}
const std::vector<std::uint8_t> prefix{0xf0,0x7d,1,3,0xf7},a{0xf0,0x7d,9,4,0xf7},b{0xf0,0x7d,7,11,0xf7};
double push(unsigned &state,const std::vector<std::uint8_t> &bytes,unsigned cc,unsigned program){unsigned sum=0;for(unsigned i=1;i+1<bytes.size();++i)sum=(33*sum+bytes[i])%16384;sum=(sum+cc*13+program*37)%16384;state=(state*17+sum)%16384;return state/16384.*.05;}
Document document(const std::filesystem::path &path,bool clap,bool late=false){
    auto d=demoDocument();d.bpm=120;d.tempo.clear();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.loopRange=false;
    auto &c=d.channels[0];c.kind=clap?"clap":"vst3";c.asset=pathToUtf8(std::filesystem::absolute(path));c.pluginState.clear();c.preset=0;c.bank=0;
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId="ordered-take";
    p.midiSysEx={{"prefix",Beat(),c.id,prefix,1,Beat()}, {"a",Beat(32,24000),c.id,a,5,Beat(32,24000)}, {"b",Beat(32,24000),c.id,b,7,Beat(32,24000)}};
    auto control=[&](const char *id,unsigned channel,unsigned number,unsigned value,std::uint64_t order,MidiControlKind kind=MidiControlKind::Controller){
        MidiControlEvent e;e.id=id;e.at=Beat(32,24000);e.channelId=c.id;e.midiChannel=channel;e.controller=number;e.value=value;e.kind=kind;e.order=order;e.orderAt=e.at;p.midiControls.push_back(e);};
    control("volume",2,7,91,2);control("program",2,5,0,3,MidiControlKind::ProgramChange);control("second-volume",11,7,81,4);
    if(late)control("late-volume",2,7,17,9);
    for(unsigned lane:{2u,11u}){Note n;n.id="note-"+std::to_string(lane);n.start=Beat(32,24000);n.duration=Beat(100,24000);n.channelId=c.id;n.midiChannel=lane;n.velocity=lane==2?.5:.4;n.pitch.value=lane==2?431:567;n.midiCaptureId=p.midiCaptureId;n.midiOrder=lane==2?6:8;n.midiOrderAt=n.start;p.notes.push_back(n);}
    auto &clip=d.clips[0];clip.start=Beat();clip.length=Beat(256,24000);clip.sourceOffset=Beat();clip.loopLength=clip.length;clip.repeat=false;clip.channelId.clear();return d;
}
std::vector<float> render(std::shared_ptr<const RenderPlan> plan,const Channel &descriptor,double rate,unsigned start,unsigned count,const std::filesystem::path &worker,std::uint32_t *latency=nullptr){
    auto pos=preparePluginProgramPosition(plan,0,descriptor,{},rate,start,worker,512,{},nullptr,true);
    if(latency)*latency=pos->latencyFrames();std::vector<float> result(count*2);std::exception_ptr error;probe::Allocations trace;
    std::thread audio([&]{try{unsigned at=0,part=0;const unsigned sizes[]{1,73,127,19,251};
        while(at<count){const auto n=std::min(count-at,sizes[part++%5]);probe::enter(&trace);const bool ok=pos->render(result.data()+at*2,int(n));probe::leave();
            if(!ok){std::cerr<<pos->instrument().processingErrorReason()<<'\n';throw std::runtime_error("Unified source render failed");}at+=n;}
        pos->stopProcessing();
    }catch(...){probe::leave();error=std::current_exception();pos->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    check(!trace.allocations && !trace.deallocations,"Unified dispatch/SDK render allocated or freed host C++ objects");return result;
}
double expected(unsigned f,unsigned delay,double rate,unsigned programs,bool late=false,unsigned cycles=1){
    unsigned state=0;const auto initial=push(state,prefix,0,0);unsigned old=state,current=state;
    push(old,a,91,0);const auto oldValue=push(old,b,91,0);push(current,a,91,5);const auto currentValue=push(current,b,91,5);
    const double volume=late?17.:91.;const auto constant=3*(volume/127*.1+81./127*.2)+2*5./(programs-1)*3*.001+oldValue+currentValue*2;
    double value=0;const auto source=std::int64_t(f)-delay;
    for(unsigned i=0;i<cycles;++i){auto frame=[&](unsigned at){return std::int64_t(std::llround((i*256.+at)/48000*rate));};
        if(source<frame(0))continue;if(source<frame(32))value+=initial*2;
        else {value+=constant;if(source<frame(132))value+=volume/127*.5*.01+81./127*.4*.02;}
    }return value;
}
void equal(std::span<const float> actual,std::span<const float> reference){check(actual.size()==reference.size(),"Unified output length changed");for(std::size_t i=0;i<actual.size();++i)if(std::abs(actual[i]-reference[i])>2e-6){std::cerr<<"sample "<<i<<" actual="<<actual[i]<<" expected="<<reference[i]<<'\n';throw std::runtime_error("Unified replay differed from reference audio");}}
void defaultEngine(Document d,const std::filesystem::path &worker,const std::filesystem::path &output,unsigned programs,unsigned &loops){
    d.masterGain=1;d.channels[0].gain=1;d.channels[0].pan=0;d.channels[0].mixer=1;d.mixer.assign(9,MixerStrip{});
    auto seed=makePlugin(pathFromUtf8(d.channels[0].asset),48000,0,{});d.channels[0].pluginState=capturePluginState(*seed);
    const auto original=d;AudioEngine engine;engine.prepare(d,std::filesystem::current_path(),48000,true,worker);
    const auto latency=engine.latencyFrames();std::exception_ptr error;probe::Allocations trace;
    auto segment=[&](unsigned start,unsigned count){
        std::thread audio([&]{try{std::array<float,512> out{};unsigned at=0;while(at<count){const auto n=std::min(127u,count-at);
            probe::enter(&trace);engine.process(out.data(),n);probe::leave();check(!engine.takePluginProcessingError(),"Default SysEx engine failed");
            for(unsigned f=0;f<n;++f)for(unsigned c=0;c<2;++c)check(std::abs(out[2*f+c]-Note::velocityPlaybackGain*expected(start+at+f,latency,48000,programs))<2e-6,"Default engine changed unified source audio or mixer gain");at+=n;}engine.stopProcessing();
        }catch(...){probe::leave();error=std::current_exception();engine.stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    };
    segment(0,2048);engine.seek(31);segment(31,1024);
    auto saved=d;engine.captureStates(saved);check(saved==original,"SysEx playback/seek changed editable preset or source events");
    const auto project=output/"project.cwv";saveProject(d,project);check(loadProject(project)==d,"Playable SysEx project round trip changed data");
    const auto midi=output/"source-channels.mid";std::filesystem::remove(midi);MidiExportReport midiReport;exportMidi(d,midi,&midiReport);check(midiReport.completed && midiReport.sourceChannelsPreserved && midiReport.notes==2,"Playable SysEx project MIDI export failed");
    const auto wav=output/("engine-"+std::to_string(programs)+(worker.empty()?"-native.wav":"-isolated.wav"));std::filesystem::remove(wav);
    check(!exportWav(d,std::filesystem::current_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker),"Fixed SysEx WAV unexpectedly reached automatic tail cap");
    SF_INFO info{};auto *file=sf_open(wav.string().c_str(),SFM_READ,&info);check(file && info.frames==256 && info.channels==2,"SysEx WAV musical length changed");
    std::vector<float> pcm(512);const auto read=sf_readf_float(file,pcm.data(),256);sf_close(file);check(read==256,"Incomplete SysEx WAV");
    for(unsigned f=0;f<256;++f)for(unsigned c=0;c<2;++c)check(std::abs(pcm[2*f+c]-Note::velocityPlaybackGain*expected(f,0,48000,programs))<2e-6,"WAV and default engine musical content disagree");
    constexpr unsigned loopStart=128,loopEnd=4096,loopLength=loopEnd-loopStart;
    auto loop=d;loop.loopRange=true;loop.loopStart=Beat(loopStart,24000);loop.loopEnd=Beat(loopEnd,24000);engine.setLoop(true);engine.prepare(loop,std::filesystem::current_path(),48000,true,worker);
    const auto loopLatency=engine.latencyFrames();
    check(loopLatency<loopLength,"SysEx test loop must exceed its latency window");
    std::atomic<bool> done=false;std::thread audio([&]{try{std::array<float,512> out{};std::uint64_t previous=0,rendered=0,drained=0;unsigned passed=0;
        while(passed<4){const auto at=engine.position();if(at<previous){++passed;++loops;}previous=at;
            probe::enter(&trace);engine.process(out.data(),127);probe::leave();check(!engine.takePluginProcessingError(),"SysEx transport loop source pool failed");
            for(unsigned f=0;f<127;++f){
                const auto absolute=rendered+f;
                // Delay the continuous stream before mapping it back into the
                // loop. The first delayed frames after a wrap belong to the
                // outgoing receiver, not the pre-roll of the incoming one.
                const auto inputFrame=absolute>=loopLatency?absolute-loopLatency:0;
                const auto source=inputFrame<loopEnd?inputFrame:loopStart+(inputFrame-loopEnd)%loopLength;
                const auto value=absolute<loopLatency?0.:Note::velocityPlaybackGain*expected(unsigned(source),0,48000,programs);
                if(absolute>=loopEnd && (absolute-loopEnd)%loopLength<loopLatency)++drained;
                for(unsigned c=0;c<2;++c)if(std::abs(out[2*f+c]-value)>=2e-6){
                    std::cerr<<"SysEx loop frame="<<absolute<<" source="<<source<<" latency="<<loopLatency
                             <<" isolated="<<!worker.empty()<<" actual="<<out[2*f+c]<<" expected="<<value<<'\n';
                    throw std::runtime_error("SysEx loop handoff lost replay/bridge history");
                }
            }
            rendered+=127;
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        check(drained>=std::uint64_t(loopLatency)*3,"SysEx loop did not compare three full outgoing latency windows");
        engine.stopProcessing();
    }catch(...){probe::leave();error=std::current_exception();engine.stopProcessing();}done=true;});
    while(!done.load()){engine.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}audio.join();if(error){std::cerr<<"loop reason: "<<engine.processingErrorReason()<<" / "<<engine.renderInstrument(0)->processingErrorReason()<<'\n';std::rethrow_exception(error);}
    check(!trace.allocations && !trace.deallocations,"Default engine/loop allocated or deleted host C++ objects");
}
void liveNoteUpdate(const std::filesystem::path &path,bool clap,const std::filesystem::path &worker,unsigned mode){
    auto before=document(path,clap);auto &pattern=before.patterns[0];
    auto future=pattern.notes.front();future.id="future-edit";future.start=Beat(160,24000);future.duration=Beat(48,24000);
    future.pitch.value=600;future.velocity=.2;future.midiOrder=10;future.midiOrderAt=future.start;pattern.notes.push_back(future);
    pattern.midiSysEx.push_back({"future-command",future.start,before.channels[0].id,a,9,future.start});
    if(mode==1){before.clips[0].sourceOffset=Beat(16,24000);before.clips[0].length=Beat(240,24000);}
    if(mode==2){before.clips[0].repeat=true;before.clips[0].length=Beat(512,24000);}
    before.masterGain=1;before.channels[0].gain=1;before.channels[0].pan=0;before.channels[0].mixer=1;before.mixer.assign(9,MixerStrip{});
    auto after=before;
    const bool packetEdit=mode>=3;
    if(mode==3) {
        auto &event=after.patterns[0].midiSysEx.back();
        event.at=Beat(104,24000);
        event.order=0;
        event.orderAt={};
    } else if(mode==4)after.patterns[0].midiSysEx.pop_back();
    else {
        after.patterns[0].notes.back().pitch.value=564.707394928;
        after.patterns[0].notes.back().velocity=.9;
    }
    check(compatiblePlaybackDocuments(before,after),"Future edit rejected by SysEx graph");
    auto oldPlan=std::make_shared<RenderPlan>(compilePlayback(before,48000));
    auto newPlan=std::make_shared<RenderPlan>(compilePlayback(after,48000));
    if(packetEdit){
        check(onlyMidiEventsAndPluginRoutesChanged(before,after),"Packet edit lost the audio receipt");
        const auto patch=preparePluginProgramPlanPatch(*oldPlan,newPlan,0,&before.channels[0],48000,{});
        check(patch && patch->safeUntil==(mode==3?104:160),"Moved or deleted SysEx has the wrong deadline");
    }else check(bool(preparePluginProgramPlanPatch(*oldPlan,newPlan,0)),"Equivalent SysEx payload ownership prevented future note patch");
    for(unsigned field=0;field<9;++field){
        auto broken=std::make_shared<RenderPlan>(*newPlan);auto commands=std::make_shared<CompiledPluginSysEx>(*newPlan->pluginSysEx);broken->pluginSysEx=commands;
        if(field==0)commands->timeline.sources[0].bytes[2]^=1;
        if(field==1)++commands->timeline.sources[0].captureOrder;
        if(field==2)commands->timeline.sources[0].beat+=.001;
        if(field==3)++commands->timeline.contexts[0].prefixCount;
        if(field==4)commands->bindings[0].context^=1;
        if(field==5)++commands->timeline.events[0].frame;
        if(field==6)commands->timeline.sources[0].captureId+="other";
        if(field==7)commands->wireExport=true;
        if(field==8){auto ref=std::find_if(broken->pluginDispatch.begin(),broken->pluginDispatch.end(),[](const auto &r){return r.sysEx;});check(ref!=broken->pluginDispatch.end(),"Missing SysEx dispatch guard fixture");ref->index=SIZE_MAX;}
        check(!preparePluginProgramPlanPatch(*oldPlan,broken,0),"Changed or malformed opaque command identity reused live DSP");
    }
    auto changed=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
    changed->prepare(before,std::filesystem::current_path(),48000,true,worker);reference->prepare(after,std::filesystem::current_path(),48000,true,worker);
    auto *identity=changed->renderInstrument(0);const auto generation=changed->playbackGeneration();
    probe::Allocations trace;std::size_t compared=0;
    auto compare=[&](unsigned frames){std::exception_ptr failure;std::thread audio([&]{try{
        std::array<float,512> actual{},expected{};unsigned at=0;
        while(at<frames){const auto n=std::min(73u,frames-at);
            probe::enter(&trace);changed->process(actual.data(),n);probe::leave();reference->process(expected.data(),n);
            check(!changed->takePluginProcessingError() && !reference->takePluginProcessingError(),"Live SysEx note update processing failed");
            for(unsigned i=0;i<n*2;++i){check(std::abs(actual[i]-expected[i])<3e-6,"Live SysEx update changed past voices, command order or future note audio");++compared;}at+=n;
        }changed->stopProcessing();reference->stopProcessing();
    }catch(...){probe::leave();failure=std::current_exception();changed->stopProcessing();reference->stopProcessing();}});audio.join();if(failure)std::rethrow_exception(failure);};
    compare(64);PlaybackCompiler compiler;
    auto queue=[&](const Document &old,const Document &next){
        const auto context=changed->playbackCompileContext();const auto ticket=compiler.submit(std::make_shared<const Document>(old),std::make_shared<const Document>(next),context);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
        for(;;){if(auto result=compiler.take();result && result->ticket==ticket){
            check(result->error.empty() && result->update && result->compilerThread!=std::this_thread::get_id(),"SysEx future note was not compiled on worker");
            check(changed->queueCompiledPlayback(result->update,result->generation)==PlaybackQueueResult::Queued,"SysEx future note was not queued");break;}
            check(std::chrono::steady_clock::now()<deadline,"SysEx note compiler timed out");std::this_thread::yield();}
    };
    queue(before,after);compare(8);changed->mainThreadTick();
    queue(after,before);compare(8);changed->mainThreadTick();
    queue(before,after);compare(2048);changed->mainThreadTick();
    check(changed->renderInstrument(0)==identity && changed->playbackGeneration()==generation && !changed->takePlanRejection() && !changed->playbackUpdatePending(),
          "SysEx note update replaced DSP, reset transport or failed adoption");
    check(!trace.allocations && !trace.deallocations,"Live SysEx plan swap/render allocated or freed host storage");
    // Historical edits still require reconstruction. Never turn an opaque
    // command change into a supposedly note-only hot update.
    auto altered=after;altered.patterns[0].midiSysEx[0].bytes[2]^=1;
    check(!compatiblePlaybackDocuments(after,altered),"Changed SysEx payload admitted as note-only update");
    altered=after;altered.clips[0].sourceOffset=Beat(1,24000);
    check(!compatiblePlaybackDocuments(after,altered),"Changed SysEx Clip history admitted as note-only update");
    altered=after;altered.patterns[0].notes[0].velocity=.1;
    const auto context=changed->playbackCompileContext();auto late=compilePlaybackChange(after,altered,context);
    check(late && changed->queueCompiledPlayback(late,context.generation)==PlaybackQueueResult::Unsafe,
          "Historical SysEx voice edit bypassed safe-prefix deadline");compare(64);
    if(packetEdit){
        altered=after;
        auto &past=altered.patterns[0].midiSysEx.front();
        past.at=Beat(17,24000);past.order=0;past.orderAt={};
        const auto current=changed->playbackCompileContext();
        auto stale=compilePlaybackChange(after,altered,current);
        check(!stale || changed->queueCompiledPlayback(stale,current.generation)==PlaybackQueueResult::Unsafe,
              "Moving a delivered SysEx packet replayed its side effects");
        compare(64);
    }
    std::cout<<"LIVE_SYSEX_NOTE clap="<<clap<<" remote="<<!worker.empty()<<" mode="<<mode<<" independentSamples="<<compared<<" undoRedo=1 sameDsp=1 hotNewDelete=0\n";
}
void cacheValidation(const std::filesystem::path &path,const std::filesystem::path &output,bool clap){
    auto d=document(path,clap);auto plan=compilePlayback(d,48000);
    auto r=std::find_if(plan.pluginProgramReceivers.begin(),plan.pluginProgramReceivers.end(),[](const auto &r){return r.event!=SIZE_MAX;});check(r!=plan.pluginProgramReceivers.end(),"Cache fixture missing preset epoch");
    auto job=compilePluginProgramPreparation(plan,std::size_t(r-plan.pluginProgramReceivers.begin()),d.channels[0],{},48000);
    PluginProgramPresetCache cache;const auto first=cache.get(job);auto renamed=job;renamed.key^=1;
    check(cache.get(renamed)==first && cache.hits()==1 && cache.preparations()==1,"Cache confused receiver lifetime with exact source content");
    auto edited=job;std::get<PluginPresetSysEx>(edited.controls[0]).bytes[2]^=1;auto second=cache.get(edited);
    check(second->state!=first->state && cache.preparations()==2,"Changed SysEx payload reused stale native preset");
    std::stop_source stop;stop.request_stop();rejects("cancelled",[&]{cache.get(job,stop.get_token());});
    bool wrongOwner=false;std::thread other([&]{try{cache.get(job);}catch(const std::logic_error &){wrongOwner=true;}});other.join();check(wrongOwner,"Cache admitted SDK preparation on another owner thread");
    cache.clear();check(cache.payloadBytes()==0,"Clearing cache retained payload budget");
    PluginProgramPresetCache one(64*1024*1024,1);one.get(job);one.get(edited);one.get(job);check(one.preparations()==3 && !one.hits(),"Bounded cache did not evict old content");
    PluginProgramPresetCache tiny(1,1);tiny.get(job);tiny.get(job);check(!tiny.payloadBytes() && tiny.preparations()==2,"Oversized cache entry exceeded payload capacity");
    // Own test copies only. VST3 loader and cache must resolve the same bundle binary.
    const auto module=clap?output/"cache-copy.clap":output/"cache-bundle.vst3"/"Contents"/"x86_64-win"/"module.vst3";
    std::filesystem::create_directories(module.parent_path());std::filesystem::copy_file(path,module,std::filesystem::copy_options::overwrite_existing);
    job.plugin=clap?module:output/"cache-bundle.vst3";PluginProgramPresetCache files;files.get(job);check(files.get(job) && files.hits()==1,"Regular/bundle module was not cached");
    std::filesystem::last_write_time(module,std::filesystem::last_write_time(module)+std::chrono::seconds(2));files.get(job);
    check(files.preparations()==2,"Changed bundle/module identity did not invalidate cached state");
}

std::vector<std::uint8_t> singleVoiceDump(unsigned coarse){
    const std::array<std::uint8_t,6> header{0xf0,0x43,0,0,1,27};
    std::vector<std::uint8_t> bytes(header.begin(),header.end());
    bytes.resize(163);
    auto *voice=bytes.data()+header.size();
    for(unsigned op=0;op<6;++op){
        auto *data=voice+op*21;
        std::fill_n(data,4,99); // envelope rates
        std::fill_n(data+4,3,99); // sustained envelope levels
        data[16]=op==5?99:0; // a single carrier in algorithm 32
        data[18]=std::uint8_t(coarse);
        data[20]=7;
    }
    std::fill_n(voice+126,4,99);
    std::fill_n(voice+130,4,50); // neutral pitch envelope
    voice[134]=31;
    voice[136]=1;
    voice[144]=24;
    constexpr std::string_view name="CW Sine   ";
    std::copy(name.begin(),name.end(),voice+145);
    unsigned sum=0;
    for(unsigned i=0;i<155;++i)sum+=voice[i];
    voice[155]=std::uint8_t((128-(sum&127))&127);
    voice[156]=0xf7;
    return bytes;
}
double toneLevel(std::span<const float> pcm,unsigned first,unsigned last,double hz){
    double real=0,imaginary=0;
    for(auto frame=first;frame<last;++frame){
        const auto phase=2*std::numbers::pi*hz*frame/48000.;
        const auto sample=double(pcm[2*frame]);
        check(std::isfinite(sample),"Dexed single-voice render produced nonfinite audio");
        real+=sample*std::cos(phase);
        imaginary+=sample*std::sin(phase);
    }
    return 2*std::hypot(real,imaginary)/(last-first);
}
void verifyDexedSingleVoice(const std::filesystem::path &plugin,const std::filesystem::path &worker,
                           const std::filesystem::path &output){
    const bool clap=plugin.extension()==".clap";
    auto d=demoDocument();
    d.bpm=120;d.tempo.clear();d.masterGain=1;d.loopRange=false;d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);
    auto &channel=d.channels[0];
    channel.kind=clap?"clap":"vst3";
    channel.asset=pathToUtf8(plugin);
    channel.pluginState.clear();channel.gain=1;channel.pan=0;
    auto &pattern=d.patterns[0];
    pattern.notes.clear();pattern.midiControls.clear();
    pattern.midiSysEx={{"sine",Beat(1,8),channel.id,singleVoiceDump(1),0,{}},
                       {"octave",Beat(9,8),channel.id,singleVoiceDump(2),0,{}}};
    for(unsigned i=0;i<2;++i){
        Note note;
        note.id=i?"octave-note":"sine-note";
        note.channelId=channel.id;
        note.start=Beat(1+2*i,2);
        note.duration=Beat(1,2);
        note.pitch={PitchBinding::AbsoluteHz,440,{}};
        note.velocity=.8;
        note.midiChannel=0;
        pattern.notes.push_back(note);
    }
    auto &clip=d.clips[0];
    clip.start=Beat{};clip.length=Beat(2);clip.sourceOffset=Beat{};clip.repeat=false;clip.channelId.clear();
    const auto label=std::string(clap?"clap":"vst3")+(worker.empty()?"-direct":"-isolated");
    const auto project=output/(label+".cwv");
    saveProject(d,project);
    const auto reopened=loadProject(project);
    check(reopened==d,"Dexed single-voice SysEx changed after reopening");
    const auto render=[&](const Document &document,const std::string &suffix){
        const auto wave=output/(label+suffix+".wav");
        check(!exportWav(document,output,wave,48000,nullptr,0,WavEncoding::Float32,false,
              -96,.25,nullptr,worker),"Dexed single-voice WAV reached automatic tail cap");
        return SampleAsset::load(wave).stereo;
    };
    const auto whole=render(reopened,"-whole");
    check(whole.size()==96000,"Unexpected Dexed whole project length");
    const auto firstFundamental=toneLevel(whole,14400,21600,440);
    const auto firstOctave=toneLevel(whole,14400,21600,880);
    const auto secondFundamental=toneLevel(whole,38400,45600,440);
    const auto secondOctave=toneLevel(whole,38400,45600,880);
    std::cout<<"DEXED_SINGLE_VOICE mode="<<label<<" first440="<<firstFundamental<<" first880="<<firstOctave
             <<" second440="<<secondFundamental<<" second880="<<secondOctave<<std::endl;
    check(firstFundamental>1e-4 && firstFundamental>firstOctave*8 &&
          secondOctave>1e-4 && secondOctave>secondFundamental*8,
          "Dexed did not apply both single-voice SysEx messages");
    auto trimmed=reopened;
    trimmed.clips[0].sourceOffset=Beat(3,2);
    trimmed.clips[0].length=Beat(1,2);
    const auto cut=render(trimmed,"-trim");
    check(cut.size()==24000,"Unexpected Dexed trimmed project length");
    const auto cutFundamental=toneLevel(cut,2400,9600,440);
    const auto cutOctave=toneLevel(cut,2400,9600,880);
    check(cutOctave>1e-4 && cutOctave>cutFundamental*8,"Dexed trim lost the single-voice SysEx history");
    const auto midi=output/(label+".mid");
    MidiExportReport report;
    exportMidi(reopened,midi,&report);
    check(report.completed && report.sourceChannelsPreserved && report.notes==2,
          "Dexed single-voice SysEx MIDI export failed");
    std::cout<<"PASS DEXED_SINGLE_VOICE mode="<<label<<" trim440="<<cutFundamental
             <<" trim880="<<cutOctave<<std::endl;
}
}
int main(int argc,char **argv){try{
    if(argc==6 && std::string_view(argv[5])=="dexed-single-voice"){
        const auto root=std::filesystem::absolute(argv[4]);
        std::filesystem::create_directories(root);
        const auto worker=std::filesystem::absolute(argv[1]);
        for(const auto index:{2,3})
            for(const auto &runner:{std::filesystem::path{},worker})
                verifyDexedSingleVoice(std::filesystem::absolute(argv[index]),runner,root);
        return 0;
    }
    check(argc==5,"Expected application, state CLAP/VST3 fixtures and output folder");unsigned samples=0,positions=0,trimmed=0,repeats=0,loops=0;
    const auto output=std::filesystem::absolute(argv[4]);std::filesystem::create_directories(output);
    for(unsigned kind=0;kind<2;++kind)for(bool remote:{false,true})for(unsigned mode=0;mode<5;++mode)
        liveNoteUpdate(std::filesystem::absolute(argv[kind+2]),kind==0,remote?std::filesystem::absolute(argv[1]):std::filesystem::path{},mode);
    for(unsigned kind=0;kind<2;++kind)for(bool remote:{false,true})for(double rate:{48000.,44100.}){
        const auto worker=remote?std::filesystem::path(argv[1]):std::filesystem::path{};
        auto d=document(argv[kind+2],kind==0);const auto original=d;const auto descriptor=d.channels[0];
        auto plan=std::make_shared<RenderPlan>(compilePluginSysExPlayback(d,rate));check(d==original,"Unified compilation modified source document");
        check(plan->pluginSysEx && plan->pluginSysEx->timeline.events.size()==3,"SysEx events lost from unified plan");
        const auto onset=std::uint64_t(std::llround(32./48000*rate));std::vector<std::string> order;
        for(const auto &r:plan->pluginDispatch)if(r.frame==onset){
            if(r.sysEx)order.push_back(plan->pluginSysEx->timeline.sources[plan->pluginSysEx->timeline.events[r.index].source].id);
            else if(r.midi && plan->midiEvents[r.index].kind==0)order.push_back(d.patterns[0].midiControls[plan->midiEvents[r.index].sourceIndex].id);
            else if(!r.midi && plan->events[r.index].on && !plan->events[r.index].pitch && !plan->events[r.index].expression)order.push_back("note-"+std::to_string(plan->events[r.index].midi.channel));
        }
        if(order!=std::vector<std::string>{"volume","program","second-volume","a","note-2","b","note-11"}){for(const auto &name:order)std::cerr<<name<<' ';std::cerr<<'\n';throw std::runtime_error("Unified source capture order changed across MIDI lanes");}
        check(std::any_of(plan->events.begin(),plan->events.end(),[](const auto &e){return e.on && !e.pitch && e.hz==431;}),"Unified pipeline quantized continuous pitch");
        d=Document{};std::uint32_t delay=0;const auto golden=render(plan,descriptor,rate,0,2048,worker,&delay);
        for(unsigned f=0;f<2048;++f)for(unsigned c=0;c<2;++c){const auto value=expected(f,delay,rate,kind?8:128);if(std::abs(golden[2*f+c]-value)>2e-6){std::cerr<<"kind="<<kind<<" remote="<<remote<<" rate="<<rate<<" frame="<<f<<" delay="<<delay<<" actual="<<golden[2*f+c]<<" expected="<<value<<'\n';throw std::runtime_error("Unified SDK audio disagrees with independent control/state oracle");}++samples;}
        for(unsigned start:{1u,31u,129u}){auto seek=render(plan,descriptor,rate,start,1024,worker);equal(seek,std::span(golden).subspan(start*2,2048));++positions;}
        if(rate==48000){
            auto cut=original;cut.clips[0].sourceOffset=Beat(16,24000);cut.clips[0].length=Beat(240,24000);
            auto cutPlan=compilePluginSysExPlayback(cut,rate);rejects("full pre-trim replay",[&]{prepareForwardPluginProgramInstrument(cutPlan,0,descriptor,{},rate,worker,512,true);});
            const auto replay=compileProgramClipReplayPlan(cut,cutPlan,rate);check(replay.prefixFrames==32,"Trim origin padding changed");
            auto cutAudio=render(replay.plan,descriptor,rate,unsigned(replay.prefixFrames),1024,worker);
            std::vector<float> cutReference(golden.begin()+32,golden.begin()+32+2048);
            // Raw source output retains device/plugin latency. The Clip gate
            // discards delayed audio originating before the visible window;
            // the outer mixer, not this source position, removes that latency.
            std::fill_n(cutReference.begin(),std::min<std::size_t>(cutReference.size(),delay*2),0.f);
            equal(cutAudio,cutReference);++trimmed;
            auto loop=original;loop.clips[0].repeat=true;loop.clips[0].length=Beat(512,24000);
            auto loopPlan=std::make_shared<RenderPlan>(compilePluginSysExPlayback(loop,rate));auto repeated=render(loopPlan,descriptor,rate,0,2048,worker);
            for(unsigned f=0;f<2048;++f)for(unsigned c=0;c<2;++c)check(std::abs(repeated[2*f+c]-expected(f,delay,rate,kind?8:128,false,2))<2e-6,"Repeated SysEx Clip reused state or wrong runtime context");++repeats;
            defaultEngine(original,worker,output,kind?8:128,loops);
            if(!remote)cacheValidation(std::filesystem::absolute(argv[kind+2]),output,kind==0);
        }
        auto only=original;only.patterns[0].notes.clear();only.patterns[0].midiControls.clear();
        auto onlyPlan=std::make_shared<RenderPlan>(compilePluginSysExPlayback(only,rate));check(onlyPlan->pluginProgramReceivers.size()==1,"SysEx-only Clip has no canonical receiver");
        auto onlyAudio=render(onlyPlan,descriptor,rate,0,1024,worker);unsigned state=0;const auto pv=push(state,prefix,0,0);push(state,a,0,0);const auto endValue=push(state,b,0,0);
        for(unsigned f=0;f<1024;++f){const auto source=std::int64_t(f)-delay;const double value=source<0?0:source<std::int64_t(onset)?pv:endValue;check(std::abs(onlyAudio[f*2]-value)<2e-6,"SysEx-only canonical receiver changed complete payload/audio");}
    }
    {
        auto d=document(argv[2],true,true);auto plan=std::make_shared<RenderPlan>(compilePluginSysExPlayback(d,48000));auto output=render(plan,d.channels[0],48000,0,1024,{});
        for(unsigned f=0;f<1024;++f)check(std::abs(output[2*f]-expected(f,0,48000,128,true))<2e-6,"Ordered CLAP input rejected or reordered late controller");
        d.channels[0].kind="vst3";d.channels[0].asset=pathToUtf8(std::filesystem::absolute(argv[3]));rejects("same sample",[&]{compilePluginSysExPlayback(d,48000);});
        d=document(argv[2],true);d.patterns[0].midiSysEx[1].order=0;d.patterns[0].midiSysEx[1].orderAt=Beat();rejects("Ambiguous mixed",[&]{compilePluginSysExPlayback(d,48000);});
        d=document(argv[2],true);d.channels[0].kind="sampler";rejects("does not support project SysEx",[&]{compilePluginSysExPlayback(d,48000);});
    }
    std::cout<<"PASS default/unified SysEx/CC/Program/note capture order and "<<samples<<" independent oracle samples, "<<positions<<" source positions, "<<trimmed<<" trimmed histories, "<<repeats<<" repeated Clip contexts, "<<loops<<" transport handoffs, WAV/MIDI and project round trip; CLAP/VST3 native/isolated at 48/44.1 kHz; host new=0 delete=0; unrepresentable mapped same-sample order rejected\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
