// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPosition.h"
#include "engine/AudioEngine.h"
#include "engine/PlaybackCompiler.h"
#include "plugins/PluginProgramVoices.h"
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>
#include <chrono>
using namespace cw;
static void check(bool b,const char *m){if(!b)throw std::runtime_error(m);}
static void close(float got,double expected,const char *m){if(!std::isfinite(got) || std::abs(got-expected)>2e-6){std::cerr<<m<<" actual="<<got<<" expected="<<expected<<'\n';throw std::runtime_error(m);}}
static std::string origin(const std::filesystem::path &path){
    auto source=makePlugin(path,48000,0,{});check(source->sendMidiCC({2,7,127}),"Multibus seed CC failed");
    std::thread audio([&]{std::array<float,2> out{};source->render(out.data(),1);source->stopProcessing();});audio.join();return capturePluginState(*source);
}
static Document document(const std::filesystem::path &path,const std::string &state,bool clap){
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.automation.clear();d.loopRange=false;
    auto &channel=d.channels[0];channel.kind=clap?"clap":"vst3";channel.asset=pathToUtf8(path);channel.preset=0;channel.pluginState=state;
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
    for(unsigned i=0;i<2;++i){Note n;n.id="bus-note-"+std::to_string(i);n.channelId=channel.id;n.midiChannel=2;n.velocity=1;n.pitch.value=i?440*std::exp2(32./1200):440;
        n.start=Beat(i?100:0,24000);n.duration=Beat(i?300:200,24000);p.notes.push_back(n);}
    MidiControlEvent program;program.id="bus-program";program.channelId=channel.id;program.midiChannel=2;program.kind=MidiControlKind::ProgramChange;program.controller=clap?127:7;program.at=Beat(100,24000);p.midiControls.push_back(program);
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(1);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
    AutomationLane lane;lane.id="bus-gain";lane.channelId=channel.id;lane.parameter=clap?"plugin:0":"plugin:1002";lane.step=true;
    lane.points={{"gain-start",Beat{},.5},{"gain-tail",Beat(300,24000),.75}};d.automation.push_back(lane);return d;
}
static double sine(int t,int start,int off,double hz,double amplitude,double phase){
    if(t<start || t>=off+64)return 0;
    return amplitude*(t<off?1:(off+64-t)/64.)*std::sin(2*std::numbers::pi*hz*(t-start)/48000.+phase);
}
static int loopRoutingWithControls(const std::filesystem::path &host,const std::filesystem::path &clap,
                                   const std::filesystem::path &vst3){
    constexpr unsigned cycle=8192;
    unsigned cases=0;
    double maximum=0;
    for(const auto &path:{clap,vst3})for(bool isolated:{false,true})for(bool prepared:{false,true})for(bool cancel:{false,true}){
        const bool isClap=path==clap;
        const auto worker=isolated?host:std::filesystem::path{};
        auto before=document(path,origin(path),isClap);
        before.automation.clear();
        before.masterGain=1;
        before.loopRange=true;
        before.loopStart=Beat{};
        before.loopEnd=Beat(cycle,24000);
        before.mixer.assign(3,MixerStrip{});
        before.mixer[1].gain=1;
        before.mixer[2].gain=.375;
        before.channels[0].gain=1;
        before.channels[0].pan=0;
        before.channels[0].pluginOutputRoutes={1,-1};
        before.patterns[0].notes[1].duration=Beat(4096,24000);
        auto &controls=before.patterns[0].midiControls;
        if(!prepared)controls.clear();
        if(prepared || !isClap)controls.push_back({"loop-volume",Beat(512,24000),
            before.channels[0].id,2,7,109,false});
        auto after=before;
        after.channels[0].pluginOutputRoutes={2,-1};
        if(prepared || !isClap)after.patterns[0].midiControls.back().value=31;
        else after.patterns[0].midiControls.push_back({"loop-volume",Beat(512,24000),
            after.channels[0].id,2,7,31,false});
        check(onlyMidiEventsAndPluginRoutesChanged(before,after),"Combined edit was classified as a source change");
        auto live=std::make_unique<AudioEngine>(),prior=std::make_unique<AudioEngine>(),incoming=std::make_unique<AudioEngine>();
        live->prepare(before,path.parent_path(),48000,true,worker,1024);
        prior->prepare(before,path.parent_path(),48000,true,worker,1024);
        incoming->prepare(after,path.parent_path(),48000,true,worker,1024);
        for(auto *engine:{live.get(),prior.get(),incoming.get()})engine->setLoop(true);
        const auto generation=live->playbackGeneration();
        const auto latency=live->latencyFrames();
        check(prior->latencyFrames()==latency && incoming->latencyFrames()==latency &&
            live->hasPreparedProgramSource(0)==prepared,"Fixture did not prepare the intended receivers");
        PlaybackCompiler compiler;
        auto receipt=std::make_shared<LoopPlaybackPublication>();
        double oldEnergy=0,editedEnergy=0,controlDifference=0;
        for(unsigned at=0;at<2*cycle;at+=128){
            if(at==2048){
                compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),
                    live->playbackCompileContext(),prepared);
                const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(15);
                std::unique_ptr<PlaybackCompiler::Result> ready;
                while(!(ready=compiler.take())){
                    check(std::chrono::steady_clock::now()<until,"Combined loop edit failed to compile");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if(!ready->error.empty())std::cerr<<ready->error<<'\n';
                check(ready->update && ready->update->loopBoundary && ready->update->outputRoutes.size()==1 &&
                    (prepared?(ready->update->rebuiltLoopProgramMask==1):
                        (ready->midiEventsOnly && (isClap?ready->update->createdLoopProgramMask==1:ready->update->futureMidiMask==1))),
                    "Combined edit missed the loop route or control receiver");
                ready->update->futureMidiPublication=!prepared;
                ready->update->loopPublication=receipt;
                PlaybackQueueResult queued;
                do{
                    live->mainThreadTick();
                    queued=live->queueCompiledPlayback(ready->update,ready->generation);
                    if(queued==PlaybackQueueResult::Busy)std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }while(queued==PlaybackQueueResult::Busy && std::chrono::steady_clock::now()<until);
                check(queued==PlaybackQueueResult::Queued,"Combined loop edit was rejected");
                if(cancel)check(receipt->cancel(),"Pending routed loop edit could not cancel");
            }
            std::array<float,256> actual{},old{},next{};
            live->process(actual.data(),128);
            prior->process(old.data(),128);
            incoming->process(next.data(),128);
            check(!live->takePluginProcessingError() && !prior->takePluginProcessingError() &&
                !incoming->takePluginProcessingError(),"Combined routed loop stopped rendering");
            check(live->playbackGeneration()==generation,"Combined routed loop restarted playback");
            if(at<cycle)check(receipt->phase()!=LoopPlaybackPublication::Phase::Adopted,"Route changed before the loop seam");
            for(unsigned i=0;i<actual.size();++i){
                const auto frame=at+i/2;
                if(cancel || frame<cycle){
                    close(actual[i],old[i],"Old routed audio changed before adoption or after cancellation");
                    oldEnergy+=double(old[i])*old[i];
                }else if(frame>=cycle+latency+(prepared?64:512)){
                    maximum=std::max(maximum,std::abs(double(actual[i])-next[i]));
                    close(actual[i],next[i],"Adopted MIDI and new route disagreed with the revised project");
                    editedEnergy+=double(next[i])*next[i];
                    const double change=next[i]-.375*old[i];
                    controlDifference+=change*change;
                }
            }
            live->mainThreadTick();
            prior->mainThreadTick();
            incoming->mainThreadTick();
        }
        check(!live->takePlanRejection() && oldEnergy>1e-6 &&
            (cancel?receipt->phase()==LoopPlaybackPublication::Phase::Cancelled:
                receipt->phase()==LoopPlaybackPublication::Phase::Adopted && editedEnergy>1e-6 && controlDifference>1e-6),
            "Combined route test did not exercise an audible controller change and its disposition");
        for(auto *engine:{live.get(),prior.get(),incoming.get()})engine->stopProcessing();
        ++cases;
    }
    std::cout<<"PASS loop MIDI with plugin output routing: "<<cases
             <<" native/isolated CLAP/VST3 adoption and cancellation cases, stable PCM error="<<maximum<<'\n';
    return 0;
}
static int sidechainWithControls(const std::filesystem::path &host,const std::filesystem::path &instrument,
                                 const std::filesystem::path &clap,const std::filesystem::path &vst3){
    constexpr unsigned cycle=8192,frames=2*cycle,block=128;
    const auto instrumentState=origin(instrument);
    unsigned cases=0;
    double maximum=0;
    for(const auto &plugin:{clap,vst3}){
        auto metadata=makePlugin(plugin,48000,0,{});
        const auto ports=metadata->inputBusInfo();
        check(ports.size()==2,"Sidechain fixture needs one main and one auxiliary input");
        const PluginInputRoute sidechain{ports[1].stableId?ports[1].id:1u,2,ports[1].stableId};
        metadata.reset();
        for(bool isolated:{false,true})for(bool looping:{false,true})for(bool cancel:{false,true}){
            const auto worker=isolated?host:std::filesystem::path{};
            auto before=document(instrument,instrumentState,true);
            before.masterGain=1;
            before.automation.clear();
            before.loopRange=looping;
            before.loopStart=Beat{};
            before.loopEnd=Beat(cycle,24000);
            before.mixer.assign(3,MixerStrip{});
            before.mixer[2].gain=0; // Feed the effect pre-fader without a dry key signal.
            before.mixer[1].effects={{newId(),pathToUtf8(plugin),{},0,true,{sidechain}}};
            before.channels[0].gain=1;
            before.channels[0].pan=0;
            before.channels[0].mixer=1;
            before.channels[0].pluginOutputRoutes={1,-1};
            Channel key;
            key.id="sidechain-key";
            key.kind=plugin==clap?"clap":"vst3";
            key.asset=pathToUtf8(plugin);
            key.mixer=2;
            before.channels.push_back(key);
            auto &pattern=before.patterns[0];
            pattern.midiControls.clear();
            const unsigned gateEnd=looping?4096:frames;
            pattern.notes[0].duration=Beat(gateEnd,24000);
            pattern.notes[1].duration=Beat(gateEnd-100,24000);
            Note keyNote;
            keyNote.id="sidechain-pulse";
            keyNote.channelId=key.id;
            keyNote.duration=Beat(gateEnd,24000);
            keyNote.pitch.value=637;
            keyNote.velocity=.7;
            pattern.notes.push_back(keyNote);
            auto routed=before;
            routed.mixer[1].effects[0].inputRoutes.clear();
            auto after=routed;
            const unsigned controlFrame=looping?512:cycle-1;
            after.patterns[0].midiControls.push_back({"sidechain-volume",Beat(controlFrame,24000),
                after.channels[0].id,2,7,31,false});
            check(onlyMidiEventsAndPluginRoutesChanged(before,after),"Sidechain edit lost its MIDI publication policy");
            auto live=std::make_unique<AudioEngine>(),prior=std::make_unique<AudioEngine>(),
                routeOnly=std::make_unique<AudioEngine>(),incoming=std::make_unique<AudioEngine>();
            live->prepare(before,host.parent_path(),48000,true,worker,1024);
            prior->prepare(before,host.parent_path(),48000,true,worker,1024);
            routeOnly->prepare(routed,host.parent_path(),48000,true,worker,1024);
            incoming->prepare(after,host.parent_path(),48000,true,worker,1024);
            for(auto *engine:{live.get(),prior.get(),routeOnly.get(),incoming.get()})engine->setLoop(looping);
            const auto generation=live->playbackGeneration();
            const auto latency=live->latencyFrames();
            const auto *effect=live->effect(1,0);
            check(effect && !live->hasPreparedProgramSource(0) && prior->latencyFrames()==latency &&
                routeOnly->latencyFrames()==latency && incoming->latencyFrames()==latency,
                "Sidechain reference changed latency or did not start with the ordinary instrument");
            auto receipt=std::make_shared<LoopPlaybackPublication>();
            const unsigned boundary=looping?cycle:((controlFrame-1)/block)*block;
            double routeEnergy=0,midiEnergy=0,fadeEnergy=0;
            for(unsigned at=0;at<frames;at+=block){
                if(at==2048){
                    const auto context=live->playbackCompileContext();
                    auto update=compilePlaybackChange(before,after,context);
                    check(update && update->createdLoopProgramMask==1 && update->auxiliarySources.size()==1 &&
                        update->loopBoundary==looping && update->linearProgramReplacement!=looping,
                        "MIDI and sidechain did not compile as a single timed update");
                    update->futureMidiPublication=true;
                    update->loopPublication=receipt;
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
                    PlaybackQueueResult queued;
                    do{
                        live->mainThreadTick();
                        queued=live->queueCompiledPlayback(update,generation);
                        if(update && update->adoptionTime)check(update->adoptionTime->frame==boundary,
                            "Linear sidechain handoff scheduled an unexpected frame");
                        if(queued==PlaybackQueueResult::Busy)std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }while(queued==PlaybackQueueResult::Busy && std::chrono::steady_clock::now()<deadline);
                    check(queued==PlaybackQueueResult::Queued && (looping || boundary<controlFrame),
                        "MIDI and sidechain did not queue ahead of the first revised event");
                    if(cancel)check(receipt->cancel(),"Timed sidechain update could not cancel");
                }
                std::array<std::array<float,2*block>,4> audio{};
                unsigned index=0;
                for(auto *engine:{live.get(),prior.get(),routeOnly.get(),incoming.get()}){
                    engine->process(audio[index++].data(),block);
                    engine->mainThreadTick();
                    check(!engine->takePluginProcessingError(),"Timed MIDI/sidechain graph failed to render");
                }
                check(live->effect(1,0)==effect && live->playbackGeneration()==generation &&
                    live->latencyFrames()==latency && live->position()==(looping && at>=cycle?at+block-cycle:at+block),
                    "Sidechain handoff changed the effect, compensation or playback clock");
                if(at+block<=boundary)check(receipt->phase()!=LoopPlaybackPublication::Phase::Adopted,
                    "Sidechain became active before its MIDI handoff");
                const auto fadeAt=boundary+effect->latencyFrames();
                const auto midiAt=controlFrame+latency+(looping?cycle:0);
                for(unsigned i=0;i<2*block;++i){
                    const auto frame=at+i/2;
                    const auto old=audio[1][i],newRoute=audio[2][i],newBoth=audio[3][i];
                    double expected=old;
                    if(!cancel && frame>=fadeAt){
                        const auto weight=std::min(1.,double(frame-fadeAt+1)/64);
                        expected=frame<midiAt?old+(newRoute-old)*weight:newBoth;
                        const double routeChange=newRoute-old,midiChange=newBoth-newRoute;
                        if(frame<fadeAt+64)fadeEnergy+=routeChange*routeChange;
                        if(frame<midiAt)routeEnergy+=routeChange*routeChange;
                        else midiEnergy+=midiChange*midiChange;
                    }
                    const auto error=std::abs(audio[0][i]-expected);
                    maximum=std::max(maximum,error);
                    if(error>2e-6)std::cerr<<"sidechain "<<(looping?"loop":"linear")
                        <<" isolated="<<isolated<<" frame="<<frame<<" fadeAt="<<fadeAt<<" midiAt="<<midiAt<<'\n';
                    close(audio[0][i],expected,"Timed MIDI and sidechain PCM differed from independent references");
                }
            }
            if(!cancel)std::cout<<"SIDECHAIN_CONTROL effect="<<(plugin==clap?"CLAP":"VST3")
                <<" loop="<<looping<<" isolated="<<isolated<<" receipt="<<int(receipt->phase())
                <<" routeEnergy="<<routeEnergy<<" midiEnergy="<<midiEnergy<<" fadeEnergy="<<fadeEnergy
                <<" latency="<<latency<<" boundary="<<boundary<<'\n';
            check(!live->takePlanRejection() && (cancel?receipt->phase()==LoopPlaybackPublication::Phase::Cancelled:
                receipt->phase()==LoopPlaybackPublication::Phase::Adopted && routeEnergy>1e-6 &&
                    midiEnergy>1e-6 && (looping || fadeEnergy>1e-8)),
                "MIDI or sidechain result did not differ audibly from the old graph");
            for(auto *engine:{live.get(),prior.get(),routeOnly.get(),incoming.get()})engine->stopProcessing();
            ++cases;
        }
    }
    std::cout<<"PASS timed MIDI with CLAP/VST3 sidechain: "<<cases
             <<" linear/loop adoption and cancellation cases, complete PCM error="<<maximum<<'\n';
    return 0;
}
static void realSevenOuts(const std::filesystem::path &host,const std::filesystem::path &plugin,
                          const std::filesystem::path &root){
    constexpr unsigned buses=7,rate=48000,releaseFrame=4096,frames=8192;
    const std::array<unsigned,4> blocks{17,111,64,251};
    std::filesystem::create_directories(root);
    for(bool isolated:{false,true}){
        const auto worker=isolated?host:std::filesystem::path{};
        auto receiver=isolated?makeRemotePlugin(host,plugin,rate,1,{}):makePlugin(plugin,rate,1,{});
        receiver->setOfflineRender(true);
        const auto ports=receiver->outputBusInfo();
        check(ports.size()==buses,"Real VST3 Seven Outs did not expose all seven outputs");
        std::array<std::vector<float>,buses> reference;
        for(auto &bus:reference)bus.resize(frames*2);
        std::array<float,512> scratch{};
        check(receiver->noteOnMidiChannel(1,440,1,0),"Real bus reference rejected note");
        for(unsigned at=0,block=0;at<frames;){
            if(at==releaseFrame)receiver->noteOff(1);
            const auto boundary=at<releaseFrame?releaseFrame:frames;
            const auto n=std::min(blocks[block++%blocks.size()],boundary-at);
            receiver->setEventProjectFrame(at);
            receiver->setTransport(120,double(at)/24000,4,4,true,false,0,2);
            receiver->render(scratch.data(),int(n));receiver->mainThreadTick();
            check(!receiver->takeProcessingError() && !receiver->takeRestartRequest(),"Real bus reference failed");
            for(unsigned bus=0;bus<buses;++bus)
                check(receiver->copyOutputBus(bus,reference[bus].data()+at*2,int(n)),"Real bus reference lost an output");
            at+=n;
        }
        receiver->stopProcessing();
        unsigned audible=0;
        for(unsigned bus=0;bus<buses;++bus){
            auto doc=demoDocument();doc.channels.resize(1);doc.patterns.resize(1);doc.clips.resize(1);
            doc.masterGain=1;doc.bpm=120;doc.tempo.clear();doc.automation.clear();doc.loopRange=false;
            auto &channel=doc.channels[0];
            channel.kind="vst3";channel.asset=pathToUtf8(plugin);channel.preset=1;channel.gain=1;channel.pan=0;
            channel.pluginOutputRoutes.assign(buses,-1);channel.pluginOutputRoutes[bus]=int(bus+1);
            doc.mixer.assign(9,MixerStrip{});
            if(bus==0)doc.mixer[3].gain=.5;
            auto &pattern=doc.patterns[0];pattern.notes.clear();pattern.midiControls.clear();
            pattern.notes.push_back({newId(),Beat{},Beat(releaseFrame,24000),Pitch{PitchBinding::AbsoluteHz,440},1,channel.id});
            auto &clip=doc.clips[0];clip.start=Beat{};clip.length=Beat(2);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
            const auto path=root/((isolated?"isolated-":"native-")+std::to_string(bus)+".cwv");
            saveProject(doc,path);
            const auto reopened=loadProject(path);
            check(reopened==doc,"Real bus route did not roundtrip");
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(reopened,root,rate,true,worker);
            auto *const instrument=engine->instrument(0);
            const auto generation=engine->playbackGeneration();
            const auto latency=engine->latencyFrames();
            auto current=reopened,previous=reopened;
            // Switch between the two audible ports, then move the second
            // port to a quieter insert, and restore the original route.
            constexpr std::array<unsigned,3> switches{701,1562,2719};
            const bool checkLive=bus==0;
            unsigned change=0;
            auto routed=[&](const Document &d,unsigned sample){
                float sum=0;
                for(unsigned port=0;port<buses;++port){
                    const auto route=d.channels[0].pluginOutputRoutes[port];
                    if(route>=0)sum+=reference[port][sample]*float(d.mixer[route].gain);
                }
                return sum;
            };
            double peak=0;
            for(unsigned at=0,block=0;at<frames;){
                if(checkLive && change<switches.size() && at==switches[change]){
                    auto next=current;
                    auto &routes=next.channels[0].pluginOutputRoutes;
                    routes[0]=change==2?1:-1;
                    routes[1]=change==2?-1:change==0?2:3;
                    check(engine->queuePlaybackUpdate(current,next),"Real output route change was rejected");
                    previous=std::move(current);current=std::move(next);++change;
                }
                auto boundary=at<releaseFrame?releaseFrame:frames;
                if(checkLive && change<switches.size())boundary=std::min(boundary,switches[change]);
                const auto n=std::min(blocks[block++%blocks.size()],boundary-at);
                engine->process(scratch.data(),n);engine->mainThreadTick();
                check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequest() &&
                    !engine->takePlanRejection(),"Real routed bus failed");
                check(engine->position()==at+n && engine->instrument(0)==instrument &&
                    engine->playbackGeneration()==generation && engine->latencyFrames()==latency,
                    "Real output routing changed playback position, receiver or compensation");
                for(unsigned i=0;i<n*2;++i){
                    const auto sample=at*2+i;
                    auto expected=routed(current,sample);
                    if(change && at+i/2<switches[change-1]+64){
                        const float blend=float(at+i/2-switches[change-1]+1)/64.f;
                        expected=routed(previous,sample)*(1-blend)+expected*blend;
                    }
                    close(scratch[i],expected,"Real routed bus differs from its independent SDK output");
                    peak=std::max(peak,std::abs(double(expected)));
                }
                at+=n;
            }
            engine->stopProcessing();
            if(checkLive){
                check(change==switches.size(),"Real output routing did not exercise all changes");
                std::cout<<"REAL_SEVEN_OUTS_HOT isolated="<<isolated<<" changes="<<change<<" comparedFrames="<<frames<<'\n';
            }
            audible+=peak>1e-7;
            std::cout<<"REAL_SEVEN_OUTS isolated="<<isolated<<" output="<<bus<<" insert="<<bus+1<<" peak="<<peak<<'\n';
        }
        check(audible>=2,"Real fixture must exercise more than one non-silent output");
    }
}
int main(int argc,char **argv){try{
    if(argc==6 && std::string_view(argv[2])=="--sidechain-controls")
        return sidechainWithControls(std::filesystem::absolute(pathFromUtf8(argv[1])),
            std::filesystem::absolute(pathFromUtf8(argv[3])),std::filesystem::absolute(pathFromUtf8(argv[4])),
            std::filesystem::absolute(pathFromUtf8(argv[5])));
    if(argc==5 && std::string_view(argv[2])=="--loop-routing-controls")
        return loopRoutingWithControls(std::filesystem::absolute(pathFromUtf8(argv[1])),
            std::filesystem::absolute(pathFromUtf8(argv[3])),std::filesystem::absolute(pathFromUtf8(argv[4])));
    if(argc==5 && std::string_view(argv[2])=="--real-seven-outs"){
        realSevenOuts(std::filesystem::absolute(pathFromUtf8(argv[1])),
            std::filesystem::absolute(pathFromUtf8(argv[3])),std::filesystem::absolute(pathFromUtf8(argv[4])));
        return 0;
    }
    check(argc==5,"Application, two multibus CLAP fixtures and multibus VST3 required");unsigned calibrated=0,positions=0;
    // Real SDK outputs with unequal per-instance delays. Each bus must be
    // aligned independently before either routing or aggregate summation.
    for(bool isolated:{false,true}){
        std::vector<PluginProgramVoices::Receiver> receivers;std::array<IInstrument *,2> raw{};
        for(unsigned i=0;i<2;++i){auto state=preparePluginProgramPreset(argv[2+i],48000,0,origin(argv[2+i]),{2,i?127u:0u}).state;
            auto source=isolated?makeRemotePlugin(argv[1],argv[2+i],48000,0,state,1024):makePlugin(argv[2+i],48000,0,state);raw[i]=source.get();receivers.push_back({i+1,std::move(source)});}
        auto source=std::make_unique<PluginProgramVoices>(std::move(receivers));const auto latency=source->latencyFrames();std::exception_ptr error;
        std::thread audio([&]{try{
            for(auto *r:raw)r->setPlaybackPreparation(true);
            check(source->activate(1) && source->noteOn(1,1,440,1,{9,2}),"Multibus kernel first note failed");
            unsigned at=0,chunk=0;std::array<float,512> sum{},main{},aux{};const unsigned sizes[]{17,111,64,251};
            auto until=[&](unsigned end){while(at<end){const auto count=std::min(sizes[chunk++%4],end-at);
                check(source->render(sum.data(),int(count)) && source->copyOutputBus(0,main.data(),int(count)) && source->copyOutputBus(1,aux.data(),int(count)),"Multibus kernel render/copy failed");
                for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);const double expected=sine(t,0,200,440,.02,0)+sine(t,100,400,440*std::exp2(32./1200),.06,0);
                    for(unsigned c=0;c<2;++c){close(main[2*f+c],expected,"Kernel main bus contained aggregate or PDC changed");close(aux[2*f+c],expected*(c?-.25:.5),"Kernel auxiliary bus alignment changed");close(sum[2*f+c],expected*(c?.75:1.5),"Kernel aggregate dropped or duplicated a bus");}++calibrated;
                }at+=count;}};
            until(100);check(source->retire(1) && source->activate(2) && source->noteOn(2,2,440*std::exp2(32./1200),1,{9,2}),"Multibus kernel program transition failed");
            until(200);check(source->noteOff(1),"Multibus old note off failed");until(400);check(source->noteOff(2) && source->retire(2),"Multibus new note off failed");until(1700);
            check(source->finished(1) && source->finished(2),"Multibus tail was not retired");source->stopProcessing();for(auto *r:raw)r->setPlaybackPreparation(false);
        }catch(...){error=std::current_exception();source->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    }
    // Compile an actual Program/automation document, prepare complete presets,
    // and compare all outputs at the factory/position wrapper boundary.
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
        const auto path=std::filesystem::path(argv[kind?4:2]);auto d=document(path,origin(path),kind==0);const auto before=d;
        auto plan=std::make_shared<const RenderPlan>(compilePlayback(d,48000));const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        auto source=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,0,worker,1024);const auto latency=source->latencyFrames();check(source->instrument().outputBusCount()==2,"Prepared source lost output layout");
        std::array<std::vector<float>,3> golden;for(auto &b:golden)b.resize(3600);std::exception_ptr error;
        std::thread audio([&]{try{
            source->instrument().setPlaybackPreparation(true);unsigned at=0,chunk=0;const unsigned sizes[]{17,111,64,251};
            while(at<1800){const auto count=std::min(sizes[chunk++%4],1800-at);
                check(source->render(golden[0].data()+at*2,int(count)) && source->copyOutputBus(0,golden[1].data()+at*2,int(count)) && source->copyOutputBus(1,golden[2].data()+at*2,int(count)),"Prepared multibus render/copy failed");
                for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);const double gain=t<300?.5:.75;double expected=0;
                    if(kind==0)expected=gain*(sine(t,0,200,440,.02,std::numbers::pi)+sine(t,100,400,440*std::exp2(32./1200),.06,std::numbers::pi));
                    else{if(t>=0 && t<328)expected+=(.1+(t<200?.01:0))*gain;if(t>=100)expected+=(.1+(t<400?.01:0))*gain+.003;}
                    for(unsigned c=0;c<2;++c){const auto index=(at+f)*2+c;const double scale=kind?-.25:c?-.25:.5;
                        close(golden[1][index],expected,"Prepared main bus contaminated by auxiliary output");close(golden[2][index],scale*expected,"Prepared auxiliary output changed");close(golden[0][index],(1+scale)*expected,"Prepared default aggregate changed");}++calibrated;
                }at+=count;
            }source->stopProcessing();source->instrument().setPlaybackPreparation(false);
        }catch(...){error=std::current_exception();source->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
        for(std::uint64_t start:{0u,99u,100u,301u,511u,1301u}){
            auto positioned=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,start,worker,1024);std::thread continuation([&]{try{
                std::array<std::array<float,512>,3> out{};unsigned at=unsigned(start);
                while(at<1800 && at<start+512){const auto count=unsigned(std::min<std::uint64_t>({73,1800-at,start+512-at}));
                    check(positioned->render(out[0].data(),int(count)) && positioned->copyOutputBus(0,out[1].data(),int(count)) && positioned->copyOutputBus(1,out[2].data(),int(count)),"Positioned multibus render/copy failed");
                    for(unsigned b=0;b<3;++b)for(unsigned i=0;i<count*2;++i)close(out[b][i],golden[b][at*2+i],"Position changed bus identity, phase or PDC");
                    at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }positioned->stopProcessing();
            }catch(...){error=std::current_exception();positioned->stopProcessing();}});continuation.join();if(error)std::rethrow_exception(error);++positions;
        }check(d==before,"Multibus playback changed project source");
    }
    std::cout<<"PASS program multibus audio: "<<calibrated<<" independently calibrated stereo frames, "<<positions<<" positions; native/isolated CLAP/VST3, unequal delays, old/new voices, tails, automation, main/auxiliary and aggregate\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
