// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginInputState.h"
#include "plugins/PluginHost.h"
#include "engine/AudioEngine.h"
#include "engine/PluginProgramPreparation.h"
#include "engine/PluginProgramPosition.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <numbers>
#include <chrono>
#include <thread>
#include <iostream>
using namespace cw;
static void check(bool b,const char *why){if(!b)throw std::runtime_error(why);}
template<class F>static void rejects(F f){bool rejected=false;try{f();}catch(const std::exception &){rejected=true;}check(rejected,"Invalid initial timeline input accepted");}
static Document document(const std::filesystem::path &path,bool clap){
    auto seed=makePlugin(path,48000,0,{});seed->setOfflineRender(true);
    for(unsigned source:{2u,11u})check(seed->sendMidiCC({source,7,127}),"Seed controller rejected");
    std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.automation.clear();d.tempo.clear();d.bpm=120;d.loopRange=false;d.masterGain=1;d.mixer.assign(1,MixerStrip{});
    auto &c=d.channels[0];c.asset=pathToUtf8(path);c.kind=clap?"clap":"vst3";c.preset=0;c.mixer=0;c.gain=1;c.pan=0;c.pluginState=capturePluginState(*seed);c.pluginOutputRoutes.clear();
    PluginInputContinuation initial{c.pluginState,{PluginPresetParameter{clap?0u:1002u,.5},MidiProgramMessage{2,clap?127u:7u},PluginPresetParameter{clap?0u:1002u,.4},MidiProgramMessage{11,clap?64u:3u}}};
    if(clap)initial.controls.emplace_back(MidiCCMessage{11,64,127}); // Fixture deliberately omits this gate from native preset state.
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId="initial-timeline-capture";p.pluginInputStates={savePluginInputState(c,initial)};
    for(unsigned i=0;i<3;++i){Note n;n.id="initial-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=i?11:2;n.start=Beat(i==2?128:0,24000);n.duration=Beat(i==2?128:256,24000);n.velocity=1;n.pitch={PitchBinding::AbsoluteHz,i==0?431.:i==1?567.:761.25,{}};p.notes.push_back(n);}
    MidiControlEvent cc;cc.id="initial-followup-cc";cc.at=Beat(64,24000);cc.orderAt=cc.at;cc.order=1;cc.channelId=c.id;cc.midiChannel=2;cc.controller=7;cc.value=90;p.midiControls.push_back(cc);
    auto program=cc;program.id="initial-followup-program";program.at=Beat(128,24000);program.orderAt=program.at;program.order=2;program.midiChannel=11;program.controller=clap?32:2;program.value=0;program.kind=MidiControlKind::ProgramChange;p.midiControls.push_back(program);
    if(clap){auto up=cc;up.id="initial-pedal-up";up.at=Beat(300,24000);up.orderAt=up.at;up.order=3;up.midiChannel=11;up.controller=64;up.value=0;p.midiControls.push_back(up);}
    auto &clip=d.clips[0];clip.start=Beat{};clip.sourceOffset=Beat{};clip.length=Beat(512,24000);clip.channelId.clear();clip.repeat=false;
    // A delayed seek can lie past the sounding Clip while still inside the
    // arrangement. Keep a silent extent so seek is not clamped to Clip end.
    Pattern silence;silence.id="initial-silent-pattern";silence.name="Silent extent";
    Clip extent;extent.id="initial-silent-clip";extent.patternId=silence.id;extent.length=Beat(2048,24000);
    d.patterns.push_back(std::move(silence));d.clips.push_back(std::move(extent));return d;
}
// Independent fixture formulas: distinct selected source groups survive a
// later Program, and the cross-source CC reaches every active SDK receiver.
static double wave(int t,bool clap){
    if(t<0)return 0;
    const double volume=t<64?1:90./127;
    if(clap){
        auto note=[&](int start,double hz,double amplitude,double phase,int end){if(t<start || t>=end+64)return 0.;return amplitude*(t<end?1:(end+64-t)/64.)*std::sin(2*std::numbers::pi*hz*(t-start)/48000.+phase);};
        return note(0,431,.02*volume*.4*3,2*std::numbers::pi*.6,256)+
            note(0,567,.02*(1+2*64./127),0,300)+note(128,761.25,.02*(1+2*32./127),0,300);
    }
    const double cc=t<64?.4:90./127;
    const double first=.1*cc+.2+.003+.007*.42+(t<256?.01*cc:0);
    const double second=.1*cc+.2+.003+.012*(3./7)+.007*(.4*3./7+.11)+(t<256?.02:0);
    const double third=.1*cc+.2+.003+.012*(2./7)+.007*(.4*2./7+.11)+(t<256?.02:0);
    // Foreign mapped CC makes the old receiver's gate conservative; it stays
    // alive until Clip end. This test's music window ends before that boundary.
    return first+second+(t>=128?third:0);
}
static void timedProgramRemap(const std::filesystem::path &path,const std::filesystem::path &root,
                              const std::filesystem::path &host){
    Document d;
    d.bpm=120;d.masterGain=1;d.loopRange=false;
    auto &channel=d.channels.front();
    channel.kind="vst3";channel.asset=pathToUtf8(path);
    d.clips.front().length=Beat(4);
    auto &pattern=d.patterns.front();
    pattern.midiCaptureId="captured-remap";
    auto add=[&](MidiControlKind kind,unsigned controller,unsigned value,unsigned order){
        auto &e=pattern.midiControls.emplace_back();
        e.id=newId();e.channelId=channel.id;e.midiChannel=2;e.kind=kind;e.controller=controller;e.value=value;
        e.at=Beat(1);e.orderAt=e.at;e.order=order;
    };
    // Storage order intentionally differs from the recorded order.
    add(MidiControlKind::Controller,7,91,3);
    add(MidiControlKind::ProgramChange,6,0,1);
    add(MidiControlKind::Controller,7,45,2);
    auto &note=pattern.notes.emplace_back();
    note.id=newId();note.channelId=channel.id;note.midiChannel=2;note.start=Beat(1);note.duration=Beat(2);
    note.velocity=1;note.pitch={PitchBinding::AbsoluteHz,431};note.midiCaptureId=pattern.midiCaptureId;
    note.midiOrder=4;note.midiOrderAt=note.start;
    const auto file=root/"captured-program-remap.cwv";
    saveProject(d,file);
    const auto reopened=loadProject(file);
    check(reopened==d,"Program remap capture changed during save/reopen");
    for(bool isolated:{false,true}){
        const auto worker=isolated?host:std::filesystem::path{};
        const auto sound=[&](const Document &project,unsigned seek,unsigned measure,double expected){
            expected*=Note::velocityPlaybackGain;
        auto engine=std::make_unique<AudioEngine>();
            engine->setLoop(false);
            engine->prepare(project,root,48000,true,worker,512);
            if(seek)engine->seek(seek);
            std::array<float,512> pcm{};
            auto remaining=measure-seek+engine->latencyFrames();
            while(remaining){
                const auto count=std::min(remaining,256u);
                engine->process(pcm.data(),count);
                remaining-=count;
            }
            engine->process(pcm.data(),256);
            check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequests(),
                  "Captured Program and CC could not play after the mapping change");
            std::cout<<"CAPTURED_PROGRAM_REMAP isolated="<<isolated<<" seek="<<seek
                     <<" measure="<<measure<<" actual="<<pcm.back()<<" expected="<<expected<<std::endl;
            for(const auto value:pcm)
                check(std::abs(value-expected)<3e-7,"Captured CC used an obsolete assignment or order");
        };
        constexpr auto mapped=.2*91/127.+.003*6/7.;
        sound(reopened,0,27000,mapped);
        sound(reopened,25500,27000,mapped);
        auto cropped=reopened;cropped.clips.front().sourceOffset=Beat(17,16);
        sound(cropped,0,1500,mapped);
        auto restart=reopened;restart.patterns.front().midiControls[1].controller=5;
        sound(restart,0,27000,.11*91/127.+.003*5/7.);
    }
}

int main(int argc,char **argv){try{
    check(argc==6 || (argc==7 && std::string(argv[6])=="--metadata-only"),"Application, reset CLAP, opaque VST3, output directory, rescan VST3 and optional --metadata-only required");
    const bool metadataOnly=argc==7;
    const auto root=std::filesystem::absolute(argv[4]);std::filesystem::create_directories(root);unsigned cases=0;std::size_t samples=0;double maximum=0;
    if(metadataOnly)timedProgramRemap(std::filesystem::absolute(argv[5]),root,std::filesystem::absolute(argv[1]));
    for(unsigned kind=0;kind<(metadataOnly?0u:2u);++kind)for(bool isolated:{false,true})for(unsigned mode=0;mode<3;++mode){
        const bool clap=kind==0;if(!clap && mode==2)continue;
        auto d=document(std::filesystem::absolute(argv[2+kind]),clap);auto &clip=d.clips[0];
        if(mode==1){clip.sourceOffset=Beat(100,24000);clip.start=Beat(50,24000);clip.length=Beat(412,24000);}
        if(mode==2){clip.repeat=true;clip.loopLength=Beat(512,24000);clip.length=Beat(1024,24000);}
        const auto file=root/("timeline-"+std::to_string(kind)+"-"+std::to_string(isolated)+"-"+std::to_string(mode)+".cwv");saveProject(d,file);d=loadProject(file);const auto original=d;
        const auto plan=compilePlayback(d,48000);check(!plan.pluginProgramReceivers.empty(),"Initial timeline did not own receivers");
        std::shared_ptr<const RenderPlan::PluginProgramInput> shared;
        for(std::size_t i=0;i<plan.pluginProgramReceivers.size();++i){const auto &r=plan.pluginProgramReceivers[i];const auto &h=plan.pluginProgramHistories[r.history];check(bool(h.input),"Initial history omitted from receiver source");
            if(shared)check(shared==h.input,"Source-channel histories copied the same opaque root");else shared=h.input;
            const auto job=compilePluginProgramPreparation(plan,i,d.channels[0],root,48000);
            if(r.event==SIZE_MAX){check(job.controls.size()==(r.address.channel==2?3:4)+unsigned(clap),"Initial receiver retained a later foreign Program or omitted its prefix");}
            else check(job.controls.size()==6+unsigned(clap) && std::get<MidiCCMessage>(job.controls[4+unsigned(clap)]).value==90 && std::get<MidiProgramMessage>(job.controls.back()).program==unsigned(clap?32:2),"Future Program omitted global initial/timed history");
        }
        auto equal=std::make_shared<RenderPlan>(compilePlayback(d,48000));check(bool(preparePluginProgramPlanPatch(plan,equal,0)),"Content-equal initial history prevented a note-only update");
        auto altered=d;altered.patterns[0].pluginInputStates[0].controls[2].value=.3;check(!preparePluginProgramPlanPatch(plan,std::make_shared<RenderPlan>(compilePlayback(altered,48000)),0),"Changed initial parameters reused stale prepared sound");
        altered=d;auto &later=altered.patterns[0].midiControls;later[0].at=Beat(256,24000);later[0].orderAt=later[0].at;std::swap(later[0],later[1]);
        const auto laterPlan=compilePlayback(altered,48000);
        for(std::size_t i=0;i<laterPlan.pluginProgramReceivers.size();++i)if(laterPlan.pluginProgramReceivers[i].event!=SIZE_MAX)
            check(compilePluginProgramPreparation(laterPlan,i,altered.channels[0],root,48000).controls.size()==5+unsigned(clap),"Future control entered an earlier Program through stale global capture order");
        altered=d;altered.channels[0].asset+="other";rejects([&]{compilePlayback(altered,48000);});
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        AudioEngine engine;engine.prepare(d,root,48000,true,worker,512);check(engine.renderInstrument(0)!=engine.instrument(0),"Saved history played through editable source");const unsigned latency=engine.latencyFrames();
        probe::Allocations trace;
        auto expected=[&](int frame){int t=frame-int(latency);if(t<0)return 0.;if(mode==1){if(t<50)return 0.;t+=50;}if(mode==2)t%=512;return Note::velocityPlaybackGain*wave(t,clap);};
        auto render=[&](unsigned start,unsigned count){std::exception_ptr failure;std::thread audio([&]{try{std::array<float,254> output{};unsigned at=0;
            while(at<count){const auto n=std::min(127u,count-at);{probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;engine.process(output.data(),n);}check(!engine.takePluginProcessingError(),"Stored initial timeline processing failed");
                for(unsigned f=0;f<n;++f)for(unsigned c=0;c<2;++c){const auto target=expected(int(start+at+f));const auto error=std::abs(double(output[2*f+c])-target);maximum=std::max(maximum,error);if(error>3e-6){std::cerr<<"DETAIL kind="<<kind<<" isolated="<<isolated<<" mode="<<mode<<" frame="<<start+at+f<<" latency="<<latency<<" actual="<<output[2*f+c]<<" expected="<<target<<'\n';throw std::runtime_error("Initial timeline golden mismatch");}++samples;}at+=n;
            }engine.stopProcessing();}catch(...){failure=std::current_exception();engine.stopProcessing();}});audio.join();if(failure)std::rethrow_exception(failure);};
        render(0,latency+(mode==2?900:300));
        engine.seek(latency+180);check(engine.position()==latency+180,"Test seek was clamped outside the arrangement");render(latency+180,150);
        auto saved=d;engine.captureStates(saved);check(saved==original,"Timeline playback changed the take or editable preset");check(!trace.allocations && !trace.deallocations,"Initial timeline allocated on audio owner");
        const auto wav=root/("timeline-"+std::to_string(kind)+"-"+std::to_string(isolated)+"-"+std::to_string(mode)+"-"+newId()+".wav");
        check(!exportWav(d,root,wav,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker,100./24000,280./24000),"WAV range hit safety limit");
        SF_INFO info{};auto *handle=sf_wchar_open(wav.c_str(),SFM_READ,&info);check(handle && info.frames==180,"Stored initial WAV range changed length");std::array<float,360> pcm{};check(sf_readf_float(handle,pcm.data(),180)==180,"Stored initial WAV read failed");sf_close(handle);
        for(unsigned f=0;f<180;++f)for(unsigned c=0;c<2;++c){const auto error=std::abs(double(pcm[2*f+c])-expected(int(100+f+latency)));maximum=std::max(maximum,error);check(error<3e-6,"Stored initial WAV differed from golden music");++samples;}
        ++cases;std::cout<<"INITIAL_TIMELINE kind="<<kind<<" isolated="<<isolated<<" mode="<<mode<<" maxError="<<maximum<<" hotNewDelete=0 saveReopen=1 seek=1 wav=1\n";
    }
    for(bool isolated:{false,true}){
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        const std::array<PluginPresetControl,4> history{{MidiCCMessage{2,7,51},MidiProgramMessage{2,7},MidiCCMessage{11,7,60},MidiProgramMessage{2,3}}};
        PluginPresetPreparationJob job(std::filesystem::absolute(argv[5]),48000,0,{},history,42,worker,512,{},
            PluginPresetPreparationJob::UnavailablePolicy::Fail,PluginPresetPreparationJob::ReceiverMode::PreserveControls);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        for(;;){job.pump();const auto status=job.status();
            check(status.phase!=PluginPresetPreparationJob::Phase::Failed,"Stopped metadata refresh rejected a supported program-list change");
            if(status.phase==PluginPresetPreparationJob::Phase::Ready){auto receiver=job.takeReceiver(42);check(receiver && status.metadataRefreshes>=1 && receiver->preset.programs.counts[2]==4,"Control-preserving metadata refresh did not publish the new program list");
                std::array<float,512> audio{};double error=0;for(unsigned at=0;at<2048;at+=256){receiver->instrument->render(audio.data(),256);if(at>=1024)for(auto value:audio)error=std::max(error,std::abs(double(value)-(.1*51/127.+.2*60/127.+.003)));}
                receiver->instrument->stopProcessing();const bool processingFailed=receiver->instrument->takeProcessingError();if(error>=4e-6 || processingFailed)std::cerr<<"METADATA_VALUE isolated="<<isolated<<" error="<<error<<" last="<<audio.back()<<" expected="<<(.1*51/127.+.2*60/127.+.003)<<" refreshes="<<status.metadataRefreshes<<" processingFailed="<<processingFailed<<" reason="<<receiver->instrument->processingErrorReason()<<'\n';check(error<4e-6 && !processingFailed,"Metadata refresh lost CC values or used obsolete program normalization");break;}
            check(status.phase!=PluginPresetPreparationJob::Phase::Consumed && std::chrono::steady_clock::now()<deadline,"Control-preserving metadata refresh timed out");
            std::this_thread::yield();
        }
        std::cout<<"INITIAL_TIMELINE_REFRESH isolated="<<isolated<<" listCount=4 historyRetained=1 sameInstance=1\n";
    }
    std::cout<<"PASS stored initial timeline: "<<cases<<" source cases, "<<samples<<" independent samples; source-specific Programs, shared CC, nonserialized sustain, old voices, source trims, repeats, seek, WAV, immutable origins and two stopped metadata refreshes\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
