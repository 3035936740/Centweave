// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Headless interface screenshots: drives AppShell through the software
// renderer without a window or audio device and writes one PNG per view.
#include "instruments/sampler/TempoOnsetPool.h"
#include "core/Paths.h"
#include "engine/MidiPlayback.h"
#ifdef CW_TEMPO_INVERSE_WORKER
#include "engine/TempoInverseWorker.h"
#endif
#ifdef CW_TEMPO_STAGE_TRACE
#include "engine/TempoStageTrace.h"
#endif
#include "engine/ProgramClipReplayPlan.h"
#include "core/RasterSettings.h"
#include "core/AdditiveSettings.h"
#include "core/RasterPresets.h"
#include "../../tests/RasterToneFixtures.h"
#include "../../tests/Sf2ExpressionTestAccess.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "plugins/PluginHost.h"
#include "plugins/OutputRouting.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/RemoteInstrument.h"
#include "platform/Process.h"
#ifdef _WIN32
#include "platform/windows/WindowOwner.h"
#endif
#include "gui/Png.h"
#include "gui/ParallelRenderer.h"
#include "gui/Viewport.h"
#include "app/WindowPresentation.h"
#include "app/WindowFileDrops.h"
#include "app/WindowTextInput.h"
#include "app/PluginRestartWake.h"
#include "ui/AppShell.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginInputState.h"
#include <cmath>
#include <charconv>
#include <cstdlib>
#include <numeric>
#include <complex>
#include <numbers>
#include <fstream>
#include <iostream>
#include <streambuf>
#include <source_location>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <future>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <process.h>
extern "C" HRESULT CW_TestWindowsOleDrop(SDL_Window *, IDataObject *, POINTL, DWORD, DWORD *);
extern "C" HRESULT CW_TestWindowsOleHover(SDL_Window *, IDataObject *, POINTL, POINTL, DWORD, DWORD *, DWORD *);
extern "C" HRESULT CW_TestWindowsOleLeave(SDL_Window *);
#endif
#include "project/ProjectIO.h"
#include "core/AudioLoopRecording.h"
#include <nlohmann/json.hpp>
#include <sndfile.h>
namespace cw {
#ifdef _WIN32
void sendMidiIdentityRequest(const MidiDevice &output);
#endif
struct UiTests {
    static SNDFILE *openWaveOutput(const std::filesystem::path &path,SF_INFO &info) {
#ifdef _WIN32
        return sf_wchar_open(path.c_str(),SFM_WRITE,&info);
#else
        return sf_open(path.c_str(),SFM_WRITE,&info);
#endif
    }
    struct DelayedRestartTrace final : std::streambuf {
        std::streambuf *previous=std::cerr.rdbuf(this);
        bool delayed=false;
        std::string_view marker;
        std::chrono::milliseconds delay;
        DelayedRestartTrace(std::string_view marker,std::chrono::milliseconds delay):marker(marker),delay(delay){}
        ~DelayedRestartTrace() override {std::cerr.rdbuf(previous);}
        std::streamsize xsputn(const char *data,std::streamsize count) override {
            if(!delayed && std::string_view(data,std::size_t(count)).find(marker)!=std::string_view::npos){
                delayed=true;
                std::this_thread::sleep_for(delay);
            }
            return previous->sputn(data,count);
        }
        int_type overflow(int_type value) override {
            return traits_type::eq_int_type(value,traits_type::eof())?traits_type::not_eof(value):
                previous->sputc(traits_type::to_char_type(value));
        }
        int sync() override {return previous->pubsync();}
    };
    static void require(bool condition, const char *message) {
        if(!condition)throw std::runtime_error(message);
    }
    static int checkDeviceChannelModes(const std::filesystem::path &base,const std::filesystem::path &fixture,
                                       const std::filesystem::path &output,bool isolated,bool combined) {
        require(fixture.extension()==".vst3" || fixture.extension()==".clap","A real Dexed plugin module is required");
        constexpr unsigned rate=48000,captureFrames=84000;
        const std::array<unsigned,3> midiChannels{0,1,0};
        const std::array<double,4> pitches{standardHz(69),standardHz(76),standardHz(72),standardHz(78)};
        const std::size_t notes=combined?3:2;
        const Beat boundary(1);
        const auto worker=isolated?currentExecutable():std::filesystem::path{};
        struct Capture final:AudioCallbackObserver {
            std::vector<float> pcm;
            std::atomic<unsigned> written{0};
            explicit Capture(unsigned frames):pcm(std::size_t(frames)*2) {}
            void enter()noexcept override {}
            void leave(float *out,std::uint32_t frames)noexcept override {
                const auto at=written.load(std::memory_order_relaxed);
                const auto count=std::min<std::size_t>(frames,pcm.size()/2-at);
                std::copy_n(out,count*2,pcm.data()+std::size_t(at)*2);
                written.store(at+unsigned(count),std::memory_order_release);
                std::fill_n(out,std::size_t(frames)*2,0.f);
            }
        };
        const auto capture=[&](unsigned controller,bool useController) {
            Document document;
            document.masterGain=1;
            auto &channel=document.channels.front();
            channel.kind=fixture.extension()==".clap"?"clap":"vst3";
            channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
            auto &pattern=document.patterns.front();
            document.clips.front().length=Beat(4);
            for(std::size_t i=0;i<notes;++i){
                Note note;
                note.id=newId();
                note.channelId=channel.id;
                note.midiChannel=midiChannels[i];
                note.start=i==2?boundary:Beat(1,4);
                note.duration=i==2?Beat(2):i==0 && !combined && !useController && controller!=122?Beat(3,4):Beat(11,4);
                note.pitch={PitchBinding::AbsoluteHz,pitches[i]};
                note.velocity=1;
                pattern.notes.push_back(std::move(note));
            }
            if(combined){
                pattern.midiCaptureId=newId();
                std::uint64_t receipt=1;
                if(useController){
                    auto discarded=pattern.notes.back();
                    discarded.id=newId();
                    discarded.pitch.value=pitches.back();
                    discarded.midiCaptureId=pattern.midiCaptureId;
                    discarded.midiOrder=receipt++;
                    discarded.midiOrderAt=boundary;
                    pattern.notes.push_back(std::move(discarded));
                }
                const auto command=[&](unsigned cc,unsigned value){
                    MidiControlEvent event{newId(),boundary,channel.id,midiChannels[0],cc,value,false};
                    event.order=receipt++;
                    event.orderAt=boundary;
                    pattern.midiControls.push_back(std::move(event));
                };
                command(120,0);
                if(useController){
                    command(122,0);
                    command(124,0);
                    command(125,0);
                    command(126,1);
                    command(127,0);
                    command(122,127);
                }
                auto &replacement=pattern.notes[2];
                replacement.midiCaptureId=pattern.midiCaptureId;
                replacement.midiOrder=receipt;
                replacement.midiOrderAt=boundary;
            }else if(useController){
                pattern.midiControls.push_back({newId(),boundary,channel.id,midiChannels[0],
                    controller,controller==126?1u:0u,false});
                if(controller==122)pattern.midiControls.push_back({newId(),Beat(2),channel.id,midiChannels[0],
                    122,127,false});
            }
            if(combined && useController){
                std::filesystem::create_directories(output);
                const auto file=output/"same-sample-channel-mode.cwv";
                saveProject(document,file);
                auto reopened=loadProject(file);
                require(document==reopened,"Same-sample MIDI order changed after reopen");
                document=std::move(reopened);
                const auto plan=compilePlayback(document,rate);
                std::vector<unsigned> orders;
                for(const auto &ref:plan.pluginDispatch){
                    if(!ref.captureOrdered || ref.frame!=24000)continue;
                    const auto order=ref.midi?plan.midiEvents[ref.index].captureOrder:plan.events[ref.index].captureOrder;
                    orders.push_back(unsigned(order));
                }
                require(orders==std::vector<unsigned>{1,2,3,4,5,6,7,8,9},
                        "Same-sample dispatch did not preserve all capture anchors");
            }
            Capture observed(captureFrames);
            auto engine=std::make_unique<AudioEngine>();
            MiniaudioBackend device(*engine);
            require(device.sampleRate()==rate,"Channel mode test requires a 48 kHz output endpoint");
            device.enableTiming(true);
            device.attachObserver(&observed);
            engine->prepare(document,base,rate,false,worker,device.pluginBridgeFrames());
            engine->seek(0,device.playbackServiceFrames());
            require(engine->instrument(0)->midiCCCapabilities().supports(midiChannels[0],controller),
                    "Plugin does not declare this channel mode");
            const auto latency=engine->latencyFrames();
            device.start();
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
            while(observed.written.load(std::memory_order_acquire)<captureFrames &&
                  std::chrono::steady_clock::now()<deadline){
                engine->mainThreadTick();
                require(!engine->takePluginProcessingError(),engine->processingErrorReason().c_str());
                require(!engine->takePluginRestartRequests(),"Plugin restarted during the channel mode device case");
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            require(device.stop(),"Cannot stop channel mode device probe");
            require(observed.written.load(std::memory_order_acquire)==captureFrames,"Device did not fill the channel mode capture");
            require(!engine->takePluginProcessingError(),engine->processingErrorReason().c_str());
            const auto timing=device.callbackTiming();
            const auto events=device.deviceEvents();
            const auto invalid=std::find_if(observed.pcm.begin(),observed.pcm.end(),
                [](float sample){return !std::isfinite(sample) || std::abs(sample)>32.f;});
            if(invalid!=observed.pcm.end())
                std::cerr<<"Channel mode outlier controller="<<controller<<" reference="<<!useController
                         <<" sample="<<std::distance(observed.pcm.begin(),invalid)/2<<" value="<<*invalid<<std::endl;
            require(invalid==observed.pcm.end(),"Unexpected sample in the physical device output");
            require(timing.coherent && timing.callbacks && !timing.invalid && !timing.overBudget &&
                    events.started==1 && !events.unexpectedStops && !events.rerouted && !events.interruptionBegan,
                    "Channel mode device callback deadline or session failed");
            std::cout<<"CHANNEL_MODE_WASAPI controller="<<controller<<" reference="<<!useController
                     <<" isolated="<<isolated<<" period="<<device.period()<<" bridge="<<device.pluginBridgeFrames()
                     <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget<<std::endl;
            return std::pair{std::move(observed.pcm),latency};
        };
        const auto tone=[&](const auto &capture,unsigned first,double hz){
            constexpr unsigned length=7680;
            const auto &[pcm,latency]=capture;
            const auto start=std::size_t(first)+latency;
            require(start+length<=pcm.size()/2,"Channel mode measurement exceeds the capture");
            std::complex<double> sum{};
            for(unsigned i=0;i<length;++i){
                const auto at=(start+i)*2;
                const auto phase=2*std::numbers::pi*i;
                const auto window=.5-.5*std::cos(phase/(length-1));
                sum+=.5*(double(pcm[at])+pcm[at+1])*window*std::polar(1.,phase*hz/rate);
            }
            return std::abs(sum)*4/(length-1);
        };
        if(combined){
            const auto actual=capture(120,true);
            const auto reference=capture(120,false);
            for(unsigned first:{9600u,30000u,54000u}){
                for(std::size_t i=0;i<pitches.size();++i){
                    const auto expected=tone(reference,first,pitches[i]);
                    const auto measured=tone(actual,first,pitches[i]);
                    const bool shouldSound=i==1 || (i==0 && first==9600) || (i==2 && first!=9600);
                    std::cout<<"CHANNEL_MODE_SAME_SAMPLE frame="<<first<<" tone="<<i
                             <<" actual="<<measured<<" reference="<<expected<<std::endl;
                    // The finite Hann window retains small contributions from other tones.
                    require(shouldSound?expected>1e-4:expected<1e-4,"Same-sample reference has incorrect voice ownership");
                    require(std::abs(measured-expected)<=std::max(1e-6,expected*.15),
                            "Same-sample mode batch differed from the hard-stop reference");
                }
            }
            std::cout<<"PASS same-sample device Channel Mode: hard stop, ordered commands, new note and independent channel"<<std::endl;
            return 0;
        }
        for(unsigned controller=122;controller<=127;++controller){
            const auto actual=capture(controller,true);
            const auto reference=capture(controller,false);
            for(unsigned first:{9600u,30000u,54000u}){
                for(std::size_t i=0;i<notes;++i){
                    const auto expected=tone(reference,first,pitches[i]);
                    const auto measured=tone(actual,first,pitches[i]);
                    std::cout<<"CHANNEL_MODE_TONE cc="<<controller<<" frame="<<first<<" channel="<<midiChannels[i]
                             <<" actual="<<measured<<" reference="<<expected<<std::endl;
                    if(i!=0 || first==9600 || controller==122)
                        require(expected>1e-5,"Channel mode comparison reference is silent");
                    require(std::abs(measured-expected)<=std::max(1e-6,expected*.15),
                            "Channel mode tone differed from the sample-aligned reference");
                }
            }
        }
        std::cout<<"PASS real device Channel Mode: CC122-127, scheduled releases, two independent channels, output muted"<<std::endl;
        return 0;
    }
    static int checkDeviceOriginRestart(const std::filesystem::path &base,
                                        const std::filesystem::path &fixture,bool isolated,bool eventDriven,bool liveEdit) {
        require(fixture.extension()==".vst3","The runtime latency VST3 fixture is required");
        using namespace std::chrono_literals;
        struct Events {
            bool owned=false;
            ~Events(){if(owned)SDL_QuitSubSystem(SDL_INIT_EVENTS);}
        } eventsLifetime;
        std::optional<PluginRestartWake> wake;
        if(eventDriven){
            if(!(SDL_WasInit(SDL_INIT_EVENTS)&SDL_INIT_EVENTS)){
                require(SDL_InitSubSystem(SDL_INIT_EVENTS),"Could not initialize the restart wake event queue");
                eventsLifetime.owned=true;
            }
            wake.emplace();
            require(wake->type()!=0,"Could not create the native restart wake relay");
        }
        constexpr unsigned rate=48000;
        constexpr std::uint64_t noteId=91;
        const auto path=std::filesystem::absolute(fixture);
        const auto worker=isolated?currentExecutable():std::filesystem::path{};
        Document document;
        document.masterGain=1;
        auto &track=document.channels.front();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pan=-1;
        track.pluginOutputRoutes={0,-1,-1};
        document.clips.front().length=Beat(24);
        auto &pattern=document.patterns.front();
        pattern.notes={{newId(),Beat{},Beat(20),{PitchBinding::AbsoluteHz,440},.5,track.id}};
        pattern.notes.front().midiChannel=11;
        pattern.midiControls={{newId(),Beat(1,32),track.id,11,66,127,false}};
        document.automation.push_back({newId(),track.id,"plugin:1007",true,true,{{newId(),Beat{},.96875}}});
        auto seed=makePlugin(path,rate,0,{});
        seed->setParameter(1002,.75);
        seed->setParameter(1006,.6875);
        track.pluginState=capturePluginState(*seed);
        auto reference=track;
        reference.id=newId();
        reference.pan=1;
        seed->setParameter(1002,.25);
        seed->setParameter(1007,.96875);
        reference.pluginState=capturePluginState(*seed);
        document.channels.push_back(std::move(reference));
        seed.reset();

        struct Capture final:AudioCallbackObserver {
            std::vector<float> pcm=std::vector<float>(rate*2*10);
            std::atomic<unsigned> written{0};
            std::atomic<IInstrument *> restartTarget{nullptr};
            std::atomic<bool> restartAccepted{false};
            bool rendered=false; // Accessed only by the callback.
            void enter()noexcept override {
                rendered=false;
                if(auto *target=restartTarget.exchange(nullptr,std::memory_order_acq_rel))
                    restartAccepted.store(target->setAutomationParameter(1006,.8125),std::memory_order_release);
            }
            void previewClock(const PreviewClockBlock &,std::uint64_t)noexcept override { rendered=true; }
            void leave(float *out,std::uint32_t frames)noexcept override {
                if(rendered){
                    const auto at=written.load(std::memory_order_relaxed);
                    const auto count=std::min<std::size_t>(frames,pcm.size()/2-at);
                    std::copy_n(out,count*2,pcm.data()+std::size_t(at)*2);
                    written.store(at+unsigned(count),std::memory_order_release);
                }
                std::fill_n(out,std::size_t(frames)*2,0.f);
            }
            float preview(unsigned frame) const {return pcm[2*frame]-pcm[2*frame+1];}
        } capture;
        auto engine=std::make_unique<AudioEngine>();
        MiniaudioBackend device(*engine);
        require(device.sampleRate()==rate,"Audition restart probe requires a 48 kHz endpoint");
        device.enableTiming(true);
        device.attachObserver(&capture);
        engine->setLoop(false);
        engine->prepare(document,base,rate,false,worker,device.pluginBridgeFrames());
        engine->seek(0,device.playbackServiceFrames());
        const auto *timeline=engine->renderInstrument(0);
        auto *origin=engine->instrument(0);
        const auto generation=engine->playbackGeneration(), budget=std::uint64_t(engine->latencyFrames());
        const auto bridge=isolated?device.pluginBridgeFrames():0u;
        require(engine->hasPreparedProgramSource(0) && origin->latencyFrames()==64+bridge && budget==128+bridge,
                "The device test did not create an independent timeline and audition source");
        device.start();
        const auto wait=[&](auto ready,const char *message){
            const auto deadline=std::chrono::steady_clock::now()+2s;
            while(!ready()){
                require(std::chrono::steady_clock::now()<deadline,message);
                engine->mainThreadTick();
                require(!engine->takePluginProcessingError(),engine->processingErrorReason().c_str());
                std::this_thread::sleep_for(1ms);
            }
        };
        const auto captured=[&]{return capture.written.load(std::memory_order_acquire);};
        wait([&]{return captured()>=4096;},"Device did not fill the startup audio");
        require(engine->previewNote(noteId,0,440,.8,true,0),"Could not sound the held audition note");
        const auto start=captured()+unsigned(budget)+4096;
        wait([&]{return captured()>=start;},"Device did not render the held audition note");
        const auto trigger=captured();
        require(capture.preview(trigger-1)>.01f,"Held audition note is silent before the restart");
        if(wake)SDL_FlushEvent(wake->type());
        if(liveEdit)require(origin->setLiveParameter(1006,.8125),"Could not enqueue the live activation-only latency change");
        else capture.restartTarget.store(origin,std::memory_order_release);
        unsigned wakeEvents=0;
        PluginRestartRequests requests;
        const auto ready=[&]{
            requests.merge(engine->takePluginRestartRequests());
            return requests.sources && engine->sourceReadyForRestartCapture(0);
        };
        if(wake){
            const auto deadline=std::chrono::steady_clock::now()+2s;
            while(std::chrono::steady_clock::now()<deadline){
                SDL_Event event{};
                if(!SDL_WaitEventTimeout(&event,500) || event.type!=wake->type())continue;
                ++wakeEvents;
                engine->mainThreadTick();
                require(!engine->takePluginProcessingError(),engine->processingErrorReason().c_str());
                if(ready())break;
            }
            require(wakeEvents && ready(),"The callback did not wake the control owner for audition capture");
        }else{
            wait(ready,"The callback did not quiesce the suspended audition before a control request");
        }
        require((liveEdit || capture.restartAccepted.load(std::memory_order_acquire)) && requests.sources==1 &&
                engine->requestSourceQuiescence(0),
                "The control owner could not accept the callback's audition restart request");
        AudioEngine::SourceRestartTiming restart;
        auto updated=document;
        require(engine->queueSourceRestart(document,updated,0,&restart,true),"Could not queue the device audition replacement");
        wait([&]{return !engine->programOriginRestartPending() && engine->instrument(0)!=origin;},
             "The device did not adopt the new audition source");
        const auto adopted=engine->sourceRestartAdoptedFrame();
        require(engine->renderInstrument(0)==timeline && engine->playbackGeneration()==generation &&
                engine->latencyFrames()==budget && engine->instrument(0)->latencyFrames()==128+bridge,
                "Audition latency update changed the independent receiver or graph budget");
        const auto heldUntil=captured()+unsigned(budget)+4096;
        wait([&]{return captured()>=heldUntil;},"Device did not render the restored audition note");
        require(!engine->takePluginRestartRequests(),"The replacement executed the latency command again");
        if(liveEdit){
            const std::string_view state=updated.channels.front().pluginState;
            constexpr std::string_view prefix="cwv-plugin-state:";
            require(state.starts_with(prefix),"Live-edit snapshot did not use the plugin state container");
            const auto snapshot=nlohmann::json::parse(state.substr(prefix.size()));
            const auto &parameters=snapshot.at("parameters");
            const auto value=std::ranges::find_if(parameters,[](const auto &parameter){return parameter.at("id")==1006;});
            require(value!=parameters.end() && value->at("value")==.6875 && !value->value("pending",false),
                    "Live-edit snapshot retained the already executed latency command");
        }
        const auto releaseAt=captured();
        require(capture.preview(releaseAt-1)>.01f,"The restored audition note was silent");
        require(engine->previewNote(noteId,0,440,0,false,0),"Could not release the restored audition note");
        const auto end=releaseAt+unsigned(budget)+4096;
        wait([&]{return captured()>=end;},"Device did not render the audition release");
        require(device.stop(),"Could not stop the audition restart probe");
        const auto callback=device.callbackTiming();
        const auto events=device.deviceEvents();
        require(callback.coherent && !callback.invalid && events.started==1 && !events.streamDisrupted(),
                "The WASAPI callback stream was disrupted");
        require(capture.preview(releaseAt-1)-capture.preview(end-1)>.01f,
                "The released audition note continued to sound");
        unsigned gapStart=0,gap=0,maximumGap=0;
        for(auto frame=trigger;frame<releaseAt;++frame){
            const float arranged=capture.pcm[2*frame+1], previous=capture.pcm[2*(frame-1)+1];
            require(std::abs((arranged-previous)-1.f/65536.f)<1e-6f,
                    "The independent arrangement skipped samples during the audition restart");
            if(std::abs(capture.preview(frame))<.005f){
                ++gap;
                if(gap>maximumGap){maximumGap=gap;gapStart=frame-gap+1;}
            }else gap=0;
        }
        require(!gap,"The audition signal did not recover after the latency update");
        std::cout<<"PASS AUDITION_RESTART_WASAPI isolated="<<isolated<<" liveEdit="<<liveEdit<<" rate="<<rate
                 <<" period="<<device.period()<<" bridge="<<bridge<<" callbacks="<<callback.callbacks
                 <<" overBudget="<<callback.overBudget<<" wakeEvents="<<wakeEvents
                 <<" quiesced="<<restart.quiescedFrame<<" controlStart="<<restart.prepareStartFrame
                 <<" published="<<restart.publishFrame<<" adopted="<<adopted
                 <<" captureMs="<<restart.captureMs<<" instanceMs="<<restart.instanceMs<<" prepareMs="<<restart.prepareMs
                 <<" gapOffset="<<(maximumGap?gapStart-trigger:0)
                 <<" gapFrames="<<maximumGap<<" gapMs="<<1000.*maximumGap/rate<<" outputMuted=1\n";
        return 0;
    }
    static int run(const std::filesystem::path &base, const std::filesystem::path &output, Language language, bool light, std::string_view test,const std::filesystem::path &fixture={},bool texturePresent=false) {
        const bool steppeControllers=test.starts_with("steppe-cc-hot-layout");
        const bool deviceSteppe=test.starts_with("steppe-hot-layout-device") ||
                               test.starts_with("steppe-cc-hot-layout-device");
        const bool steppeHotLayout=steppeControllers || deviceSteppe || test=="steppe-hot-layout" || test=="steppe-hot-layout-isolated";
        const bool ordrumboxProgramCase=test=="ordrumbox-program" || test=="ordrumbox-program-isolated";
        const bool clapAudioLayoutCase=test=="clap-audio-layout" || test=="clap-audio-layout-isolated";
        const bool privateLoopNative=test=="plugin-restart-vst3-device-prepared-loop-native";
        const bool privateLoopIsolated=test=="plugin-restart-vst3-device-prepared-loop-isolated";
        const bool privateLoopRestart=privateLoopNative || privateLoopIsolated;
        const auto *linearCoverMode=std::getenv("CENTWEAVE_TEST_LINEAR_COVER");
        const std::string_view linearCoverKind=linearCoverMode?linearCoverMode:"";
        const bool seekOpeningRequested=linearCoverKind=="opening-seek" || linearCoverKind=="opening-seek-long";
        const bool openingLinearCoverTest=(linearCoverKind=="opening" || linearCoverKind=="opening-multi" ||
            linearCoverKind=="opening-multi-cc" || seekOpeningRequested) &&
            (test=="plugin-restart-vst3-device-prepared-native" || test=="plugin-restart-vst3-device-prepared-native-wake" ||
             test=="plugin-restart-vst3-device-prepared-isolated");
        const bool openingMultiReceiverTest=openingLinearCoverTest && linearCoverKind!="opening";
        const bool seekOpeningTest=openingLinearCoverTest && seekOpeningRequested;
        const bool openingMultiCcTest=openingLinearCoverTest && (linearCoverKind=="opening-multi-cc" || seekOpeningTest);
        const bool linearCoverTest=openingLinearCoverTest ||
            ((test=="plugin-restart-vst3-device-prepared-history-24s-native" ||
              test=="plugin-restart-vst3-device-prepared-history-24s") && linearCoverMode);
        const auto *loopCoverMode=privateLoopRestart?std::getenv("CENTWEAVE_TEST_LOOP_COVER"):nullptr;
        const std::string_view loopCoverKind=loopCoverMode?loopCoverMode:"";
        const bool stalledOpeningLoop=privateLoopNative && loopCoverKind=="short-authored-opening-wait";
        const bool shortWrapCover=loopCoverKind=="short-authored" || stalledOpeningLoop;
        const bool repeatDspRestart=loopCoverKind=="multi-mixed-dsp-repeat";
        const bool repeatLoopCommand=loopCoverKind=="multi-mixed-command-repeat" || repeatDspRestart;
        const auto *programProtectionSetting=privateLoopNative && repeatLoopCommand?
            std::getenv("CENTWEAVE_TEST_PREPARED_DIRECT_PROTECTION"):nullptr;
        const bool protectedProgramLoop=programProtectionSetting!=nullptr;
        const auto programProtectionFrames=protectedProgramLoop && std::string_view(programProtectionSetting)=="3072"?
            directVst3PlaybackProtectionShortFrames:directVst3PlaybackProtectionFrames;
        const bool mixedWaitingWrap=loopCoverKind=="multi-mixed-command-waiting-wrap";
        const bool mixedLoopHistory=repeatLoopCommand || mixedWaitingWrap || loopCoverKind=="multi-mixed-command";
        const bool stableLoopPrefix=loopCoverKind=="multi-nonlane-prefix";
        const bool rejectedLoopCover=mixedLoopHistory || loopCoverKind=="multi-rejected-command";
        const bool loopNonLaneHistory=mixedLoopHistory || stableLoopPrefix || loopCoverKind=="multi-nonlane-history" ||
            loopCoverKind=="multi-nonlane-history-wrap";
        const bool loopInheritedHistory=loopCoverMode && (std::string_view(loopCoverMode)=="multi-history-wrap" ||
            std::string_view(loopCoverMode)=="multi-nonlane-history-wrap");
        const bool loopManualHistory=loopInheritedHistory || loopNonLaneHistory ||
            (loopCoverMode && std::string_view(loopCoverMode)=="multi-history");
        const bool loopAutomationWaiting=loopCoverMode && std::string_view(loopCoverMode)=="multi-lane-waiting";
        const bool selectiveLoopWaiting=loopAutomationWaiting || (loopCoverMode && std::string_view(loopCoverMode)=="multi-waiting");
        const bool selectiveLoopCover=shortWrapCover || rejectedLoopCover || loopManualHistory || selectiveLoopWaiting ||
            (loopCoverMode && std::string_view(loopCoverMode)=="multi");
        const bool selectiveWaitingCoverTest=selectiveLoopWaiting ||
            (linearCoverTest && std::string_view(linearCoverMode)=="multi-waiting");
        const bool selectiveCoverTest=(openingLinearCoverTest && openingMultiReceiverTest) ||
            selectiveLoopCover || selectiveWaitingCoverTest || (linearCoverTest && std::string_view(linearCoverMode)=="multi");
        const bool holdCoverThroughWrap=selectiveLoopCover &&
            (shortWrapCover || mixedWaitingWrap || std::getenv("CENTWEAVE_TEST_WAIT_FOR_LOOP_RESTART"));
        const bool delayedLinearCoverTest=linearCoverTest && std::string_view(linearCoverMode)=="late";
        const bool repeatWaitingCoverTest=linearCoverTest &&
            (std::string_view(linearCoverMode)=="nonlane-waiting-repeat" || std::string_view(linearCoverMode)=="waiting-repeat");
        const bool repeatCoverControls=repeatWaitingCoverTest || repeatLoopCommand;
        const bool nonLaneWaitingTest=(selectiveWaitingCoverTest && !loopAutomationWaiting) || (linearCoverTest &&
            (std::string_view(linearCoverMode)=="nonlane-waiting" || std::string_view(linearCoverMode)=="nonlane-waiting-repeat"));
        const bool waitingCoverTest=nonLaneWaitingTest || loopAutomationWaiting || repeatWaitingCoverTest ||
            (linearCoverTest && std::string_view(linearCoverMode)=="waiting");
        const bool nonLaneCoverTest=nonLaneWaitingTest || loopNonLaneHistory ||
            (linearCoverTest && std::string_view(linearCoverMode)=="nonlane");
        const bool manualCoverTest=loopManualHistory || waitingCoverTest || nonLaneCoverTest ||
            (linearCoverTest && std::string_view(linearCoverMode)=="manual");
        const bool preRestartManualTest=manualCoverTest && !nonLaneWaitingTest && !loopAutomationWaiting;
        const bool coverTest=linearCoverTest || loopCoverMode;
        const bool lateCoverControls=linearCoverTest || selectiveLoopWaiting || loopManualHistory;
        const unsigned coverControlOn=stalledOpeningLoop?13777:shortWrapCover?18117:mixedWaitingWrap?61017:openingMultiCcTest?10509:
            openingLinearCoverTest?12017:lateCoverControls?42017:15017;
        const unsigned coverControlOff=shortWrapCover?20331:mixedWaitingWrap?66291:openingLinearCoverTest?15591:lateCoverControls?46291:19291;
        const unsigned repeatControlOn=64013,repeatControlOff=68951;
        const auto lastCoverControl=repeatCoverControls?repeatControlOff:coverControlOff;
        const auto waitingCoverCheckEnd=selectiveWaitingCoverTest?65024u:coverControlOff+256;
        const auto privateReleaseBeat=repeatWaitingCoverTest?4:3;
        const auto privateReleaseProbe=shortWrapCover?23552u:repeatWaitingCoverTest?97792u:73728u;
        const unsigned loopFixtureLength=shortWrapCover?24576u:96000u;
        const auto coverCaptureBase=loopInheritedHistory?loopFixtureLength:0u;
        const auto referenceEnd=shortWrapCover?loopFixtureLength+4096:holdCoverThroughWrap?100096u:privateReleaseProbe;
#ifdef _WIN32
        struct ScopedRestartSignal {
            HANDLE event=nullptr,ack=nullptr,ownerMapping=nullptr;
            volatile LONG *owner=nullptr;
            bool clearMidiChannel=false,oldestReceiver=false,gestureProbe=false;
            bool arm(bool bindAudioOwner,bool oldest=false,bool secondGesture=false,bool injectSecondGesture=false){
                const auto name=L"Local\\CentweaveVst3Restart-"+pathFromUtf8(newId()).wstring();
                event=CreateEventW(nullptr,FALSE,FALSE,name.c_str());
                ack=CreateEventW(nullptr,FALSE,FALSE,(name+L"-ack").c_str());
                if(!event || !ack || !SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",name.c_str()))return false;
                if(!bindAudioOwner)return true;
                if(oldest){
                    oldestReceiver=SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_OLDEST",L"1")!=0;
                    if(!oldestReceiver)return false;
                }
                if(secondGesture){
                    gestureProbe=SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_ON_SECOND_GESTURE",
                                                         injectSecondGesture?L"1":L"0")!=0;
                    if(!gestureProbe)return false;
                }
                const DWORD ownerBytes=(gestureProbe?8:oldestReceiver?4:1)*sizeof(LONG);
                ownerMapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,
                    ownerBytes,(name+L"-owner").c_str());
                if(ownerMapping)owner=static_cast<volatile LONG *>(MapViewOfFile(ownerMapping,FILE_MAP_WRITE,0,0,ownerBytes));
                return owner!=nullptr;
            }
            ~ScopedRestartSignal(){
                if(owner)UnmapViewOfFile(const_cast<LONG *>(owner));
                if(ownerMapping)CloseHandle(ownerMapping);
                if(!event)return;
                SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_SIGNAL",nullptr);
                SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_MIN_FRAME",nullptr);
                if(oldestReceiver)SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_OLDEST",nullptr);
                if(gestureProbe)SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_ON_SECOND_GESTURE",nullptr);
                if(clearMidiChannel)SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",nullptr);
                CloseHandle(event);
                if(ack)CloseHandle(ack);
            }
        } loopCoverSignal;
        if(coverTest && !rejectedLoopCover){
            // The audio-owner filter keeps a concurrently replaying standby
            // from consuming signals intended for device playback.
            const bool bindAudioOwner=(openingLinearCoverTest && test!="plugin-restart-vst3-device-prepared-isolated") ||
                (shortWrapCover && privateLoopNative);
            require(loopCoverSignal.arm(bindAudioOwner),"Could not arm the prepared VST3 restart signal");
        }
#endif
        const bool privateDeviceNativeWake=test=="plugin-restart-vst3-device-prepared-native-wake";
        const bool privateLongNative=privateLoopNative || test=="plugin-restart-vst3-device-prepared-history-24s-native";
        const bool privateDeviceNative=privateDeviceNativeWake || privateLongNative ||
                                       test=="plugin-restart-vst3-device-prepared-native";
        const bool privateDeviceRetry=test=="plugin-restart-vst3-device-prepared-isolated-retry";
        const int privateHistoryBeats=shortWrapCover?8:(privateLoopRestart || privateLongNative || test=="plugin-restart-vst3-device-prepared-history-24s" ||
                                       (seekOpeningTest && linearCoverKind=="opening-seek-long"))?48:
                                      (test=="plugin-restart-vst3-device-prepared-history-4s" || seekOpeningTest)?8:0;
        const unsigned privateHistoryFrames=unsigned(privateHistoryBeats)*24000;
        const bool privateDeviceIsolated=privateDeviceRetry || (privateHistoryBeats && !privateDeviceNative) ||
                                         test=="plugin-restart-vst3-device-prepared-isolated";
        const bool privateDeviceRestart=privateDeviceNative || privateDeviceIsolated;
#ifdef _WIN32
        if((seekOpeningTest || shortWrapCover) && privateDeviceIsolated){
            // A long private replay may still be processing the historical prefix.
            // It must not consume the restart signal intended for audible playback.
            const auto firstAudible=std::to_wstring(privateHistoryFrames+(shortWrapCover?12800:8192));
            require(SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_MIN_FRAME",firstAudible.c_str()),
                    "Could not scope the restart signal to audible playback");
        }
#endif
        const bool wakeRestart=privateDeviceNativeWake || privateLongNative || privateDeviceIsolated ||
                               test=="plugin-restart-vst3-device-isolated-repeat-wake";
        const bool compareRestartWait=wakeRestart || test=="plugin-restart-vst3-device-isolated-repeat-wait";
        const bool repeatedDeviceRestart=!privateDeviceRestart &&
            (compareRestartWait || test=="plugin-restart-vst3-device-isolated-repeat");
        const bool insertDeviceRepeatNative=test=="plugin-restart-vst3-device-insert-repeat-native";
        const bool insertDeviceRepeat=insertDeviceRepeatNative || test=="plugin-restart-vst3-device-insert-repeat-isolated";
        const bool duskProbe=test=="plugin-restart-vst3-dusk-eq-metadata";
        const bool duskNative=test=="plugin-restart-vst3-device-dusk-eq-native";
        const bool duskEq=duskProbe || duskNative || test=="plugin-restart-vst3-device-dusk-eq-isolated";
        const char *oversamplingFixture=duskEq?"4K EQ 2":"QuadMorphFilter";
        const bool duskAutomation=duskEq && !duskProbe && std::getenv("CENTWEAVE_TEST_DUSK_OVERSAMPLING_READ");
        const bool duskEditor=duskEq && !duskProbe && std::getenv("CENTWEAVE_TEST_DUSK_OVERSAMPLING_EDITOR");
        constexpr unsigned duskGrowFrame=24576,duskShrinkFrame=65536;
        const bool quadProbe=duskProbe || test=="plugin-restart-vst3-quad-metadata";
        const bool quadLong=duskEq || test=="plugin-restart-vst3-device-quad-long-native" ||
                            test=="plugin-restart-vst3-device-quad-long-isolated";
        const bool quadDeviceNative=quadProbe || duskNative || test=="plugin-restart-vst3-device-quad-native" ||
                                    test=="plugin-restart-vst3-device-quad-long-native";
        const bool quadDevice=quadDeviceNative || quadLong || test=="plugin-restart-vst3-device-quad-isolated";
        const bool insertDeviceDry=quadDevice || insertDeviceRepeat || test=="plugin-restart-vst3-device-insert-dry";
        const bool insertDeviceRestart=insertDeviceDry || test=="plugin-restart-vst3-device-insert";
        const bool paintPriority=test=="plugin-restart-vst3-device-mixed-paint-priority";
        const bool paintControl=test=="plugin-restart-vst3-device-mixed-paint-control";
        const bool paintScenario=paintPriority || paintControl;
        const bool mixedDevice=paintScenario || test=="plugin-restart-vst3-device-mixed-native" ||
                               test=="plugin-restart-vst3-device-mixed-isolated";
        const bool simultaneousDevice=mixedDevice || test=="plugin-restart-vst3-device-simultaneous-native" ||
                                      test=="plugin-restart-vst3-device-simultaneous-isolated";
        const bool burstRestartWake=simultaneousDevice && !mixedDevice &&
            std::getenv("CENTWEAVE_TEST_DEVICE_BURST_WAKE");
        const bool deviceRestart=privateDeviceRestart || insertDeviceRestart || repeatedDeviceRestart || simultaneousDevice ||
                                 test=="plugin-restart-vst3-device-native" || test=="plugin-restart-vst3-device-isolated";
        const bool simultaneousRestart=simultaneousDevice || test=="plugin-restart-vst3-simultaneous-native" ||
                                       test=="plugin-restart-vst3-simultaneous-isolated";
        const bool vst3Restart=deviceRestart || simultaneousRestart || test=="plugin-restart-vst3-native" ||
                               test=="plugin-restart-vst3-isolated";
        const bool nativeRestart=privateDeviceNative || insertDeviceRepeatNative || quadDeviceNative ||
                                 (simultaneousRestart && test.ends_with("-native")) ||
                                 test=="plugin-restart-native" || test=="plugin-restart-layout-native" || test=="plugin-restart-latency-native" || test=="plugin-restart-vst3-native" || test=="plugin-restart-vst3-device-native";
        if(vst3Restart)test="plugin-restart-latency";
        else if(nativeRestart)test.remove_suffix(7);
        const bool staleMpeOutput=test=="plugin-mpe-output-stale" || test=="plugin-mpe-output-stale-isolated";
        require(staleMpeOutput || steppeHotLayout || clapAudioLayoutCase || ordrumboxProgramCase || test == "effect-loop-edge" || test == "effect-loop-edge-isolated" || test == "effect-loop-native" || test == "effect-loop-native-isolated" || test == "effect-loop-take" || test == "effect-loop-take-isolated" || test == "eq-loop-take" || test == "plugin-loop-native-parameter-short-isolated" || test == "plugin-loop-parameter-clock" || test == "plugin-loop-parameter-clock-isolated" || test == "plugin-loop-parameter-write" || test == "plugin-loop-parameter-write-isolated" || test == "plugin-clap-native-parameter" || test == "plugin-clap-native-parameter-isolated" || test == "plugin-loop-native-parameter" || test == "plugin-loop-native-parameter-isolated" || test == "plugin-native-parameter" || test == "plugin-native-parameter-isolated" || test == "plugin-timeline-parameter" || test == "plugin-timeline-parameter-isolated" || test == "plugin-loop-first" || test == "plugin-loop-first-isolated" || test == "plugin-loop-history" || test == "plugin-loop-history-isolated" || test == "plugin-input-edit-loss" || test == "plugin-input-edit-loss-isolated" || test == "plugin-mpe-output" || test == "plugin-mpe-output-isolated" || test == "workflow-interactions" || test == "plugin-midi-cc-realtime" || test == "transport-feedback" || test == "responsive-workspace" || test == "responsive-panels" || test == "responsive-toolbar" || test == "future-cc-update" || test == "future-cc-update-isolated" || test == "future-cc-device" || test == "future-cc-device-isolated" || test == "future-cc-device-add" || test == "future-cc-device-add-isolated" || test == "future-cc-device-first" || test == "future-cc-device-first-isolated" || test == "future-cc-device-first-late-isolated" || test == "future-cc-device-first-loop" || test == "future-cc-device-first-loop-isolated" || test == "future-cc-device-first-loop-history" || test == "future-cc-device-first-loop-history-isolated" || test == "future-cc-deadline" || test == "sysex-note-update" || test == "sysex-note-update-isolated" || test == "shortcut-focus" || test == "tempo-sampler" || (test == "tempo-sampler-device" || test == "tempo-sampler-device-half" || test == "tempo-sampler-device-half-trace" || test == "tempo-sampler-device-normal" || test == "tempo-sampler-device-double" || test == "tempo-sampler-device-double-unison" || test == "tempo-sampler-device-double-transposed" || test == "tempo-sampler-device-double-transposed-trace" || test == "tempo-sampler-device-burst") || test == "additive" || test == "spectral-mask" || test == "harmonics" || test == "plugin-input-parameter" || test == "plugin-input-parameter-isolated" || test == "plugin-midi-repair" || test == "plugin-midi-repair-isolated" || test == "plugin-midi-bank" || test == "plugin-midi-bank-isolated" || test == "plugin-midi-history" || test == "plugin-midi-history-isolated" || test == "midi-sysex-recording" || test == "midi-sysex" || test == "plugin-program-preset" || test == "plugin-program-preset-isolated" || test == "plugin-program-preset-dexed" || test == "plugin-program-preset-dexed-isolated" || test == "plugin-program-preset-dexed-bank-cc" || test == "plugin-program-preset-dexed-bank-cc-isolated" || test == "plugin-program-preset-dexed-clap" || test == "plugin-program-preset-dexed-clap-isolated" || test == "plugin-program-preset-dexed-clap-bank" || test == "plugin-program-preset-dexed-clap-bank-isolated" || test == "plugin-program-preset-dexed-clap-bank-cc" || test == "plugin-program-preset-dexed-clap-bank-cc-isolated" || test == "plugin-program-preset-dexed-clap-bank-cc-learn" || test == "plugin-program-preset-dexed-clap-bank-cc-learn-isolated" || test == "plugin-program-preset-dynamic" || test == "plugin-program-preset-dynamic-isolated" || test == "plugin-program-preset-dynamic-ports" || test == "plugin-program-preset-dynamic-ports-isolated" || test == "plugin-program-preset-dynamic-latency" || test == "sf2-deadline-retry" || test == "sf2-ended-restore" || test == "sf2-limiter-bypass-live" || test == "sf2-limiter-lookahead-rebuild" || test == "sf2-reverb-predelay-live" || test == "sf2-pitch-live-ui" || test == "sf2-pressure-live-ui" || test == "sf2-brightness-live-ui" || test == "sf2-note-loop-undo" || test == "sf2-note-undo" || test == "sf2-automatic-restore" || test == "sf2-expression-reset" || test == "sf2-control-history" || test == "playback-registry" || test == "sampler-control-history" || test == "midi-gate-edit" || test == "midi-held-pitch" || test == "midi-note-update" || test == "audio-comp" || test == "audio-punch" || test == "audio-loop" || test == "midi-realtime" || test == "midi-events" || test == "midi-program" || test == "performance-window" || test == "performance-1080p" || test == "plugin-midi-cc-isolated" || test == "plugin-midi-cc" || test == "raster-tuning" || test == "raster-sfx" || test == "raster-import" || test == "raster-custom" || test == "raster-params" || test == "sampler-cc" || test == "midi-cc" || test == "midi-export" || test == "midi-mpe" || test == "time-stretch" || test == "plugin-sidechain" || test == "plugin-restart-latency" || test == "plugin-restart-layout" || test == "plugin-restart" || test == "plugin-failure" || test == "performance-unique" || test == "performance" || test == "smoke" || test == "layout" || test == "transport" || test == "roll" || test == "playlist" || test.starts_with("playlist-plugin-history") || test == "playlist-sf2-linear" || test == "mixer" || test == "dialogs", "Unknown GUI test case");
        std::filesystem::create_directories(output);
        const auto user = output / "user-data";
        std::filesystem::create_directories(user);
        gui::Font font;
        font.load(base / "resources/fonts/CentweaveSansSC-Regular.ttf");
        gui::Gui gui(font);
        struct EventScope {
            bool active;
            explicit EventScope(bool enable) : active(enable) {
                if (active && !SDL_InitSubSystem(SDL_INIT_EVENTS))
                    throw std::runtime_error(SDL_GetError());
            }
            ~EventScope() { if (active) SDL_QuitSubSystem(SDL_INIT_EVENTS); }
        } restartEvents(compareRestartWait || deviceSteppe || burstRestartWake);
        std::optional<PluginRestartWake> restartWake;
        if(wakeRestart || deviceSteppe || burstRestartWake){
            restartWake.emplace();
            require(restartWake->type()!=0,"Could not register plugin restart wake event");
        }
        auto appOwner = std::make_unique<AppShell>(base, user, false);
        auto &app = *appOwner;
        // An unavailable native chooser selects the actual built-in browser.
        // Device-free rendering must not call GetOpenFileNameW / desktop portals.
        app.fileChooser_ = [](FileDialogKind) {return std::optional<std::filesystem::path>{};};
        app.configureUi(language, light, false);
        gui::Surface surface;
        gui::ParallelRenderer rasterizer;
        float width = 1440, height = 900;
        double clock = 0;
        auto frame = [&](gui::Input input = {}) {
            clock += 1.0 / 30;
            gui.beginFrame(input, width, height, clock);
            app.draw(gui);
            gui.endFrame();
        };
        auto shot = [&](const char *name) {
            for (int i = 0; i < 3; ++i) frame();
            surface.resize(int(width), int(height));
            rasterizer.render(surface,gui.drawOrder(),1,gui.theme().desktop);
            const auto path = output / (std::string(name) + (language == Language::Chinese ? "-zh" : "-en") + (light ? "-light" : "-dark") + ".png");
            gui::writePng(surface, path);
            require(std::filesystem::file_size(path) > 1000, "Empty GUI screenshot");
            std::cout << pathToUtf8(path) << std::endl;
        };
        auto click = [&](gui::Vec2 point, int count = 1) {
            gui::Input input;input.mouse = point;
            frame(input);frame(input);
            input.buttons[0] = true;input.presses[0] = 1;input.clickCount[0] = count;
            frame(input);
            input.buttons[0] = false;input.presses[0] = 0;input.clickCount[0] = 0;input.releases[0] = 1;
            frame(input);
            input.releases[0] = 0;frame(input);
        };
        auto key = [&](gui::Key key, unsigned mods = 0) {
            gui::Input input;input.mods = mods;input.keys.push_back({key, mods, false});frame(input);frame();
        };
        auto textPoint = [&](std::string_view text) {
            std::optional<gui::Vec2> point;
            for(const auto *list : gui.drawOrder())
                for(const auto &command : list->commands())
                    if(command.type == gui::DrawCmd::Text &&
                       std::string_view(list->textData()).substr(command.offset, command.count) == text)
                        point = gui::Vec2{command.rect.cx(), command.rect.cy()};
            if(!point)std::cerr<<"Missing UI text: "<<text<<std::endl;
            require(point.has_value(), "Expected UI text was not rendered");
            return *point;
        };
        auto queueLoopRange=[&](std::string_view fromStart,std::string_view fromEnd,
                                const char *toStart,const char *toEnd){
            frame();frame();
            click(textPoint(localized("Next loop range...",language)));
            frame();
            auto editLoopBeat=[&](const char *label,std::string_view before,const char *after){
                const auto row=textPoint(localized(label,language));
                std::optional<gui::Vec2> field;
                for(const auto *list:gui.drawOrder())for(const auto &command:list->commands())
                    if(command.type==gui::DrawCmd::Text && std::abs(command.rect.cy()-row.y)<4 &&
                        std::string_view(list->textData()).substr(command.offset,command.count)==before)
                        field=gui::Vec2{command.rect.cx(),command.rect.cy()};
                require(field.has_value(),"Queued loop beat field was not drawn");
                click(*field,2);require(gui.keyboardCaptured(),"Loop range number did not capture the keyboard");
                key(gui::Key::A,gui::ModCtrl);
                gui::Input input;input.text=after;frame(input);key(gui::Key::Enter);
            };
            editLoopBeat("Loop start / beats",fromStart,toStart);
            editLoopBeat("Loop end / beats",fromEnd,toEnd);
            click(textPoint(localized("Queue loop range",language)));
        };
        app.pendingProjectAction_ = AppShell::ProjectAction::Demo;
        app.completeProjectAction();
        frame();frame();
#include "../../tests/Sf2AutomaticRestoreUiCase.h"
#include "../../tests/HarmonicUiCase.h"
#include "../../tests/SpectralMaskUiCase.h"
#include "../../tests/AdditiveUiCase.h"
#include "../../tests/TempoSamplerUiCase.h"
#include "../../tests/ShortcutFocusUiCase.h"
#include "../../tests/TransportFeedbackUiCase.h"
#include "../../tests/WorkflowInteractionUiCase.h"
#include "../../tests/ResponsiveToolbarUiCase.h"
#include "../../tests/ResponsivePanelsUiCase.h"
#include "../../tests/ResponsiveWorkspaceUiCase.h"
#include "../../tests/PluginInputParameterUiCase.h"
#include "../../tests/Sf2DeadlineRetryUiCase.h"
#include "../../tests/Sf2ExpressionUiCase.h"
#include "../../tests/PlaybackRegistryUiCase.h"
#include "../../tests/SamplerControlUiCase.h"
#include "../../tests/MidiGateUiCase.h"
#include "../../tests/MidiHeldPitchUiCase.h"
#include "../../tests/MidiNoteUpdateUiCase.h"
#include "../../tests/SysExNoteUpdateUiCase.h"
#include "../../tests/AudioCompUiCase.h"
        if(test=="audio-punch"){
            app.stop();app.document_=demoDocument();app.document_.channels.resize(1);app.document_.channels[0].kind="sampler";app.document_.channels[0].asset.clear();
            app.document_.patterns.resize(1);app.document_.patterns[0].notes.clear();app.document_.patterns[0].midiControls.clear();app.document_.clips.clear();app.document_.tempo.clear();app.document_.bpm=120;app.document_.loopRange=false;app.loop_=false;app.seekBeat_=2;
            app.recordingChannels_=2;
            app.startInputSession(nullptr,false,false);
            const auto recordingKey=app.latencyDeviceKey();
            app.closeInputSession();
            app.latencyProfiles_={{recordingKey,137,false,true}};
            app.recordingChannels_=1;
            const auto original=app.document_;app.openRecording();frame();frame();click(textPoint(localized("Mono",language)));click(textPoint(localized("Stereo",language)));click(textPoint(localized("Manual Punch In / Out",language)));
            require(app.recordingManualPunchEnabled_ && app.recordingAccompaniment_ && !app.recordingPunchEnabled_ && !app.recordingLoopEnabled_,"Manual Punch mode not applied");shot("audio-punch-setup");
            click(textPoint(localized("Start recording",language)));require(app.recorder_ && app.recorder_->manualPunch() && app.headlessInput_ && app.recordingError_.empty(),"Manual Punch did not start");shot("audio-punch-armed");
            std::vector<float> input(8192*2),audio(512*2);for(unsigned i=0;i<8192;++i){input[i*2]=float(std::sin(i*.071)*.25);input[i*2+1]=-float(std::cos(i*.049)*.12);}unsigned cursor=0;
            auto feed=[&](unsigned end){while(cursor<end){const auto n=std::min(256u,end-cursor);app.headlessInput_->process(input.data()+cursor*2,audio.data(),n);cursor+=n;}frame();frame();};
            feed(512);
            require(app.recorder_->compensationFrames()==137,"Recording did not preserve its applied compensation");
            textPoint(std::string(localized("Applied recording compensation",language))+
                      " +2.854 ms (+137 "+localized("frames",language)+")");
            click(textPoint(localized("Punch In",language)));require(app.recorder_->punchPending(),"Punch In not queued");feed(1700);click(textPoint(localized("Punch Out",language)));click(textPoint(localized("Monitor input",language)));require(app.monitorEnabled_,"Monitoring toggle failed during Punch");
            feed(2300);click(textPoint(localized("Punch In",language)));feed(3900);click(textPoint(localized("Punch Out",language)));click(textPoint(localized("Monitor input",language)));require(!app.monitorEnabled_,"Monitoring could not be disabled between punches");
            feed(4500);click(textPoint(localized("Punch In",language)));feed(5300);frame();shot("audio-punch-active");click(textPoint(localized("Stop and add take",language)));
            require(app.recorder_ && app.recordingPostroll_ && app.recorder_->punchOpen(),
                    "Manual Punch stopped before collecting the compensated tail");
            feed(5364);
            require(app.recorder_ && app.recorder_->frames()==5364 && !app.recorder_->punchOpen() &&
                    app.headlessInput_->recordingPhase()==RecordingPhase::Postroll &&
                    app.engine_.position()==48000+5300,
                    "Post-roll did not close Punch at Stop while freezing accompaniment");
            feed(5500);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);while(app.recordingFuture_.valid() && std::chrono::steady_clock::now()<deadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(!app.recorder_ && !app.recordingFuture_.valid() && !app.recordingPartial_ && app.recordingError_.empty(),("Manual Punch import failed: "+app.recordingError_).c_str());
            require(app.document_.channels.size()==2 && app.document_.clips.size()==3,"Three punches did not share one instrument track");
            const auto path=app.recordingPath_;const auto raw=SampleAsset::load(path);require(raw.frames()==5437 && std::equal(raw.stereo.begin(),raw.stereo.end(),input.begin()),"Punch monitoring changed dry WAV");
            const auto journal=recordingJournalPath(path);const auto take=readRecordingTake(journal);require(take.punch && take.compensationFrames==137 &&
                    take.punchBoundaries==std::vector<std::uint64_t>{512,1700,2300,3900,4500,5300},"Punch UI boundaries were not acknowledged at callback positions");
            const auto &lastPart=app.document_.clips.back();
            const auto &lastNote=app.document_.patterns.back().notes.front();
            const TempoMap punchTempo(app.document_);
            require(std::llround(punchTempo.secondsAt(lastPart.start.value())*48000)==48000+4500 &&
                    std::llround(punchTempo.secondsAt(lastPart.length.value())*48000)==800 &&
                    std::llround(lastNote.sampleOffsetSeconds*48000)==4637,
                    "Last Punch did not use the compensated tail at its original timeline position");
            const auto saved=app.document_;app.recordingOpen_=false;app.playlistBeatWidth_=500;app.playlistFirstBeat_=1.95;frame();shot("audio-punch-parts");
            app.saveTo(output/"audio-punch.cwv");require(loadProject(output/"audio-punch.cwv")==saved,"Punch source offsets lost on save/reopen");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Punch import undo not atomic");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"Punch import redo failed");
            auto checkpoint=nlohmann::json::parse(std::ifstream(journal));checkpoint["acknowledged"]=false;{std::ofstream f(journal,std::ios::binary);f<<checkpoint.dump();}
            app.recordingRecoveryRows_={readRecordingTake(journal)};app.recordingRecoveryRow_=0;app.startRecordingRecovery();const auto recoveryDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            while(app.recordingRecoveryFuture_.valid() && std::chrono::steady_clock::now()<recoveryDeadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(app.recoveredRecording_ && app.recordingRecoveryError_.empty(),"Punch recovery copy failed");app.addRecoveredRecording();require(app.document_.channels.size()==3 && app.document_.clips.size()==6,"Recovered Punch lost its gaps or created one track per piece");
            app.saveTo(output/"audio-punch-recovered.cwv");require(loadProject(output/"audio-punch-recovered.cwv")==app.document_,"Recovered Punch project lost source offsets");key(gui::Key::Z,gui::ModCtrl);require(app.document_==saved,"Recovered Punch import undo failed");
            // An ordinary take applies compensation at import instead of
            // expressing it as per-note offsets on a Punch region.
            app.recordingManualPunchEnabled_=false;
            app.recordingAccompaniment_=true;
            constexpr unsigned stopAt=1400;
            std::vector<float> impulseInput(1600*2);
            struct PlacementCase {unsigned rate;double origin;int advance;bool tempoRamp;};
            constexpr std::array placementCases{
                PlacementCase{48000,0.,137,true},PlacementCase{48000,4.25,137,true},
                PlacementCase{48000,4.25,-137,true},PlacementCase{192000,.01,125,false},
                PlacementCase{48000,1000.75/288000.,0,false}};
            for(const auto [takeRate,origin,advance,tempoRamp]:placementCases){
                app.stop();
                app.document_=original;
                if(tempoRamp)app.document_.tempo={{"take-accelerando",Beat{},120,true},{"take-fast",Beat(8),240,false}};
                else app.document_.bpm=10;
                app.seekBeat_=origin;
                app.audioSettings_.sampleRate=takeRate;
                auto keyForRate=recordingKey;
                keyForRate.rate=keyForRate.inputRate=keyForRate.outputRate=takeRate;
                app.latencyProfiles_={{keyForRate,advance,true,true}};
                const auto beforeTake=app.document_;
                const auto takeFrames=stopAt+unsigned(std::max(0,advance));
                const std::array impulses{advance?45u:0u,649u,1021u,1464u,takeFrames-1};
                std::fill(impulseInput.begin(),impulseInput.end(),0.f);
                for(const auto sourceFrame:impulses){
                    impulseInput[sourceFrame*2]=.25f;
                    impulseInput[sourceFrame*2+1]=-.125f;
                }
                const TempoMap tempo(app.document_);
                const auto captureStart=std::int64_t(tempo.secondsAt(origin)*takeRate);
                app.openRecording();frame();frame();
                click(textPoint(localized("Start recording",language)));
                require(app.recorder_ && !app.recorder_->manualPunch() && app.headlessInput_ &&
                        app.recorder_->compensationFrames()==advance && app.engine_.position()==std::uint64_t(captureStart),
                        "Ordinary compensated recording did not start from its playhead");
                const auto collect=[&](unsigned first,unsigned end){
                    while(first<end){
                        const auto count=std::min(256u,end-first);
                        app.headlessInput_->process(impulseInput.data()+first*2,audio.data(),count);
                        first+=count;
                    }
                    frame();frame();
                };
                collect(0,stopAt);
                click(textPoint(localized("Stop and add take",language)));
                if(advance>0){
                    require(app.recordingPostroll_ && app.headlessInput_,"Ordinary take lost latency post-roll");
                    collect(stopAt,takeFrames);
                }
                const auto finish=std::chrono::steady_clock::now()+std::chrono::seconds(15);
                while(app.recordingFuture_.valid() && std::chrono::steady_clock::now()<finish){
                    frame();
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                require(!app.recorder_ && !app.recordingFuture_.valid() && !app.recordingPartial_ &&
                        app.recordingError_.empty() && app.document_.clips.size()==1 &&
                        app.document_.channels.size()==2,"Ordinary compensated take failed to import");
                const auto source=SampleAsset::load(app.recordingPath_);
                require(source.frames()==takeFrames &&
                        std::equal(source.stereo.begin(),source.stereo.end(),impulseInput.begin()),
                        "Recording compensation modified the dry WAV");
                std::vector<std::int64_t> expected;
                for(const auto sourceFrame:impulses){
                    const auto aligned=captureStart+sourceFrame-advance;
                    if(sourceFrame<takeFrames && aligned>=0)expected.push_back(aligned);
                }
                std::sort(expected.begin(),expected.end());
                const auto verifyPlacement=[&](std::string_view kind){
                    const auto project=output/(std::string(kind)+"-placement-"+std::to_string(captureStart)+"-"+
                                               std::to_string(advance)+".cwv");
                    app.saveTo(project);
                    const auto reopened=loadProject(project);
                    require(reopened==app.document_,"Ordinary recording placement failed to roundtrip");
                    auto playback=std::make_unique<AudioEngine>();
                    playback->setLoop(false);playback->prepare(reopened,project.parent_path(),takeRate,true);
                    const auto renderFrames=unsigned(captureStart)+takeFrames+512;
                    std::vector<float> rendered(renderFrames*2);
                    playback->process(rendered.data(),renderFrames);
                    std::vector<std::int64_t> actual;
                    for(unsigned i=0;i<renderFrames;++i)
                        if(std::abs(rendered[i*2])>.001f || std::abs(rendered[i*2+1])>.001f)
                            actual.push_back(i);
                    std::cout<<"RECORDING_PLACEMENT kind="<<kind<<" rate="<<takeRate<<" origin="<<origin
                             <<" advance="<<advance<<" captureStart="<<captureStart<<" dryFrames="<<takeFrames
                             <<" impulses="<<actual.size()<<" firstExpected="<<expected.front()
                             <<" firstActual="<<(actual.empty()?-1:actual.front())<<" exact="<<(actual==expected)<<'\n';
                    require(actual==expected,"Reopened recording audio differs from the compensated sample positions");
                };
                verifyPlacement("ordinary");
                if(takeRate==192000 || !advance){
                    const auto journal=recordingJournalPath(app.recordingPath_);
                    auto checkpoint=nlohmann::json::parse(std::ifstream(journal));
                    checkpoint["acknowledged"]=false;
                    {std::ofstream file(journal,std::ios::binary);file<<checkpoint.dump();}
                    app.document_=beforeTake;
                    app.recordingRecoveryRows_={readRecordingTake(journal)};
                    app.recordingRecoveryRow_=0;
                    app.startRecordingRecovery();
                    const auto recoveredBy=std::chrono::steady_clock::now()+std::chrono::seconds(15);
                    while(app.recordingRecoveryFuture_.valid() && std::chrono::steady_clock::now()<recoveredBy){
                        frame();
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                    require(app.recoveredRecording_ && app.recordingRecoveryError_.empty(),"Ordinary recording recovery failed");
                    app.addRecoveredRecording();
                    require(app.document_.clips.size()==1,"Recovered recording did not create its clip");
                    verifyPlacement("recovered");
                }
            }
            std::cout<<"PASS continuous Punch UI: actual arm/start, repeated In/Out, monitoring on/off, open-gate stop, one track/three parts, dry WAV, save/undo and recovery import\n";return 0;
        }
        if(test=="audio-loop"){
            app.stop();app.document_=demoDocument();app.document_.channels.resize(1);app.document_.channels[0].kind="sampler";app.document_.channels[0].asset.clear();
            for(auto &p:app.document_.patterns){p.notes.clear();p.midiControls.clear();}app.document_.clips.clear();app.document_.tempo.clear();app.document_.bpm=120;
            app.document_.loopRange=true;app.document_.loopStart=Beat(2);app.document_.loopEnd=Beat(35,16);app.loop_=false;app.seekBeat_=0;
            const auto original=app.document_;app.openRecording();frame();frame();click(textPoint(localized("Mono",language)));click(textPoint(localized("Stereo",language)));click(textPoint(localized("Loop audio takes",language)));
            require(app.recordingLoopEnabled_ && app.recordingAccompaniment_ && !app.recordingPunchEnabled_,"Loop recording checkbox not applied");shot("audio-loop-setup");
            click(textPoint(localized("Start recording",language)));require(app.recorder_ && app.headlessInput_ && app.recordingError_.empty(),"Loop recording did not start");
            const auto loop=compileAudioRecordingLoop(original,app.recordingRate_);const auto count=loop.frames*2+loop.frames/2;
            std::vector<float> input(count*2),audio(1024);for(std::size_t i=0;i<count;++i){input[i*2]=float((i*37)%1021)/2048;input[i*2+1]=-float((i*13)%509)/1024;}
            std::uint64_t cursor=0;
            const auto capture=[&](std::uint64_t end){
                while(cursor<end){
                    const auto n=unsigned(std::min<std::uint64_t>((cursor%2)?17:256,end-cursor));
                    app.headlessInput_->process(input.data()+cursor*2,audio.data(),n);cursor+=n;
                }
            };
            capture(loop.frames);
            const auto *recorder=app.recorder_.get();
            queueLoopRange("2.000","2.188","3","4");
            require(app.nextRecordingLoopRange_ && app.nextRecordingLoopRange_->start==Beat(3) &&
                app.nextRecordingLoopRange_->end==Beat(4) && app.recorder_.get()==recorder &&
                app.document_==original,"Queued audio loop range changed the active take");
            capture(count);
            require(app.engine_.position()==loop.firstFrame+count%loop.frames,"Loop capture did not follow accompaniment");frame();shot("audio-loop-recording");click(textPoint(localized("Stop and add take",language)));
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            while(app.recordingFuture_.valid() && std::chrono::steady_clock::now()<deadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(!app.recorder_ && !app.recordingFuture_.valid() && !app.recordingPartial_ && app.recordingError_.empty(),"Loop take import failed");
            require(app.document_.channels.size()==2 && app.document_.channels.back().recordedTakes && app.document_.channels.back().recordedTakes->regions.size()==3,"Loop did not create one track with three takes");
            const auto rawPath=app.recordingPath_;const auto raw=SampleAsset::load(rawPath);require(raw.stereo==input,"Loop UI recording changed stereo input");
            app.recordingOpen_=false;frame();frame();
            require(!app.nextRecordingLoopRange_ && app.document_.loopStart==Beat(3) && app.document_.loopEnd==Beat(4) &&
                app.document_.channels.back().recordedTakes->at==original.loopStart,
                "New audio loop range did not apply after the original take imported");
            const auto withNewRange=app.document_;
            key(gui::Key::Z,gui::ModCtrl);
            auto onlyTake=withNewRange;onlyTake.loopStart=original.loopStart;onlyTake.loopEnd=original.loopEnd;
            require(app.document_==onlyTake,"Undoing a queued audio range removed its take");
            const auto saved=app.document_;app.channelSettingsOpen_=true;frame();frame();
            auto takeLabel=[&](unsigned index){const auto &g=*app.document_.channels.back().recordedTakes;const auto &r=g.regions[index];char text[96];std::snprintf(text,sizeof(text),"%s %llu | %.3f s",localized("Take",language),static_cast<unsigned long long>(r.pass+1),double(r.frames)/g.rate);return std::string(text);};
            const auto firstLabel=takeLabel(0);click(textPoint(takeLabel(2)));click(textPoint(firstLabel));require(app.document_.channels.back().recordedTakes->selected==0,"Actual take combo did not select first pass");
            const auto selected=app.document_;shot("audio-loop-selection");key(gui::Key::Z,gui::ModCtrl);require(app.document_==saved,"Take selection undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==selected,"Take selection redo failed");
            frame();click(textPoint(localized("Remove selected pass",language)));require(app.document_.channels.back().recordedTakes->regions.size()==2,"Actual remove-pass button failed");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==selected && SampleAsset::load(rawPath).stereo==raw.stereo,"Removing pass destroyed WAV or could not be undone");
            app.saveTo(output/"audio-loop.cwv");require(loadProject(output/"audio-loop.cwv")==selected,"Selected loop take save/reopen failed");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==saved,"Undo selection after save failed");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Loop import not one undo transaction");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"Loop import redo failed");
            const auto journal=recordingJournalPath(rawPath);auto checkpoint=nlohmann::json::parse(std::ifstream(journal));checkpoint["acknowledged"]=false;
            {std::ofstream file(journal,std::ios::binary);file<<checkpoint.dump();require(bool(file),"Recovery fixture checkpoint write failed");}
            app.channelSettingsOpen_=false;app.recordingRecoveryRows_={readRecordingTake(journal)};app.recordingRecoveryRow_=0;app.startRecordingRecovery();
            const auto recoveryDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            while(app.recordingRecoveryFuture_.valid() && std::chrono::steady_clock::now()<recoveryDeadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(app.recoveredRecording_ && app.recordingRecoveryError_.empty(),"Loop recovery copy failed");app.addRecoveredRecording();
            require(app.document_.channels.size()==3 && app.document_.channels.back().recordedTakes && app.document_.channels.back().recordedTakes->regions.size()==3,"Recovered loop imported as a single linear clip");
            auto recoveredGroup=*app.document_.channels.back().recordedTakes;const auto &originalGroup=*saved.channels.back().recordedTakes;
            for(std::size_t i=0;i<recoveredGroup.regions.size();++i){auto r=recoveredGroup.regions[i];r.id=originalGroup.regions[i].id;require(r==originalGroup.regions[i],"Recovered loop region changed");}
            app.saveTo(output/"audio-loop-recovered.cwv");require(loadProject(output/"audio-loop-recovered.cwv")==app.document_,"Recovered loop project did not reopen");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==saved,"Recovered loop import undo failed");
            for(bool deviceInterrupted:{true,false}){
                app.openRecording();frame();frame();
                click(textPoint(localized("Start recording",language)));
                require(app.recorder_ && app.headlessInput_,"Could not start recording for input failure fixture");
                constexpr unsigned retainedFrames=1024,blockFrames=256;
                for(unsigned at=0;at<retainedFrames;at+=blockFrames){
                    const bool missing=!deviceInterrupted && at==blockFrames;
                    app.headlessInput_->process(missing?nullptr:input.data()+at*2,audio.data(),blockFrames);
                }
                const auto retainedPath=app.recordingPath_;
                app.finishRecording(false,deviceInterrupted);
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
                while(app.recordingFuture_.valid() && std::chrono::steady_clock::now()<deadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
                const auto reason=deviceInterrupted?"Audio device interrupted the recording. WAV retained for review.":
                    "Missing audio input was filled with silence. WAV retained for review.";
                require(!app.recorder_ && !app.recordingFuture_.valid() && app.recordingPartial_ &&
                        !app.inputRunning_ && !app.inputSession_ && app.document_==saved &&
                        app.recordingResult_.paddedInput==(deviceInterrupted?0:blockFrames) && app.recordingResult_.dropped==0 &&
                        app.recordingError_.starts_with(localized(reason,language)),
                        "Input failure did not retain the take and report its cause");
                const auto retained=SampleAsset::load(retainedPath);
                std::vector<float> expected(input.begin(),input.begin()+retainedFrames*2);
                if(!deviceInterrupted)std::fill(expected.begin()+blockFrames*2,expected.begin()+blockFrames*4,0.f);
                const auto retainedCheckpoint=readRecordingTake(recordingJournalPath(retainedPath));
                require(retained.stereo==expected && retainedCheckpoint.loop &&
                        retainedCheckpoint.confirmed==retainedFrames && retainedCheckpoint.paddedInput==(deviceInterrupted?0:blockFrames) &&
                        retainedCheckpoint.closed && !retainedCheckpoint.acknowledged,
                        "Input failure changed the recorded PCM or lost the recovery checkpoint");
                click(textPoint(localized("Add retained recording",language)));
                require(!app.recordingPartial_ && app.document_.channels.size()==saved.channels.size()+1,
                        "The retained recording could not be imported explicitly");
                app.recordingOpen_=false;frame();
                key(gui::Key::Z,gui::ModCtrl);
                require(app.document_==saved,"Retained recording import could not be undone");
            }
            std::cout<<"PASS loop audio UI: recording, recovery, device interruption and explicit retained take import\n";return 0;
        }
        if(test=="midi-export"){
            app.document_=demoDocument();app.document_.patterns.resize(1);app.document_.clips.resize(1);app.document_.patterns[0].notes.clear();
            for(int i=0;i<96;++i){Note n{newId(),Beat{},Beat(2),{PitchBinding::AbsoluteHz,431.+i,{}},.6,app.document_.channels[0].id};if(i==0)n.pitchCurve={{Beat{},0},{Beat(1),2400}};app.document_.patterns[0].notes.push_back(std::move(n));}
            const auto original=app.document_;auto path=std::filesystem::absolute(output/(std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+"-export.mid"));
            app.fileChooser_=[&](FileDialogKind kind){return kind==FileDialogKind::ExportFile?std::optional<std::filesystem::path>(path):std::nullopt;};
            app.exportSettingsOpen_=true;frame();frame();click(textPoint(localized("Choose output...",language)));
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
            while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<deadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(!app.exportFuture_.valid() && app.exportMidiReport_.completed && app.exportMidiReport_.ports==7 && app.exportMidiReport_.peakVoices==96,"Actual MIDI export UI did not finish independent multi-port voices");
            require(std::filesystem::is_regular_file(path) && app.document_==original,"MIDI export UI changed project or lost output");
            require(app.status_.find(localized("Map MIDI ports separately in the receiving software.",language))!=std::string::npos,"Multi-port receiver warning missing");
            app.exportSettingsOpen_=true;frame();shot("midi-export-report");
            app.document_=demoDocument();auto &source=app.document_.patterns[0];source.notes.clear();source.midiControls.clear();source.midiSysEx.clear();
            app.document_.channels[0].kind="vst3";app.document_.channels[0].asset="not-loaded.vst3";app.document_.channels[0].preset=257;app.document_.channels[0].bank=16384;
            for(unsigned lane:{2u,11u}){Note n;n.id=newId();n.channelId=app.document_.channels[0].id;n.start=Beat();n.duration=Beat(1);n.pitch.value=lane==2?431:567;n.midiChannel=lane;source.notes.push_back(n);}
            source.midiSysEx.push_back({newId(),Beat(),app.document_.channels[0].id,{0xf0,0x7d,42,0xf7},0,{}});
            auto &sourceClip=app.document_.clips[0];sourceClip.start=Beat();sourceClip.sourceOffset=Beat();sourceClip.length=Beat(4);sourceClip.loopLength=Beat(2);sourceClip.repeat=true;
            const auto sourceDocument=app.document_;path=std::filesystem::absolute(output/(std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+"-sysex-source.mid"));
            app.exportSettingsOpen_=true;frame();frame();click(textPoint(localized("Choose output...",language)));
            const auto sourceDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
            while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<sourceDeadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(!app.exportFuture_.valid() && app.exportMidiReport_.completed && app.exportMidiReport_.sourceChannelsPreserved && app.exportMidiReport_.ports==2 && app.exportMidiReport_.notes==4,"Actual SysEx source-channel export UI failed");
            require(std::filesystem::is_regular_file(path) && app.document_==sourceDocument,"SysEx MIDI UI changed original document or omitted output");
            require(app.status_.find(localized("Source channels preserved. Route each MIDI port separately.",language))!=std::string::npos,"SysEx source-port routing warning missing");
            require(app.exportMidiReport_.nativePresetsOmitted && app.status_.find(localized("MIDI excludes native plugin presets and parameters; configure the receiving instrument.",language))!=std::string::npos,"Native preset omission feedback missing");
            app.exportSettingsOpen_=true;frame();shot("sysex-midi-export-report");
            auto &failedClip=app.document_.clips[0];failedClip.sourceOffset=Beat(1,2);failedClip.start=Beat(3);
            const auto failedClipId=failedClip.id;
            app.document_.patterns[0].midiSysEx.push_back({newId(),Beat(3,4),app.document_.channels[0].id,{0xf0,0x7d,43,0xf7},0,{}});
            const auto failedDocument=app.document_;
            path=std::filesystem::absolute(output/(std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+"-sysex-failed.mid"));
            frame();click(textPoint(localized("Choose output...",language)));
            const auto failedDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
            while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<failedDeadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(!app.exportFuture_.valid() && !app.exportMidiReport_.completed && app.exportMidiReport_.preRoll &&
                    app.exportMidiReport_.preRoll->clipId==failedClipId && app.exportSettingsOpen_ &&
                    !std::filesystem::exists(path) && app.document_==failedDocument,(std::string("Failed SysEx export lost its clip context or modified the project: ")+app.status_).c_str());
            frame();shot("sysex-midi-export-pre-roll");
            textPoint(localized("SysEx history requires pre-roll.",language));
            click(textPoint(localized("Show affected clip",language)));
            require(app.playlistWin_.open && app.clipSelection_==failedClipId && !app.exportSettingsOpen_,
                    "Pre-roll failure did not reveal the affected Playlist clip");
            app.exportSettingsOpen_=true;frame();frame();
            click(textPoint(localized("Include audible pre-roll in MIDI",language)));
            click(textPoint(localized("Choose output...",language)));
            const auto preRollDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
            while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<preRollDeadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(!app.exportFuture_.valid() && app.exportMidiReport_.completed && app.exportMidiReport_.expandedPreRollClips==1 &&
                    std::filesystem::is_regular_file(path) && app.document_==failedDocument &&
                    app.status_.find(localized("MIDI includes audible source pre-roll.",language))!=std::string::npos,
                    "Opt-in audible pre-roll did not export the previously rejected Clip");
            std::cout<<"PASS MIDI export UI: actual output button, 96 voices / 7 private ports and SysEx source-channel repeated Clips / 2 isolated ports, reports, receiver warnings and unchanged projects\n";return 0;
        }
        if(test=="raster-tuning"){
            app.document_=demoDocument();auto &channel=app.document_.channels[0];channel.kind="raster";channel.name="RasterTone";channel.asset.clear();RasterSettings settings;settings.intervalDivisions=0;channel.pluginState=writeRasterSettings(settings);const auto original=app.document_;app.channelSettingsOpen_=true;shot("raster-native-tuning");textPoint(localized("Native five-limit just intonation",language));const auto at=textPoint(localized("Native interval tuning",language));click({app.dialogRects_.at("channel-settings").x+300,at.y});click(textPoint("1-EDO"));const auto changed=app.document_;require(readRasterSettings(changed.channels[0].pluginState).intervalDivisions==1 && changed.patterns==original.patterns && changed.referenceHz==original.referenceHz,"Native tuning selection changed notes or failed to update");require(nlohmann::json::parse(documentJson(changed))["formatVersion"]==32,"Native tuning format gate missing");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Native tuning undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==changed,"Native tuning redo failed");app.saveTo(output/"native-tuning.cwv");require(loadProject(output/"native-tuning.cwv")==changed,"Native tuning project roundtrip failed");shot("raster-native-tuning-edited");
            auto openAndScroll=[&](const char *label,const char *visibleItem){const auto at=textPoint(localized(label,language));click({app.dialogRects_.at("channel-settings").x+300,at.y});const auto inside=textPoint(visibleItem);gui::Input input;input.mouse=inside;input.wheel.y=-100;frame(input);input.wheel={};frame(input);};
            openAndScroll("Native interval tuning","1-EDO");click(textPoint("93-EDO"));require(readRasterSettings(app.document_.channels[0].pluginState).intervalDivisions==93,"Last native tuning entry cannot be selected by scrolling");
            openAndScroll("Native preset","0  PULSE WAVE");click(textPoint("123  EDIT TONE-D"));const auto last=readRasterSettings(app.document_.channels[0].pluginState);require(last.namedPreset==123 && last.intervalDivisions==93 && app.document_.channels[0].preset==18,"Last native preset cannot be selected by scrolling");app.saveTo(output/"last-native-preset.cwv");require(loadProject(output/"last-native-preset.cwv")==app.document_,"Last native choices did not save");shot("raster-last-preset");std::cout<<"PASS Native tuning UI: just/EDO control, unchanged notes/Hz, undo/redo and format32 save/reopen\n";return 0;
        }
        if(test=="raster-sfx"){
            app.document_=demoDocument();auto &channel=app.document_.channels[0];channel.kind="raster";channel.asset.clear();channel.name="RasterTone";channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;const auto original=app.document_;const auto file=output/"sfx.json";{std::ofstream out(file);out<<R"({"version":1,"presets":[{"id":1,"title":"First","speed":12,"events":[[0,0,60,5,4,0,12,0,0],[2,0,72,5,4,0,12,0,0]]},{"id":2,"title":"Second","speed":6,"events":[[0,0,60,0,4,0,12,0,0]]}]})";}
            app.fileChooser_=[&](FileDialogKind kind){require(kind==FileDialogKind::RasterSfx,"Wrong SFX chooser filter");return std::optional<std::filesystem::path>(file);};app.channelSettingsOpen_=true;frame();frame();click(textPoint(localized("Import SFX library...",language)));const auto imported=app.document_;auto state=readRasterSettings(imported.channels[0].pluginState);require(state.sequence && state.sequence->sourceId==1 && imported.patterns==original.patterns && imported.referenceHz==original.referenceHz,"SFX chooser lost sequence or modified notes");
            auto choose=[&](const char *label,const char *item){const auto point=textPoint(localized(label,language));click({app.dialogRects_.at("channel-settings").x+300,point.y});click(textPoint(item));};choose("SFX preset","2  Second");state=readRasterSettings(app.document_.channels[0].pluginState);require(state.sequence && state.sequence->sourceId==2,"Actual SFX choice did not change source");choose("Native preset","4  PIANO LIKE");state=readRasterSettings(app.document_.channels[0].pluginState);require(!state.sequence && state.namedPreset==4 && state.effect==3,"Native preset did not return to instrument mode");key(gui::Key::Z,gui::ModCtrl);const auto selected=app.document_;state=readRasterSettings(selected.channels[0].pluginState);require(state.sequence && state.sequence->sourceId==2,"Preset undo lost imported sequence");
            auto instrument=makeBuiltinInstrument(selected.channels[0],base,48000,true);require(instrument->noteOn(1,431.25,.8),"UI SFX root rejected");std::vector<float> out(4096);instrument->render(out.data(),2048);require(std::any_of(out.begin(),out.end(),[](float v){return v!=0;}),"UI imported SFX silent");app.saveTo(output/"sfx.cwv");require(loadProject(output/"sfx.cwv")==selected && nlohmann::json::parse(documentJson(selected))["formatVersion"]==31,"SFX UI save/reopen lost data");shot("raster-sfx-selected");std::cout<<"PASS SFX UI: actual import, source selection, native preset, undo, audio and format31 save/reopen\n";return 0;
        }
        if(test=="raster-import"){
            app.document_=demoDocument();auto &channel=app.document_.channels[0];channel.kind="raster";channel.asset.clear();channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;
            RasterSettings originalSettings;applyRasterNamedPreset(originalSettings,channel.preset,4);originalSettings.gain=.8;channel.pluginState=writeRasterSettings(originalSettings);const auto original=app.document_;auto bank=defaultRasterToneBank();for(unsigned i=0;i<64;++i)bank[0].waveform[i]=float(std::sin(2*3.141592653589793*i/64));bank[1].pitch[3]=.5f;bank[2].volume[8]=.25f;const auto file=output/"original-tone-bank.vstpreset";const auto data=raster_fixture::preset(raster_fixture::native(raster_fixture::xml(bank)));{std::ofstream out(file,std::ios::binary);out.write(data.data(),data.size());}
            app.fileChooser_=[&](FileDialogKind kind){require(kind==FileDialogKind::RasterToneBank,"Import used wrong file filter");return std::optional<std::filesystem::path>(file);};app.channelSettingsOpen_=true;shot("raster-import-before");click(textPoint(localized("Import custom tone bank...",language)));const auto changed=app.document_;const auto settings=readRasterSettings(changed.channels[0].pluginState);
            require(settings.namedPreset== -1 && settings.customTones && *settings.customTones==bank && settings.gain==originalSettings.gain,"Actual import button lost source bank or current parameters");require(changed.patterns==original.patterns && changed.clips==original.clips && changed.markers==original.markers && changed.referenceHz==original.referenceHz && changed.edo==original.edo && changed.channels[0].preset==15,"Tone import modified notes, tuning or wrong source");
            auto instrument=makeBuiltinInstrument(changed.channels[0],base,48000,true);require(instrument->noteOn(1,431,.8),"Imported GUI bank cannot play");std::vector<float> audio(8192);instrument->render(audio.data(),4096);require(std::any_of(audio.begin(),audio.end(),[](float v){return v!=0;}),"Imported GUI bank audio silent");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Tone import undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==changed,"Tone import redo failed");app.saveTo(output/"imported.cwv");require(loadProject(output/"imported.cwv")==changed,"Imported tone project did not reopen");shot("raster-import-after");
            {std::ofstream out(file,std::ios::binary|std::ios::trunc);out<<"broken";}app.dialogScroll_["channel-settings"]=0;frame();frame();click(textPoint(localized("Import custom tone bank...",language)));require(app.document_==changed && app.status_=="Invalid or unsupported RasterTone tone bank","Failed import modified project or omitted error");std::cout<<"PASS Raster import UI: actual VST3 preset chooser, all slots, preserved notes/tuning, audio, undo/redo, save/reopen and failed import atomicity\n";return 0;
        }
        if(test=="raster-custom"){
            app.document_=demoDocument();auto &channel=app.document_.channels[0];channel.kind="raster";channel.name="RasterTone";channel.asset.clear();channel.preset=15;channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;RasterSettings settings;settings.customTones=defaultRasterToneBank();channel.pluginState=writeRasterSettings(settings);
            auto rendered=[&]{auto instrument=makeBuiltinInstrument(app.document_.channels[0],base,48000,true);require(instrument->noteOn(1,431,.8),"Custom GUI note rejected");std::vector<float> out(8192);instrument->render(out.data(),4096);return out;};
            const auto original=app.document_;const auto oldAudio=rendered();app.channelSettingsOpen_=true;shot("raster-custom-tables");const auto label=textPoint(localized("Waveform table",language));click({label.x,label.y+50});
            for(const char *name:{"Pitch table","Volume table"}){if(std::string_view(name)=="Volume table"){app.dialogScroll_["channel-settings"]=350;frame();frame();}const auto at=textPoint(localized(name,language));click({at.x,at.y+50});}
            const auto changed=app.document_;require(changed!=original,"Actual custom waveform drawing did not change state");const auto current=readRasterSettings(changed.channels[0].pluginState);require((*current.customTones)[0].waveform!=(*settings.customTones)[0].waveform && (*current.customTones)[0].pitch!=(*settings.customTones)[0].pitch && (*current.customTones)[0].volume!=(*settings.customTones)[0].volume && (*current.customTones)[1]==(*settings.customTones)[1] && (*current.customTones)[2]==(*settings.customTones)[2] && (*current.customTones)[3]==(*settings.customTones)[3],"Custom drawing modified wrong slot");require(rendered()!=oldAudio,"Custom drawing did not change actual audio");
            for(int i=0;i<3;++i)key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Custom waveform undo failed");for(int i=0;i<3;++i)key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==changed,"Custom waveform redo failed");app.saveTo(output/"custom-tone.cwv");require(loadProject(output/"custom-tone.cwv")==changed,"Custom GUI project roundtrip failed");require(nlohmann::json::parse(documentJson(changed))["formatVersion"]==30,"Custom GUI format gate missing");shot("raster-custom-edited");std::cout<<"PASS Custom Raster UI: drawing, independent slots, changed audio, undo/redo and format30 save/reopen\n";return 0;
        }
        if(test=="raster-params"){
            app.document_=demoDocument();auto &channel=app.document_.channels[0];channel.kind="raster";channel.name="RasterTone";channel.asset.clear();channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;
            const auto original=app.document_;app.channelSettingsOpen_=true;shot("raster-parameters");textPoint(localized("Raster output",language));textPoint(localized("Tone volume",language));
            app.dialogScroll_["channel-settings"]=100000;frame();frame();click(textPoint(localized("Follow project tempo",language)));
            require(readRasterSettings(app.document_.channels[0].pluginState).followTempo,"Actual Raster tempo checkbox did not save native state");
            const auto saved=app.document_;require(nlohmann::json::parse(documentJson(saved))["formatVersion"]==29,"Raster UI edit omitted project version gate");
            app.saveTo(output/"raster-parameters.cwv");require(loadProject(output/"raster-parameters.cwv")==saved,"Raster UI settings did not reopen");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Raster UI edit undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"Raster UI edit redo failed");
            click(textPoint(localized("Reset RasterTone parameters",language)));require(readRasterSettings(app.document_.channels[0].pluginState)==RasterSettings{},"Actual Raster reset button did not restore native defaults");
            require(app.dialogRects_.at("channel-settings").bottom()<=height,"Raster settings extend below screen");shot("raster-parameters-scrolled");
            std::cout<<"PASS Raster UI: native controls, actual tempo checkbox/reset, state/version29, undo/redo, save/reopen and visible scroll region\n";return 0;
        }
        if(test.starts_with("plugin-program-preset")){
            const bool realDexed=test.starts_with("plugin-program-preset-dexed");
            require(realDexed?std::filesystem::exists(fixture):std::filesystem::is_regular_file(fixture),
                "Program preset UI fixture missing");
            const bool isolated=test.ends_with("-isolated"),vst3=fixture.extension()==".vst3";
            app.document_=demoDocument();app.document_.channels.resize(1);app.document_.patterns.resize(1);app.document_.clips.resize(1);
            auto &channel=app.document_.channels[0];channel.kind=vst3?"vst3":"clap";channel.name="Program preset receiver";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
            auto seed=makePlugin(fixture,48000,0,{});channel.pluginState=capturePluginState(*seed);seed.reset();
            require(!app.document_.patterns[0].notes.empty(),"Preset UI needs microtonal notes");app.document_.patterns[0].notes[0].pitch={PitchBinding::AbsoluteHz,564.707394928,{}};
            app.isolatePlugins_=isolated;app.isolatePluginsDraft_=isolated;app.headlessAudio_=true;app.channelSettingsOpen_=true;
            if(!test.starts_with("plugin-program-preset-dynamic"))app.ensurePluginPreview();
            const auto original=app.document_;
            if(realDexed){
                app.dialogRects_["channel-settings"]={470,30,610,850};
                frame();gui.bringToFront("channel-settings");frame();
                shot("dexed-program-before");
                require(app.engine_.instrument(0) &&
                        app.engine_.instrument(0)->midiProgramCapabilities().supports(0,31),
                    "Dexed did not expose the tested program");
                require(vst3 || test.starts_with("plugin-program-preset-dexed-clap"),
                    "Dexed native editor case requires VST3");
#ifdef _WIN32
                const auto owner=CreateWindowExW(0,L"STATIC",L"Centweave Dexed test owner",
                    WS_OVERLAPPEDWINDOW,100,100,800,600,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
                require(owner!=nullptr,"Could not create Dexed editor test owner");
                struct EditorOwner {
                    HWND window;
                    ~EditorOwner(){setApplicationWindowOwner(nullptr);DestroyWindow(window);}
                } ownerScope{owner};
                setApplicationWindowOwner(owner);
                auto visibleEditors=[&]{
                    struct Query {HWND owner;unsigned visible=0;} query{owner};
                    EnumWindows([](HWND window,LPARAM data)->BOOL{
                        auto &q=*reinterpret_cast<Query *>(data);
                        if(GetWindow(window,GW_OWNER)==q.owner && IsWindowVisible(window)){
                            wchar_t name[64]{};
                            GetClassNameW(window,name,64);
                            if(std::wstring_view(name)==L"CentweavePluginEditor")++q.visible;
                        }
                        return TRUE;
                    },reinterpret_cast<LPARAM>(&query));
                    return query.visible;
                };
                if(vst3){
                    click(textPoint(localized("Open plugin",language)));
                    require(visibleEditors()==1,"Dexed native editor did not open");
                }
#endif
                const auto waitSelection=[&]{
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
                    while(app.pendingProgramSelection_){
                        app.tick();
                        require(std::chrono::steady_clock::now()<deadline,"Dexed program selection timed out");
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                };
                const auto apply=[&]{
                    app.pluginProgramChannel_=1;
                    app.pluginProgramNumber_=32;
                    frame();
                    click(textPoint(localized("Apply plugin program",language)));
                    require(bool(app.pendingProgramSelection_),"Dexed program button did not start preparation");
                };
                apply();
                frame();
                click(textPoint(localized("Cancel program preparation",language)));
                waitSelection();
                require(app.document_==original && app.status_.find("cancelled")!=std::string::npos,
                    "Cancelling Dexed program preparation changed the project");
#ifdef _WIN32
                if(vst3)require(visibleEditors()==1,"Cancelling Dexed selection hid the original editor");
#endif
                apply();
                waitSelection();
                require(app.document_.channels[0].pluginState!=original.channels[0].pluginState,
                    ("Dexed program was not committed: "+app.status_).c_str());
#ifdef _WIN32
                require(visibleEditors()==0,"Dexed selection left the previous preset editor visible");
#endif
                const auto selected=app.document_;
                require(selected.patterns==original.patterns && selected.clips==original.clips &&
                        selected.mixer==original.mixer && selected.referenceHz==original.referenceHz,
                    "Dexed program selection changed notes, tuning, arrangement or mixer");
                const auto file=output/"dexed-selected.cwv";
                app.saveTo(file);
                const auto reopened=loadProject(file);
                require(reopened==selected,"Dexed project save/reopen changed the selected program");
#ifdef _WIN32
                auto verifySelectedEditor=[&](double expectedProgram){
                    frame();
                    click(textPoint(localized("Open plugin",language)));
                    require(visibleEditors()==1,"Dexed selected preset editor did not reopen exactly once");
                    const auto parameters=app.engine_.instrument(0)->parameters();
                    const auto selector=std::find_if(parameters.begin(),parameters.end(),
                        [](const auto &p){return p.programSelector;});
                    require(selector!=parameters.end(),"Dexed native editor controller omitted the program selector");
                    std::cout<<"Dexed selected editor Program parameter="<<selector->value<<std::endl;
                    require(std::abs(selector->value-expectedProgram)<1e-7,
                        "Dexed reopened editor controller still has a different program");
                    app.engine_.instrument(0)->hideEditor();
                };
                if(vst3)verifySelectedEditor(1.);
#endif
                auto renderPreset=[&](const std::string &state){
                    auto instrument=makePlugin(fixture,48000,0,state);
                    instrument->setOfflineRender(true);
                    require(instrument->noteOnMidiChannel(1,440,1,0),"Dexed preset rejected audition");
                    std::vector<float> samples(8192);
                    for(std::size_t frame=0;frame<4096;frame+=256){
                        instrument->render(samples.data()+frame*2,256);
                        require(!instrument->takeProcessingError(),"Dexed preset render failed");
                    }
                    return samples;
                };
                const auto baseline=renderPreset(original.channels[0].pluginState);
                const auto baselineRepeat=renderPreset(original.channels[0].pluginState);
                const auto after=renderPreset(reopened.channels[0].pluginState);
                double energy=0,selectedEnergy=0,repeatDelta=0,selectedDelta=0;
                for(std::size_t i=0;i<baseline.size();++i){
                    require(std::isfinite(baseline[i]) && std::isfinite(baselineRepeat[i]) && std::isfinite(after[i]),
                        "Dexed rendered nonfinite audio");
                    energy+=double(baseline[i])*baseline[i];
                    selectedEnergy+=double(after[i])*after[i];
                    repeatDelta+=std::pow(double(baseline[i])-baselineRepeat[i],2);
                    selectedDelta+=std::pow(double(baseline[i])-after[i],2);
                }
                require(energy>1e-5 && selectedEnergy>1e-5 &&
                        selectedDelta>std::max(energy*.0004,repeatDelta*100),
                    "Saved Dexed preset did not produce an audible program change");
                app.restoreHistory(false);
                require(app.document_==original,"Dexed program undo did not restore the project");
                app.restoreHistory(true);
                require(app.document_==selected,"Dexed program redo did not restore the selected preset");
                auto history=original;
                auto &pattern=history.patterns[0];
                pattern.notes.resize(1);
                auto &note=pattern.notes[0];
                note.start=Beat(1);
                note.duration=Beat(1);
                note.pitch={PitchBinding::AbsoluteHz,440,{}};
                note.midiChannel=0;
                history.clips[0].start=Beat{};
                history.clips[0].length=Beat(2);
                history.clips[0].sourceOffset=Beat{};
                history.clips[0].repeat=false;
                history.loopRange=false;
                auto reference=history;
                reference.channels[0].pluginState=reopened.channels[0].pluginState;
                auto unchanged=history;
                MidiControlEvent program;
                program.id="dexed-history-program";
                program.channelId=history.channels[0].id;
                program.at=Beat(1,2);
                program.midiChannel=0;
                program.kind=MidiControlKind::ProgramChange;
                program.controller=31;
                pattern.midiControls.push_back(program);
                const auto historyFile=output/"dexed-history.cwv";
                saveProject(history,historyFile);
                const auto reloadedHistory=loadProject(historyFile);
                require(reloadedHistory==history,"Dexed historical Program Change was not saved");
                const auto worker=app.pluginWorkerExecutable();
                auto renderRange=[&](const Document &document,const char *name){
                    const auto wav=output/name;
                    std::filesystem::remove(wav);
                    require(!exportWav(document,base,wav,48000,nullptr,0,WavEncoding::Float32,false,
                        -96,.25,nullptr,worker,1,2),"Dexed range export reached the tail limit");
                    return SampleAsset::load(wav).stereo;
                };
                const auto chased=renderRange(reloadedHistory,"dexed-chased.wav");
                const auto expected=renderRange(reference,"dexed-reference.wav");
                const auto unselected=renderRange(unchanged,"dexed-unselected.wav");
                require(!chased.empty() && chased.size()==expected.size() && chased.size()==unselected.size(),
                    "Dexed range export changed length");
                if(test.starts_with("plugin-program-preset-dexed-clap-bank") ||
                   test.starts_with("plugin-program-preset-dexed-bank-cc")){
                    constexpr std::string_view snapshotPrefix="cwv-plugin-state:";
                    const auto &state=original.channels[0].pluginState;
                    require(state.starts_with(snapshotPrefix),"Dexed cartridge requires a native snapshot");
                    const auto snapshot=nlohmann::json::parse(state.substr(snapshotPrefix.size()));
                    const auto bytes=decodePluginState(snapshot.at("native").get<std::string>());
                    const std::string_view xml(reinterpret_cast<const char *>(bytes.data()),bytes.size());
                    constexpr std::string_view attribute="sysex=\"4104.";
                    const auto at=xml.find(attribute);
                    require(at!=std::string_view::npos,"Dexed state does not contain a 32-voice cartridge");
                    const auto begin=at+attribute.size(),end=xml.find('"',begin);
                    require(end!=std::string_view::npos && end-begin==5472,
                        "Unexpected encoded Dexed cartridge size");
                    // The fixture extracts the bank from its own installed
                    // instance, so no factory cartridge is stored in the repo.
                    constexpr std::string_view alphabet=".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";
                    std::vector<std::uint8_t> bank;
                    unsigned bits=0,accumulator=0;
                    for(char c:xml.substr(begin,end-begin)){
                        const auto digit=alphabet.find(c);
                        require(digit!=std::string_view::npos,"Invalid Dexed cartridge encoding");
                        accumulator|=unsigned(digit)<<bits;
                        bits+=6;
                        if(bits>=8){bank.push_back(std::uint8_t(accumulator));accumulator>>=8;bits-=8;}
                    }
                    require(bank.size()==4104 && bank[0]==0xf0 && bank[1]==0x43 && bank[3]==9 &&
                            bank.back()==0xf7,"Invalid Dexed cartridge SysEx");
                    std::swap_ranges(bank.begin()+6,bank.begin()+6+128,bank.begin()+6+31*128);
                    auto bankProject=reloadedHistory;
                    bankProject.patterns[0].midiSysEx.push_back({"dexed-cartridge",Beat(1,4),
                        bankProject.channels[0].id,std::move(bank),0,{}});
                    const auto file=output/"dexed-dynamic-cartridge.cwv";
                    saveProject(bankProject,file);
                    require(loadProject(file)==bankProject,"Dynamic Dexed cartridge failed to reopen");
                    if(test.find("-bank-cc")!=std::string_view::npos){
                        auto &mixed=bankProject.patterns[0];
                        mixed.midiCaptureId="dexed-cartridge-cc";
                        auto &dump=mixed.midiSysEx.front();
                        dump.order=1;dump.orderAt=dump.at;
                        const auto pedal=[&](const char *id,Beat at,unsigned value,unsigned order){
                            MidiControlEvent event;
                            event.id=id;event.channelId=bankProject.channels[0].id;
                            event.at=at;event.orderAt=at;event.order=order;
                            event.controller=64;event.value=value;return event;
                        };
                        auto &switchProgram=mixed.midiControls.front();
                        switchProgram.order=3;switchProgram.orderAt=switchProgram.at;
                        mixed.midiControls.insert(mixed.midiControls.begin(),pedal("dexed-hold",dump.at,127,2));
                        mixed.midiControls.push_back(pedal("dexed-release",Beat(3,2),0,5));
                        auto &capturedNote=mixed.notes.front();
                        capturedNote.duration=Beat(1,8);capturedNote.midiCaptureId=mixed.midiCaptureId;
                        capturedNote.midiOrder=4;capturedNote.midiOrderAt=capturedNote.start;
                        if(vst3){
                            bool unsupported=false;
                            try{(void)compilePlayback(bankProject,48000);}
                            catch(const std::exception &e){unsupported=std::string_view(e.what())==mappedMidiControlOrderError;}
                            require(unsupported,"VST3 accepted unrepresentable SysEx-before-parameter order");
                            // VST3 exposes two queues. Move the CC by one sample
                            // to give the requested ordering an exact boundary.
                            auto &hold=mixed.midiControls.front();
                            hold.at=hold.orderAt=Beat(6001,24000);
                        }
                        const auto mixedFile=output/"dexed-cartridge-cc.cwv";
                        saveProject(bankProject,mixedFile);
                        const auto savedMix=loadProject(mixedFile);
                        require(savedMix==bankProject,"Dexed SysEx and CC anchors changed on reopening");

                        // The factory slot 0 is the independent audio reference
                        // for slot 31 in the swapped cartridge.
                        auto playedFromPreset=savedMix;
                        auto &referencePattern=playedFromPreset.patterns[0];
                        referencePattern.midiSysEx.clear();
                        referencePattern.midiControls.erase(referencePattern.midiControls.begin()+1);
                        auto noPedal=savedMix;
                        auto &withoutPedal=noPedal.patterns[0].midiControls;
                        withoutPedal.erase(withoutPedal.begin()+2);
                        withoutPedal.erase(withoutPedal.begin());
                        const auto actual=renderRange(savedMix,"dexed-cartridge-cc-chased.wav");
                        const auto contrast=renderRange(noPedal,"dexed-cartridge-cc-no-pedal.wav");
                        const auto correct=renderRange(playedFromPreset,"dexed-cartridge-cc-reference.wav");
                        require(actual.size()==48000 && actual.size()==contrast.size() && actual.size()==correct.size(),
                                "Dexed SysEx and CC changed the 24,000-frame render window");
                        double holdEnergy=0,holdDelta=0,releaseDelta=0,tailEnergy=0,totalEnergy=0,totalDelta=0;
                        for(std::size_t i=0;i<actual.size();++i){
                            require(std::isfinite(actual[i]) && std::isfinite(contrast[i]) && std::isfinite(correct[i]),
                                    "Dexed SysEx and CC produced nonfinite audio");
                            const double diff=double(actual[i])-correct[i];
                            totalEnergy+=double(correct[i])*correct[i];
                            totalDelta+=diff*diff;
                            const auto frame=i/2;
                            if(frame>=19000)tailEnergy+=double(actual[i])*actual[i];
                            if(frame>=4500 && frame<11000){
                                holdEnergy+=double(correct[i])*correct[i];
                                holdDelta+=diff*diff;
                                const double unheld=double(contrast[i])-correct[i];
                                releaseDelta+=unheld*unheld;
                            }
                        }
                        std::cout<<"Dexed SysEx and CC format="<<(vst3?"VST3":"CLAP")<<" isolated="<<isolated
                                 <<" holdEnergy="<<holdEnergy<<" holdDelta="<<holdDelta
                                 <<" noPedalDelta="<<releaseDelta<<" tailEnergy="<<tailEnergy<<" totalDelta="<<totalDelta<<std::endl;
                        require(holdEnergy>1e-5 && holdDelta<holdEnergy*.0004 && releaseDelta>holdEnergy*.02 &&
                                totalDelta<totalEnergy*.0004 && tailEnergy<holdEnergy*.05,
                                "Dexed did not preserve the CC64 hold and release through cartridge and Program selection");
                        const auto comparePlayback=[&](const Document &project,unsigned begin,const char *label){
                            auto engine=std::make_unique<AudioEngine>();
                            engine->setLoop(false);
                            engine->prepare(project,base,48000,true,worker);
                            const auto offset=begin+engine->latencyFrames();
                            std::array<float,512> pcm{};
                            double delta=0;
                            for(unsigned frame=0;frame<offset+actual.size()/2;){
                                const unsigned count=std::min<unsigned>(256,offset+unsigned(actual.size()/2)-frame);
                                engine->process(pcm.data(),count);
                                require(!engine->takePluginProcessingError() && !engine->takePluginRestartRequests(),
                                        "Dexed timeline playback failed");
                                for(unsigned i=0;i<count;++i)if(frame+i>=offset)for(unsigned c=0;c<2;++c){
                                    const auto diff=double(pcm[2*i+c])-actual[2*(frame+i-offset)+c];
                                    delta+=diff*diff;
                                }
                                frame+=count;
                            }
                            std::cout<<"Dexed SysEx and CC "<<label<<" delta="<<delta<<std::endl;
                            require(delta<totalEnergy*.0004,"Playback differed from the range export");
                        };
                        comparePlayback(savedMix,24000,"linear");
                        auto trimmedMix=savedMix;
                        trimmedMix.clips.front().sourceOffset=Beat(1);
                        trimmedMix.clips.front().length=Beat(1);
                        comparePlayback(trimmedMix,0,"trim");
#ifdef _WIN32
                        if(!vst3 && test.find("-learn")!=std::string_view::npos){
                            // Dexed's MIDI Learn is internal to the CLAP MIDI input.
                            // Both copies use the same cartridge, timeline and CC.
                            const auto renderMappedCc=[&](const char *target,const char *name,unsigned seekFrame=0){
                                constexpr std::string_view tag="<midiCC/>";
                                require(bytes.size()>8 && std::string_view(xml.data(),4)=="VC2!",
                                        "Unexpected Dexed CLAP state header");
                                std::uint32_t xmlSize=0;
                                for(unsigned i=0;i<4;++i)xmlSize|=std::uint32_t(bytes[4+i])<<(8*i);
                                require(xmlSize<=bytes.size()-8,"Invalid Dexed CLAP state XML length");
                                const auto tagAt=xml.substr(8,xmlSize).find(tag);
                                require(tagAt!=std::string_view::npos,"Dexed CLAP state already has a MIDI Learn mapping");
                                const std::string mapping=std::string("<midiCC><mapping cc=\"277\" target=\"")+
                                    target+"\"/></midiCC>";
                                auto mappedBytes=bytes;
                                if(*target){
                                    const auto tagBegin=mappedBytes.erase(mappedBytes.begin()+8+tagAt,
                                        mappedBytes.begin()+8+tagAt+tag.size());
                                    mappedBytes.insert(tagBegin,mapping.begin(),mapping.end());
                                    xmlSize+=std::uint32_t(mapping.size()-tag.size());
                                    for(unsigned i=0;i<4;++i)mappedBytes[4+i]=std::uint8_t(xmlSize>>(8*i));
                                }
                                auto mappedState=snapshot;
                                mappedState["native"]=encodePluginState(mappedBytes);
                                auto project=savedMix;
                                project.channels[0].pluginState=std::string(snapshotPrefix)+mappedState.dump();
                                auto &pattern=project.patterns[0];
                                auto event=pedal("dexed-learned-cc",Beat(3,4),0,4);
                                event.controller=21;
                                pattern.midiControls.insert(pattern.midiControls.begin()+2,event);
                                pattern.notes.front().midiOrder=5;
                                pattern.midiControls.back().order=6;
                                const auto path=output/name;
                                saveProject(project,path);
                                const auto reopened=loadProject(path);
                                require(reopened==project,"Dexed MIDI Learn project changed on reopening");

                                auto engine=std::make_unique<AudioEngine>();
                                engine->setLoop(false);
                                engine->prepare(reopened,base,48000,true,worker);
                                if(seekFrame)engine->seek(seekFrame);
                                std::array<float,512> pcm{};
                                const auto attack=24000u-seekFrame+engine->latencyFrames();
                                double energy=0;
                                for(unsigned pos=0;pos<attack+9000;){
                                    const auto count=std::min(256u,attack+9000-pos);
                                    engine->process(pcm.data(),count);
                                    if(engine->takePluginProcessingError())
                                        throw std::runtime_error(std::string("Dexed MIDI Learn ")+target+" at frame "+
                                            std::to_string(pos)+": "+engine->processingErrorReason());
                                    if(const auto restart=engine->takePluginRestartRequests()){
                                        std::cout<<"Dexed MIDI Learn target="<<(*target?target:"unmapped")
                                                 <<" seekFrame="<<seekFrame<<" restartFrame="<<pos
                                                 <<" editable="<<restart.sources
                                                 <<" replay="<<restart.replaySources<<std::endl;
                                        return -1.;
                                    }
                                    MSG message{};
                                    for(unsigned pending=0;pending<64 && PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++pending){
                                        require(message.message!=WM_QUIT,"Quit during Dexed MIDI Learn playback");
                                        TranslateMessage(&message);
                                        DispatchMessageW(&message);
                                    }
                                    engine->mainThreadTick();
                                    for(unsigned i=0;i<count;++i)if(pos+i>=attack){
                                        require(std::isfinite(pcm[2*i]) && std::isfinite(pcm[2*i+1]),
                                                "Dexed MIDI Learn produced nonfinite audio");
                                        energy+=double(pcm[2*i])*pcm[2*i]+double(pcm[2*i+1])*pcm[2*i+1];
                                    }
                                    pos+=count;
                                }
                                return energy;
                            };
                            const auto unmapped=renderMappedCc("","dexed-cc-unmapped.cwv");
                            const auto resonance=renderMappedCc("Resonance","dexed-cc-resonance.cwv");
                            const auto volume=renderMappedCc("Output","dexed-cc-output.cwv");
                            std::cout<<"Dexed CLAP MIDI Learn isolated="<<isolated<<" resonanceEnergy="<<resonance
                                     <<" outputEnergy="<<volume<<" unmappedEnergy="<<unmapped<<std::endl;
                            require(unmapped>1e-5 && resonance>1e-5 && volume>=0 && volume<resonance*.01,
                                    "Dexed MIDI Learn did not route CC21 to the saved target");
                            constexpr unsigned afterCcBeforeNote=21000;
                            const auto soughtResonance=renderMappedCc("Resonance","dexed-cc-resonance-seek.cwv",afterCcBeforeNote);
                            const auto soughtVolume=renderMappedCc("Output","dexed-cc-output-seek.cwv",afterCcBeforeNote);
                            std::cout<<"Dexed CLAP MIDI Learn seek isolated="<<isolated<<" resonanceEnergy="<<soughtResonance
                                     <<" outputEnergy="<<soughtVolume<<std::endl;
                            require(soughtResonance>1e-5 && soughtVolume>=0 && soughtVolume<soughtResonance*.01,
                                    "Dexed MIDI Learn did not restore CC21 after seeking");
                        }
#endif
                        return 0;
                    }
                    const auto changed=renderRange(loadProject(file),"dexed-cartridge-chased.wav");
                    require(changed.size()==unselected.size(),"Dynamic Dexed cartridge changed the rendered range");
                    double expectedDelta=0,oldBankDelta=0,referenceEnergy=0;
                    for(std::size_t i=0;i<changed.size();++i){
                        require(std::isfinite(changed[i]),"Dynamic Dexed cartridge produced nonfinite audio");
                        expectedDelta+=std::pow(double(changed[i])-unselected[i],2);
                        oldBankDelta+=std::pow(double(changed[i])-chased[i],2);
                        referenceEnergy+=double(unselected[i])*unselected[i];
                    }
                    std::cout<<"Dexed cartridge Program 31 expectedDelta="<<expectedDelta
                             <<" oldBankDelta="<<oldBankDelta<<" referenceEnergy="<<referenceEnergy<<std::endl;
                    require(referenceEnergy>1e-5 && expectedDelta<referenceEnergy*.0004 &&
                            oldBankDelta>referenceEnergy*.01,
                        "Program 31 did not switch to the cartridge's new voice");
                    std::cout<<"PASS Dexed CLAP dynamic cartridge isolated="<<isolated<<std::endl;
                    return 0;
                }
                auto compareChase=[&](const std::vector<float> &samples,unsigned phase){
                    require(samples.size()==expected.size(),"Dexed range length changed");
                    double zeroLagDelta=0,unselectedDelta=0,referenceEnergy=0;
                    for(std::size_t i=0;i<samples.size();++i){
                        require(std::isfinite(samples[i]) && std::isfinite(expected[i]) && std::isfinite(unselected[i]),
                            "Dexed range export produced nonfinite audio");
                        zeroLagDelta+=std::pow(double(samples[i])-expected[i],2);
                        unselectedDelta+=std::pow(double(unselected[i])-expected[i],2);
                        referenceEnergy+=double(expected[i])*expected[i];
                    }
                    std::cout<<"Dexed range export programPhaseFrames="<<phase
                             <<" zeroLagDelta="<<zeroLagDelta<<" referenceEnergy="<<referenceEnergy
                             <<" unselectedDelta="<<unselectedDelta<<std::endl;
                    require(referenceEnergy>1e-5 && unselectedDelta>referenceEnergy*.0004 &&
                            zeroLagDelta<referenceEnergy*.0004,
                        "Dexed Program Change waveform or its predicted startup phase changed");
                };
                compareChase(chased,32);
                // Keep the note at frame 24000. Change only the program's
                // activation phase relative to Dexed's 64-sample DSP quantum.
                for(const unsigned phase:{0u,16u,48u}){
                    auto phaseHistory=reloadedHistory;
                    phaseHistory.patterns[0].midiControls[0].at=Beat(11968+phase,24000);
                    const auto name="dexed-chase-phase-"+std::to_string(phase)+".wav";
                    compareChase(renderRange(phaseHistory,name.c_str()),phase);
                }
                auto renderTransport=[&](const Document &document,double startBeat){
                    app.stop();
                    app.preparedDocument_.reset();
                    app.document_=document;
                    app.loop_=false;
                    app.metronome_=false;
                    app.seekBeat_=startBeat;
                    app.play();
                    const auto startFrame=std::uint64_t(startBeat*24000);
                    require(app.playing_ && app.engine_.position()==startFrame,
                        "Dexed transport did not start at the selected project frame");
                    const auto latency=app.engine_.latencyFrames();
                    constexpr unsigned frames=8192;
                    std::vector<float> stereo((frames+latency)*2);
                    for(unsigned at=0;at<frames+latency;at+=256){
                        const auto count=std::min(256u,frames+latency-at);
                        app.engine_.process(stereo.data()+at*2,count);
                        app.engine_.mainThreadTick();
                        require(!app.engine_.takePluginProcessingError(),
                            ("Dexed transport failed: "+app.engine_.processingErrorReason()).c_str());
                        require(!app.engine_.takePluginRestartRequest(),"Dexed transport requested plugin restart");
                        if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    }
                    app.engine_.stopProcessing();
                    app.stop();
                    require(app.document_.patterns==document.patterns && app.document_.clips==document.clips,
                        "Dexed transport rewrote historical MIDI events or clips");
                    stereo.erase(stereo.begin(),stereo.begin()+std::size_t(latency)*2);
                    return stereo;
                };
                for(const auto startBeat:{.75,1.}){
                    const auto live=renderTransport(reloadedHistory,startBeat);
                    const auto liveReference=renderTransport(reference,startBeat);
                    double referenceEnergy=0,delta=0;
                    for(std::size_t i=0;i<live.size();++i){
                        require(std::isfinite(live[i]) && std::isfinite(liveReference[i]),
                            "Dexed transport produced nonfinite audio");
                        referenceEnergy+=double(liveReference[i])*liveReference[i];
                        delta+=std::pow(double(live[i])-liveReference[i],2);
                    }
                    std::cout<<"Dexed transport startBeat="<<startBeat<<" zeroLagDelta="<<delta
                             <<" referenceEnergy="<<referenceEnergy<<std::endl;
                    require(referenceEnergy>1e-5 && delta<referenceEnergy*.0004,
                        "Dexed transport chase differs from the selected preset");
                }
                app.document_=selected;
                app.ensurePluginPreview();
                shot("dexed-program-selected");
                app.stop();
                app.preparedDocument_.reset();
                app.document_=original;
                app.document_.patterns[0].notes.clear();
                app.document_.patterns[0].midiControls.clear();
                app.seekBeat_=0;
                app.midiCountInBars_=0;
                app.midiInput_=MidiInputPort::createLoopback();
                app.midiConnectedName_="Dexed software loopback";
                app.startMidiRecording();
                app.refreshMidiAudio();
                require(app.midiAudioEngine_==&app.engine_ && app.engine_.supportsLiveProgramInput(0),
                    "Dexed did not arm its live program input");
                const auto timestamp=[](unsigned frame){
                    return 200000000000ull+std::uint64_t(std::llround(double(frame)*1e9/48000));
                };
                const auto inject=[&](unsigned frame,unsigned packet){
                    require(app.midiInput_->inject({packet,0,timestamp(frame)}),"Dexed loopback delivery failed");
                };
                std::array<float,512> inputAudio{};
                float auditionPeak=0;
                const auto recordDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(12);
                bool drained=false;
                for(unsigned frame=0;!drained;frame+=256){
                    if(frame==256){
                        inject(frame,0xc0u|(31u<<8));
                        inject(frame,0x90u|(69u<<8)|(127u<<16));
                    }
                    if(frame==4352)inject(frame,0x80u|(69u<<8));
                    app.engine_.mainThreadTick();
                    app.engine_.processInputAt(nullptr,0,inputAudio.data(),256,timestamp(frame));
                    app.midiTick();
                    for(const auto value:inputAudio)auditionPeak=std::max(auditionPeak,std::abs(value));
                    const auto status=app.engine_.liveProgramInputStatus();
                    require(status && !status->failed && app.midiError_.empty() &&
                            !app.engine_.takePluginProcessingError(),
                        ("Dexed Program Change input failed: "+app.midiError_+" / "+app.status_).c_str());
                    drained=frame>=4352 && status->active>=2 && !status->preparing &&
                        frame>=4352+status->preparationDelayFrames+app.engine_.latencyFrames()+512;
                    require(std::chrono::steady_clock::now()<recordDeadline,"Dexed live Program input did not drain");
                    if(!drained)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
                require(auditionPeak>1e-5f && auditionPeak<.02f,"Dexed live input did not play the selected quiet preset");
                frame();
                click(textPoint(localized("Stop and keep MIDI take",language)));
                const auto recorded=app.document_;
                const auto &take=recorded.patterns.back();
                require(!app.midiTake_ && take.midiControls.size()==1 && take.notes.size()==1,
                    "Dexed take lost the Program Change or its note");
                const auto &event=take.midiControls.front();
                const auto &recordedNote=take.notes.front();
                require(event.kind==MidiControlKind::ProgramChange && event.controller==31 &&
                        event.midiChannel==0 && !event.consumed && recordedNote.midiChannel==0 &&
                        event.at==recordedNote.start && event.order<recordedNote.midiOrder,
                    "Dexed take changed same-frame Program and note ordering");
                require(recorded.channels[0].pluginState==original.channels[0].pluginState,
                    "Dexed recording rewrote the editable source preset");
                const auto takeFile=output/"dexed-recorded.cwv";
                app.saveTo(takeFile);
                require(loadProject(takeFile)==recorded,"Dexed recorded project failed to reopen");
                const auto midiFile=output/"dexed-recorded.mid";
                std::filesystem::remove(midiFile);
                exportMidi(recorded,midiFile);
                std::ifstream midi(midiFile,std::ios::binary);
                const std::string midiBytes{std::istreambuf_iterator<char>(midi),{}};
                require(midiBytes.starts_with("MThd") && midiBytes.find("\xc0\x1f")!=std::string::npos,
                    "Dexed take MIDI export lost its channel-zero Program 31");
                std::cout<<"Dexed software MIDI take peak="<<auditionPeak
                         <<" programOrder="<<event.order<<" noteOrder="<<recordedNote.midiOrder<<std::endl;
#ifdef _WIN32
                if(vst3){
                    app.pendingProjectAction_=AppShell::ProjectAction::Open;
                    app.pendingProjectPath_=file;
                    app.completeProjectAction();
                    require(app.document_==reopened,"AppShell did not open the saved Dexed project");
                    app.channelSettingsOpen_=true;
                    app.dialogRects_["channel-settings"]={470,30,610,850};
                    frame();gui.bringToFront("channel-settings");frame();
                    verifySelectedEditor(1.);

                    app.stop();
                    app.detachMidiAudio();
                    app.midiInput_.reset();
                    app.midiConnectedName_.clear();
                    app.preparedDocument_.reset();
                    app.document_=reloadedHistory;
                    app.document_.channels[0].pluginState=reopened.channels[0].pluginState;
                    app.document_.patterns[0].midiControls[0].at=Beat(10);
                    app.document_.loopRange=true;
                    app.document_.loopStart=Beat(1);
                    app.document_.loopEnd=Beat(2);
                    app.loop_=true;
                    app.seekBeat_=1;
                    app.play();
                    require(app.playing_ && app.canSelectPluginProgramDuringPlayback(),
                        ("Dexed loop cannot prepare a live program selection: input primed="+
                         std::to_string(app.engine_.pluginInputPrimed(0))+" source matches="+
                         std::to_string(app.engine_.sourceMatches(0,app.document_.channels[0]))).c_str());
                    frame();
                    click(textPoint(localized("Open plugin",language)));
                    require(visibleEditors()==1,"Dexed loop's original native editor did not open");
                    const auto generation=app.engine_.playbackGeneration();
                    const auto *originalEditorOwner=app.engine_.instrument(0);
                    const auto loopPattern=app.document_.patterns[0];
                    app.pluginProgramChannel_=1;
                    app.pluginProgramNumber_=1;
                    frame();
                    click(textPoint(localized("Apply plugin program",language)));
                    require(app.pendingProgramSelection_ && visibleEditors()==1,
                        "Dexed loop selection removed the editor before adoption");
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(35);
                    float loopPeak=0;
                    bool wrapped=false;
                    while(app.pendingProgramSelection_ || app.playbackCompileTicket_ || app.pendingSourceReplay_ ||
                          app.playbackRecompilePending_ || app.engine_.playbackUpdatePending()){
                        app.tick();
                        const auto before=app.engine_.position();
                        app.engine_.process(inputAudio.data(),256);
                        wrapped|=app.engine_.position()<before;
                        for(float value:inputAudio)loopPeak=std::max(loopPeak,std::abs(value));
                        require(app.playing_ && std::chrono::steady_clock::now()<deadline,
                            "Dexed loop program update did not settle while playing");
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    app.tick();
                    require(app.playing_ && app.engine_.playbackGeneration()==generation && wrapped && loopPeak>1e-5f &&
                            app.playbackCompileError_.empty() && !app.engine_.takePluginProcessingError() &&
                            app.engine_.instrument(0)!=originalEditorOwner && app.document_.patterns[0]==loopPattern &&
                            app.engine_.sourceMatches(0,app.document_.channels[0]),
                        ("Dexed loop preset handoff failed: "+app.status_+" / "+app.playbackCompileError_).c_str());
                    require(visibleEditors()==0,"Dexed retired editor survived the loop preset handoff");
                    verifySelectedEditor(0.);
                    require(app.playing_ && app.engine_.playbackGeneration()==generation,
                        "Opening the new Dexed editor restarted the loop");
                    std::cout<<"Dexed live loop editor handoff peak="<<loopPeak<<" retiredEditors=0"<<std::endl;
                    app.stop();
                }
#endif
                std::cout<<"PASS Dexed "<<(vst3?"VST3":"CLAP")<<" program UI isolated="<<isolated
                         <<" normalizedRepeatDistance="<<std::sqrt(repeatDelta/energy)
                         <<" normalizedProgramDistance="<<std::sqrt(selectedDelta/energy)
                         <<" savedPresetRms="<<std::sqrt(selectedEnergy/after.size())<<'\n';
                return 0;
            }
            if(test.starts_with("plugin-program-preset-dynamic")){
                require(vst3 || test.starts_with("plugin-program-preset-dynamic-ports"),"Dynamic Program fixture requires VST3");
                app.stop();
                app.preparedDocument_.reset();
                app.loop_=false;
                app.metronome_=false;
                auto arrangement=original;
                arrangement.bpm=120;
                arrangement.masterGain=1;
                arrangement.tempo.clear();
                arrangement.loopRange=false;
                arrangement.patterns[0].notes.clear();
                arrangement.patterns[0].midiControls.clear();
                arrangement.clips[0].start=Beat{};
                arrangement.clips[0].length=Beat(4);
                arrangement.clips[0].sourceOffset=Beat{};
                arrangement.clips[0].repeat=false;
                MidiControlEvent program;
                program.id="dynamic-program";
                program.channelId=arrangement.channels[0].id;
                program.kind=MidiControlKind::ProgramChange;
                program.controller=3;
                arrangement.patterns[0].midiControls.push_back(program);
                auto start=[&](const Document &document){
                    app.stop();
                    app.preparedDocument_.reset();
                    app.document_=document;
                    app.seekBeat_=0;
                    app.play();
                    require(app.playing_ && app.engine_.instrument(0)->midiProgramCapabilities().counts[0]==8,
                        "Dynamic Program fixture did not start with eight programs");
                };
                auto measure=[&]{
                    float sample=0;
                    std::array<float,512> stereo{};
                    for(unsigned block=0;block<16;++block){
                        app.engine_.process(stereo.data(),256);
                        app.engine_.mainThreadTick();
                        require(!app.engine_.takePluginProcessingError(),"Dynamic Program rendering failed");
                        if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(4));
                        sample=stereo[0];
                    }
                    return sample;
                };
                if(test.starts_with("plugin-program-preset-dynamic-ports") || test=="plugin-program-preset-dynamic-latency"){
                    if(!vst3){
                        arrangement.patterns[0].midiControls.clear();
                        arrangement.channels[0].pluginOutputRoutes={-1,0};
                        app.document_=arrangement;
                        app.seekBeat_=0;
                        app.play();
                        auto *originalSource=app.engine_.instrument(0);
                        const auto generation=app.engine_.playbackGeneration();
                        const auto latency=app.engine_.latencyFrames();
                        require(originalSource && originalSource->outputBusCount()==2,"CLAP Program layout fixture did not start with two outputs");
                        const auto baseline=measure();
                        auto settleLayout=[&]{
                            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
                            std::array<float,512> audio{};
                            do {
                            app.tick();
                            app.engine_.process(audio.data(),256);
                            require(app.playing_ && !app.engine_.takePluginProcessingError() &&
                                    std::chrono::steady_clock::now()<deadline,
                                    ("CLAP Program layout change interrupted playback: "+app.status_).c_str());
                            for(unsigned frame=0;frame<256;++frame)
                                require(std::abs(audio[2*frame]-.125f)<1e-6f &&
                                        std::abs(audio[2*frame+1]+.25f)<1e-6f,
                                        "CLAP output change interrupted or misrouted the auxiliary signal");
                            if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                            }while(app.pendingProgramSelection_ || app.playbackCompileTicket_ || app.engine_.playbackUpdatePending());
                            require(app.engine_.playbackGeneration()==generation && app.engine_.latencyFrames()==latency &&
                                    app.engine_.sourceMatches(0,app.document_.channels[0]),"CLAP Program rebuilt playback or did not adopt the draft");
                        };
                        auto checkLayout=[&](bool expanded){
                            const auto *source=app.engine_.instrument(0);
                            const auto &channel=app.document_.channels[0];
                            require(source->outputBusCount()==(expanded?3:2) &&
                                    source->outputBusInfo()[expanded?2:1].id==101 &&
                                    channel.pluginOutputIds==std::vector<std::uint32_t>{100,101,102} &&
                                    channel.pluginOutputRoutes==std::vector<int>{-1,0,-1},
                                    ("CLAP Program layout or stable route was not adopted: "+app.status_+" / "+app.playbackCompileError_).c_str());
                        };
                        app.applyPluginProgram(0,1);settleLayout();checkLayout(true);
                        require(app.engine_.instrument(0)!=originalSource,"CLAP Program did not replace the original receiver");
                        app.applyPluginProgram(0,0);settleLayout();checkLayout(false);
                        app.restoreHistory(false);settleLayout();checkLayout(true);
                        app.restoreHistory(true);settleLayout();checkLayout(false);
                        require(std::abs(baseline-.125f)<1e-6f && std::abs(measure()-baseline)<1e-6f,
                                "CLAP Program moved the audible auxiliary output to another route");
                        app.stop();
                        const auto saved=app.document_;
                        const auto file=output/"clap-live-program-layout.cwv";
                        app.saveTo(file);
                        require(loadProject(file)==saved,"CLAP Program layout did not survive save and reopen");
                        std::cout<<"PASS CLAP live Program layout isolated="<<isolated<<": growth, shrink, undo and redo with continuous PCM\n";
                        return 0;
                    }
                    if(test=="plugin-program-preset-dynamic-latency"){
                        constexpr unsigned budget=128,requestFrame=2048,controlFrame=24576,endFrame=25600;
                        app.protectDirectVst3Playback_=false;
                        arrangement.patterns[0].midiControls.clear();
                        auto parallel=arrangement.channels[0];
                        parallel.id=newId();
                        parallel.name="Native PDC reference";
                        arrangement.channels.push_back(parallel);
                        for(unsigned track=0;track<2;++track){
                            auto &channel=arrangement.channels[track];
                            channel.pluginOutputRoutes={int(2+track),-1,-1};
                            auto seed=makePlugin(fixture,48000,0,{});
                            seed->setParameter(1002,track?.25:.75);
                            seed->setParameter(1006,.6875);
                            seed->setParameter(1007,.96875);
                            seed->setParameter(1008,track?0.:.90625);
                            seed->setParameter(1015,.53125);
                            channel.pluginState=capturePluginState(*seed);
                            Note note{newId(),Beat{},Beat(3),Pitch{PitchBinding::AbsoluteHz,440},.8,channel.id};
                            note.midiChannel=11;
                            arrangement.patterns[0].notes.push_back(note);
                            auto &controls=arrangement.patterns[0].midiControls;
                            controls.push_back({newId(),Beat{},channel.id,11,7,32,false});
                            controls.push_back({newId(),Beat(controlFrame,24000),channel.id,11,7,112,false});
                        }
                        // Score controls continue during preparation and the latency-aligned fade.
                        for(unsigned at=requestFrame+64,index=0;at<controlFrame-256;at+=256,++index)
                            arrangement.patterns[0].midiControls.push_back({newId(),Beat(at,24000),
                                arrangement.channels[0].id,11,7,index%2?84u:52u,false});
                        std::ranges::stable_sort(arrangement.patterns[0].midiControls,{},
                            [](const auto &control){return control.at.value();});
                        struct PcmCapture final:MixerBusObserver {
                            explicit PcmCapture(unsigned frames):pcm(frames) {}
                            std::vector<std::array<float,4>> pcm;
                            std::uint64_t captured=0;
                            bool discontinuity=false;
                            void capture(std::uint64_t first,unsigned frames,
                                         std::span<const std::array<float,512>> buses) noexcept override {
                                if(first!=captured || first+frames>pcm.size() || buses.size()<4){
                                    discontinuity=true;
                                    return;
                                }
                                for(unsigned i=0;i<frames;++i)
                                    pcm[first+i]={buses[2][2*i],buses[2][2*i+1],buses[3][2*i],buses[3][2*i+1]};
                                captured+=frames;
                            }
                        } actual(endFrame),reference(endFrame);
                        auto uninterrupted=std::make_unique<AudioEngine>();
                        uninterrupted->setLoop(false);
                        uninterrupted->prepare(arrangement,base,48000,false);
                        uninterrupted->attachMixerBusObserver(&reference);
                        start(arrangement);
                        app.engine_.attachMixerBusObserver(&actual);
                        struct DetachObserver {
                            AudioEngine &engine;
                            ~DetachObserver(){engine.attachMixerBusObserver(nullptr);}
                        } detach{app.engine_};
                        const auto generation=app.engine_.playbackGeneration();
                        const auto *old=app.engine_.instrument(0);
                        const auto *other=app.engine_.instrument(1);
                        require(!app.engine_.hasPreparedProgramSource(0) && !app.engine_.hasPreparedProgramSource(1) &&
                                old->latencyFrames()==64 && other->latencyFrames()==budget &&
                                app.engine_.latencyFrames()==budget,"Program latency fixture requires ordinary direct playback");
                        const auto advance=[&]{
                            std::array<float,512> pcm{};
                            app.engine_.process(pcm.data(),256);
                            uninterrupted->process(pcm.data(),256);
                            app.tick();
                            require(app.playing_ && app.engine_.playbackGeneration()==generation &&
                                    app.engine_.latencyFrames()==budget && app.engine_.instrument(1)==other &&
                                    app.playbackCompileError_.empty() && !app.engine_.takePluginProcessingError(),
                                    ("Live Program selection interrupted playback: "+app.status_+" / "+app.playbackCompileError_).c_str());
                        };
                        while(app.engine_.position()<requestFrame)advance();
                        const auto request=app.engine_.position();
                        require(old->logicalVoices()==1,"Program latency fixture did not start the held note");
                        app.applyPluginProgram(0,7);
                        do{
                            advance();
                            std::this_thread::sleep_for(std::chrono::milliseconds(3));
                        }while((app.pendingProgramSelection_ || app.playbackCompileTicket_ ||
                                app.engine_.playbackUpdatePending()) && app.engine_.position()<controlFrame-512);
                        const auto *incoming=app.engine_.instrument(0);
                        const auto adopted=app.engine_.position();
                        require(incoming!=old && incoming->latencyFrames()==budget && incoming->logicalVoices()==1 &&
                                adopted>request && adopted<controlFrame-512 &&
                                app.engine_.sourceMatches(0,app.document_.channels[0]) &&
                                !app.pendingProgramSelection_ && !app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending(),
                                ("Live Program did not adopt the committed activation latency: "+app.status_).c_str());
                        while(app.engine_.position()<endFrame)advance();
                        require(!actual.discontinuity && !reference.discontinuity && actual.captured==endFrame &&
                                reference.captured==endFrame,"Program latency test missed mixer PCM");
                        float error=0,minimum=1;
                        unsigned firstMismatch=endFrame,maxErrorFrame=0,maxErrorSample=0;
                        for(unsigned frame=budget;frame<endFrame;++frame)
                            for(unsigned sample=0;sample<4;++sample){
                                const auto delta=std::abs(actual.pcm[frame][sample]-reference.pcm[frame][sample]);
                                if(delta>1e-6f)firstMismatch=std::min(firstMismatch,frame);
                                if(delta>error){error=delta;maxErrorFrame=frame;maxErrorSample=sample;}
                                minimum=std::min(minimum,std::abs(actual.pcm[frame][sample]));
                            }
                        const auto edge=controlFrame+budget;
                        const auto control=actual.pcm[edge][0]-actual.pcm[edge-1][0];
                        std::cout<<"PROGRAM_ACTIVATION_LATENCY request="<<request<<" settled="<<adopted
                                 <<" compared="<<endFrame-budget<<" error="<<error<<" minimum="<<minimum
                                 <<" cc7Step="<<control;
                        if(firstMismatch!=endFrame)
                            std::cout<<" firstMismatch="<<firstMismatch<<" maxErrorFrame="<<maxErrorFrame
                                     <<" bus="<<2+maxErrorSample/2
                                     <<" actual="<<actual.pcm[maxErrorFrame][maxErrorSample]
                                     <<" expected="<<reference.pcm[maxErrorFrame][maxErrorSample];
                        std::cout<<std::endl;
                        require(error<=1e-6f && minimum>.001f && control>.01f,
                                "Program latency changed either track or lost the held voice or scheduled CC7");
                        app.stop();
                        return 0;
                    }
                    arrangement.channels[0].pluginOutputRoutes={2,3,-1};
                    auto portSeed=makePlugin(fixture,48000,0,{});
                    // The ordinary latency fixture also requests a restart
                    // on its first audio block if this parameter is zero.
                    portSeed->setParameter(1002,.75);
                    arrangement.channels[0].pluginState=capturePluginState(*portSeed);
                    portSeed.reset();
                    start(arrangement);
                    const auto initialPorts=app.engine_.instrument(0)->outputBusInfo();
                    require(app.engine_.hasPreparedProgramSource(0) && initialPorts.size()==3 &&
                            initialPorts[1].name=="Auxiliary output",
                        "Program port recovery fixture did not prepare its routed source");
                    const auto beforeAudio=measure();
                    const auto frameBefore=app.engine_.position();
                    const auto latencyBefore=app.engine_.latencyFrames();
                    // Drive the editable SDK instance while the arrangement uses
                    // its private receiver. This simulates DSP feedback from a
                    // live parameter edit without opening an editor in the fixture.
                    auto *editorSource=app.engine_.instrument(0);
                    editorSource->setParameter(1002,.25);
                    std::array<float,512> scratch{};
                    for(unsigned attempt=0;attempt<12;++attempt){
                        editorSource->render(scratch.data(),256);
                        editorSource->mainThreadTick();
                        require(!editorSource->takeProcessingError(),"Program layout notification source failed");
                        if(app.engine_.observePluginRestartRequests())break;
                        if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    require(bool(app.engine_.observePluginRestartRequests()),"VST3 source did not request a layout rebuild");
                    app.tick();
                    require(app.playing_ && app.engine_.position()==frameBefore &&
                            app.engine_.latencyFrames()==latencyBefore+64 &&
                            app.engine_.hasPreparedProgramSource(0) && app.document_.patterns==arrangement.patterns &&
                            app.document_.channels[0].pluginOutputRoutes==std::vector<int>{2,-1,3},
                        ("Program and port rebuild failed: "+app.status_).c_str());
                    const auto ports=app.engine_.renderInstrument(0)->outputBusInfo();
                    require(ports.size()==3 && ports[2].name=="Auxiliary output",
                        "Program receiver exposed the old output order");
                    const auto afterAudio=measure();
                    const auto recovered=app.document_;
                    auto neutralProgram=recovered;
                    neutralProgram.patterns[0].midiControls[0].controller=0;
                    app.stop();
                    app.preparedDocument_.reset();
                    app.document_=neutralProgram;
                    app.seekBeat_=0;
                    app.play();
                    const auto neutralAudio=measure();
                    std::cout<<"Dynamic Program port rebuild frame="<<frameBefore<<" latency="<<latencyBefore
                             <<"->"<<latencyBefore+64<<" priorSample="<<beforeAudio<<" recoveredSample="<<afterAudio
                             <<" programZeroSample="<<neutralAudio<<std::endl;
                    constexpr float programContribution=.003f/7;
                    require(std::abs(beforeAudio-.75f*(.075f+programContribution))<1e-6f &&
                            std::abs(neutralAudio-.75f*.025f)<1e-6f &&
                            std::abs((afterAudio-neutralAudio)-.75f*programContribution)<1e-6f,
                        "Program event did not contribute the expected signal after port recovery");
                    app.stop();
                    app.document_=recovered;
                    const auto file=output/"dynamic-program-port-recovery.cwv";
                    app.saveTo(file);
                    require(loadProject(file)==recovered,"Recovered Program and port layout did not save");
                    std::cout<<"PASS dynamic Program port recovery isolated="<<isolated<<std::endl;
                    return 0;
                }
                auto invalidate=[&]{
                    app.engine_.instrument(0)->setParameter(2000,1);
                    require(app.engine_.instrument(0)->midiProgramCapabilities().counts[0]==0,
                        "Previous Program mapping remained visible after invalidation");
                    app.tick();
                };
                start(arrangement);
                const auto beforeAudio=measure();
                const auto frameBefore=app.engine_.position();
                invalidate();
                require(app.playing_ && app.engine_.position()==frameBefore &&
                        app.engine_.instrument(0)->midiProgramCapabilities().counts[0]==4 &&
                        app.document_.patterns==arrangement.patterns,
                    ("Dynamic Program rebuild failed: "+app.status_).c_str());
                const auto afterAudio=measure();
                std::cout<<"Dynamic Program same-frame rebuild frame="<<frameBefore
                         <<" oldSample="<<beforeAudio<<" newSample="<<afterAudio<<std::endl;
                require(std::abs(beforeAudio-.003f/7)<1e-6f && std::abs(afterAudio-.001f)<1e-6f,
                    "Dynamic Program used old normalization after rebuilding");
                const auto goodFile=output/"dynamic-program-recovered.cwv";
                app.saveTo(goodFile);
                require(loadProject(goodFile)==app.document_,"Dynamic Program state failed to persist");
                auto invalid=arrangement;
                invalid.patterns[0].midiControls[0].controller=7;
                start(invalid);
                measure();
                invalidate();
                require(!app.playing_ && app.document_.patterns==invalid.patterns &&
                        app.document_.channels[0].pluginState!=invalid.channels[0].pluginState,
                    ("Invalid Program recovery did not preserve project events: "+app.status_).c_str());
                const auto invalidFile=output/"dynamic-program-retained.cwv";
                app.saveTo(invalidFile);
                require(loadProject(invalidFile)==app.document_,"Retained Program event failed to persist");
                auto remapped=arrangement;
                auto &events=remapped.patterns[0].midiControls;
                events[0].midiChannel=2;
                events[0].at=Beat(1,48);
                MidiControlEvent volume;
                volume.id="dynamic-mapping-volume";
                volume.channelId=program.channelId;
                volume.midiChannel=2;
                volume.controller=7;
                volume.value=127;
                events.insert(events.begin(),volume);
                start(remapped);
                const auto originalMap=app.engine_.instrument(0)->midiParameterMap();
                require(originalMap && (*originalMap)[2][7].id==1002,"Expected initial CC7 parameter");
                const auto prior=measure();
                const auto resumeFrame=app.engine_.position();
                app.engine_.instrument(0)->setParameter(2002,1);
                require(!app.engine_.instrument(0)->midiParameterMap(),"Old CC7 assignment remained available");
                app.tick();
                require(app.playing_ && app.engine_.position()==resumeFrame &&
                        app.document_.patterns==remapped.patterns,
                    ("Program recovery after remap failed: "+app.status_).c_str());
                const auto newMap=app.engine_.instrument(0)->midiParameterMap();
                require(newMap && (*newMap)[2][7].id==1011,"New CC7 assignment was not restored");
                const auto recovered=measure();
                std::cout<<"Dynamic Program CC7 reassignment frame="<<resumeFrame
                         <<" oldSample="<<prior<<" newSample="<<recovered<<std::endl;
                require(std::abs(prior-(.1f+.009f/7))<1e-6f &&
                        std::abs(recovered-(.2f+.009f/7))<1e-6f,
                    "Program replay used the wrong CC assignment or lost the Program");
                const auto remappedFile=output/"dynamic-program-remapped.cwv";
                app.saveTo(remappedFile);
                require(loadProject(remappedFile)==app.document_,"Remapped Program project failed to reopen");
                std::cout<<"PASS dynamic Program project recovery isolated="<<isolated<<std::endl;
                return 0;
            }
            app.pluginProgramChannel_=3;app.pluginProgramNumber_=vst3?8:128;
            shot("plugin-program-before");click(textPoint(localized("Apply plugin program",language)));
            const auto programDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
            while(app.pendingProgramSelection_){app.tick();require(std::chrono::steady_clock::now()<programDeadline,"Asynchronous program selection timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            require(app.document_.channels[0].pluginState!=original.channels[0].pluginState,"Actual program button did not store the preset");
            const auto selected=app.document_;
            require(selected.patterns==original.patterns && selected.clips==original.clips && selected.mixer==original.mixer && selected.referenceHz==original.referenceHz,"Program selection altered notes, tuning, arrangement or mixer");
            const auto file=output/"program-selected.cwv";app.saveTo(file);require(loadProject(file)==selected,"Full program project save/reopen mismatch");
            auto restored=makePlugin(fixture,48000,0,loadProject(file).channels[0].pluginState);std::array<float,512> audio{};restored->render(audio.data(),256);
            for(unsigned f=vst3?64:0;f<256;++f)require(std::abs(audio[f*2]-.003f)<2e-7 && audio[f*2]==audio[f*2+1],"Saved program did not reopen to selected sound");
            bool rejected=false;try{app.applyPluginProgram(16,0);}catch(const std::exception &){rejected=true;}
            require(rejected && app.document_==selected,"Failed program selection mutated project");
            app.restoreHistory(false);require(app.document_==original,"Program preset undo lost native origin or notes");
            app.restoreHistory(true);require(app.document_==selected,"Program preset redo failed");
            app.ensurePluginPreview();shot("plugin-program-selected");
            require(app.engine_.renderInstrument(0)==app.engine_.instrument(0),"Manual preset selection unnecessarily created a timeline source");
            app.loop_=false;
            app.stop();
            app.midiInputHistory_.eraseTrack(app.document_.channels[0].id);
            app.play();
            require(app.playing_ && !app.engine_.hasPreparedProgramSource(0),"Ordinary preset fixture did not start");
            const auto ordinaryGeneration=app.engine_.playbackGeneration();
            const auto *ordinaryOwner=app.engine_.instrument(0);
            app.engine_.process(audio.data(),256);
            app.pluginProgramNumber_=2;
            app.dialogRects_["channel-settings"]={470,60,470,810};
            frame();gui.bringToFront("channel-settings");frame();
            require(app.canSelectPluginProgramDuringPlayback(),
                    ("Ordinary playback did not enable Program selection, input primed="+
                     std::to_string(app.engine_.pluginInputPrimed(0))+" source matches="+
                     std::to_string(app.engine_.sourceMatches(0,app.document_.channels[0]))).c_str());
            click(textPoint(localized("Apply plugin program",language)));
            require(bool(app.pendingProgramSelection_) || app.playbackCompileTicket_ ||
                    app.engine_.playbackUpdatePending(),
                    ("Ordinary program button did not start preparation: "+app.status_).c_str());
            const auto ordinaryDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
            while(app.pendingProgramSelection_ || app.playbackCompileTicket_ || app.engine_.playbackUpdatePending()){
                app.tick();
                app.engine_.process(audio.data(),256);
                require(app.playing_ && !app.engine_.takePluginProcessingError() &&
                        std::chrono::steady_clock::now()<ordinaryDeadline,"Ordinary preset did not settle during playback");
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            require(app.engine_.playbackGeneration()==ordinaryGeneration && app.engine_.instrument(0)!=ordinaryOwner &&
                    app.engine_.sourceMatches(0,app.document_.channels[0]) &&
                    app.document_.patterns==selected.patterns,"Ordinary preset did not adopt continuously");
            app.stop();
            app.document_=selected;
            app.preparedDocument_.reset();app.loop_=false;app.document_.loopRange=false;
            auto &historyPattern=app.document_.patterns[0];historyPattern.notes.resize(1);historyPattern.midiControls.clear();historyPattern.midiCaptureId="ui-historical-program";
            auto &held=historyPattern.notes[0];held.start=Beat(1);held.duration=Beat(2);held.midiChannel=2;held.midiOrder=3;held.midiOrderAt=held.start;held.midiCaptureId=historyPattern.midiCaptureId;
            MidiControlEvent historical;historical.id="outside-window-program";historical.at=Beat(10);historical.channelId=app.document_.channels[0].id;historical.midiChannel=2;historical.kind=MidiControlKind::ProgramChange;historical.controller=vst3?7:127;historical.order=2;historical.orderAt=historical.at;historyPattern.midiControls.push_back(historical);
            app.document_.clips[0].start=Beat{};app.document_.clips[0].length=Beat(4);app.document_.clips[0].sourceOffset=Beat{};app.document_.clips[0].repeat=false;
            const auto unsupported=app.document_;app.play();
            require(app.playing_ && app.engine_.renderInstrument(0)!=app.engine_.instrument(0) && app.engine_.renderInstrument(0)->usesPreparedProgramReceivers() && app.document_==unsupported,"Historical plugin preset did not enter independent DAW playback or changed the project");
            float audible=0;for(unsigned at=0;at<32000;at+=256){const auto count=std::min(256u,32000-at);std::array<float,512> block{};app.engine_.process(block.data(),count);for(unsigned i=0;i<count*2;++i)audible=std::max(audible,std::abs(block[i]));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
            app.engine_.stopProcessing();require(audible>1e-6 && !app.engine_.takePluginProcessingError(),"Historical plugin playback was silent or failed");
            const auto retainedFile=output/"program-history-retained.cwv";app.saveTo(retainedFile);const auto retained=loadProject(retainedFile);
            require(retained==app.document_ && retained.patterns==unsupported.patterns && retained.clips==unsupported.clips,"Played historical plugin events or microtonal notes were lost on save/reopen");
            shot("plugin-program-history-playing");
            app.stop();app.preparedDocument_.reset();
            app.document_.loopRange=true;app.document_.loopStart=Beat(1);app.document_.loopEnd=Beat(2);
            app.loop_=true;app.seekBeat_=1;
            app.play();
            app.channelSettingsOpen_=true;
            const auto loopBefore=app.document_;
            auto generation=app.engine_.playbackGeneration();
            auto *oldOwner=app.engine_.instrument(0);
            app.engine_.process(audio.data(),256);
            app.pluginProgramNumber_=2;
            app.dialogRects_["channel-settings"]={470,60,470,810};
            frame();gui.bringToFront("channel-settings");frame();
            require(app.canSelectPluginProgramDuringPlayback(),"Program button did not enable for a plugin playback pool");
            click(textPoint(localized("Apply plugin program",language)));
            require(app.playing_ && (app.pendingProgramSelection_ || app.playbackCompileTicket_),
                ("Loop program button did not begin preparation: "+app.status_).c_str());
            auto settleProgram=[&]{
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(35);
                while(app.pendingProgramSelection_ || app.playbackCompileTicket_ || app.pendingSourceReplay_ ||
                      app.playbackRecompilePending_ || app.engine_.playbackUpdatePending()){
                    app.tick();app.engine_.process(audio.data(),256);
                    require(app.playing_ && std::chrono::steady_clock::now()<deadline,"Loop preset update did not settle");
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                app.tick();
                const bool processingFailed=app.engine_.takePluginProcessingError();
                require(app.playing_ && app.engine_.playbackGeneration()==generation &&
                    app.playbackCompileError_.empty() && !processingFailed &&
                    app.engine_.sourceMatches(0,app.document_.channels[0]),
                    ("Loop preset adoption failed: "+app.status_+" / "+app.playbackCompileError_).c_str());
            };
            settleProgram();
            const auto newProgram=app.document_.channels[0].pluginState;
            require(app.engine_.instrument(0)!=oldOwner && newProgram!=loopBefore.channels[0].pluginState &&
                app.document_.patterns==loopBefore.patterns,"Loop preset replacement changed notes or retained the old preset");
            app.restoreHistory(false);settleProgram();
            require(app.document_.channels[0].pluginState!=newProgram,"Loop preset undo did not restore the earlier preset");
            app.restoreHistory(true);settleProgram();
            require(app.document_.channels[0].pluginState==newProgram,"Loop preset redo did not restore the selected preset");
            std::cout<<"PASS program preset UI: loop button, boundary adoption and continuous undo/redo\n";
            app.stop();app.preparedDocument_.reset();
            app.loop_=false;app.seekBeat_=1;
            app.play();
            generation=app.engine_.playbackGeneration();
            oldOwner=app.engine_.instrument(0);
            app.engine_.process(audio.data(),256);
            app.pluginProgramNumber_=3;
            frame();gui.bringToFront("channel-settings");frame();
            require(app.canSelectPluginProgramDuringPlayback(),"Program button did not enable for linear playback");
            click(textPoint(localized("Apply plugin program",language)));
            require(app.playing_ && (app.pendingProgramSelection_ || app.playbackCompileTicket_),
                "Linear program button did not begin preparation");
            settleProgram();
            require(app.engine_.instrument(0)!=oldOwner && app.document_.channels[0].pluginState!=newProgram,
                "Linear playback retained the old preset");
            std::cout<<"PASS program preset UI: linear button and continuous adoption\n";
            app.stop();std::cout<<"PASS program preset UI: actual button, full state, source channel, microtonal notes, undo/redo, failure transaction, reopen audio and independent historical program playback\n";return 0;
        }
        if(test=="plugin-midi-repair" || test=="plugin-midi-repair-isolated"){
            const bool isolated=test=="plugin-midi-repair-isolated",clap=fixture.extension()==".clap";require(!fixture.empty(),"Repair input fixture required");
            const auto rootOutput=output;
            for(bool automatic:{false,true}){
            const auto output=automatic?rootOutput/"automatic":rootOutput;std::filesystem::create_directories(output);
            app.stop();app.preparedDocument_.reset();app.midiHistoryQuarantined_=false;app.midiControlInput_.reset();app.midiPerformance_.resetInput([](MidiAction){});app.pluginFailure_=false;app.nativeMidiFailure_=false;app.midiEventsOpen_=false;
            app.document_=Document{};app.document_.masterGain=1;app.document_.mixer.assign(2,MixerStrip{});app.document_.referenceHz=431;
            app.isolatePlugins_=isolated;app.isolatePluginsDraft_=isolated;auto &channel=app.document_.channels[0];channel.kind=clap?"clap":"vst3";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));channel.name="Repair input receiver";channel.mixer=0;
            auto seed=makePlugin(fixture,48000,0,{});channel.pluginState=capturePluginState(*seed);const auto sourceState=channel.pluginState;seed.reset();
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Repair loopback";app.startMidiRecording();app.refreshMidiAudio();
            constexpr std::uint64_t epoch=300000000000ull;const auto ns=[](unsigned f){return epoch+std::uint64_t(std::llround(double(f)*1e9/48000));};
            const auto packet=[](unsigned s,unsigned a,unsigned b=0){return s|(a<<8)|(b<<16);};const unsigned invalid=clap?126:127;
            const std::array<std::pair<unsigned,std::uint32_t>,5> events{{{0,packet(178,7,127)},{0,packet(146,69,127)},{512,packet(194,invalid)},{512,packet(146,70,127)},{522,packet(130,70)}}};
            unsigned at=0,next=0;std::array<float,128> audio{};const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
            auto advance=[&]{app.engine_.mainThreadTick();app.engine_.processInputAt(nullptr,0,audio.data(),64,ns(at));at+=64;app.midiTick();if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(2));};
            for(;;){while(next<events.size() && events[next].first<at+64){const auto [when,message]=events[next++];require(app.midiInput_ && app.midiInput_->inject({message,0,ns(when)}),"Repair loopback admission failed");}advance();
                const auto status=app.engine_.liveProgramInputStatus();if(status && status->failed)break;
                require(std::chrono::steady_clock::now()<deadline,"Invalid input request did not report its failure");
            }
            require(next==events.size() && app.midiTake_ && app.midiInput_ && !app.midiError_.empty(),"Input preparation failure discarded the take or hid feedback");
            float heldPeak=0;for(unsigned i=0;i<4;++i){advance();for(auto v:audio)heldPeak=std::max(heldPeak,std::abs(v));}require(heldPeak>(clap?.005:.105),"Failed request stopped an unrelated held voice before explicit repair");
            const auto shortOnFrame=app.engine_.midiEventFrameAt(ns(512)),shortOffFrame=app.engine_.midiEventFrameAt(ns(522));
            require(shortOnFrame>=0 && shortOffFrame>shortOnFrame && std::abs(double(shortOffFrame-shortOnFrame)-10)<=1.01,"Source timestamp conversion exceeded one-sample precision");
            const TempoMap inputTempo(app.document_);const auto shortBeats=inputTempo.beatAt(double(shortOffFrame)/48000)-inputTempo.beatAt(double(shortOnFrame)/48000);
            if(automatic){
                frame();shot("plugin-midi-repair-automatic-failed");
                require(app.midiInput_->inject({packet(146,71,127),0,ns(at)}),"Post-failure driver input was lost");
                const auto autoDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                while(app.midiTake_){advance();require(std::chrono::steady_clock::now()<autoDeadline,"Post-failure key silently fell back instead of keeping the take");}
            }else{
                require(app.midiInput_->inject({packet(130,69),0,ns(at)}),"Held release was rejected after request failure");for(unsigned i=0;i<10;++i)advance();
                frame();shot("plugin-midi-repair-failed");click(textPoint(localized("Keep take and repair MIDI events",language)));
            }
            require(!app.midiTake_ && app.midiEventsOpen_ && app.pluginFailure_ && app.nativeMidiFailure_,"Repair action did not keep the take and open its editor");
            const auto failed=app.document_;const auto &take=failed.patterns.back();require(take.notes.size()==(automatic?3:2) && take.midiControls.size()==2 && take.midiControls[1].controller==invalid,"Repair action lost original notes or failed Program");
            require(!app.midiInput_ && app.midiHistoryQuarantined_ && app.midiControlInput_.history().size()==2,"Repair did not isolate and retain the raw device history");
            std::cerr<<"REPAIR_CAPTURE pitch="<<take.notes[0].pitch.value<<" short="<<take.notes[1].duration.value()<<" sourceUnchanged="<<(failed.channels[0].pluginState==sourceState)<<'\n';
            require(take.notes[0].pitch.value==431,"Failure changed the recorded microtonal pitch");
            require(std::abs(take.notes[1].duration.value()-shortBeats)<1e-6,"Failure changed the timestamped short duration");
            require(failed.channels[0].pluginState==sourceState,"Failure changed the original plugin preset");
            const auto failedFile=output/"plugin-midi-failed.cwv";app.saveTo(failedFile);require(loadProject(failedFile)==failed,"Failed raw take could not be saved and reopened");
            const auto worker=isolated?currentExecutable():std::filesystem::path{};const auto badWav=output/"plugin-midi-failed.wav";std::filesystem::remove(badWav);bool refused=false;
            try{exportWav(failed,base,badWav,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker);}catch(const std::exception &){refused=true;}
            require(refused && !std::filesystem::exists(badWav),"Failed request silently rendered or published partial WAV");
            frame();shot(automatic?"plugin-midi-repair-automatic-editor":"plugin-midi-repair-editor");
            click(textPoint(localized("Retry repaired playback",language)));require(!app.playing_ && app.pluginFailure_ && !app.midiEventError_.empty() && app.document_==failed,"Unrepaired retry hid failure or mutated the take");
            auto rowPoint=[&](const std::string &part){std::optional<gui::Vec2> result;for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text){const auto text=std::string_view(list->textData()).substr(c.offset,c.count);if(text.find(part)!=std::string_view::npos)result=gui::Vec2{c.rect.cx(),c.rect.cy()};}require(result.has_value(),"Failed Program row not visible");return *result;};
            click(rowPoint(std::string(localized("Program Change",language))+" "+std::to_string(invalid)));require(app.midiEventSelected_==take.midiControls[1].id,"Repair event lost its stable ID");
            click(textPoint(std::to_string(invalid)),2);gui::Input input;input.text="0";frame(input);key(gui::Key::Enter);
            auto repaired=failed;repaired.patterns.back().midiControls[1].controller=0;require(app.document_==repaired,"Program repair changed unrelated data");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==failed,"Repair undo lost raw failure");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==repaired,"Repair redo failed");
            click(textPoint(localized("Retry repaired playback",language)));require(app.playing_ && !app.pluginFailure_ && app.midiEventError_.empty(),"Repaired retry did not resume playback");
            float peak=0;for(unsigned f=0;f<24576;f+=256){std::array<float,512> samples{};app.engine_.mainThreadTick();app.engine_.process(samples.data(),256);for(auto v:samples)peak=std::max(peak,std::abs(v));if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));}
            require(peak>.005 && !app.engine_.takePluginProcessingError(),"Repaired take failed audible playback");app.stop();require(app.document_==repaired,"Playback changed the repaired take");
            const auto file=output/"plugin-midi-repaired.cwv";app.saveTo(file);const auto reopened=loadProject(file);require(reopened==repaired,"Repaired project did not round trip");
            const auto mid=output/"plugin-midi-repaired.mid";std::filesystem::remove(mid);exportMidi(reopened,mid);
            const auto wav=output/"plugin-midi-repaired.wav";std::filesystem::remove(wav);exportWav(reopened,base,wav,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker);
            require(std::filesystem::file_size(wav)>1000 && std::filesystem::file_size(mid)>50,"Repaired take exports missing");shot(automatic?"plugin-midi-repair-automatic-kept":"plugin-midi-repair-kept");
            std::cout<<"PASS plugin MIDI repair UI automatic="<<automatic<<": held sound survives failed request, retained raw input, short take and preset, failed retry/WAV refusal, actual event edit, undo/redo, retry audio, project and MIDI/WAV exports\n";
            }return 0;
        }
        if(test=="plugin-midi-bank" || test=="plugin-midi-bank-isolated"){
            const bool isolated=test=="plugin-midi-bank-isolated",clap=fixture.extension()==".clap";require(!fixture.empty(),"Bank input fixture required");
            app.document_=Document{};app.document_.masterGain=1;app.isolatePlugins_=isolated;app.isolatePluginsDraft_=isolated;
            auto &channel=app.document_.channels[0];channel.kind=clap?"clap":"vst3";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));channel.name="Bank input receiver";
            auto seed=makePlugin(fixture,48000,0,{});channel.pluginState=capturePluginState(*seed);const auto sourceState=channel.pluginState;seed.reset();
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Bank loopback";
            app.startMidiRecording();app.refreshMidiAudio();require(app.engine_.supportsLiveControllerInput(0,2,0) && app.engine_.supportsLiveControllerInput(0,2,32),"Bank SDK capability was lost in input configuration");
            constexpr std::uint64_t epoch=200000000000ull;const auto ns=[](unsigned f){return epoch+std::uint64_t(std::llround(double(f)*1e9/48000));};
            const auto packet=[](unsigned s,unsigned a,unsigned b=0){return s|(a<<8)|(b<<16);};
            const std::array<std::pair<unsigned,std::uint32_t>,10> events{{{0,packet(178,7,127)},{0,packet(146,69,127)},{64,packet(178,0,1)},{80,packet(178,32,2)},{100,packet(146,70,127)},{200,packet(130,70)},{256,packet(194,clap?127:7)},{256,packet(178,32,3)},{256,packet(146,72,127)},{266,packet(130,72)}}};
            unsigned next=0,at=0,ready=0;float peak=0;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);std::array<float,128> audio{};
            while(!ready || at<ready+app.engine_.latencyFrames()+512){
                while(next<events.size() && events[next].first<at+64){const auto &[when,message]=events[next++];require(app.midiInput_->inject({message,0,ns(when)}),"Bank loopback delivery failed");}
                app.engine_.mainThreadTick();app.engine_.processInputAt(nullptr,0,audio.data(),64,ns(at));for(auto value:audio)peak=std::max(peak,std::abs(value));at+=64;app.midiTick();
                const auto status=app.engine_.liveProgramInputStatus();require(status && !status->failed && app.midiError_.empty(),"Bank/CC input reported unsupported playback");
                if(!ready && status->active>=2 && !status->preparing)ready=unsigned(512+status->preparationDelayFrames);
                require(std::chrono::steady_clock::now()<deadline,"Bank UI input did not finish preparing");if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            require(next==events.size() && peak>.01,"Bank input produced no sound");require(app.engine_.liveProgramInputStatus()->delayFrames==0,"Bank UI audition retained an idle preparation delay");frame();shot("plugin-bank-recording");click(textPoint(localized("Stop and keep MIDI take",language)));
            const auto saved=app.document_;const auto &take=saved.patterns.back();require(take.notes.size()==3 && take.midiControls.size()==5,"Bank input lost notes or control messages");
            for(const auto &control:take.midiControls)require(control.midiChannel==2 && !control.consumed,"Bank control source was rewritten");
            require(take.midiControls[0].controller==7 && take.midiControls[0].value==127 && take.midiControls[1].controller==0 && take.midiControls[1].value==1 && take.midiControls[2].controller==32 && take.midiControls[2].value==2,"Bank MSB/LSB prefix changed");
            require(take.midiControls[3].kind==MidiControlKind::ProgramChange && take.midiControls[3].controller==(clap?127u:7u) && take.midiControls[4].controller==32 && take.midiControls[4].value==3 && take.midiControls[3].at==take.midiControls[4].at && take.midiControls[3].order<take.midiControls[4].order,"Same-time Program and later pending Bank order changed");
            require(saved.channels[0].pluginState==sourceState,"Input Bank rewrote the project preset");const auto file=output/"plugin-bank.cwv";app.saveTo(file);const auto reopened=loadProject(file);require(reopened==saved,"Bank take failed project round trip");
            std::filesystem::remove(output/"plugin-bank.mid");exportMidi(reopened,output/"plugin-bank.mid");
            const auto worker=isolated?currentExecutable():std::filesystem::path{};
            auto render=[&](const Document &document){auto engine=std::make_unique<AudioEngine>();engine->prepare(document,base,48000,true,worker);const auto latency=engine->latencyFrames(),frames=4096+latency;std::vector<float> samples(frames*2);for(unsigned cursor=0;cursor<frames;){const auto count=std::min(256u,frames-cursor);engine->process(samples.data()+cursor*2,count);cursor+=count;}require(!engine->takePluginProcessingError(),"Recorded Bank project failed offline replay");engine->stopProcessing();samples.erase(samples.begin(),samples.begin()+latency*2);return samples;};
            const auto original=render(saved),restored=render(reopened);require(original==restored && std::any_of(restored.begin(),restored.end(),[](float v){return std::abs(v)>.01;}),"Saved Bank project audio changed or was silent");
            const auto wav=output/"plugin-bank.wav";std::filesystem::remove(wav);exportWav(reopened,base,wav,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker);
            SF_INFO info{};auto *reader=sf_open(pathToUtf8(wav).c_str(),SFM_READ,&info);require(reader && info.channels==2 && info.samplerate==48000,"Bank WAV export unavailable");std::vector<float> exported(8192);const auto count=sf_readf_float(reader,exported.data(),4096);sf_close(reader);require(count==4096,"Bank WAV export was truncated");
            for(unsigned i=0;i<exported.size();++i)require(std::abs(exported[i]-restored[i])<1e-6,"WAV export changed Bank project audio");shot("plugin-bank-kept");app.stop();
            std::cout<<"PASS plugin Bank input UI: raw CC, MSB/LSB and same-time Program order, old notes, private preset, project round trip, MIDI and matching WAV export\n";return 0;
        }
        if(test=="plugin-midi-history" || test=="plugin-midi-history-isolated"){
            const bool isolated=test=="plugin-midi-history-isolated";require(!fixture.empty(),"Plugin history fixture required");
            app.document_=Document{};app.document_.masterGain=1;app.isolatePlugins_=isolated;app.isolatePluginsDraft_=isolated;
            auto &channel=app.document_.channels[0];channel.kind="vst3";channel.name="History input receiver";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
            auto seed=makePlugin(fixture,48000,0,{});channel.pluginState=capturePluginState(*seed);const auto sourceState=channel.pluginState;seed.reset();
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;
            for(auto message:{MidiMessage{178,7,47},MidiMessage{194,7,0},MidiMessage{194,127,0},MidiMessage{178,126,91},MidiMessage{178,7,91}})app.midiControlInput_.consume(message);
            app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="History loopback";
            app.startMidiRecording();app.refreshMidiAudio();require(app.midiTake_ && !app.midiError_.empty() && app.midiAudioEngine_==&app.engine_ && app.engine_.supportsLiveProgramInput(0),"Historical plugin input was not restored before recording");
            constexpr std::uint64_t originNs=100000000000ull;std::uint64_t clockFrame=0;
            const auto ns=[&](std::uint64_t frame){return originNs+std::uint64_t(std::llround(double(frame)*1e9/48000));};
            auto advance=[&](AudioEngine &engine,unsigned frames){std::vector<float> audio(frames*2);for(unsigned at=0;at<frames;){engine.mainThreadTick();const auto count=std::min(256u,frames-at);engine.processInputAt(nullptr,0,audio.data()+at*2,count,ns(clockFrame));at+=count;clockFrame+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));}require(!engine.takePluginProcessingError(),"Restored plugin input failed to render");return audio;};
            require(app.midiInput_->inject({146|(69<<8)|(127<<16),0,ns(clockFrame)}),"History driver note rejected");const auto audio=advance(app.engine_,12000);app.midiTick();
            // Exact continuation retains a baseline for unselected sources.
            // This diagnostic fixture emits CC-dependent DC even without notes:
            // baseline .10, selected receiver .10, and the held note .01.
            for(unsigned i=10000;i<12000;++i)require(std::abs(audio[i*2]-(.21*91/127.+.003))<3e-7 && audio[i*2]==audio[i*2+1],"Restored Program/CC or source-channel note was incorrect");
            require(app.midiInput_->inject({130|(69<<8),0,ns(clockFrame)}),"History driver release rejected");advance(app.engine_,512);app.midiTick();frame();shot("plugin-history-recording");click(textPoint(localized("Stop and keep MIDI take",language)));
            const auto saved=app.document_;const auto &take=saved.patterns.back();require(!app.midiTake_ && take.notes.size()==1 && take.notes[0].midiChannel==2,"Restored plugin take lost note source");
            require(take.midiControls.empty() && take.pluginInputStates.size()==1,"Initial controls were duplicated on the take timeline");
            const auto &prefix=take.pluginInputStates[0].controls;
            require(prefix.size()==3 && prefix[0].number==7 && prefix[0].value==47 && prefix[1].kind==Pattern::PluginInputControl::Kind::Program && prefix[1].number==7 && prefix[2].value==91,"Rejected pre-take controls were recorded or valid prefix order changed");
            require(take.pluginInputStates[0].origin==sourceState,"Recording folded or rebased the original plugin preset");
            require(app.midiControlInput_.history().size()==5 && saved.channels[0].pluginState==sourceState,"Chase erased raw input history or rewrote the project preset");
            const auto file=output/"plugin-input-history.cwv";app.saveTo(file);require(loadProject(file)==saved,"Restored history take failed project round trip");shot("plugin-history-kept");
            auto replayOwner=std::make_unique<AudioEngine>();auto &replay=*replayOwner;replay.prepare(loadProject(file),output,48000,true,isolated?currentExecutable():std::filesystem::path{});
            const auto noteAt=unsigned(std::llround(TempoMap(saved).secondsAt(saved.clips.back().start.value()+take.notes[0].start.value())*48000));
            const auto readAt=noteAt+replay.latencyFrames()+1024;const auto replayed=advance(replay,readAt+256);
            for(unsigned i=readAt;i<readAt+256;++i)require(std::abs(replayed[i*2]-(.11*91/127.+.003))<3e-7,"Saved take did not replay its accepted source history exactly once");
            replay.stopProcessing();
            auto second=saved.channels[0];second.id=newId();second.name="Restored second track";app.document_.channels.push_back(second);app.selectChannel(1);app.refreshMidiAudio();
            require(app.midiAudioTrack_==second.id && app.midiAudioEngine_==&app.auditionEngine_,"Plugin input track handoff did not restore the new target");clockFrame+=48000;
            require(app.midiInput_->inject({146|(69<<8)|(127<<16),0,ns(clockFrame)}),"Track handoff note rejected");const auto switched=advance(app.auditionEngine_,2048);app.midiTick();
            // Idle input now retains the same independent baseline/selected
            // groups as recording, including this fixture's autonomous DC.
            for(unsigned i=1536;i<2048;++i)require(std::abs(switched[i*2]-(.21*91/127.+.003))<3e-7,"Track handoff lost the restored sound");
            require(app.document_.channels[1].pluginState==sourceState && app.midiControlInput_.history().size()==5,"Track handoff changed preset or raw history");shot("plugin-history-switched");app.stop();
            const auto beforeReplacement=app.document_;app.document_.channels[0].kind="sampler";app.document_.channels[0].asset.clear();app.document_.channels[0].pluginState.clear();app.changed(beforeReplacement);
            require(app.document_.patterns.back().pluginInputStates.empty() && app.document_.patterns.back().notes==beforeReplacement.patterns.back().notes,"Replacing an instrument retained a foreign preset or altered recorded notes");
            app.restoreHistory(false);require(app.document_.patterns.back().pluginInputStates==beforeReplacement.patterns.back().pluginInputStates,"Undo did not restore the recorded instrument origin");
            app.stop();app.preparedDocument_.reset();app.selectChannel(0);app.midiControlInput_.reset();
            app.midiError_.clear();app.seekBeat_=0;app.startMidiRecording();app.refreshMidiAudio();
            require(app.midiAudioEngine_==&app.engine_ && app.engine_.supportsLiveProgramInput(0) &&
                !app.engine_.supportsLiveControllerInput(0,2,0) && !app.engine_.supportsLiveControllerInput(0,2,32),
                "Bank fallback fixture must support Program but map neither Bank controller");
            // Invoke the UI path before the driver has routed the message to audio.
            app.handleMidi(178|(1u<<16));app.handleMidi(178|(32u<<8)|(2u<<16));
            require(app.midiError_.empty(),"GUI fallback dropped an unmapped Bank Select before its Program");
            advance(app.engine_,256);
            app.handleMidi(194);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
            while(!app.engine_.liveProgramInputStatus()->failed){
                advance(app.engine_,256);app.midiTick();
                require(std::chrono::steady_clock::now()<deadline,
                    "Unmapped Bank Select was lost and the valid Program selected the wrong bank");
            }
            const auto &raw=app.midiControlInput_.history();
            require(app.midiTake_ && raw.size()==3 && raw[0].message.key==0 && raw[0].message.value==1 &&
                raw[1].message.key==32 && raw[1].message.value==2 && raw[2].message.status==194,
                "Rejected Bank/Program did not preserve its raw input order or take");
            app.stop();
            std::cout<<"PASS plugin input history UI: loopback pre-record restore, valid take prefix, raw history retained, source audio, track handoff and project round trip; unmapped Bank fallback rejected safely\n";return 0;
        }
        if(test=="plugin-midi-cc" || test=="plugin-midi-cc-isolated" || test=="plugin-midi-cc-realtime"){
            const bool realtime=test=="plugin-midi-cc-realtime",isolated=test!="plugin-midi-cc";
            require(!fixture.empty(),"Plugin CC UI fixture is required");
            const bool clap=fixture.extension()==".clap";
            app.document_=Document{};app.document_.masterGain=1;app.isolatePlugins_=isolated;app.isolatePluginsDraft_=isolated;
            auto &channel=app.document_.channels[0];channel.kind=clap?"clap":"vst3";channel.name="CC receiver";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
            auto seed=makePlugin(fixture,48000,0,{});channel.pluginState=capturePluginState(*seed);seed.reset();
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;const auto original=app.document_;
            auto send=[&](unsigned type,unsigned key,unsigned value=0){app.handleMidi((type|2)|(key<<8)|(value<<16));};
            auto requireInputHealthy=[&]{
                if(const auto state=app.engine_.liveProgramInputStatus();state && state->failed){
                    std::cerr<<"CC_INPUT_FAILURE reason="<<state->reason;
                    if(state->processingFailure){const auto &failure=*state->processingFailure;std::cerr<<" receiver="<<failure.receiverKey;
                        if(failure.isolated){const auto &d=*failure.isolated;std::cerr<<" bridge="<<d.bridgeFrames<<" pipeline="<<d.failure<<" clock="<<d.failureClock<<" due="<<d.failureDue<<" queued="<<d.failureQueued<<" roundTripNs="<<d.failureRoundTripNs;}}
                    std::cerr<<'\n';throw std::runtime_error("Live MIDI receiver failed before the CC amplitude check");
                }
            };
            auto startTake=[&]{
                // The accelerated, device-free audio comparison must prepare
                // the entire engine/input cohort offline, not just its unused
                // editable preset. A separate case exercises realtime bridges.
                if(!realtime){app.stop();app.engine_.prepare(app.document_,base,48000,true,isolated?currentExecutable():std::filesystem::path{});app.preparedDocument_=std::make_shared<const Document>(app.document_);}
                app.startMidiRecording();
            };
            auto advance=[&](float *out,unsigned frames){
                if(!realtime)app.engine_.process(out,frames);
                else for(unsigned at=0;at<frames;){const auto count=std::min(256u,frames-at);app.engine_.process(out+at*2,count);at+=count;std::this_thread::sleep_for(std::chrono::milliseconds(6));}
                requireInputHealthy();
            };
            startTake();send(176,7,0);send(144,69,127);std::vector<float> audio(24000);advance(audio.data(),12000);
            require(std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"Mapped VST3 live CC mute failed");
            send(176,7,127);advance(audio.data(),12000);for(unsigned i=6000;i<12000;++i)require(std::abs(audio[i*2]-.11)<1e-7 && audio[i*2]==audio[i*2+1],"Mapped VST3 live CC/source channel audio mismatch");
            send(128,69);advance(audio.data(),6000);send(176,7,0);advance(audio.data(),6000);
            require(app.midiError_.empty() && !app.engine_.takePluginProcessingError(),"Mapped VST3 recording reported unsupported CC");
            frame();textPoint(localized("Recorded MIDI events",language));shot("plugin-midi-cc-recording");click(textPoint(localized("Stop and keep MIDI take",language)));
            const auto saved=app.document_;const auto &take=saved.patterns.back();require(!app.midiTake_ && take.notes.size()==1 && take.notes[0].midiChannel==2 && take.notes[0].duration==Beat(1),"Mapped VST3 Keep lost note lifetime/source");
            require(take.midiControls.size()==3 && take.midiControls[0].value==0 && take.midiControls[1].value==127 && take.midiControls[2].value==0,"Mapped VST3 take lost controller order");
            for(const auto &cc:take.midiControls)require(cc.midiChannel==2 && cc.controller==7 && !cc.consumed,"Mapped VST3 raw CC bytes changed");
            const auto file=output/"plugin-midi-cc.cwv";app.saveTo(file);const auto reopened=loadProject(file);require(reopened==saved,"Mapped VST3 take save/reopen mismatch");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Mapped VST3 CC/note take undo was not atomic");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"Mapped VST3 take redo failed");
            auto replay=[&](const Document &document){auto engine=std::make_unique<AudioEngine>();engine->prepare(document,base,48000,true,isolated?currentExecutable():std::filesystem::path{});std::vector<float> out(96000);for(unsigned at=0;at<48000;){const auto count=std::min(48000-at,256u);engine->process(out.data()+at*2,count);at+=count;}require(!engine->takePluginProcessingError(),"Mapped VST3 recorded CC replay failed");return out;};
            const auto reference=replay(saved),restored=replay(reopened);require(reference==restored,"Mapped VST3 saved CC take changed audio");for(unsigned frame=2000;frame<9000;++frame)require(restored[frame*2]==0,"Mapped VST3 replay initial mute lost");for(unsigned frame=15000;frame<22000;++frame)require(std::abs(restored[frame*2]-.11)<1e-7,"Mapped VST3 replay unmute/source lost");for(unsigned frame=34000;frame<40000;++frame)require(restored[frame*2]==0,"Mapped VST3 replay final mute lost");
            shot("plugin-midi-cc-kept");
            // First CC arrives after the note started; its final value must not
            // become the reopened instrument's initial preset value.
            app.stop();app.preparedDocument_.reset();app.document_=original;app.midiControlInput_.reset();app.seekBeat_=0;
            startTake();send(144,69,127);advance(audio.data(),12000);require(std::all_of(audio.begin(),audio.end(),[](float value){return value==0;}),"Late-CC recording origin changed");
            send(176,7,127);advance(audio.data(),12000);send(128,69);advance(audio.data(),12000);frame();click(textPoint(localized("Stop and keep MIDI take",language)));
            const auto pending=app.document_;require(pending.patterns.back().midiControls.size()==1 && pending.patterns.back().midiControls[0].at==Beat(1,2),"Late CC position changed during Keep");
            const auto lateFile=output/"plugin-midi-cc-delayed.cwv";app.saveTo(lateFile);const auto delayed=app.document_;require(loadProject(lateFile)==delayed,"Late-CC project roundtrip failed");const auto lateAudio=replay(loadProject(lateFile));require(replay(pending)==lateAudio,"Recapturing opaque state during save changed late-CC audio");
            for(unsigned frame=2000;frame<9000;++frame)require(lateAudio[frame*2]==0,"Final recorded CC leaked into reopened preset");for(unsigned frame=15000;frame<22000;++frame)require(std::abs(lateAudio[frame*2]-.11)<1e-7,"Late-CC recording lost scheduled unmute");
            key(gui::Key::Z,gui::ModCtrl);auto undone=app.document_;undone.channels[0].pluginState=original.channels[0].pluginState;require(undone==original,"Late-CC take undo left notes or controls");const auto undoAudio=replay(app.document_);require(std::all_of(undoAudio.begin(),undoAudio.end(),[](float value){return value==0;}),"Late-CC undo retained performance as preset");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);auto redo=app.document_;redo.channels[0].pluginState=delayed.channels[0].pluginState;require(redo==delayed && replay(app.document_)==lateAudio,"Late-CC take redo changed document or sound");shot("plugin-midi-cc-delayed");
            std::cout<<"PASS "<<(isolated?"isolated ":"local ")<<(clap?"CLAP":"mapped VST3")<<" UI: "<<(realtime?"paced realtime":"offline engine/input cohort")<<", input CC, actual Keep, source channel, undo/redo, save/reopen, delayed first CC and matching replay audio\n";return 0;
        }
#include "../../tests/MidiSysExUiCase.h"
#include "../../tests/MidiSysExRecordingUiCase.h"
        if(test=="midi-realtime"){
            require(std::filesystem::is_regular_file(fixture),"Realtime MIDI SF2 fixture missing");
            app.stop();app.document_=Document{};app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));app.document_.patterns[0].notes.clear();app.loop_=false;app.seekBeat_=0;
            app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Loopback";app.refreshMidiAudio();
            require(app.midiAudioEngine_==&app.auditionEngine_,"Idle input not routed to audition engine");
            constexpr std::uint64_t epoch=10000000000ULL;
            const auto at=[](std::uint64_t origin,unsigned f){return origin+std::uint64_t(std::llround(f*1e9/48000));};
            const auto inject=[&](std::uint64_t ns,unsigned status,unsigned k,unsigned v){require(app.midiInput_ && app.midiInput_->inject({status|(k<<8)|(v<<16),0,ns}),"Loopback driver delivery failed");};
            auto reference=std::make_unique<AudioEngine>();reference->prepare(app.document_,base,48000);reference->setAuditionOnly(true);
            reference->previewNote((1ULL<<63)|3,0,440,100./127,true,0,at(epoch,329));
            inject(at(epoch,73),144,69,100);
            std::vector<float> actual(2048),expected(2048);
            app.auditionEngine_.processInputAt(nullptr,0,actual.data(),512,epoch);reference->processInputAt(nullptr,0,expected.data(),512,epoch);
            require(std::any_of(actual.begin(),actual.begin()+1024,[](float x){return std::abs(x)>.001f;}),"No audio while GUI input queue was untouched");
            const auto firstPcmOnset=[](const std::vector<float> &pcm){
                for(unsigned frame=0;frame<512;++frame)
                    if((std::max)(std::abs(pcm[2*frame]),std::abs(pcm[2*frame+1]))>=1e-5f)return frame;
                return 512u;
            };
            const auto onset=firstPcmOnset(actual);
            require(onset>=329 && onset<512 && onset==firstPcmOnset(expected),
                    "The MIDI audition PCM onset did not match the scheduled keyboard reference");
            app.midiTick();require(app.midiPerformance_.voices()==1 && app.midiLastHz_==440,"GUI did not preserve routed input state");
            const auto inputTiming=app.auditionEngine_.midiInputTiming();
            require(inputTiming.received==1 && inputTiming.dispatched==1 && !inputTiming.late,"Live MIDI timing counters lost accepted note");
            app.midiPanelOpen_=true;frame();frame();textPoint(localized("MIDI received",language));textPoint(localized("Rejected audition notes",language));textPoint(localized("Max MIDI lateness",language));
            shot("midi-timing");app.midiPanelOpen_=false;

            app.auditionEngine_.processInputAt(nullptr,0,actual.data()+1024,512,at(epoch,512));reference->processInputAt(nullptr,0,expected.data()+1024,512,at(epoch,512));
            for(unsigned i=0;i<actual.size();++i)require(std::abs(actual[i]-expected[i])<1e-6,"GUI consumption duplicated an already-auditioned note");
            auto second=app.document_.channels[0];second.id=newId();second.name="Second input track";app.document_.channels.push_back(second);
            app.selectChannel(1);app.refreshMidiAudio();require(app.midiAudioTrack_==second.id && app.midiAudioChannel_==0 && !app.midiPerformance_.voices(),"Track handoff retained previous input lane or held GUI key");
            require(app.midiLastHz_==440,"Track handoff cleared the current MIDI session's last note");
            app.midiClockWaitUntil_=std::chrono::steady_clock::now()+std::chrono::milliseconds(100);
            app.replaceMidiInput(MidiInputPort::createLoopback(),"Second MIDI input");
            require(app.midiClockWaitUntil_==std::chrono::steady_clock::time_point{} && app.midiLastHz_==0,
                    "New MIDI device inherited the previous device's clock wait or last note");
            app.midiPanelOpen_=true;frame();frame();textPoint(localized("Waiting for a note",language));
            app.midiPanelOpen_=false;
            app.replaceMidiInput(nullptr);
            require(!app.midiInput_ && app.midiLastHz_==0,"Disconnect left a last MIDI note");
#ifdef _WIN32
            const MidiDevice referenceInput{8,"Calibration input","midi/selected-input"};
            const MidiDevice referenceOutput{6,"Calibration output","midi/selected-output"};
            const MidiDevice neighborInput{3,referenceInput.name,"midi/other-input"};
            const MidiDevice neighborOutput{2,referenceOutput.name,"midi/other-output"};
            const MidiDevice logicalInput{9,"Separate MIDI port",neighborInput.deviceInterface};
            const MidiDevice unknownInput{10,neighborInput.name};
            app.midiDevices_={neighborInput,referenceInput,logicalInput,unknownInput};
            app.midiLoopbackOutputs_={neighborOutput,referenceOutput};
            app.midiDevicesEnumerated_=true;
            app.midiDeviceIndex_=0;
            app.midiLoopbackInputIndex_=1;
            app.midiLoopbackOutputIndex_=1;
            app.replaceMidiInput(MidiInputPort::createLoopback(),neighborInput.name,neighborInput.deviceInterface);
            const auto *playingInput=app.midiInput_.get();
            const auto *playingEngine=app.midiAudioEngine_;
            require(app.canMeasureMidiLoopback(),
                    "A separate stable return with the playing port's name was blocked");
            app.midiLoopbackInputIndex_=0;
            require(!app.canMeasureMidiLoopback(),"The connected playing input was offered as a loopback probe");
            app.midiLoopbackInputIndex_=3;
            require(!app.canMeasureMidiLoopback(),"A same-name return without a device interface was accepted");
            app.midiLoopbackInputIndex_=1;
            app.midiConnectedInterface_.clear();
            require(!app.canMeasureMidiLoopback(),"A same-name return was accepted without the connected port's interface");
            app.midiConnectedInterface_=neighborInput.deviceInterface;
            app.midiConnectedName_.clear();
            require(!app.canMeasureMidiLoopback(),"An unidentified playing port allowed a second input handle");
            app.midiConnectedName_=neighborInput.name;
            app.midiLoopbackInputIndex_=2;
            require(app.canMeasureMidiLoopback(),"A different logical port on the playing interface was blocked");
            app.midiLoopbackInputIndex_=-1;
            require(app.midiOffsetProfile().second==neighborInput.deviceInterface && !app.canMeasureMidiLoopback(),
                    "No return selection did not fall back to the connected recording profile");
            app.saveMidiRecordingAdvance(neighborInput.name,7,neighborInput.deviceInterface);
            app.midiLoopbackInputIndex_=1;
            const auto [returnName,returnInterface]=app.midiOffsetProfile();
            app.saveMidiRecordingAdvance(std::string(returnName),-4,returnInterface);
            require(app.midiRecordingAdvance(returnName,returnInterface)==-4 &&
                    app.midiRecordingAdvance(app.midiConnectedName_,app.midiConnectedInterface_)==7,
                    "Editing the selected return profile changed the playing input's offset");
            std::promise<MidiLoopbackTiming> measurement;
            app.midiLoopbackFuture_=measurement.get_future();
            app.openMidiPanel();
            require(app.midiDevices_.size()==4 && app.midiDeviceIndex_==0 && app.midiLoopbackInputIndex_==1 &&
                    app.midiDevices_[1].id==8 && app.midiLoopbackOutputIndex_==1 &&
                    app.midiLoopbackOutputs_[1].id==6 && app.midiInput_.get()==playingInput &&
                    app.midiAudioEngine_==playingEngine && !app.canMeasureMidiLoopback(),
                    "Reopening MIDI panel retargeted an in-progress measurement");
            frame();
            textPoint(localized("MIDI loopback input",language));
            textPoint(localized("Measuring MIDI round trip...",language));
            textPoint(localized("MIDI offset profile",language));
            MidiLoopbackTiming result;
            result.medianMs=4.25;
            result.spreadMs=.5;
            measurement.set_value(result);
            frame();
            require(app.midiLoopbackTiming_ && app.midiLoopbackTiming_->medianMs==4.25 &&
                    app.midiDeviceIndex_==0 && app.midiLoopbackInputIndex_==1 && app.midiLoopbackOutputIndex_==1 &&
                    app.midiInput_.get()==playingInput && app.canMeasureMidiLoopback(),
                    "Calibration finished against the wrong selection or failed to display");
            auto renumberedInput=referenceInput;renumberedInput.id=14;
            auto renumberedOutput=referenceOutput;renumberedOutput.id=11;
            app.updateMidiDeviceLists({renumberedInput,neighborInput},{renumberedOutput,neighborOutput});
            require(app.midiDeviceIndex_==1 && app.midiLoopbackInputIndex_==0 && app.midiLoopbackOutputIndex_==0 &&
                    app.midiDevices_[0].id==14 && app.midiLoopbackOutputs_[0].id==11 &&
                    app.midiLoopbackTiming_ && app.midiLoopbackTiming_->medianMs==4.25,
                    "Port refresh changed the measured interface pair after renumbering");
            auto duplicateInput=renumberedInput;duplicateInput.id=15;
            app.updateMidiDeviceLists({renumberedInput,duplicateInput,neighborInput},{neighborOutput});
            require(app.midiDeviceIndex_==2 && app.midiLoopbackInputIndex_==-1 &&
                    app.midiLoopbackOutputIndex_==-1 && !app.midiLoopbackTiming_ && !app.canMeasureMidiLoopback(),
                    "Ambiguous input or missing output silently inherited a calibration");
            app.updateMidiDeviceLists({renumberedInput},{renumberedOutput});
            require(app.midiDeviceIndex_==-1 && app.midiLoopbackInputIndex_==-1 &&
                    app.midiLoopbackOutputIndex_==-1 && !app.midiLoopbackTiming_,
                    "Available ports were selected without confirming a replacement pair");
            app.midiPanelOpen_=false;
            app.midiLoopbackOutputs_.clear();
#endif
            app.replaceMidiInput(MidiInputPort::createLoopback(),"Loopback");
            app.stop();app.midiControlInput_.reset();app.midiPerformance_.resetInput([](MidiAction){});
            {
                std::ofstream offsets(user/"midi-recording-offsets.txt",std::ios::trunc);
                require(bool(offsets),"Could not reset the MIDI recording offset fixture");
            }
            app.loadAudioSettings();
            const auto offsetsBeforeOtherWindow=app.midiRecordingAdvances_;
            app.saveMidiRecordingAdvance("Loopback",5);
            app.midiRecordingAdvances_=offsetsBeforeOtherWindow;
            app.saveMidiRecordingAdvance("Second MIDI input",-3);
            app.midiRecordingAdvances_.clear();app.loadAudioSettings();
            require(app.midiRecordingAdvance("Loopback")==5 && app.midiRecordingAdvance("Second MIDI input")==-3 &&
                    app.midiRecordingAdvance("Unknown input")==0,"A stale MIDI offset writer erased another port's advance");
            app.midiDevices_={{1,"Loopback"},{2,"Loopback"}};
            require(app.midiRecordingAdvance("Loopback")==0,"An ambiguous MIDI input inherited a profile");
            const std::string primaryInterface=R"(\\?\midi-test\first)";
            const std::string otherInterface=R"(\\?\midi-test\second)";
            app.midiDevices_={{1,"Loopback",primaryInterface},{2,"Loopback",otherInterface},{3,"Second MIDI input",primaryInterface}};
            require(app.midiRecordingAdvance("Loopback",primaryInterface)==0 &&
                    app.midiRecordingAdvance("Second MIDI input",primaryInterface)==-3,
                    "An identified port inherited the wrong legacy profile");
            app.saveMidiRecordingAdvance("Loopback",5,primaryInterface);
            app.saveMidiRecordingAdvance("Loopback",-8,otherInterface);
            app.saveMidiRecordingAdvance("Second MIDI input",0,primaryInterface);
            app.midiRecordingAdvances_.clear();app.loadAudioSettings();
            app.midiDevices_={{4,"Loopback",otherInterface},{8,"Second MIDI input",primaryInterface},{19,"Loopback",primaryInterface}};
            require(app.midiRecordingAdvance("Loopback",primaryInterface)==5 && app.midiRecordingAdvance("Loopback",otherInterface)==-8 &&
                    app.midiRecordingAdvance("Second MIDI input",primaryInterface)==0 && app.midiRecordingAdvance("Second MIDI input")==-3,
                    "MIDI profiles moved with numeric IDs or ignored an explicit zero");
            app.replaceMidiInput(MidiInputPort::createLoopback(),"Loopback",primaryInterface);
#ifdef _WIN32
            app.midiLoopbackInputIndex_=0;
            app.midiLoopbackOutputs_={referenceOutput};
            app.midiLoopbackOutputIndex_=0;
            require(app.midiOffsetProfile().second==otherInterface && app.canMeasureMidiLoopback(),
                    "The return selection did not remain independent of the playing input");
#endif
            app.startMidiRecording();app.refreshMidiAudio();require(app.midiAudioEngine_==&app.engine_,"Recording input not routed to main engine");
            require(app.midiTakeAdvanceMs_==5,"Recording did not lock the connected port's MIDI offset");
#ifdef _WIN32
            require(!app.canMeasureMidiLoopback(),"MIDI loopback measurement was enabled during a take");
            app.midiLoopbackInputIndex_=-1;
            app.midiLoopbackOutputs_.clear();
            app.midiLoopbackOutputIndex_=-1;
#endif
            constexpr auto recordingEpoch=epoch+1000000000ULL;
            app.engine_.processInputAt(nullptr,0,actual.data(),512,recordingEpoch);
            require(app.midiCaptureBeat(at(recordingEpoch,73))==app.midiTake_->origin(),"MIDI advance crossed the start of the take");
            app.midiDevices_={{1,"Loopback",primaryInterface},{2,"Loopback",primaryInterface}};
            require(app.midiRecordingAdvance("Loopback",primaryInterface)==0 && app.midiTakeAdvanceMs_==5,
                    "Device refresh reassigned the offset of an indistinguishable port or changed an active take");
            inject(at(recordingEpoch,585),144,69,100);app.engine_.processInputAt(nullptr,0,actual.data(),512,at(recordingEpoch,512));const auto sourceOn=app.engine_.midiEventFrameAt(at(recordingEpoch,585));require(std::abs(sourceOn-585)<=1,"Source NoteOn clock exceeded one-sample rounding");app.midiTick();
            require(app.midiLastHz_==440 && app.midiLastKey_==69,"Reconnected MIDI device did not report its own note");
            inject(at(recordingEpoch,1050),128,69,0);
            app.midiTick();
            require(app.midiTake_ && app.midiInput_ && app.midiPendingShort_ && app.midiError_.empty(),
                    "A pending clock interval interrupted the recording");
            app.engine_.processInputAt(nullptr,0,actual.data(),512,at(recordingEpoch,1100));
            const auto sourceOff=app.engine_.midiEventFrameAt(at(recordingEpoch,1050));
            require(sourceOff==980,"The next callback did not resolve jittered Note Off");
            app.midiTick();
            require(!app.midiPendingShort_ && app.midiError_.empty(),"The deferred Note Off was not recorded");
            const auto sourceCc=app.engine_.midiEventFrameAt(at(recordingEpoch,1176));
            require(std::abs(sourceCc-1100)<=1,"Source controller clock exceeded one-sample rounding");
            inject(at(recordingEpoch,1630),176,7,99); // Beyond the last callback.
            app.midiTick();
            require(app.midiPendingShort_ && app.midiTake_,"Stop fixture did not retain its pending event");
            inject(at(recordingEpoch,1176),176,7,80); // A later receipt with a known position.
            app.pause();
            require(app.midiInput_ && !app.midiTake_ && !app.midiPendingShort_ &&
                    app.midiClockWaitUntil_==std::chrono::steady_clock::time_point{} &&
                    app.status_=="MIDI take kept. Some events lacked an audio clock position.",
                    "Pausing with pending input did not keep the take and report timing loss");
            const auto &take=app.document_.patterns.back();require(take.notes.size()==1 && take.notes[0].channelId==second.id,"Direct input recording duplicated or misplaced note");
            require(std::abs(take.notes[0].start.value()-double(sourceOn-240)/24000)<1e-6 && std::abs(take.notes[0].duration.value()-double(sourceOff-sourceOn)/24000)<1e-6,"MIDI recording advance or note duration changed unexpectedly");
            require(std::any_of(take.midiControls.begin(),take.midiControls.end(),[sourceCc](const auto &e){return e.controller==7 && e.value==80 && std::abs(e.at.value()-double(sourceCc-240)/24000)<1e-6;}),"Recording finish lost the unpolled controller or its compensated timestamp");
            require(std::none_of(take.midiControls.begin(),take.midiControls.end(),[](const auto &e){return e.controller==7 && e.value==99;}),
                    "Recording finish fabricated a position for an unresolved event");
            app.midiDevices_.clear();
            app.saveMidiRecordingAdvance("Loopback",0);
            app.saveMidiRecordingAdvance("Loopback",0,primaryInterface);
            app.loadAudioSettings();
            require(app.midiRecordingAdvance("Loopback",primaryInterface)==0 && app.midiRecordingAdvance("Loopback",otherInterface)==-8 &&
                    app.midiRecordingAdvance("Loopback")==0 && app.midiRecordingAdvance("Second MIDI input")==-3,
                    "Clearing one MIDI input profile changed another");
            app.saveTo(output/"realtime-midi.cwv");require(loadProject(output/"realtime-midi.cwv")==app.document_,"Realtime MIDI take did not roundtrip");
            app.startMidiRecording();app.refreshMidiAudio();
            const auto timeoutEpoch=recordingEpoch+500000000ULL;
            const PreviewClockBlock timeoutClock{timeoutEpoch,1e9/48000};
            const auto shortTail=timeoutClock.advanced(480);
            app.engine_.processInputAt(nullptr,0,actual.data(),480,timeoutEpoch,timeoutClock);
            app.engine_.processInputAt(nullptr,0,actual.data(),32,shortTail.ns,shortTail);
            inject(at(timeoutEpoch,73),144,69,100);app.midiTick();
            require(app.midiPerformance_.voices()==1,"Timeout fixture did not hold a note");
            const auto timeoutRelease=at(timeoutEpoch,560);
            inject(timeoutRelease,128,69,0);app.midiTick();
            require(app.midiPendingShort_ && app.midiTake_ && !app.midiTakeTimingLoss_ &&
                    app.midiClockWaitUntil_!=std::chrono::steady_clock::time_point{},
                    "A timestamp beyond a small device block did not wait for the recording clock");
            app.midiClockWaitUntil_=std::chrono::steady_clock::now()-std::chrono::milliseconds(1);
            app.midiTick();
            require(app.midiTake_ && app.midiInput_ && app.midiTakeTimingLoss_ &&
                    !app.midiPendingShort_ && !app.midiPerformance_.voices(),
                    "Clock timeout disconnected input or left the key pressed");
            const auto releaseCutoff=app.engine_.position();
            const auto continuedClock=timeoutClock.advanced(512);
            app.engine_.processInputAt(nullptr,0,actual.data(),512,continuedClock.ns,continuedClock);
            require(app.engine_.midiEventFrameAt(timeoutRelease,false,true)==560,
                    "The expired timestamp did not exercise an otherwise valid later clock window");
            inject(at(timeoutEpoch,700),144,72,100);
            inject(at(timeoutEpoch,800),128,72,0);
            app.midiTick();
            require(app.midiTake_ && app.midiTake_->size()==2 && !app.midiPerformance_.voices(),
                    "Recording did not recover after the clock timeout");
            app.finishMidiRecording(true);
            const auto &recovered=app.document_.patterns.back().notes;
            require(app.status_=="MIDI take kept. Some events lacked an audio clock position." &&
                    recovered.size()==2 && !recovered.front().midiKeyRelease &&
                    std::abs(recovered.front().start.value()+recovered.front().duration.value()-
                             double(releaseCutoff)/24000)<1e-6,
                    "Missing release was not bounded at the observed cursor");
            app.startMidiRecording();app.refreshMidiAudio();
            const auto stallEpoch=recordingEpoch+750000000ULL;
            app.engine_.processInputAt(nullptr,0,actual.data(),512,stallEpoch);
            inject(at(stallEpoch,73),144,69,100);app.midiTick();
            inject(at(stallEpoch,1100),128,69,0);
            app.engine_.processInputAt(nullptr,0,actual.data(),512,at(stallEpoch,1920));
            require(app.engine_.midiEventFrameAt(at(stallEpoch,1100),false,true)==MidiRecordingClock::callbackGap,
                    "Known callback gap was not distinguished from invalid driver timestamps");
            inject(at(stallEpoch,2000),144,72,100);
            inject(at(stallEpoch,2100),128,72,0);
            app.midiTick();
            require(app.midiInput_ && app.midiTake_ && app.midiTakeTimingLoss_ &&
                    app.midiTake_->size()==2 && !app.midiPerformance_.voices(),
                    "Confirmed callback gap dropped later input or kept a key pressed");
            frame();
            textPoint(localized("Some events lacked an audio clock position.",language));
            click(textPoint(localized("Stop and keep MIDI take",language)));
            require(app.status_=="MIDI take kept. Some events lacked an audio clock position.",
                    "Confirmed callback gap was not reported when saving the take");
            app.startMidiRecording();app.refreshMidiAudio();
            const auto evictionEpoch=recordingEpoch+800000000ULL;
            app.engine_.processInputAt(nullptr,0,actual.data(),512,evictionEpoch);
            inject(at(evictionEpoch,73),144,69,100);app.midiTick();
            require(app.midiPerformance_.voices()==1 && app.midiTake_->size()==1,
                    "Clock eviction fixture did not record its first key");
            const auto oldRelease=at(evictionEpoch,425);
            inject(oldRelease,128,69,37);
            inject(at(evictionEpoch,450),176,11,17);
            constexpr unsigned smallBlock=32;
            constexpr unsigned endOfHistory=512+MidiRecordingClock::historyBlocks*smallBlock;
            for(unsigned offset=512;offset<endOfHistory;offset+=smallBlock)
                app.engine_.processInputAt(nullptr,0,actual.data(),smallBlock,at(evictionEpoch,offset));
            require(app.engine_.midiEventFirstTimestamp()==evictionEpoch &&
                    app.engine_.midiEventFrameAt(oldRelease,false,true)==-1 &&
                    app.engine_.midiInputTiming().dispatched==3 && app.midiPerformance_.voices()==1,
                    "Clock history was not evicted after the engine dispatched the queued release and CC");
            const auto evictionCutoff=app.engine_.position();
            const auto recent=at(evictionEpoch,endOfHistory-smallBlock/2);
            const auto expectedControlFrame=app.engine_.midiEventFrameAt(recent,false,true);
            require(expectedControlFrame>=0,"Later CC lost its callback position");
            inject(recent,176,11,82);app.midiTick();
            require(app.midiInput_ && app.midiTake_ && app.midiTakeTimingLoss_ &&
                    app.midiError_.empty() && !app.midiPendingShort_ && !app.midiPerformance_.voices(),
                    "Evicted short MIDI halted the take or left the held key down");
            app.engine_.processInputAt(nullptr,0,actual.data(),512,at(evictionEpoch,endOfHistory));
            inject(at(evictionEpoch,endOfHistory+64),144,72,100);
            inject(at(evictionEpoch,endOfHistory+128),128,72,20);
            app.midiTick();
            require(app.midiTake_ && app.midiTake_->size()==2 && !app.midiPerformance_.voices(),
                    "An evicted MIDI clock slot prevented subsequent note capture");
            app.finishMidiRecording(true);
            const auto &evictionTake=app.document_.patterns.back();
            require(evictionTake.notes.size()==2 && !evictionTake.notes.front().midiKeyRelease &&
                    evictionTake.notes.back().midiKeyRelease &&
                    std::abs(evictionTake.notes.front().start.value()+evictionTake.notes.front().duration.value()-
                             double(evictionCutoff)/24000)<1e-6 &&
                    app.status_=="MIDI take kept. Some events lacked an audio clock position.",
                    "Keep fabricated the missing physical release or failed to report timing loss");
            require(std::none_of(evictionTake.midiControls.begin(),evictionTake.midiControls.end(),[](const auto &event){
                        return event.controller==11 && event.value==17;
                    }) && std::any_of(evictionTake.midiControls.begin(),evictionTake.midiControls.end(),[&](const auto &event){
                        return event.controller==11 && event.value==82 &&
                            std::abs(event.at.value()-double(std::max<std::uint64_t>(evictionCutoff,expectedControlFrame))/24000)<1e-6;
                    }),"Eviction fabricated a CC position or removed the later controller");

            app.startMidiRecording();app.refreshMidiAudio();
            const auto panicEpoch=recordingEpoch+900000000ULL;
            app.engine_.processInputAt(nullptr,0,actual.data(),512,panicEpoch);
            inject(at(panicEpoch,73),144,69,100);app.midiTick();
            inject(at(panicEpoch,530),128,69,0);app.midiTick();
            require(app.midiPendingShort_ && app.midiPerformance_.voices()==1,
                    "Panic fixture did not wait for a held note's release");
            app.releaseMidiNotes(true);
            require(app.midiTake_ && app.midiInput_ && app.midiTakeTimingLoss_ &&
                    !app.midiPendingShort_ && !app.midiPerformance_.voices(),
                    "Panic could not release MIDI while a clock event was pending");
            app.finishMidiRecording(true);
            app.startMidiRecording();app.refreshMidiAudio();const auto overflowEpoch=recordingEpoch+1000000000ULL;
            app.engine_.processInputAt(nullptr,0,actual.data(),512,overflowEpoch);
            for(unsigned i=0;i<255;++i)inject(at(overflowEpoch,73+i),144,69,100);
            require(!app.midiInput_->inject({128|(69<<8),0,at(overflowEpoch,400)}),"Expected bounded queue failure missing");app.midiTick();require(!app.midiInput_ && app.midiError_.find("overflow")!=std::string::npos,"Driver overflow did not disconnect safely");
            require(app.midiLastHz_==0,"Driver disconnect left a last MIDI note");
            require(!app.midiTake_ && app.document_.patterns.back().notes.size()==255,"Overflow discarded accepted input before keeping the take");
            app.midiPanelOpen_=true;shot("midi-realtime");app.midiPanelOpen_=false;
            const auto rejectedSample=std::filesystem::absolute(output/"audition-refusal.wav");
            SF_INFO info{};info.channels=1;info.samplerate=48000;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *file=sf_wchar_open(rejectedSample.c_str(),SFM_WRITE,&info);
#else
            auto *file=sf_open(rejectedSample.c_str(),SFM_WRITE,&info);
#endif
            require(file,"Cannot create audition-refusal sample");std::vector<float> tone(48000);
            for(unsigned n=0;n<48000;++n)tone[n]=float(.2*std::sin(2*3.14159265358979323846*440*n/48000));
            const auto count=sf_writef_float(file,tone.data(),48000);const auto close=sf_close(file);require(count==48000 && !close,"Audition-refusal sample incomplete");
            app.stop();app.document_=Document{};app.preparedDocument_.reset();app.channelIndex_=app.patternIndex_=0;app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;
            auto &sampler=app.document_.channels[0];sampler.kind="sampler";sampler.asset=pathToUtf8(rejectedSample);
            sampler.sampler.tempoSync=true;sampler.sampler.sourceBpm=120;sampler.sampler.rootHz=440;sampler.sampler.tempoVoices=2;sampler.sampler.loop=true;
            app.midiControlInput_.reset();app.midiPerformance_.resetInput([](MidiAction){});app.midiHistoryQuarantined_=false;app.midiError_.clear();
            app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Loopback";app.refreshMidiAudio();app.startMidiRecording();app.refreshMidiAudio();
            const auto refusalEpoch=overflowEpoch+1000000000ULL;
            inject(at(refusalEpoch,73),144,105,100);app.engine_.processInputAt(nullptr,0,actual.data(),512,refusalEpoch);app.midiTick();
            require(app.midiInput_ && app.midiTake_ && app.midiError_.empty() && app.engine_.midiInputTiming().rejectedNotes==1 && app.engine_.instrument(0)->logicalVoices()==0,
                    "Rejected sampler pitch disconnected input, lost the take or failed diagnostics");
            require(std::all_of(actual.begin(),actual.begin()+1024,[](float v){return v==0;}),"Rejected sampler pitch made sound");
            app.midiPanelOpen_=true;shot("midi-audition-refused");app.midiPanelOpen_=false;
            inject(at(refusalEpoch,600),128,105,0);app.engine_.processInputAt(nullptr,0,actual.data(),512,at(refusalEpoch,512));app.midiTick();app.finishMidiRecording(true);
            const auto &refusedTake=app.document_.patterns.back();require(refusedTake.notes.size()==1 && refusedTake.notes[0].pitch.binding==PitchBinding::AbsoluteHz && refusedTake.notes[0].pitch.value==3520 && refusedTake.notes[0].duration.value()>0,
                    "Instrument refusal discarded or quantized the recorded input note");
            app.saveTo(output/"rejected-audition-midi.cwv");require(loadProject(output/"rejected-audition-midi.cwv")==app.document_,"Rejected audition recording did not survive save/reopen");
            std::cout<<"PASS realtime MIDI: unpolled audio, source timing, clock eviction, overflow recovery and refused sampler audition retained in recorded/saved input\n";return 0;
        }
        if(test=="midi-events"){
            require(std::filesystem::is_regular_file(fixture),"MIDI event SF2 fixture missing");
            app.document_=demoDocument();app.document_.channels.resize(1);app.document_.patterns.resize(1);app.document_.clips.resize(1);app.document_.patterns[0].notes.clear();app.document_.patterns[0].midiControls.clear();
            app.document_.channels[0].kind="sf2";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));app.document_.channels[0].bank=app.document_.channels[0].preset=0;
            app.document_.bpm=120;app.document_.tempo.clear();app.document_.markers.clear();app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;
            auto send=[&](unsigned type,unsigned value,unsigned data=0){app.handleMidi(type|(value<<8)|(data<<16));};
            app.startMidiRecording();send(144,69,100);std::vector<float> live(24000);app.engine_.process(live.data(),12000);send(192,127);app.engine_.process(live.data(),128);frame();
            require(!app.midiTake_ && app.pluginFailure_ && app.nativeMidiFailure_ && app.status_.starts_with("SF2 MIDI") && app.document_.patterns.size()==2,"Failed live program did not keep the take or its actual failure reason");
            const auto failed=app.document_;const auto &take=failed.patterns.back();require(take.notes.size()==1 && take.midiControls.size()==1 && take.midiControls[0].controller==127,"Failed take lost original event or notes");
            auto render=[&](const Document &d){auto owner=std::make_unique<AudioEngine>();auto &e=*owner;e.prepare(d,base,48000,true);std::vector<float> data(48000);for(unsigned at=0;at<24000;){const auto count=std::min(128u,24000-at);e.process(data.data()+2*at,count);at+=count;}require(!e.takePluginProcessingError(),"Repaired MIDI take still failed");return data;};
            bool rejected=false;try{render(failed);}catch(...){rejected=true;}require(rejected,"Unavailable recorded program was silently accepted");
            click(textPoint(localized("EDIT",language)));click(textPoint(localized("MIDI event editor",language)));
            require(app.midiEventsOpen_,"Edit menu did not open MIDI events");
            auto rowPoint=[&](const std::string &part){std::optional<gui::Vec2> result;for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text){const auto text=std::string_view(list->textData()).substr(c.offset,c.count);if(text.find(part)!=std::string_view::npos)result=gui::Vec2{c.rect.cx(),c.rect.cy()};}require(result.has_value(),"MIDI event row not visible");return *result;};
            click(rowPoint(std::string(localized("Program Change",language))+" 127"));require(app.midiEventSelected_==take.midiControls[0].id,"Event selection lost stable ID");
            click(textPoint("127"),2);gui::Input input;input.text="0";frame(input);key(gui::Key::Enter);
            auto expected=failed;expected.patterns.back().midiControls[0].controller=0;
            require(app.document_==expected,"Typing program number changed other note/event data");const auto repaired=app.document_;const auto heard=render(repaired);
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==failed,"MIDI program edit did not undo");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==repaired,"MIDI program edit did not redo");
            click(textPoint("0.500000"),2);input={};input.text="0.25";frame(input);key(gui::Key::Enter);
            require(app.document_.patterns.back().midiControls[0].at==Beat(1,4) && app.document_.patterns.back().midiControls[0].order==0 && app.document_.patterns.back().midiControls[0].orderAt==Beat{},"Moving MIDI event retained stale capture order");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==repaired,"MIDI event time edit did not restore capture provenance");
            app.seekBeat_=0;click(textPoint(localized("Retry playback",language)));require(app.playing_ && !app.pluginFailure_,"Retry did not resume repaired take");
            app.engine_.process(live.data(),256);require(!app.engine_.takePluginProcessingError(),"Repaired take failed real-time retry");app.stop();
            shot("midi-events-repaired");
            click(textPoint(localized("Delete MIDI event",language)));require(app.document_.patterns.back().midiControls.empty() && app.document_.patterns.back().notes==take.notes,"Deleting MIDI event changed recorded notes");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==repaired,"MIDI event delete did not undo");
            click(textPoint(localized("Add CC event",language)));
            require(app.midiEventDraft_ && app.document_==repaired,"Adding CC did not open an uncommitted draft");
            click(textPoint("100"),2);input={};input.text="64";frame(input);key(gui::Key::Enter);
            click(textPoint(localized("Insert MIDI event",language)));
            const auto &events=app.document_.patterns.back().midiControls;require(events.size()==2,"Adding CC event failed");require(std::any_of(events.begin(),events.end(),[](const auto &e){return e.kind==MidiControlKind::Controller && e.controller==7 && e.value==64;}),"CC value typing failed");
            const auto quieter=render(app.document_);double loud=0,quiet=0;for(std::size_t i=0;i<heard.size();++i){loud+=double(heard[i])*heard[i];quiet+=double(quieter[i])*quieter[i];}require(loud>0 && quiet<loud*.7,"Edited CC did not affect actual audio");
            const auto ccEdited=app.document_;
            click(textPoint("0.000000"),2);input={};input.text="1";frame(input);key(gui::Key::Enter);
            const auto &moved=app.document_.patterns.back().midiControls;
            require(moved.size()==2 && moved[0].kind==MidiControlKind::ProgramChange && moved[1].at==Beat(1),"Moving event did not maintain chronological model order");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==ccEdited,"Event reorder did not undo");
            click(textPoint(localized("Add Program event",language)));
            require(app.midiEventDraft_ && app.document_==ccEdited,"Adding Program did not open an uncommitted draft");
            click(textPoint(localized("Insert MIDI event",language)));
            require(app.document_.patterns.back().midiControls.size()==3,"Adding Program event failed");key(gui::Key::Z,gui::ModCtrl);require(app.document_==ccEdited,"Adding event did not undo");
            app.saveTo(output/"midi-events.cwv");require(loadProject(output/"midi-events.cwv")==ccEdited,"Edited MIDI events failed save/reopen");
            std::filesystem::remove(output/"midi-events.wav");ExportOptions options;options.tailSeconds=0;exportProject(ccEdited,base,output/"midi-events.wav",nullptr,options);require(std::filesystem::file_size(output/"midi-events.wav")>1000,"Repaired MIDI event WAV export failed");
            require(app.midiControlInput_.history().size()==1 && app.midiControlInput_.history()[0].message.key==127,"Event repair erased device history");
            app.midiControlInput_.reset();for(const auto &m:std::vector<MidiMessage>{{176,0,1},{176,32,0},{192,1,0},{192,127,0}})app.midiControlInput_.consume(m);
            app.midiControlInput_.resetControllers();app.midiControlInput_.resetControllers();
            auto chasedOwner=std::make_unique<AudioEngine>();auto &chased=*chasedOwner;chased.prepare(app.document_,base,48000,true);app.primeMidiControls(chased,0);require(!chased.takePluginProcessingError() && !app.midiError_.empty(),"Panic prevented historical sound recovery");
            auto &many=app.document_.patterns.back().midiControls;many.clear();for(unsigned i=0;i<2048;++i)many.push_back({newId(),Beat(i,4),app.document_.channels[0].id,0,7,100,false});
            frame();auto pagePoint=textPoint(localized("Event page",language));pagePoint.x+=139;click(pagePoint,2);input={};input.text="256";frame(input);key(gui::Key::Enter);
            require(app.midiEventPage_==255,"MIDI event page typing failed");
            unsigned rows=0;for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text){const auto text=std::string_view(list->textData()).substr(c.offset,c.count);if(text.find(std::string(localized("CC event",language))+" 7 = 100")!=std::string_view::npos)++rows;}
            require(rows==8,"MIDI event list did not bound visible rows");shot("midi-events-page");
            app.midiEventsOpen_=false;app.midiControlInput_.reset();
            for(const auto &m:std::vector<MidiMessage>{{176,101,0},{176,100,6},{176,6,3}})app.midiControlInput_.consume(m);
            while(app.midiControlInput_.history().size()<MidiControlInput::capacity)app.midiControlInput_.consume({192,0,0});
            const auto historySize=app.midiControlInput_.history().size();
            app.openMidiPanel();
            app.dialogRects_["midi"]={40,100,480,740};
            app.dialogScroll_["midi"]=0;
            app.midiError_.clear();
            frame();frame();click(textPoint(localized("MIDI Panic",language)));
            require(app.midiError_=="Panic history limit reached; reconnect MIDI input to clear history" && app.midiControlInput_.history().size()==historySize,
                    ("Panic capacity failure escaped UI or erased history: error="+app.midiError_+
                     "; events="+std::to_string(app.midiControlInput_.history().size())).c_str());
            shot("midi-panic-history-limit");
            std::cout<<"PASS MIDI event editor: failed live take, actual menu/select/type/delete/add, undo/redo, audio, WAV/save, Panic history and paged rows\n";return 0;
        }
        if(test=="midi-program"){
            require(std::filesystem::is_regular_file(fixture),"Program SF2 fixture missing");
            app.document_=demoDocument();app.document_.channels.resize(1);app.document_.patterns.resize(1);app.document_.clips.resize(1);app.document_.patterns[0].notes.clear();app.document_.patterns[0].midiControls.clear();
            app.document_.channels[0].kind="sf2";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));app.document_.channels[0].bank=app.document_.channels[0].preset=0;app.document_.bpm=120;app.document_.tempo.clear();app.document_.markers.clear();
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;const auto original=app.document_;
            auto send=[&](unsigned type,unsigned key,unsigned value=0){app.handleMidi((type|3)|(key<<8)|(value<<16));};
            app.startMidiRecording();send(176,0,0);send(176,32,0);send(144,69,100);send(192,1,255);std::vector<float> live(48000);app.engine_.process(live.data(),12000);send(128,69);send(176,0,1);send(176,32,0);send(192,1);send(144,72,100);app.engine_.process(live.data()+24000,12000);send(128,72);
            require(app.midiError_.empty() && !app.midiOutputFailed_,"Native Program Change input rejected");
            frame();textPoint(localized("Recorded MIDI events",language));shot("midi-program-recording");click(textPoint(localized("Stop and keep MIDI take",language)));
            const auto saved=app.document_;const auto &take=saved.patterns.back();require(!app.midiTake_ && take.notes.size()==2 && take.notes[0].midiChannel==3 && take.notes[1].midiChannel==3,"Program take lost source notes");require(std::count_if(take.midiControls.begin(),take.midiControls.end(),[](const auto &e){return e.kind==MidiControlKind::ProgramChange && e.controller==1 && !e.consumed && e.value==0;})==2,"Program messages lost type/order");require(saved.channels[0].bank==0 && saved.channels[0].preset==0,"Timed Program Change rewrote static track preset");
            auto replay=[&](const Document &d){auto owner=std::make_unique<AudioEngine>();auto &e=*owner;e.prepare(d,base,48000,true);std::vector<float> data(48000);for(int i=0;i<24000;i+=128)e.process(data.data()+2*i,std::min(128,24000-i));require(!e.takePluginProcessingError(),"Program replay failed");return data;};
            const auto heard=replay(saved);double difference=0;for(std::size_t i=0;i<heard.size();++i)difference=std::max(difference,std::abs(double(heard[i])-live[i]));require(difference<1e-5,"Live program sequence and recorded playback disagree");
            app.saveTo(output/"midi-program.cwv");const auto reopened=loadProject(output/"midi-program.cwv");require(reopened==saved && replay(reopened)==heard,"Program save/reopen changed events or audio");key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Program recording undo not atomic");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"Program recording redo failed");
            std::filesystem::remove(output/"midi-program.mid");exportMidi(reopened,output/"midi-program.mid");shot("midi-program-kept");
            // An unavailable request before recording must not block a later valid
            // selection or be fabricated as a successful event in the new take.
            app.stop();app.document_=original;app.preparedDocument_.reset();app.seekBeat_=0;app.midiControlInput_.reset();
            for(const auto &m:std::vector<MidiMessage>{{179,0,1},{179,32,0},{195,1,0},{179,0,127},{195,127,0},{179,0,0},{195,0,0}})
                app.midiControlInput_.consume(m);
            auto chaseOwner=std::make_unique<AudioEngine>();auto &chase=*chaseOwner;chase.prepare(original,base,48000,true);
            app.primeMidiControls(chase,0);
            require(!chase.takePluginProcessingError() && !app.midiError_.empty(),"Historical invalid program poisoned audition chase");
            require(app.midiControlInput_.history().size()==7,"Recovery erased original input history");
            app.startMidiRecording();
            require(app.midiTake_ && !app.midiError_.empty() && !app.engine_.takePluginProcessingError(),"Failed historical program blocked recording");
            app.midiPanelOpen_=true;frame();
            textPoint(localized("Unavailable historical Program Change skipped; previous valid sound retained",language));
            shot("midi-program-recovery-warning");
            send(144,69,100);std::vector<float> recovered(48000);app.engine_.process(recovered.data(),12000);send(128,69);
            app.finishMidiRecording(true);
            const auto &recovery=app.document_.patterns.back();
            require(recovery.notes.size()==1 && std::none_of(recovery.midiControls.begin(),recovery.midiControls.end(),[](const auto &e){return e.kind==MidiControlKind::ProgramChange && e.controller==127;}),"Failed historical request entered the new take");
            const auto recoveredReplay=replay(app.document_);double recoveryDifference=0;
            for(std::size_t i=0;i<24000;++i)recoveryDifference=std::max(recoveryDifference,std::abs(double(recoveredReplay[i])-recovered[i]));
            if(recoveryDifference>=1e-5)std::cerr<<"recovery delta="<<recoveryDifference<<"\n";require(recoveryDifference<1e-5,"Recovered input and recorded playback disagree");
            app.saveTo(output/"midi-program-recovery.cwv");require(loadProject(output/"midi-program-recovery.cwv")==app.document_,"Recovered take failed roundtrip");
            std::cout<<"PASS Program Change UI: real input handler, timed SF2 audition/record, Keep, source identity, static preset preservation, undo/redo, save/reopen audio and MIDI export\n";return 0;
        }
        if(test=="sampler-cc"){
            const auto sample=std::filesystem::absolute(output/"sampler.wav");SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *file=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);
#else
            auto *file=sf_open(sample.c_str(),SFM_WRITE,&info);
#endif
            require(file,"Cannot create sampler UI fixture");std::vector<float> tone(96000);
            for(unsigned i=0;i<48000;++i)tone[2*i]=tone[2*i+1]=float(.2*std::sin(2*3.141592653589793*440*i/48000));
            const auto written=sf_writef_float(file,tone.data(),48000);const auto closed=sf_close(file);require(written==48000 && !closed,"Sampler UI fixture write failed");
            app.document_=demoDocument();for(auto &pattern:app.document_.patterns){pattern.notes.clear();pattern.midiControls.clear();}
            auto &channel=app.document_.channels[0];channel.kind="sampler";channel.name=localized("Sampler",language);channel.asset=pathToUtf8(sample);channel.sampler.loop=true;channel.sampler.attack=channel.sampler.decay=0;channel.sampler.release=.02;
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;const auto original=app.document_;
            auto send=[&](unsigned type,unsigned key,unsigned value=0){app.handleMidi((type|3)|(key<<8)|(value<<16));};
            app.startMidiRecording();send(176,7,0);send(144,69,100);std::vector<float> audio(24000);app.engine_.process(audio.data(),12000);
            require(std::all_of(audio.begin(),audio.end(),[](float v){return v==0;}),"Sampler live CC7 failed to mute");
            send(176,7,100);send(176,10,0);send(176,11,64);app.engine_.process(audio.data(),12000);
            double left=0,right=0;for(unsigned i=0;i<12000;++i){left+=double(audio[2*i])*audio[2*i];right+=double(audio[2*i+1])*audio[2*i+1];}
            require(left>.01 && right<1e-12,"Sampler CC volume/expression/pan did not reach audition");
            send(176,64,127);send(128,69);app.engine_.process(audio.data(),12000);require(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-5f;}),"Sampler live sustain cut held note");
            send(176,64,0);app.engine_.process(audio.data(),4800);require(app.midiError_.empty(),"Mapped sampler CC reported unsupported");
            frame();textPoint(localized("Recorded MIDI events",language));shot("sampler-cc-recording");click(textPoint(localized("Stop and keep MIDI take",language)));
            const auto saved=app.document_;require(!app.midiTake_ && saved.patterns.back().notes.size()==1 && saved.patterns.back().notes[0].midiChannel==3 && saved.patterns.back().notes[0].duration==Beat(3,2),"Sampler Keep lost MIDI source or held lifetime");
            require(std::any_of(saved.patterns.back().midiControls.begin(),saved.patterns.back().midiControls.end(),[](const auto &cc){return cc.controller==11 && cc.value==64 && !cc.consumed;}),"Sampler expression not recorded");
            const auto project=output/"sampler-cc.cwv";app.saveTo(project);const auto reopened=loadProject(project);require(reopened==saved,"Sampler controller take did not save/reopen");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Sampler CC take undo not atomic");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"Sampler CC take redo failed");
            auto renderTake=[&](const Document &document){auto engine=std::make_unique<AudioEngine>();engine->prepare(document,base,48000,true);std::vector<float> out(96000);for(unsigned at=0;at<48000;){const auto count=std::min(48000-at,256u);engine->process(out.data()+2*at,int(count));at+=count;}require(!engine->takePluginProcessingError(),"Recorded sampler CC playback failed");return out;};
            const auto reference=renderTake(saved),restored=renderTake(reopened);require(reference==restored,"Sampler CC take audio changed after reopen");
            double muted=0,audible=0,rightReplay=0;for(unsigned i=2000;i<10000;++i)muted+=double(restored[2*i])*restored[2*i];for(unsigned i=15000;i<22000;++i){audible+=double(restored[2*i])*restored[2*i];rightReplay+=double(restored[2*i+1])*restored[2*i+1];}
            require(muted==0 && audible>.01 && rightReplay==0,"Recorded sampler CC timeline not replayed");
            // A new controlled clip is prepared off-thread, then adopted at
            // the recording loop boundary. Compare the actual PCM to a fresh
            // normal playback, not just to queue flags.
            auto loopBefore=original,loopAfter=saved;
            for(auto *document:{&loopBefore,&loopAfter}){
                document->loopRange=true;document->loopStart=Beat{};document->loopEnd=Beat(4);
            }
            auto boundaryEngine=std::make_unique<AudioEngine>();boundaryEngine->prepare(loopBefore,base,48000,true);
            boundaryEngine->setLoop(true);boundaryEngine->setMidiLoopRecording(true);
            require(boundaryEngine->queuePlaybackUpdate(loopBefore,loopAfter,true),"New sampler CC clip rejected at loop boundary");
            std::vector<float> silence(192000);boundaryEngine->process(silence.data(),96000);
            std::vector<float> adopted(96000);boundaryEngine->process(adopted.data(),48000);
            require(!boundaryEngine->hasUnappliedPlaybackUpdate() && !boundaryEngine->takePluginProcessingError(),
                    "Sampler boundary control state adoption failed");
            const auto boundaryReference=renderTake(loopAfter);
            double boundaryDifference=0;for(std::size_t i=0;i<adopted.size();++i)
                boundaryDifference=std::max(boundaryDifference,std::abs(double(adopted[i])-boundaryReference[i]));
            require(boundaryDifference<1e-6,"Sampler loop CC adoption changed PCM relative to normal playback");
            boundaryEngine->mainThreadTick();
            const auto adoptedContext=boundaryEngine->playbackCompileContext();
            require(adoptedContext.midi && !adoptedContext.midi->events.empty(),"Boundary control cache was not handed back to GUI");
            auto secondPass=loopAfter;secondPass.patterns.back().midiControls[0].value=64;
            require(boundaryEngine->queuePlaybackUpdate(loopAfter,secondPass,true),"Second native-control boundary update used stale cache");
            boundaryEngine->process(silence.data(),48000);boundaryEngine->process(adopted.data(),48000);
            const auto secondReference=renderTake(secondPass);
            boundaryDifference=0;for(std::size_t i=0;i<adopted.size();++i)
                boundaryDifference=std::max(boundaryDifference,std::abs(double(adopted[i])-secondReference[i]));
            require(boundaryDifference<1e-6 && !boundaryEngine->takePluginProcessingError(),"Second sampler loop controls failed PCM reference");
            app.channelSettingsOpen_=true;shot("sampler-cc-mapping");textPoint(localized("MIDI controllers",language));textPoint(localized("CC 7: volume; 10: stereo balance; 11: expression.",language));
            require(app.dialogRects_.at("channel-settings").y>=0 && app.dialogRects_.at("channel-settings").bottom()<=height,"Sampler settings grew beyond the visible screen");
            std::cout<<"PASS sampler CC UI: MIDI input, mute/expression/pan/sustain, actual Keep, source/lifetime, undo/redo, save/reopen and replay audio\n";return 0;
        }
        if(test=="midi-cc"){
            app.document_=demoDocument();for(auto &pattern:app.document_.patterns){pattern.notes.clear();pattern.midiControls.clear();}
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;const auto original=app.document_;
            auto send=[&](unsigned source,unsigned type,unsigned key,unsigned value=0){app.handleMidi((type|source)|(key<<8)|(value<<16));};
            app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(1);
            // Arrangement CC is already prepared and must survive a note-only overdub.
            app.document_.patterns[0].midiControls.push_back(
                {newId(),Beat{},app.document_.channels[0].id,3,7,96,false});
            app.loop_=true;
            app.startMidiRecording();
            send(3,144,69,100);
            std::vector<float> retryAudio(48000);
            app.engine_.process(retryAudio.data(),12000);
            send(3,128,69);
            app.engine_.process(retryAudio.data(),12000);
            require(app.midiTake_ && app.midiLoop_ && app.midiTake_->size()==1 &&
                    app.midiLoop_->completedEnd(app.engine_.capturePosition())==1,
                    "Loop retry fixture did not capture a complete pass");
            // Inject the worker's stale result at the GUI handoff.
            constexpr std::uint64_t staleTicket=UINT64_MAX-1;
            app.playbackReady_=std::make_unique<PlaybackCompiler::Result>();
            app.playbackReady_->ticket=app.playbackCompileTicket_=staleTicket;
            app.playbackReady_->generation=app.engine_.playbackGeneration();
            app.playbackReady_->loopBoundary=true;
            app.playbackReady_->retryMidi=true;
            app.midiLoopRequestedEnd_=1;
            app.midiLoopRequestedRevision_=app.midiLoopRevision_;
            app.pollPlaybackCompilation();
            require(app.playbackCompileTicket_ && app.playbackCompileTicket_!=staleTicket &&
                    app.playbackLoopEnd_==1 && app.playbackLoopRevision_==app.midiLoopRevision_,
                    "Stale loop overdub did not resubmit the completed take");
            app.cancelPlaybackCompilation();
            auto obsolete=app.document_;
            for(unsigned key=60;key<80;++key){
                Note note;
                note.id=newId();note.channelId=obsolete.channels[0].id;
                note.pitch.value=standardHz(key);note.duration=Beat(1);
                obsolete.patterns[0].notes.push_back(std::move(note));
            }
            auto changedControls=obsolete;
            changedControls.patterns[0].midiControls[0].value=32;
            auto controlBoundary=compilePlaybackChange(app.document_,changedControls,app.engine_.playbackCompileContext(),true);
            require(controlBoundary && controlBoundary->replacementMidi && controlBoundary->midiControlMask==1,
                    "Native boundary controls were not privately prepared");
            require(app.engine_.queuePlaybackUpdate(app.document_,obsolete,true) &&
                    app.engine_.hasUnappliedPlaybackUpdate(),"Could not queue the obsolete loop fixture");
            app.engine_.deferMidiLoopPublication();
            app.engine_.process(retryAudio.data(),12000);
            require(!app.engine_.hasUnappliedPlaybackUpdate() && app.engine_.instrument(0)->logicalVoices()==0,
                    "An already queued note-only snapshot played after publication was deferred");
            app.engine_.setMidiLoopRecording(true);
            require(app.engine_.queuePlaybackUpdate(app.document_,obsolete,true),
                    "Unchanged accompaniment controls blocked loop re-queue");
            app.engine_.process(retryAudio.data(),24000);
            require(!app.engine_.hasUnappliedPlaybackUpdate() && app.engine_.instrument(0)->logicalVoices()>=20 &&
                    !app.engine_.takePluginProcessingError(),
                    "Loop failed to adopt note overdub with existing accompaniment controls");
            // SF2 also needs its native snapshot envelope, not sampler bytes.
            auto sf2Boundary=std::make_unique<AudioEngine>();sf2Boundary->prepare(app.document_,base,48000,true);
            sf2Boundary->setLoop(true);sf2Boundary->setMidiLoopRecording(true);
            require(sf2Boundary->queuePlaybackUpdate(app.document_,changedControls,true),"SF2 boundary controller update rejected");
            sf2Boundary->process(retryAudio.data(),24000);
            std::vector<float> sf2Actual(24000),sf2Expected(24000);
            sf2Boundary->process(sf2Actual.data(),12000);
            auto sf2Reference=std::make_unique<AudioEngine>();sf2Reference->prepare(changedControls,base,48000,true);
            sf2Reference->process(sf2Expected.data(),12000);
            double sf2Difference=0,sf2Energy=0;
            for(std::size_t i=0;i<sf2Actual.size();++i){sf2Difference=std::max(sf2Difference,std::abs(double(sf2Actual[i])-sf2Expected[i]));sf2Energy+=double(sf2Actual[i])*sf2Actual[i];}
            require(sf2Difference<1e-6 && sf2Energy>1e-7 && !sf2Boundary->takePluginProcessingError(),
                    "SF2 loop control adoption disagreed with normal playback PCM");
            app.finishMidiRecording(false);
            app.document_=original;app.preparedDocument_.reset();app.loop_=false;app.seekBeat_=0;
            send(2,176,101,0);send(2,176,100,0);send(2,176,6,12);send(2,176,7,0);
            app.startMidiRecording();require(app.midiControlTake_ && app.midiControlTake_->events().size()==4,"Recording start lost pre-record CC history");
            const auto primed=app.midiControlTake_->events();
            require(primed[0].controller==101 && primed[1].controller==100 && primed[2].controller==6 && primed[2].consumed && primed[3].controller==7 && !primed[3].consumed,"Pre-record CC order or consumed classification changed");
            for(const auto &event:primed)require(event.midiChannel==2 && event.at==Beat{},"Pre-record controller source/origin changed");
            // Compare identical attack windows. A piano's later decay is much
            // quieter, so comparing muted attack to unmuted decay biases dB.
            auto referenceEngine=std::make_unique<AudioEngine>();referenceEngine->prepare(original,base,48000,true);referenceEngine->setAuditionOnly(true);
            referenceEngine->previewNote(1,0,standardHz(69),100./127,true,2);std::vector<float> referenceAttack(24000);referenceEngine->process(referenceAttack.data(),12000);
            double referenceEnergy=0;for(float value:referenceAttack)referenceEnergy+=double(value)*value;
            require(referenceEnergy>1e-7,"Reference piano attack is silent");referenceEngine.reset();
            send(2,144,69,100);std::vector<float> audio(24000);app.engine_.process(audio.data(),12000);
            double mutedEnergy=0;for(float value:audio){require(std::isfinite(value),"Pre-record CC7 produced non-finite audio");mutedEnergy+=double(value)*value;}
            send(2,176,7,100);send(2,176,10,32);send(2,176,64,127);app.engine_.process(audio.data(),12000);
            require(std::any_of(audio.begin(),audio.end(),[](float value){return std::isfinite(value) && std::abs(value)>1e-6f;}),"Live CC7 did not restore audible MIDI input");
            double audibleEnergy=0;for(float value:audio){require(std::isfinite(value),"Live CC7 produced non-finite audio");audibleEnergy+=double(value)*value;}
            std::cout<<"CC7 input muted energy "<<mutedEnergy<<" matched attack "<<referenceEnergy<<" attenuation dB "<<10*std::log10(mutedEnergy/referenceEnergy)<<'\n';
            require(audibleEnergy>0 && mutedEnergy<referenceEnergy*std::pow(10.,-85./10),"Pre-record CC7 attenuation was not restored to main engine");
            send(2,128,69);app.engine_.process(audio.data(),12000);send(2,176,64,0);
            frame();textPoint(localized("Recorded MIDI events",language));shot("midi-cc-recording");
            click(textPoint(localized("Stop and keep MIDI take",language)));
            require(!app.midiTake_ && !app.midiControlTake_ && app.document_.patterns.size()==original.patterns.size()+1,"Actual Keep button did not commit/reset both takes");
            const auto saved=app.document_;const auto &take=saved.patterns.back();
            require(take.notes.size()==1 && take.notes[0].midiChannel==2 && take.notes[0].duration==Beat(3,2),"CC sustain/source was not recorded into note lifetime");
            require(take.midiControls.size()==8 && take.midiControls[6].consumed && take.midiControls[7].consumed,"Captured controller bytes or consumed pedal markers lost");
            app.saveTo(output/"midi-cc-recording.cwv");require(loadProject(output/"midi-cc-recording.cwv")==saved,"CC take save/reopen mismatch");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"CC and note take was not one undo transaction");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"CC take redo failed");

            app.releaseMidiNotes(true);app.seekBeat_=2;app.startMidiRecording();send(5,176,11,37);app.engine_.process(audio.data(),12000);
            app.finishMidiRecording(true);require(app.document_.patterns.back().notes.empty() && app.document_.patterns.back().midiControls.size()==1 && app.document_.patterns.back().midiControls[0].midiChannel==5,"Controller-only take was discarded");
            const auto ccOnly=app.document_;app.releaseMidiNotes(true);app.startMidiRecording();send(5,176,11,99);app.finishMidiRecording(false);
            require(app.document_==ccOnly && !app.midiControlTake_,"Discard retained controller data or changed project");

            app.releaseMidiNotes(true);app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(2);app.loop_=true;app.seekBeat_=0;
            const auto beforeLoop=app.document_;app.startMidiRecording();
            send(3,176,1,40);
            std::vector<float> loopAudio(96000);app.engine_.process(loopAudio.data(),48000);
            const auto *midiTake=app.midiTake_.get();const auto position=app.engine_.capturePosition();
            queueLoopRange("0.000","2.000","1","3");
            require(app.nextRecordingLoopRange_ && app.nextRecordingLoopRange_->start==Beat(1) &&
                app.nextRecordingLoopRange_->end==Beat(3) && app.midiTake_.get()==midiTake &&
                app.engine_.capturePosition()==position && app.document_==beforeLoop,
                "Queued MIDI range changed the active recording clock");
            send(3,176,1,90);app.engine_.process(audio.data(),12000);
            // A rejected native history must not stop transport or discard
            // the live take. Later input can still submit another snapshot.
            app.playbackReady_=std::make_unique<PlaybackCompiler::Result>();
            app.playbackReady_->ticket=app.playbackCompileTicket_=staleTicket;
            app.playbackReady_->generation=app.engine_.playbackGeneration();
            app.playbackReady_->loopBoundary=true;
            app.playbackReady_->error="Unsupported boundary history fixture";
            app.pollPlaybackCompilation();
            require(app.playing_ && app.midiTake_ && !app.playbackReady_ && !app.playbackCompileTicket_ &&
                    app.midiError_=="Unsupported boundary history fixture",
                    "Loop preparation failure stopped recording or lost its error");
            app.midiError_.clear();
            // Simulate a stale worker result arriving before the next tick.
            app.playbackReady_=std::make_unique<PlaybackCompiler::Result>();
            app.playbackReady_->ticket=app.playbackCompileTicket_=staleTicket;
            app.playbackReady_->generation=app.engine_.playbackGeneration();
            app.playbackReady_->loopBoundary=true;
            app.playbackReady_->retryMidi=true;
            app.pollPlaybackCompilation();
            require(app.playing_ && app.midiTake_ && app.playbackCompileTicket_ && app.playbackCompileTicket_!=staleTicket,
                    "Controller-only loop did not resubmit its complete history");
            const auto ccDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(app.playbackCompileTicket_){
                app.engine_.mainThreadTick();app.pollPlaybackCompilation();
                require(std::chrono::steady_clock::now()<ccDeadline,"Native CC loop compilation timed out");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            require(app.playing_ && app.engine_.hasUnappliedPlaybackUpdate() && app.midiError_.empty(),
                    "Controller-only loop failed to queue a complete native history");
            frame();shot("midi-cc-loop-live");
            app.finishMidiRecording(true);frame();frame();
            require(!app.nextRecordingLoopRange_ && app.document_.loopStart==Beat(1) && app.document_.loopEnd==Beat(3),
                "Queued MIDI loop range did not apply after Keep");
            const auto withLoopEdit=app.document_;
            key(gui::Key::Z,gui::ModCtrl);
            auto rawOnly=withLoopEdit;rawOnly.loopStart=beforeLoop.loopStart;rawOnly.loopEnd=beforeLoop.loopEnd;
            require(app.document_==rawOnly,"Undoing a queued MIDI range removed its take");
            const auto &folded=app.document_.patterns.back();require(folded.notes.empty() && folded.midiControls.size()==2 && folded.midiControls[0].at==Beat{} && folded.midiControls[1].at==Beat(2) && folded.midiControls[0].value==40 && folded.midiControls[1].value==90,"Controller-only loop take lost original chronological order");
            require(app.document_.patterns.size()==beforeLoop.patterns.size()+1 && app.document_.clips.size()==beforeLoop.clips.size()+2,"CC loop take did not create one Pattern with one clip per pass");
            const auto &firstPass=app.document_.clips[beforeLoop.clips.size()],&lastPass=app.document_.clips.back();
            require(firstPass.patternId==folded.id && lastPass.patternId==folded.id && firstPass.sourceOffset==Beat{} && firstPass.length==Beat(2) && lastPass.sourceOffset==Beat(2) && lastPass.start==Beat{} && lastPass.length==Beat(1,2),"CC loop pass source windows changed");
            app.saveTo(output/"midi-cc-loop.cwv");require(loadProject(output/"midi-cc-loop.cwv")==app.document_,"Loop CC project roundtrip failed");

            // Begin mid-pass, change volume late in that pass, then play a note
            // in the following pass. The next clip must chase the previous CC.
            app.releaseMidiNotes(true);app.document_=demoDocument();for(auto &pattern:app.document_.patterns){pattern.notes.clear();pattern.midiControls.clear();}
            app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(4);app.loop_=true;app.seekBeat_=1.5;
            const auto previousClips=app.document_.clips.size();app.startMidiRecording();app.engine_.process(loopAudio.data(),48000);send(3,176,7,50);
            app.engine_.process(audio.data(),12000);app.engine_.process(audio.data(),12000);send(3,144,69,100);
            app.engine_.process(audio.data(),12000);send(3,128,69);
            for(int i=0;i<3;++i)app.engine_.process(audio.data(),12000);
            app.finishMidiRecording(true);const auto inherited=app.document_;
            const auto &chronological=inherited.patterns.back();const auto &partial=inherited.clips[previousClips],&tail=inherited.clips.back();
            require(chronological.midiControls.size()==1 && chronological.midiControls[0].at==Beat(2) && chronological.notes.size()==1 && chronological.notes[0].start==Beat(3),"Unfolded loop source events were shifted");
            require(inherited.clips.size()==previousClips+2 && partial.start==Beat(3,2) && partial.sourceOffset==Beat{} && partial.length==Beat(5,2) && tail.start==Beat{} && tail.sourceOffset==Beat(5,2) && tail.length==Beat(5,2),"First partial pass or final partial pass source window incorrect");
            auto reference=inherited;reference.patterns.back().midiControls[0].at=Beat{};
            auto plain=reference;plain.patterns.back().midiControls[0].value=100;
            auto renderLoop=[&](const Document &document){auto engine=std::make_unique<AudioEngine>();engine->prepare(document,base,48000,true);std::vector<float> result(192000);for(int at=0;at<96000;at+=256)engine->process(result.data()+2*at,std::min(256,96000-at));require(!engine->takePluginProcessingError(),"Recorded loop CC playback failed");return result;};
            const auto actualAudio=renderLoop(inherited),expectedAudio=renderLoop(reference),defaultAudio=renderLoop(plain);
            double difference=0,energy=0,defaultEnergy=0;for(std::size_t i=0;i<actualAudio.size();++i){difference=std::max(difference,std::abs(double(actualAudio[i])-expectedAudio[i]));energy+=double(actualAudio[i])*actualAudio[i];defaultEnergy+=double(defaultAudio[i])*defaultAudio[i];}
            require(difference<1e-6 && energy>1e-7 && defaultEnergy>energy*1.5,"Next loop pass lost inherited CC7=50 or sounded at default volume");
            app.saveTo(output/"midi-cc-loop-inherited.cwv");require(loadProject(output/"midi-cc-loop-inherited.cwv")==inherited,"Inherited loop CC history did not survive saving");

            // Stopping exactly at the pass boundary must not add an empty pass.
            app.releaseMidiNotes(true);app.document_=demoDocument();for(auto &pattern:app.document_.patterns){pattern.notes.clear();pattern.midiControls.clear();}
            app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(4);app.loop_=true;app.seekBeat_=1.5;
            const auto beforeBoundary=app.document_.clips.size();app.startMidiRecording();send(3,176,7,50);
            app.engine_.process(loopAudio.data(),48000);app.engine_.process(audio.data(),12000);app.finishMidiRecording(true);
            require(app.document_.clips.size()==beforeBoundary+1 && app.document_.clips.back().start==Beat(3,2) && app.document_.clips.back().length==Beat(5,2),"Exact loop tail boundary manufactured another pass");
            app.releaseMidiNotes(true);app.document_=demoDocument();for(auto &pattern:app.document_.patterns){pattern.notes.clear();pattern.midiControls.clear();}
            auto secondChannel=app.document_.channels.front();secondChannel.id=newId();app.document_.channels.push_back(secondChannel);app.loop_=false;app.seekBeat_=0;app.channelIndex_=0;
            send(2,176,7,0);app.selectChannel(app.document_.channels.size()-1);send(2,144,69,100);
            app.auditionEngine_.process(audio.data(),12000);double independentEnergy=0;for(float value:audio)independentEnergy+=double(value)*value;
            send(2,176,7,100);app.auditionEngine_.process(audio.data(),12000);double switchedAudible=0;for(float value:audio)switchedAudible+=double(value)*value;
            require(switchedAudible>0 && independentEnergy>referenceEnergy*.01,"Another track's CC mute leaked into a new instrument");
            app.selectChannel(0);send(2,144,69,100);app.auditionEngine_.process(audio.data(),12000);double returnedMuted=0;for(float value:audio)returnedMuted+=double(value)*value;
            require(returnedMuted<referenceEnergy*std::pow(10.,-85./10),"Returning to the original track lost its own CC mute");
            app.releaseMidiNotes(true);app.startMidiRecording();send(2,144,69,100);app.engine_.process(audio.data(),12000);send(2,176,66,127);send(2,128,69);app.engine_.process(audio.data(),12000);
            app.releaseMidiNotes(true);app.engine_.process(audio.data(),12000);
            require(std::all_of(audio.begin()+2048,audio.end(),[](float value){return std::abs(value)<1e-7f;}),"Panic left pedal-held audio sounding");
            app.finishMidiRecording(true);require(app.document_.patterns.back().notes.size()==1 && app.document_.patterns.back().notes[0].duration==Beat(1),"Panic did not capture the final note release");
            require(std::any_of(app.document_.patterns.back().midiControls.begin(),app.document_.patterns.back().midiControls.end(),[](const auto &event){return event.controller==120 && !event.consumed;}),"Panic controller reset missing from take");
            // A receiver may reject the mode command itself; the original
            // bytes still survive and its implicit key release must be recorded.
            for(unsigned mode:{124u,125u,126u,127u}){
                app.stop();app.document_=original;app.preparedDocument_.reset();app.channelIndex_=app.patternIndex_=0;app.loop_=false;app.seekBeat_=0;
                app.midiControlInput_.reset();app.midiPerformance_.resetInput([](MidiAction){});app.midiError_.clear();
                app.startMidiRecording();send(2,144,69,100);send(11,144,72,100);app.engine_.process(audio.data(),12000);
                send(2,176,mode,mode==126?3:0);require(app.midiPerformance_.voices()==1,"Mode input left a stale GUI key or released another source");
                app.engine_.process(audio.data(),12000);send(2,128,69);send(11,128,72);app.finishMidiRecording(true);
                const auto &modeTake=app.document_.patterns.back();require(modeTake.notes.size()==2 && modeTake.midiControls.size()==1,
                        "Mode input recording duplicated or discarded data");
                for(const auto &note:modeTake.notes)require(note.duration==(note.midiChannel==2?Beat(1,2):Beat(1)),"Mode input recorded the later physical key-up");
                const auto &command=modeTake.midiControls.front();require(command.controller==mode && command.value==(mode==126?3u:0u) && !command.consumed && command.at==Beat(1,2),
                        "Implicit release consumed or changed the original mode command");
                const auto path=output/("channel-mode-input-"+std::to_string(mode)+".cwv");app.saveTo(path);require(loadProject(path)==app.document_,"Mode input take did not save/reopen");
            }
            std::cout<<"PASS MIDI CC UI: existing recording workflows and CC124-127 logical release, source isolation, raw bytes and saved input lifetimes\n";return 0;
        }
        if(test=="midi-mpe"){
            app.document_=demoDocument();for(auto &pattern:app.document_.patterns)pattern.notes.clear();
            app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;const auto original=app.document_;
            auto send=[&](unsigned channel,unsigned type,unsigned a,unsigned b=0){app.handleMidi((type|channel)|(a<<8)|(b<<16));};
            auto rpn=[&](unsigned c,unsigned parameter,unsigned value){send(c,176,101,0);send(c,176,100,parameter);send(c,176,6,value);};
            rpn(0,6,2);rpn(1,0,12);send(0,224,0,96);send(1,224,0,96);
            app.startMidiRecording();send(1,144,69,100);send(2,144,69,100);
            auto preview=app.midiTake_->snapshot(1);require(preview.size()==2 && preview[0].pitchCurve.front().cents==600 && preview[1].pitchCurve.empty(),"Recording start lost MPE configuration or pre-note controls");
            std::vector<float> audio(24000);app.engine_.process(audio.data(),12000);
            require(std::any_of(audio.begin(),audio.end(),[](float v){return std::isfinite(v) && std::abs(v)>1e-6f;}),"MPE audition was silent");
            send(0,176,64,127);send(1,128,69);send(1,224,0,0);send(1,144,69,100);
            app.engine_.process(audio.data(),6000);send(0,224,0,32);app.engine_.process(audio.data(),6000);send(0,176,64,0);send(1,128,69);send(2,128,69);
            app.finishMidiRecording(true);require(app.document_.patterns.size()==original.patterns.size()+1,"MPE take not committed");
            const auto notes=app.document_.patterns.back().notes;require(notes.size()==3 && notes[0].id!=notes[2].id && notes[0].duration==Beat(1),"Sustained MPE same-key reuse lost identity or duration");
            require(notes[0].pitchCurve.back().cents==600 && notes[2].pitchCurve.front().cents==-1200,"Released-note MPE expression contaminated recording");
            const auto &master=app.document_.patterns.back().masterPitch;
            require(master.size()==6 && std::count_if(master.begin(),master.end(),[](const auto &e){return e.midiChannel==1 && e.at==Beat{} && e.cents==100;})==1 && std::count_if(master.begin(),master.end(),[](const auto &e){return e.midiChannel==1 && e.at==Beat(3,4) && e.cents==-100;})==1,"Application recording did not retain independent master events");
            const auto saved=app.document_;app.saveTo(output/"mpe-recording.cwv");require(loadProject(output/"mpe-recording.cwv")==saved,"MPE application save/reopen mismatch");
            const auto replay=compilePlayback(loadProject(output/"mpe-recording.cwv"),48000);
            const auto &takeClip=saved.clips.back();
            for(unsigned i=0;i<notes.size();++i){const auto id=midiRuntimeId(takeClip,{&notes[i],0,0,0,0});double hz=0;for(const auto &e:replay.events)if(e.id==id && (e.on || e.pitch) && e.frame<=19000)hz=e.hz;const double cents=i==0?500:i==1?-100:-1300;require(std::abs(hz-440*std::exp2(cents/1200))<1e-9,"Saved application MPE master/member playback disagrees with captured pitch");}
            auto aggregate=saved;auto &legacy=aggregate.patterns.back();legacy.masterPitch.clear();
            legacy.notes[0].pitchCurve={{Beat{},700,true},{Beat(3,4),500,true}};
            legacy.notes[1].pitchCurve={{Beat{},100,true},{Beat(3,4),-100,true}};
            legacy.notes[2].pitchCurve={{Beat{},-1100,true},{Beat(1,4),-1300,true}};
            auto recordedAudio=std::make_unique<AudioEngine>(),referenceAudio=std::make_unique<AudioEngine>();recordedAudio->prepare(loadProject(output/"mpe-recording.cwv"),base,48000,true);referenceAudio->prepare(aggregate,base,48000,true);
            std::array<float,512> recordedBlock{},referenceBlock{};double maxDifference=0,recordedPeak=0;
            for(unsigned at=0;at<36000;at+=256){const auto count=std::min(256u,36000-at);recordedAudio->process(recordedBlock.data(),count);referenceAudio->process(referenceBlock.data(),count);for(unsigned i=0;i<count*2;++i){require(std::isfinite(recordedBlock[i]) && std::isfinite(referenceBlock[i]),"Recorded MPE replay produced nonfinite audio");recordedPeak=std::max(recordedPeak,std::abs(double(recordedBlock[i])));maxDifference=std::max(maxDifference,std::abs(double(recordedBlock[i])-referenceBlock[i]));}}
            require(recordedPeak>1e-6 && maxDifference<=1e-6 && !recordedAudio->takePluginProcessingError() && !referenceAudio->takePluginProcessingError(),"Independent recorded master/member audio differs from known aggregate pitch reference");recordedAudio->stopProcessing();referenceAudio->stopProcessing();
            std::cout<<"PASS MPE recorded SF2 PCM reference: 36000 frames, peak="<<recordedPeak<<", maxDifference="<<maxDifference<<"\n";
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"MPE take not one undo transaction");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==saved,"MPE take redo changed curves");
            app.openMidiPanel();frame();shot("mpe-input-zones");
            require(app.midiPerformance_.lowerZoneMembers()==2,"Stop discarded input zone configuration");
            app.midiPanelOpen_=false;app.stop();app.document_=original;app.patternIndex_=0;app.channelIndex_=0;app.history_=History{};app.preparedDocument_.reset();app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(1);app.loop_=true;app.seekBeat_=0;send(1,224,0,64);
            const auto loopBefore=app.document_;app.startMidiRecording();send(1,144,69,100);app.engine_.process(audio.data(),12000);send(0,224,0,96);app.engine_.process(audio.data(),12000);app.engine_.process(audio.data(),12000);send(0,224,0,48);app.engine_.process(audio.data(),6000);send(1,128,69);
            app.updateMidiLoopPlayback();require(app.playbackCompileTicket_,"Native master/CC history did not enter loop compilation");app.cancelPlaybackCompilation();app.finishMidiRecording(true);
            const auto loopSaved=app.document_;require(loopSaved.patterns.size()==loopBefore.patterns.size()+1 && loopSaved.clips.size()==loopBefore.clips.size()+2,"Master loop take did not retain unfolded source passes");
            const auto &loopPattern=loopSaved.patterns.back();require(loopPattern.notes.size()==1 && loopPattern.notes[0].duration==Beat(7,4) && std::any_of(loopPattern.masterPitch.begin(),loopPattern.masterPitch.end(),[](const auto &e){return e.midiChannel==1 && e.at==Beat(3,2) && e.cents==-50;}),"Later-loop master pitch folded into an earlier pass");
            app.saveTo(output/"mpe-master-loop.cwv");require(loadProject(output/"mpe-master-loop.cwv")==loopSaved,"Master loop save/reopen mismatch");app.restoreHistory(false);require(app.document_==loopBefore,"Master loop Keep is not one undo");app.restoreHistory(true);require(app.document_==loopSaved,"Master loop redo lost independent data");
            app.stop();app.document_=original;app.patternIndex_=0;app.channelIndex_=0;
            app.history_=History{};app.preparedDocument_.reset();app.loop_=false;app.seekBeat_=0;
            send(0,224,0,96);
            app.startMidiRecording();send(1,144,69,100);
            app.engine_.process(audio.data(),12000);
            app.releaseMidiNotes(true);
            const auto &panicMaster=app.midiTake_->masterPitch();
            require(std::any_of(panicMaster.begin(),panicMaster.end(),[](const auto &event){
                return event.midiChannel==1 && event.at==Beat(1,2) && event.cents==0;
            }),"Panic did not capture a master bend reset without a subsequent Note On");
            app.finishMidiRecording(true);
            const auto panicSaved=app.document_;
            app.saveTo(output/"mpe-master-panic.cwv");
            require(loadProject(output/"mpe-master-panic.cwv")==panicSaved,"Recorded master panic did not survive save/reopen");
            app.stop();app.document_=original;app.patternIndex_=0;app.channelIndex_=0;
            app.history_=History{};app.preparedDocument_.reset();app.seekBeat_=0;
            app.midiControlInput_.reset();
            app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(1);
            app.loop_=true;
            app.startMidiRecording();
            send(0,224,0,96);send(1,144,69,100);
            app.engine_.process(audio.data(),12000);send(1,128,69);
            app.engine_.process(audio.data(),12000);
            app.engine_.process(audio.data(),1);
            send(0,224,0,32);send(1,144,69,100);
            app.engine_.process(audio.data(),12000);send(1,128,69);
            app.engine_.process(audio.data(),12000);
            app.updateMidiLoopPlayback();
            require(app.playbackCompileTicket_!=0,"Master-only builtin take did not submit a loop update");
            const auto masterDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(!app.playbackReady_){
                app.playbackReady_=app.playbackCompiler_.take();
                require(std::chrono::steady_clock::now()<masterDeadline,"Master-only loop compilation timed out");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            require(app.playbackReady_->update && app.playbackReady_->after->clips.size()==app.document_.clips.size()+2,
                    "Master-only loop did not preserve two source windows");
            std::vector<double> loopOnsets;
            for(const auto &event:app.playbackReady_->update->plan.events)
                if(event.on && !event.pitch && !event.expression)loopOnsets.push_back(event.hz);
            std::sort(loopOnsets.begin(),loopOnsets.end());
            require(loopOnsets.size()==2 && std::abs(loopOnsets[0]-440*std::exp2(-1./12))<1e-8 &&
                    std::abs(loopOnsets[1]-440*std::exp2(1./12))<1e-8,
                    "Later master bend changed the earlier loop pass");
            app.pollPlaybackCompilation();
            require(app.playing_ && app.engine_.hasUnappliedPlaybackUpdate(),"Master-only loop update was not queued");
            app.engine_.process(audio.data(),12000);
            app.engine_.process(audio.data(),12000);
            app.engine_.process(audio.data(),1000);
            require(!app.engine_.hasUnappliedPlaybackUpdate() && app.engine_.instrument(0)->logicalVoices()>0 &&
                    !app.engine_.takePluginProcessingError(),"Master-only loop update did not play at the boundary");
            app.finishMidiRecording(false);
            app.stop();app.document_=original;app.patternIndex_=0;app.channelIndex_=0;
            app.history_=History{};app.preparedDocument_.reset();app.seekBeat_=0;app.loop_=false;
            send(0,208,72);send(0,176,74,100);
            app.startMidiRecording();send(1,144,69,100);send(1,208,31);send(1,176,74,46);
            app.engine_.process(audio.data(),12000);send(0,176,64,127);send(1,128,69);
            send(0,208,96);send(0,176,74,33);
            app.engine_.process(audio.data(),6000);app.releaseMidiNotes(true);app.finishMidiRecording(true);
            const auto expressionSaved=app.document_;
            const auto &expressionTake=expressionSaved.patterns.back();
            const auto hasExpression=[&](Beat at,bool brightness,double value){
                return std::any_of(expressionTake.masterExpression.begin(),expressionTake.masterExpression.end(),[&](const auto &event){
                    return event.midiChannel==1 && event.at==at && event.brightness==brightness && event.value==value;
                });
            };
            require(hasExpression(Beat{},false,72./127) && hasExpression(Beat{},true,100./127) &&
                    hasExpression(Beat(1,2),false,96./127) && hasExpression(Beat(1,2),true,33./127) &&
                    hasExpression(Beat(3,4),false,0) && hasExpression(Beat(3,4),true,64./127),
                    "Independent GUI manager expression lost initial, released-tail, or Panic state");
            require(expressionTake.notes.size()==1 && expressionTake.notes[0].pressureCurve.size()==1 &&
                    expressionTake.notes[0].pressureCurve.front().value==31./127 &&
                    expressionTake.notes[0].brightnessCurve.size()==1 && expressionTake.notes[0].brightnessCurve.front().value==46./127,
                    "GUI take stored combined manager/member curves");
            app.saveTo(output/"mpe-manager-expression.cwv");
            require(loadProject(output/"mpe-manager-expression.cwv")==expressionSaved,"Independent GUI expression failed save/reopen");
            app.restoreHistory(false);require(app.document_==original,"GUI expression take undo failed");
            app.restoreHistory(true);require(app.document_==expressionSaved,"GUI expression take redo failed");

            app.stop();app.document_=original;app.patternIndex_=0;app.channelIndex_=0;
            app.history_=History{};app.preparedDocument_.reset();app.seekBeat_=0;
            app.document_.loopRange=true;app.document_.loopStart=Beat{};app.document_.loopEnd=Beat(1);app.loop_=true;
            const auto expressionLoopBefore=app.document_;
            app.startMidiRecording();send(0,208,12);
            app.engine_.process(audio.data(),12000);app.engine_.process(audio.data(),12000);
            app.engine_.process(audio.data(),1);send(0,208,102);
            app.engine_.process(audio.data(),6000);app.updateMidiLoopPlayback();
            auto adoptExpressionPass=[&](unsigned remainingFrames){
                require(!app.midiLoopNeedsFullHistory() && app.playbackCompileTicket_,"Native expression-only pass was not submitted");
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
                while(app.playbackCompileTicket_){
                    app.engine_.mainThreadTick();app.pollPlaybackCompilation();
                    require(std::chrono::steady_clock::now()<deadline,"Native expression-only loop compilation timed out");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                require(app.engine_.hasUnappliedPlaybackUpdate(),"Native expression-only loop update was not queued");
                for(unsigned done=0;done<remainingFrames;){
                    const auto count=std::min(12000u,remainingFrames-done);
                    app.engine_.process(audio.data(),count);done+=count;
                }
                require(!app.engine_.hasUnappliedPlaybackUpdate() && !app.engine_.takePluginProcessingError(),
                        "Native expression-only loop update failed to play at the boundary");
                app.engine_.mainThreadTick();app.pollPlaybackCompilation();
            };
            adoptExpressionPass(18001);
            const auto firstScope=midiClipContext(app.midiLoopClip_,0);
            auto expressionState=[&](std::uint64_t scope,unsigned pressure){
                const auto snapshot=app.engine_.instrument(0)->midiControlState({scope,1});
                require(snapshot.size()>9 && snapshot[4]==2 && snapshot[5]==pressure+1,
                        "Loop boundary restored the wrong SF2 manager pressure");
            };
            expressionState(firstScope,12);
            app.updateMidiLoopPlayback();adoptExpressionPass(24000);
            expressionState(firstScope,12);
            expressionState(midiClipContext(app.midiLoopClip_+":1",0),102);
            app.finishMidiRecording(true);
            const auto &controllerTake=app.document_.patterns.back();
            require(controllerTake.notes.empty() && app.document_.clips.size()>=expressionLoopBefore.clips.size()+2 &&
                    std::any_of(controllerTake.masterExpression.begin(),controllerTake.masterExpression.end(),[](const auto &event){
                        return event.midiChannel==1 && event.at.value()>=1 && !event.brightness && event.value==102./127;
                    }),"Controller-only expression take lost its unfolded second pass");
            std::cout<<"PASS MPE application input: pre-record zone/range, independent master/member capture, sustained same-key voices, compiled pitch, unfolded loop, undo and save\n";return 0;
        }
        if(test=="time-stretch"){
            const auto audioFile=std::filesystem::absolute(output/"stretch-source.wav");
            SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *file=sf_wchar_open(audioFile.c_str(),SFM_WRITE,&info);
#else
            auto *file=sf_open(audioFile.c_str(),SFM_WRITE,&info);
#endif
            require(file,"Cannot create stretch UI fixture");std::vector<float> tone(96000);
            for(unsigned i=0;i<48000;++i)tone[2*i]=tone[2*i+1]=float(.1*std::sin(2*3.141592653589793*440*i/48000));
            const auto count=sf_writef_float(file,tone.data(),48000);const auto closed=sf_close(file);require(count==48000 && closed==0,"Cannot write stretch UI fixture");
            app.document_.channels.resize(1);app.document_.patterns.resize(1);app.document_.clips.resize(1);
            auto &channel=app.document_.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(audioFile);channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;
            auto &clip=app.document_.clips[0];clip.start=Beat(4);clip.length=Beat(2);clip.channelId=channel.id;clip.row=0;
            const auto sourceId=clip.id;
            app.document_.patterns[0].notes={{newId(),Beat(0),Beat(2),Pitch{},1,channel.id}};
            const auto original=app.document_;app.showPlaylist();app.mixerWin_.open=app.rackWin_.open=false;
            app.clipSelection_=sourceId;app.partPropertiesOpen_=true;app.partStretchRatio_=1.5;
            app.dialogRects_["part-properties"]={450,90,440,650};frame();frame();gui.bringToFront("part-properties");frame();
            shot("time-stretch-settings");const auto action=textPoint(localized("Render stretched audio",language));
            require(app.dialogRects_["part-properties"].contains(action),"Final form action clipped by automatic dialog height");click(action);
            auto finish=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<deadline){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}require(!app.exportFuture_.valid(),"Stretch UI job timed out");};finish();
            require(app.document_.channels.size()==2 && app.document_.clips[0].muted && app.document_.clips.back().length==Beat(3),"Actual stretch UI did not add/mute correct parts");
            const auto rendered=pathFromUtf8(app.document_.channels.back().asset);require(std::filesystem::is_regular_file(rendered),"Stretch UI result missing");
            require(app.document_.patterns[0]==original.patterns[0] && app.document_.mixer==original.mixer,"Stretch UI changed original notes or mixer");
            const auto after=app.document_;key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Stretch UI undo was not one transaction");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==after,"Stretch UI redo failed");
            app.saveTo(output/"time-stretch.cwv");require(loadProject(output/"time-stretch.cwv")==app.document_,"Stretch UI project roundtrip failed");
            app.seekBeat_=4;app.play();std::array<float,1024> samples{};app.engine_.process(samples.data(),512);
            require(app.playing_ && std::any_of(samples.begin(),samples.end(),[](float value){return std::abs(value)>1e-6f;}),"Stretched UI track was silent");app.stop();
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Could not restore original for stale/cancel cases");
            app.startPartStretch(sourceId,3);require(app.partStretchJob_.has_value(),"Stale stretch job did not start");const auto retained=app.partStretchJob_->output;
            app.document_.masterGain=.42;const auto edited=app.document_;finish();
            require(app.document_==edited && std::filesystem::is_regular_file(retained),"Stale stretch overwrote edits or discarded completed audio");
            app.startPartStretch(sourceId,3);require(app.partStretchJob_.has_value(),"Cancellation job did not start");const auto cancelled=app.partStretchJob_->output;app.exportCancel_=true;finish();
            require(app.document_==edited && !std::filesystem::exists(cancelled),"Cancelled stretch changed project or published audio");
            shot("time-stretch-result");std::cout<<"PASS stretch UI: actual button, new audio, one undo/redo, save, playback, stale guard and cancellation\n";return 0;
        }
        if(steppeHotLayout){
            require(fixture.extension()==".clap","Steppe Script Player is required");
            const bool isolated=test.ends_with("-isolated");
            const bool cycleLayout=test=="steppe-cc-hot-layout-device-loop" ||
                                   test=="steppe-cc-hot-layout-device-loop-isolated";
            std::optional<DelayedRestartTrace> slowLoop;
            if(cycleLayout && std::getenv("CENTWEAVE_TEST_SLOW_PRIORITY_LOOP_CONSTRUCTION"))
                slowLoop.emplace("PRIORITY_LOOP_CONSTRUCTION",std::chrono::milliseconds(2100));
            const bool longHistory=cycleLayout || test=="steppe-cc-hot-layout-device-long" ||
                                   test=="steppe-cc-hot-layout-device-long-isolated";
            const unsigned historyBeats=longHistory?48:0;
            const auto historyFrames=std::uint64_t(historyBeats)*24000;
            constexpr unsigned loopBeats=4;
            constexpr std::uint64_t loopFrames=loopBeats*24000;
            const auto scripts=std::filesystem::absolute(output/"scripts").lexically_normal();
            const auto *library=std::getenv("SUPPLE_SCRIPT_LIBRARY");
            require(library && std::filesystem::absolute(pathFromUtf8(library)).lexically_normal()==scripts,
                    "Point SUPPLE_SCRIPT_LIBRARY at this case's scripts folder");
            const auto script=scripts/"ports"/"ports.cpp";
            std::filesystem::create_directories(script.parent_path());
            auto writeScript=[&](bool extra){
                const auto stamp=std::filesystem::exists(script)?std::filesystem::last_write_time(script):
                                 std::filesystem::file_time_type::clock::now();
                std::ofstream file(script,std::ios::trunc|std::ios::binary);
                file<<"#include <supple/script.h>\nstruct PortTone : Instrument {\n"
                    <<"static constexpr Info info = {.name = \"Port Tone\", .id = \"com.centweave.porttone\", ";
                if(extra)file<<".outputs = {\"Extra\"}, ";
                file<<".voices = 4};\n"
                    <<"void startVoice(int v) {}\nvoid releaseVoice(int v) { voiceFinished(v); }\nvoid process(Block& io) {\n"
                    <<"  for (int v = 0; v < voiceCount(); ++v) {\n"
                    <<"    if (!voicePlaying(v)) continue;\n"
                    <<"    for (int i = 0; i < io.frames; ++i) {\n"
                    <<"      for (int c = 0; c < io.channels; ++c) {\n"
                    <<"        io[c][i] += 0.125;\n";
                if(extra)file<<"        io.output(0, c)[i] += 0.25;\n";
                file<<"      }\n    }\n  }\n}\n};\n";
                file.close();
                require(bool(file),"Could not write the Steppe patch");
                std::filesystem::last_write_time(script,stamp+std::chrono::seconds(2));
            };
            writeScript(steppeControllers);
            const auto path=std::filesystem::absolute(fixture);
            app.stop();app.document_=Document{};app.preparedDocument_.reset();
            app.headlessAudio_=!deviceSteppe;app.loop_=cycleLayout;app.metronome_=false;app.seekBeat_=historyBeats;
            if(longHistory)app.document_.bpm=120;
            if(cycleLayout){
                app.document_.loopRange=true;
                app.document_.loopStart=Beat(historyBeats);
                app.document_.loopEnd=Beat(historyBeats+loopBeats);
            }
            app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
            app.document_.masterGain=1;
            auto &channel=app.document_.channels.front();
            channel.kind="clap";channel.asset=pathToUtf8(path);
            channel.pluginOutputIds={0,1};channel.pluginOutputRoutes={1,2};
            app.document_.clips.front().length=Beat(historyBeats+16);
            auto &pattern=app.document_.patterns.front();
            pattern.notes={{newId(),Beat(1,16),steppeControllers?Beat(1,8):Beat(12),Pitch{PitchBinding::AbsoluteHz,431},1,channel.id}};
            if(steppeControllers){
                pattern.notes.front().midiChannel=0;
                pattern.midiControls={{newId(),Beat{},channel.id,0,64,127,false},
                                      {newId(),Beat(historyBeats+8),channel.id,0,64,0,false}};
            }
            const auto notes=app.document_.patterns;
            constexpr unsigned pedalReleased=3,auditionStarted=4,auditionReleased=5;
            struct SteppeObserver final:AudioCallbackObserver {
                std::atomic<unsigned> phase{0},badSamples{0};
                std::array<std::atomic<unsigned>,6> gaps{},matchingFrames{};
                std::array<float,6> expected{.125f,.375f,.125f,.375f,0.f,0.f};
                unsigned observedPhase=0,quietRun=0,maxQuiet=0,exactRun=0;
                void enter() noexcept override {}
                void leave(float *output,std::uint32_t frames) noexcept override{
                    const auto current=phase.load(std::memory_order_acquire);
                    if(current!=observedPhase){observedPhase=current;quietRun=maxQuiet=exactRun=0;}
                    const float target=expected[current];
                    bool exact=true;
                    for(unsigned i=0;i<frames;++i){
                        const float left=output[2*i],right=output[2*i+1];
                        if(!std::isfinite(left) || !std::isfinite(right))badSamples.fetch_add(1,std::memory_order_relaxed);
                        quietRun=std::max(std::abs(left),std::abs(right))<.0625f?quietRun+1:0;
                        maxQuiet=std::max(maxQuiet,quietRun);
                        exact=exact && std::abs(left-target)<1e-5f && std::abs(right-target)<1e-5f;
                    }
                    gaps[current].store(maxQuiet,std::memory_order_relaxed);
                    exactRun=exact?exactRun+frames:0;
                    matchingFrames[current].store(exactRun,std::memory_order_release);
                    std::fill_n(output,2*frames,0.f);
                }
            } observer;
            if(steppeControllers)observer.expected={.375f,.125f,.375f,0.f,.375f,0.f};
            struct DetachSteppeObserver {
                AppShell &app;
                ~DetachSteppeObserver(){
                    if(app.device_ && app.device_->stop())app.device_->attachObserver(nullptr);
                    else app.device_.reset();
                }
            } detach{app};
            if(deviceSteppe){
                app.device_=std::make_unique<MiniaudioBackend>(app.engine_);
                app.device_->attachObserver(&observer);
                app.device_->enableTiming(true);
            }
            app.play();
            require(app.playing_ && app.engine_.instrument(0)->outputBusCount()==(steppeControllers?2:1),
                    ("Steppe project did not start with the requested layout: "+app.status_).c_str());
            require(!steppeControllers || app.engine_.hasPreparedProgramSource(0),
                    "Steppe sustain fixture did not instantiate the MIDI history receiver");
            if(longHistory)require(app.engine_.capturePosition()>=historyFrames,
                                   "Steppe playback did not start at the historical seek point");
            std::array<float,512> pcm{};
            AudioEngine::SourceRestartTiming timing;
            app.sourceRestartTiming_=&timing;
            struct ClearTiming {AppShell &app;~ClearTiming(){app.sourceRestartTiming_=nullptr;}} clearTiming{app};
            double pumpMaximumMs=0;
            unsigned quietRun=0,longestQuiet=0,captureWakes=0;
            auto pump=[&]{
                const auto before=app.engine_.capturePosition();
                const auto start=std::chrono::steady_clock::now();
                app.tick();
                pumpMaximumMs=std::max(pumpMaximumMs,std::chrono::duration<double,std::milli>(
                    std::chrono::steady_clock::now()-start).count());
                const auto after=app.engine_.capturePosition();
                require(app.playing_ && (deviceSteppe?after>=before:after==before) && !app.pluginFailure_,
                        ("Steppe restart changed the play cursor: "+app.status_).c_str());
                if(deviceSteppe){
                    SDL_Event event{};
                    if(!app.quiescingPluginRestart_){
                        SDL_WaitEventTimeout(&event,2);
                        return;
                    }
                    // A long wait distinguishes the audio-owner ACK from polling.
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(32);
                    do {
                        if(SDL_WaitEventTimeout(&event,4) && event.type==restartWake->type() &&
                           app.engine_.sourceReadyForRestartCapture(0)){
                            ++captureWakes;
                            break;
                        }
                    }while(std::chrono::steady_clock::now()<deadline);
                    return;
                }
                app.engine_.process(pcm.data(),256);
                require(!app.engine_.takePluginProcessingError(),app.engine_.processingErrorReason().c_str());
                for(std::size_t i=0;i<pcm.size();i+=2){
                    quietRun=std::max(std::abs(pcm[i]),std::abs(pcm[i+1]))<.0625f?quietRun+1:0;
                    longestQuiet=std::max(longestQuiet,quietRun);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            };
            auto settle=[&](unsigned phase){
                const bool extra=(phase%2!=0)!=steppeControllers;
                longestQuiet=quietRun=0;
                pumpMaximumMs=0;
                timing={};
                const auto generation=app.engine_.playbackGeneration();
                const auto fallback=app.pluginRestartRecoveries_;
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                const auto expected=extra?.375f:.125f;
                const auto openedAt=app.engine_.capturePosition();
                const auto firstWrap=cycleLayout?historyFrames+
                    ((openedAt-historyFrames)/loopFrames+1)*loopFrames:0;
                bool pendingLoopRestart=false;
                do{
                    pump();
                    if(steppeControllers && (app.engine_.playbackGeneration()!=generation || app.pluginRestartRecoveries_!=fallback))
                        throw std::runtime_error("Steppe sustain was interrupted by a full playback rebuild: "+app.status_);
                    const auto *playingSource=app.engine_.renderInstrument(0);
                    const auto ports=playingSource->outputBusInfo();
                    if(cycleLayout && phase)
                        pendingLoopRestart|=playingSource->processingSuspendedForRestart() ||
                            (phase==1 && slowLoop && slowLoop->delayed);
                    const bool matches=deviceSteppe?observer.matchingFrames[phase].load(std::memory_order_acquire)>=1024:
                       std::all_of(pcm.begin(),pcm.end(),[&](float sample){return std::abs(sample-expected)<1e-5f;});
                    // The private receiver retains a missing auxiliary bus as silence.
                    const bool layout=steppeControllers?
                        ports.size()==2 && playingSource->missingOutputBusMask()==(extra?0u:2u) &&
                        !app.engine_.programOriginRestartPending() &&
                        app.engine_.instrument(0)->outputBusCount()==(extra?2:1):
                        ports.size()==(extra?2:1);
                    const auto captured=app.engine_.capturePosition();
                    // A prepared old-layout spare can carry the first wrap
                    // while the fresh layout finishes replay. Observe that
                    // cycle too and still require an uninterrupted device trace.
                    const bool wrapped=!cycleLayout || !phase ||
                        (pendingLoopRestart && captured>=firstWrap && captured<firstWrap+2*loopFrames &&
                         !playingSource->processingSuspendedForRestart());
                    if(layout && matches && wrapped && (!steppeControllers || app.engine_.position()>6000+app.engine_.latencyFrames())){
                        if(phase==1 && slowLoop)
                            require(slowLoop->delayed && captured>=firstWrap+loopFrames,
                                    "Steppe did not recover from the controlled missed loop handoff");
                        if(cycleLayout && phase)
                            std::cout<<"Steppe loop phase="<<phase<<" firstWrap="<<firstWrap
                                     <<" wrapIndex="<<(captured-firstWrap)/loopFrames+1
                                     <<" capture="<<captured<<" projectFrame="<<app.engine_.position()
                                     <<" pendingObserved=1\n";
                        require(!extra || (ports[1].id==1 && ports[1].name=="Extra"),"Steppe auxiliary port identity changed");
                        const auto &model=app.document_.channels.front();
                        require(model.pluginOutputIds==std::vector<std::uint32_t>{0,1} &&
                                model.pluginOutputRoutes==std::vector<int>{1,2} && app.document_.patterns==notes,
                                "Steppe reload lost project notes or a stable output route");
                        std::cout<<"Steppe outputs "<<ports.size()<<" at "<<app.engine_.capturePosition()<<" peak "<<expected
                                 <<" generationDelta="<<(app.engine_.playbackGeneration()-generation)
                                 <<" fallbackDelta="<<(app.pluginRestartRecoveries_-fallback)
                                 <<" gapFrames="<<(deviceSteppe?observer.gaps[phase].load(std::memory_order_relaxed):longestQuiet)<<" ownerTickMs="<<pumpMaximumMs
                                 <<" request="<<timing.requestFrame<<" captured="<<timing.quiescedFrame
                                 <<" queued="<<timing.queueFrame<<" captureMs="<<timing.captureMs
                                 <<" instanceMs="<<timing.instanceMs<<" prepareMs="<<timing.prepareMs
                                 <<" workerLaunchMs="<<timing.worker.launchMs<<" workerReplyMs="<<timing.worker.replyMs
                                 <<" workerPluginMs="<<timing.worker.pluginMs<<" workerSetupMs="<<timing.worker.workerSetupMs
                                 <<" workerClientMs="<<timing.worker.clientMs<<" bridgeSetupMs="<<timing.worker.bridgeSetupMs
                                 <<" bridgePreallocated="<<timing.worker.bridgePreallocated<<" status="<<app.status_<<'\n';
                        if(phase && deviceSteppe && isolated && !steppeControllers)
                            require(timing.worker.bridgePreallocated,"Isolated Steppe restart did not use the prepared audio queue");
                        require(app.engine_.playbackGeneration()==generation && app.pluginRestartRecoveries_==fallback,
                                "Steppe hot reload fell back to a full playback rebuild");
                        return;
                    }
                }while(std::chrono::steady_clock::now()<deadline);
                if(cycleLayout){
                    const auto *source=app.engine_.renderInstrument(0);
                    std::cerr<<"Steppe loop timeout phase="<<phase<<" firstWrap="<<firstWrap
                             <<" capture="<<app.engine_.capturePosition()<<" pendingObserved="<<pendingLoopRestart
                             <<" nowPending="<<source->processingSuspendedForRestart()
                             <<" missingMask="<<source->missingOutputBusMask()
                             <<" originPorts="<<app.engine_.instrument(0)->outputBusCount()
                             <<" originPending="<<app.engine_.programOriginRestartPending()
                             <<" matchedFrames="<<observer.matchingFrames[phase].load(std::memory_order_acquire)
                             <<" gapFrames="<<observer.gaps[phase].load(std::memory_order_relaxed)
                             <<" ownerTickMs="<<pumpMaximumMs<<'\n';
                }
                throw std::runtime_error("Timed out waiting for the Steppe output transition: "+app.status_);
            };
            settle(0);
            for(unsigned phase=1;phase<(steppeControllers?3u:4u);++phase){
                observer.phase.store(phase,std::memory_order_release);
                writeScript((phase%2!=0)!=steppeControllers);
                settle(phase);
                if(longHistory)
                    require(observer.gaps[phase].load(std::memory_order_relaxed)==0,
                            "Steppe receiver went quiet before the prepared restart");
            }
            if(cycleLayout){
                const auto frame=app.engine_.capturePosition();
                const auto nextWrap=historyFrames+((frame-historyFrames)/loopFrames+1)*loopFrames;
                const auto generation=app.engine_.playbackGeneration();
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(app.engine_.capturePosition()<nextWrap+2048 && std::chrono::steady_clock::now()<deadline)
                    pump();
                require(app.engine_.capturePosition()>=nextWrap+2048 && app.engine_.playbackGeneration()==generation &&
                        !observer.gaps[2].load(std::memory_order_relaxed),
                        "Steppe double transition did not retain the next ordinary cycle's held audio");
            }
            if(steppeControllers && !cycleLayout){
                const auto beforeRelease=historyFrames+192000+app.engine_.latencyFrames();
                require(app.engine_.position()<beforeRelease,"Steppe port changes exceeded the pedal interval");
                const auto stableDeviceAudio=[&](unsigned phase){
                    return observer.matchingFrames[phase].load(std::memory_order_acquire)>=1024;
                };
                const auto matchesPcm=[&](float expected){
                    return std::all_of(pcm.begin(),pcm.end(),[&](float sample){return std::abs(sample-expected)<1e-5f;});
                };
                if(deviceSteppe){
                    observer.phase.store(pedalReleased,std::memory_order_release);
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                    while((app.engine_.position()<beforeRelease+512 || !stableDeviceAudio(pedalReleased)) &&
                          std::chrono::steady_clock::now()<deadline)pump();
                    require(app.engine_.position()>=beforeRelease+512 && stableDeviceAudio(pedalReleased),
                            "Steppe kept the note in the device callback after the scheduled pedal release");
                }else{
                    while(app.engine_.position()<beforeRelease+512){
                        app.engine_.process(pcm.data(),256);
                        require(!app.engine_.takePluginProcessingError(),app.engine_.processingErrorReason().c_str());
                        if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    require(matchesPcm(0),"Steppe kept the note after the scheduled pedal release");
                }
                const auto audition=(1ULL<<63)|1;
                const auto generation=app.engine_.playbackGeneration();
                auto checkAudition=[&](unsigned phase,bool noteOn){
                    observer.phase.store(phase,std::memory_order_release);
                    require(app.engine_.previewNote(audition,0,431,noteOn?1:0,noteOn),
                            "Could not send an audition note to the refreshed Steppe");
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                    do{
                        pump();
                        require(!app.engine_.programOriginRestartPending() && app.engine_.playbackGeneration()==generation,
                                "Steppe audition triggered another origin rebuild");
                        if(deviceSteppe?stableDeviceAudio(phase):matchesPcm(observer.expected[phase]))return true;
                    }while(std::chrono::steady_clock::now()<deadline);
                    return false;
                };
                require(checkAudition(auditionStarted,true),"The refreshed Steppe origin did not audition both routed outputs");
                require(checkAudition(auditionReleased,false),"The refreshed Steppe origin did not release the audition note");
            }
            if(deviceSteppe){
                const auto device=app.device_->deviceEvents();
                const auto callback=app.device_->callbackTiming();
                require(app.device_->running() && app.device_->sampleRate()==48000 &&
                        device.started==1 && !device.unexpectedStops && !device.rerouted && !device.interruptionBegan &&
                        callback.coherent && callback.callbacks>32 && !callback.invalid && !observer.badSamples.load(),
                        "Steppe device run lost a stable WASAPI callback session");
                require(captureWakes>0,"Device restart acknowledgement did not wake the owner");
                std::cout<<"WASAPI rate="<<app.device_->sampleRate()<<" period="<<app.device_->period()
                         <<" bridge="<<app.device_->pluginBridgeFrames()<<" historyFrames="<<historyFrames<<" callbacks="<<callback.callbacks
                         <<" overBudget="<<callback.overBudget<<" maxLoad="<<callback.maxLoad
                         <<" captureWakes="<<captureWakes<<" outputMuted=1\n";
            }
            app.stop();
            const auto save=output/"steppe-hot-layout.cwv";
            app.saveTo(save);
            const auto document=loadProject(save);
            require(document==app.document_ && document.patterns==notes,"Steppe layout and notes failed to reopen");
            auto rendered=std::make_unique<AudioEngine>();
            rendered->prepare(document,base,48000,true,app.pluginWorkerExecutable());
            require(rendered->instrument(0)->outputBusCount()==2,"Reloaded project did not restore the auxiliary bus");
            bool audible=false;
            for(int i=0;i<16;++i){
                rendered->process(pcm.data(),256);
                require(!rendered->takePluginProcessingError(),rendered->processingErrorReason().c_str());
                audible|=std::all_of(pcm.begin(),pcm.end(),[](float sample){return std::abs(sample-.375f)<1e-5f;});
            }
            require(audible,"Reopened Steppe project did not render both routed outputs");
            std::cout<<"PASS real Steppe plugin-initiated hot reload: "<<
                (cycleLayout?"2 -> 1 -> 2 outputs at successive loop wraps with CC64 held":
                 steppeControllers?"2 -> 1 -> 2 outputs, CC64 held note and pedal release":"1 -> 2 -> 1 -> 2 outputs")
                <<", cursor, routes, audio and save/reopen\n";
            return 0;
        }
        if(ordrumboxProgramCase){
            require(fixture.extension()==".clap","orDrumbox Program Change requires a CLAP fixture");
            const bool isolated=test.ends_with("-isolated");
            const auto path=std::filesystem::absolute(fixture);
            const auto worker=isolated?currentExecutable():std::filesystem::path{};
            auto seed=makePlugin(path,48000,0,{});
            require(seed->midiProgramCapabilities().supports(0,1) && seed->outputBusCount()==17,
                    "Expected orDrumbox with MIDI Program Change and 17 outputs");
            const auto native=seed->saveState();
            require(native.size()>8,"Missing orDrumbox library state");
            const auto parsed=nlohmann::json::parse(native.begin()+8,native.end());
            const auto library=nlohmann::json::parse(parsed.at("fields").at("library").get<std::string>()).get<std::string>();
            auto makeState=[&](bool exchanged){
                auto state=parsed;
                auto patterns=nlohmann::json::parse(library);
                const auto examples=patterns.at("patterns");
                require(examples.size()>1,"Missing source patterns");
                auto early=examples[0].at("tracks").at(0),late=early;
                require(early.at("name")=="KICK","Expected the demo kick track");
                early["notes"]=nlohmann::json::array({{1,0,0}});
                late["notes"]=nlohmann::json::array({{1,2,0}});
                patterns["songs"]=nlohmann::json::array();
                patterns["patterns"]=nlohmann::json::array({examples[0],examples[1]});
                patterns["patterns"][0]["tracks"]=nlohmann::json::array({exchanged?late:early});
                patterns["patterns"][1]["tracks"]=nlohmann::json::array({exchanged?early:late});
                state["fields"]["library"]=nlohmann::json(patterns.dump()).dump();
                const auto data=state.dump();
                std::vector<std::uint8_t> bytes(8);
                for(unsigned index=0;index<8;++index)bytes[index]=std::uint8_t(std::uint64_t(data.size())>>(8*index));
                bytes.insert(bytes.end(),data.begin(),data.end());
                return pluginStateWithAudioConfiguration(encodePluginState(bytes),1);
            };
            Document project;
            project.bpm=120;
            project.clips[0].length=Beat(8);
            auto &channel=project.channels.front();
            channel.kind="clap";channel.asset=pathToUtf8(path);
            seed.reset();
            auto &programs=project.patterns.front().midiControls;
            MidiControlEvent change;
            change.id="ordrumbox-program";change.channelId=channel.id;change.at=Beat(1);
            change.kind=MidiControlKind::ProgramChange;
            programs.push_back(change);
            std::array<std::array<double,8>,4> peaks{};
            for(unsigned slot=0;slot<peaks.size();++slot){
                channel.pluginState=makeState(slot>=2);
                programs.front().controller=slot%2;
                const auto file=output/("ordrumbox-program-"+std::to_string(slot)+".cwv");
                const auto wav=output/("ordrumbox-program-"+std::to_string(slot)+".wav");
                saveProject(project,file);
                const auto restored=loadProject(file);
                require(restored==project,"MIDI Program or library did not survive project save/reopen");
                std::filesystem::remove(wav);
                exportWav(restored,base,wav,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker,0,8);
                const auto pcm=SampleAsset::load(wav).stereo;
                require(pcm.size()==2*8*24000,"orDrumbox WAV length changed");
                for(unsigned beat=0;beat<peaks[slot].size();++beat)
                    for(unsigned sample=beat*48000;sample<(beat+1)*48000;++sample)
                        peaks[slot][beat]=std::max(peaks[slot][beat],std::abs(double(pcm[sample])));
                std::cout<<"slot="<<slot<<" beat peaks";
                for(const auto peak:peaks[slot])std::cout<<' '<<peak;
                std::cout<<std::endl;
            }
            const auto referenceKick=peaks[0][0];
            require(referenceKick>0.1 && std::abs(peaks[1][0]-referenceKick)<1e-6,
                    "Program Change altered sound before its timeline position");
            for(unsigned slot=0;slot<peaks.size();++slot){
                const bool early=slot==0 || slot==3;
                require(std::abs(peaks[slot][early?4:6]-referenceKick)<1e-6 && peaks[slot][early?6:4]<0.01,
                        "Program Change did not select the requested library pattern");
            }
            std::cout<<"PASS orDrumbox Program Change followed both saved pattern mappings in rendered audio\n";return 0;
        }
        if(clapAudioLayoutCase){
            require(fixture.extension()==".clap","CLAP audio layout fixture required");
            app.stop();app.document_=Document{};app.history_=History{};app.channelIndex_=0;
            app.isolatePlugins_=app.isolatePluginsDraft_=test=="clap-audio-layout-isolated";
            const auto path=std::filesystem::absolute(fixture);
            auto seed=makePlugin(path,48000,0,{});
            const auto choices=seed->audioConfigurations();
            const auto stereoIt=std::find_if(choices.begin(),choices.end(),[](const auto &choice){return choice.outputs==1;});
            const auto multiIt=std::find_if(choices.begin(),choices.end(),[](const auto &choice){return choice.outputs==17;});
            require(stereoIt!=choices.end() && multiIt!=choices.end() && seed->outputBusCount()==17,
                    "orDrumbox must advertise one- and 17-output layouts");
            const auto stereo=*stereoIt,multi=*multiIt;
            const auto originalPorts=seed->outputBusInfo();
            auto &channel=app.document_.channels.front();
            channel.kind="clap";channel.asset=pathToUtf8(path);channel.pluginState=capturePluginState(*seed);
            for(const auto &port:originalPorts)channel.pluginOutputIds.push_back(port.id);
            channel.pluginOutputRoutes.assign(originalPorts.size(),-1);
            channel.pluginOutputRoutes.front()=0;channel.pluginOutputRoutes.back()=1;
            const auto original=app.document_;
            app.document_.patterns.front().notes={{newId(),Beat(1,8),Beat(1),
                Pitch{PitchBinding::AbsoluteHz,440*std::exp2((36.-69.)/12.)},1,channel.id}};
            const auto notes=app.document_.patterns;
            seed.reset();
            auto panelFrame=[&](gui::Input input={}){
                clock+=1./30;gui.beginFrame(input,width,height,clock);
                gui::Rect window{10,10,600,880};
                if(gui.beginWindow("clap-audio-layout-settings","CLAP",window)){
                    Form form(gui,{20,40,550,830});app.pluginPanel(form);
                }
                gui.endWindow();gui.endFrame();
            };
            auto panelClick=[&](gui::Vec2 point){
                gui::Input input;input.mouse=point;panelFrame(input);
                input.buttons[0]=true;input.presses[0]=1;input.clickCount[0]=1;panelFrame(input);
                input.buttons[0]=false;input.presses[0]=0;input.clickCount[0]=0;input.releases[0]=1;
                panelFrame(input);panelFrame();
            };
            auto select=[&](const PluginAudioConfiguration &choice){
                panelFrame();panelFrame();
                panelClick(textPoint(localized("Show plugin audio layouts",language)));
                panelClick({220,textPoint(localized("Plugin audio layout",language)).y});
                panelClick(textPoint(choice.name));
                require(app.status_==localized("Plugin audio layout saved.",language),app.status_.c_str());
            };
            auto checkSaved=[&](const PluginAudioConfiguration &choice,const char *fileName){
                const auto file=output/fileName;
                app.saveTo(file);
                const auto reopened=loadProject(file);
                require(reopened.patterns==notes,"Changing audio layout changed the notes");
                const auto &source=reopened.channels.front();
                const auto route=std::find(source.pluginOutputIds.begin(),source.pluginOutputIds.end(),originalPorts.back().id);
                require(route!=source.pluginOutputIds.end() &&
                        source.pluginOutputRoutes[std::size_t(route-source.pluginOutputIds.begin())]==1,
                        "Saved auxiliary output lost its mixer assignment");
                AudioEngine render;
                render.prepare(reopened,base,48000,true,app.pluginWorkerExecutable());
                auto *instance=render.instrument(0);
                require(instance && instance->audioConfiguration()==choice.id && instance->outputBusCount()==choice.outputs,
                        "Saved audio layout did not prepare the selected physical buses");
                std::array<float,512> audio{};float peak=0;
                for(int block=0;block<64;++block){
                    render.process(audio.data(),256);
                    for(float sample:audio)peak=std::max(peak,std::abs(sample));
                    if(render.takePluginProcessingError())throw std::runtime_error(render.processingErrorReason());
                    if(render.takePluginRestartRequest())throw std::runtime_error("Saved layout requested restart at block "+std::to_string(block));
                }
                require(peak>1e-4f,"Saved layout returned silent audio");
                std::cout<<"layout "<<choice.id<<" outputs "<<choice.outputs<<" saved auxiliary mixer=1 peak "<<peak<<'\n';
            };
            select(stereo);
            require(app.document_.channels.front().pluginState!=original.channels.front().pluginState,
                    "Stereo layout selection did not change saved plugin state");
            checkSaved(stereo,"stereo.cwv");
            select(multi);
            checkSaved(multi,"multi.cwv");
            key(gui::Key::Z,gui::ModCtrl);
            checkSaved(stereo,"undo.cwv");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
            checkSaved(multi,"redo.cwv");
            std::cout<<"PASS orDrumbox layout combo, immediate save, reopen, PCM, route retention and Undo/Redo\n";return 0;
        }
        if(test=="plugin-mpe-output" || test=="plugin-mpe-output-isolated" || staleMpeOutput){
            require(fixture.extension()==".clap","MPE fixture required");app.stop();app.document_=Document{};
            app.isolatePlugins_=app.isolatePluginsDraft_=test.ends_with("-isolated");app.channelIndex_=0;
            app.document_.channels[0].kind="clap";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));
            app.document_.patterns[0].notes={{newId(),Beat{},Beat(8),Pitch{PitchBinding::AbsoluteHz,431},1,app.document_.channels[0].id}};app.document_.clips[0].length=Beat(8);
            std::string currentPreset;
            if(staleMpeOutput){
                auto native=makePlugin(std::filesystem::absolute(fixture),48000,0,{});
                const MpeOutputConfig unavailable{false,15,48,true};
                require(!native->configureMpeOutput(unavailable) && native->applyProjectParameter(0,.625),
                        "Stale MPE fixture requires a native-only receiver and a writable preset");
                currentPreset=capturePluginState(*native);
                constexpr std::string_view prefix="cwv-plugin-state:";
                auto snapshot=nlohmann::json::parse(std::string_view(currentPreset).substr(prefix.size()));
                snapshot["version"]=2;
                snapshot["mpeOutput"]=unavailable.packed();
                auto &state=app.document_.channels[0].pluginState;
                state=std::string(prefix)+snapshot.dump();
                const auto layoutState=pluginStateWithAudioConfiguration(state,17);
                const auto stripped=pluginStateWithoutMpeOutput(layoutState);
                const auto layout=nlohmann::json::parse(std::string_view(stripped).substr(prefix.size()));
                require(!pluginMpeOutputState(stripped) && layout.at("version")==3 && layout.at("audioConfiguration")==17 &&
                        layout.at("native")==snapshot.at("native") && layout.at("parameters")==snapshot.at("parameters"),
                        "Removing the previous override damaged a saved layout or preset");
            }
            const auto original=app.document_;
            auto panelFrame=[&](gui::Input input={}){clock+=1./30;gui.beginFrame(input,width,height,clock);gui::Rect window{10,10,600,880};if(gui.beginWindow("mpe-output-settings","MPE",window)){Form form(gui,{20,40,550,830});app.pluginPanel(form);}gui.endWindow();gui.endFrame();};
            auto panelClick=[&](gui::Vec2 point,int count=1){gui::Input input;input.mouse=point;panelFrame(input);input.buttons[0]=true;input.presses[0]=1;input.clickCount[0]=count;panelFrame(input);input.buttons[0]=false;input.presses[0]=0;input.clickCount[0]=0;input.releases[0]=1;panelFrame(input);panelFrame();};
            if(staleMpeOutput){
                panelFrame();panelFrame();
                require(app.mpeDraft_.useMidiMpe,"MPE setting did not expose the old binding");
                panelClick(textPoint(localized("Use MIDI-MPE for notes",language)));
                panelClick(textPoint(localized("Apply MPE output",language)));
                auto repaired=original;repaired.channels[0].pluginState=currentPreset;
                require(app.document_==repaired,"Clearing an unavailable dialect failed or changed the preset");
                key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"MPE recovery Undo failed");
                key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==repaired,"MPE recovery Redo failed");
                app.play();
                require(app.playing_ && app.engine_.instrument(0)->supportsLivePitch() &&
                        app.engine_.instrument(0)->mpeOutputConfiguration()==MpeOutputConfig{},
                        "Clearing the unavailable binding did not restore native note playback");
                app.stop();
                app.saveTo(output/"mpe-recovered.cwv");
                require(loadProject(output/"mpe-recovered.cwv")==repaired,"Saved MPE recovery did not reopen");
                std::cout<<"PASS cleared obsolete explicit MIDI-MPE binding, preserved preset, layout, notes and Undo/Redo\n";
                return 0;
            }
            auto number=[&](const char *label,const char *value){panelClick({220,textPoint(localized(label,language)).y},2);gui::Input input;input.text=value;panelFrame(input);input={};input.keys.push_back({gui::Key::Enter,0,false});panelFrame(input);panelFrame();};
            panelFrame();panelFrame();panelClick({220,textPoint(localized("MPE zone",language)).y});panelClick(textPoint(localized("Upper zone (manager 16)",language)));
            number("MPE member channels","7");number("Bend range (st)","24");
            panelClick(textPoint(localized("Use MIDI-MPE for notes",language)));
            require(app.document_==original && app.mpeDraft_==MpeOutputConfig{true,7,24,true},"MPE draft controls changed document before Apply or lost numeric input");
            panelClick(textPoint(localized("Apply MPE output",language)));const auto edited=app.document_;
            require(pluginMpeOutputState(edited.channels[0].pluginState)==MpeOutputConfig{true,7,24,true} && edited.patterns==original.patterns,"Actual MPE Apply lost config or changed notes");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"MPE config Undo failed");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==edited,"MPE config Redo failed");
            app.play();require(app.playing_ && app.engine_.instrument(0)->mpeOutputConfiguration()==MpeOutputConfig{true,7,24,true},"Play did not prepare saved MPE zone");
            panelFrame();const auto beforePlaying=app.document_;panelClick({220,textPoint(localized("MPE zone",language)).y});require(app.playing_ && app.document_==beforePlaying && app.mpeDraft_==MpeOutputConfig{true,7,24,true},"Disabled MPE controls edited a playing source");app.stop();
            app.saveTo(output/"mpe-output.cwv");require(loadProject(output/"mpe-output.cwv")==app.document_ && pluginMpeOutputState(app.document_.channels[0].pluginState)==MpeOutputConfig{true,7,24,true},"MPE UI save/reopen lost config");
            panelFrame();surface.resize(int(width),int(height));rasterizer.render(surface,gui.drawOrder(),1,gui.theme().desktop);gui::writePng(surface,output/"mpe-output.png");
            std::cout<<"PASS MPE settings UI: actual dialect/zone/numeric controls, staged Apply, Undo/Redo, prepared playback, playing guard and save/reopen\n";return 0;
        }
        if(test=="plugin-sidechain"){
            require(std::filesystem::is_regular_file(fixture),"Missing sidechain fixture");app.isolatePlugins_=true;
            const auto effectId=newId();app.document_.mixer[1].effects.push_back({effectId,pathToUtf8(std::filesystem::absolute(fixture)),{},0,true});
            app.mixerSelection_=1;app.effectsExpanded_.insert(effectId);app.mixerWin_.open=true;app.mixerWin_.rect={250,70,1150,780};gui.bringToFront("mixer");
            const auto notes=app.document_.patterns;frame();frame();app.play();require(app.playing_,"Sidechain UI playback did not start");frame();
            const auto ports=app.engine_.effect(1,0)->inputBusInfo();require(ports.size()==2,"Missing auxiliary input UI metadata");
            const std::vector<PluginInputRoute> expected{{ports[1].stableId?ports[1].id:1u,2,ports[1].stableId}};
            char sourceLabel[64];std::snprintf(sourceLabel,sizeof(sourceLabel),localized("Insert %d",language),2);
            click(textPoint(localized("No send",language)));click(textPoint(sourceLabel));frame();
            require(app.playing_,"Adding a send to an existing SDK input stopped playback");
            require(app.document_.mixer[1].effects[0].inputRoutes==expected,"Actual auxiliary combo did not set stable-ID source");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_.mixer[1].effects[0].inputRoutes.empty(),"Input route undo failed");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_.mixer[1].effects[0].inputRoutes==expected,"Input route redo failed");
            auto withMissing=expected;withMissing.push_back({999,1,true});app.setEffectInputRoutes(1,0,std::move(withMissing));frame();frame();shot("plugin-sidechain-missing");
            click(textPoint(localized("Remove unavailable input sends",language)));
            require(app.document_.mixer[1].effects[0].inputRoutes==expected,"Missing input cleanup removed a valid route");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_.mixer[1].effects[0].inputRoutes.size()==2,"Missing input cleanup undo failed");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_.mixer[1].effects[0].inputRoutes==expected,"Missing input cleanup redo failed");
            require(app.document_.patterns==notes,"Input routing modified notes");
            app.saveTo(output/"plugin-sidechain.cwv");require(loadProject(output/"plugin-sidechain.cwv")==app.document_,"Auxiliary route project roundtrip failed");
            app.play();std::array<float,1024> audio{};for(unsigned block=0;block<12;++block){app.engine_.process(audio.data(),512);frame();std::this_thread::sleep_for(std::chrono::milliseconds(12));require(app.playing_ && !app.pluginFailure_,"Auxiliary routed GUI playback failed");}
            auto *heldEffect=app.engine_.effect(1,0);const auto liveGeneration=app.engine_.playbackGeneration();
            auto settleLiveRoute=[&]{
                for(unsigned pass=0;pass<200;++pass){
                    app.engine_.process(audio.data(),512);frame();
                    require(app.playing_ && !app.pluginFailure_,"Existing auxiliary source edit interrupted playback");
                    if(!app.playbackCompileTicket_ && !app.playbackReady_ && !app.engine_.playbackUpdatePending() && app.preparedDocument_ && *app.preparedDocument_==app.document_)break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                require(!app.playbackCompileTicket_ && !app.playbackReady_ && !app.engine_.playbackUpdatePending(),"Live auxiliary source edit did not settle");
                require(app.engine_.effect(1,0)==heldEffect && app.engine_.playbackGeneration()==liveGeneration,"Auxiliary source UI recreated the plugin or playback graph");
            };
            char nextSourceLabel[64];std::snprintf(nextSourceLabel,sizeof(nextSourceLabel),localized("Insert %d",language),3);
            click(textPoint(sourceLabel));click(textPoint(nextSourceLabel));
            require(app.playing_ && app.document_.mixer[1].effects[0].inputRoutes[0].source==3,"Actual auxiliary source combo stopped playback or lost its selection");
            settleLiveRoute();
            key(gui::Key::Z,gui::ModCtrl);settleLiveRoute();require(app.document_.mixer[1].effects[0].inputRoutes==expected,"Live auxiliary source undo failed");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settleLiveRoute();require(app.document_.mixer[1].effects[0].inputRoutes[0].source==3,"Live auxiliary source redo failed");
            click(textPoint(nextSourceLabel));click(textPoint(localized("No send",language)));settleLiveRoute();
            require(app.document_.mixer[1].effects[0].inputRoutes.empty(),"Actual no-send combo did not remove the live send");
            key(gui::Key::Z,gui::ModCtrl);settleLiveRoute();require(app.document_.mixer[1].effects[0].inputRoutes[0].source==3,"Live send removal undo failed");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settleLiveRoute();require(app.document_.mixer[1].effects[0].inputRoutes.empty(),"Live send removal redo failed");
            click(textPoint(localized("No send",language)));click(textPoint(sourceLabel));settleLiveRoute();
            require(app.document_.mixer[1].effects[0].inputRoutes==expected,"Re-adding the live send lost its port/source mapping");
            require(app.document_.patterns==notes,"Live auxiliary source editing changed notes");
            app.saveTo(output/"plugin-sidechain-live.cwv");require(loadProject(output/"plugin-sidechain-live.cwv")==app.document_,"Live auxiliary source save roundtrip failed");
            const auto heldSource=app.engine_.instrument(0);const auto heldPdc=app.engine_.latencyFrames();
            auto togglePreparedEffect=[&]{
                const auto label=textPoint(pathToUtf8(fixture.stem()));std::optional<gui::Vec2> toggle;
                for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
                    if(cmd.type==gui::DrawCmd::RoundGradient && cmd.rect.h==24 && cmd.rect.w>100 && cmd.rect.contains(label))toggle=gui::Vec2{cmd.rect.x-15,cmd.rect.cy()};
                require(toggle.has_value(),"Effect enable checkbox geometry not found");click(*toggle);
            };
            auto settleBypass=[&]{const auto at=app.engine_.position();settleLiveRoute();require(app.engine_.instrument(0)==heldSource && app.engine_.latencyFrames()==heldPdc && app.engine_.position()>at,"Effect bypass replaced source/PDC or stopped musical time");};
            togglePreparedEffect();require(!app.document_.mixer[1].effects[0].enabled,"Actual effect checkbox did not bypass");settleBypass();
            key(gui::Key::Z,gui::ModCtrl);require(app.document_.mixer[1].effects[0].enabled,"Effect bypass undo failed");settleBypass();
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(!app.document_.mixer[1].effects[0].enabled,"Effect bypass redo failed");settleBypass();
            togglePreparedEffect();require(app.document_.mixer[1].effects[0].enabled,"Actual checkbox did not restore prepared effect");settleBypass();
            togglePreparedEffect();require(!app.document_.mixer[1].effects[0].enabled,"Actual checkbox final bypass failed");settleBypass();
            app.saveTo(output/"plugin-bypass-live.cwv");require(loadProject(output/"plugin-bypass-live.cwv")==app.document_,"Live plugin bypass save roundtrip failed");shot("plugin-bypass-live");
            app.stop();app.engine_.releasePrepared();app.preparedDocument_.reset();app.enginePreviewing_=false;app.play();
            require(app.playing_ && !app.engine_.effect(1,0),"Cold bypass unexpectedly prepared an effect");
            key(gui::Key::Z,gui::ModCtrl);require(!app.playing_ && app.document_.mixer[1].effects[0].enabled,"Cold enable undo did not stop for resource preparation");
            app.play();require(app.playing_ && app.engine_.effect(1,0),"Play did not prepare cold enabled effect");
            std::cout<<"PASS effect bypass UI: actual off/on checkbox, undo/redo, stable source/effect/PDC/time, save/reopen and cold-enable stop/replay\n";
            app.stop();
            if(ports[1].stableId){
                // Load an old project whose sidechain used a port index.
                app.document_.mixer[1].effects[0].inputRoutes={{1,2,false}};
                app.preparedDocument_.reset();app.play();app.stop();
                app.engine_.captureStates(app.document_,true);
                require(app.document_.mixer[1].effects[0].inputRoutes==expected,"Restart snapshot did not preserve the legacy sidechain's port identity");
                app.document_.mixer[1].effects[0].inputRoutes={{1,3,false}};
                app.engine_.captureStates(app.document_,true);
                require(app.document_.mixer[1].effects[0].inputRoutes==std::vector<PluginInputRoute>{{ports[1].id,3,true}},
                        "Staged sidechain source change left an ordinal route behind");
                app.document_.mixer[1].effects[0].inputRoutes={{31,2,false}};
                const auto unavailable=app.document_;
                bool refused=false;
                try{app.engine_.captureStates(app.document_,true);}
                catch(const std::exception &e){refused=std::string_view(e.what()).find("unavailable sidechain")!=std::string_view::npos;}
                require(refused && app.document_==unavailable,"Unsafe restart changed or rebound an unavailable legacy sidechain");
                app.engine_.captureStates(app.document_);
                require(app.document_.mixer[1].effects[0].inputRoutes==unavailable.mixer[1].effects[0].inputRoutes,"Normal Save discarded the unavailable route");
                app.document_.mixer[1].effects[0].inputRoutes=expected;
            }
            shot("plugin-sidechain");
            app.stop();
            auto &sourceChannel=app.document_.channels[0];
            sourceChannel.kind=fixture.extension()==".clap"?"clap":"vst3";
            sourceChannel.asset=pathToUtf8(std::filesystem::absolute(fixture));
            sourceChannel.mixer=0;
            app.channelIndex_=0;
            app.setPlaybackCursor(0);
            app.play();
            const auto *source=app.engine_.instrument(0);
            const auto sourceGeneration=app.engine_.playbackGeneration();
            const auto sourceLatency=app.engine_.latencyFrames();
            auto outputPanel=[&](gui::Input input={}){
                clock+=1./30;gui.beginFrame(input,width,height,clock);
                gui::Rect window{10,10,600,700};
                if(gui.beginWindow("output-routing-settings","Output routing",window)){
                    Form form(gui,{20,40,550,640});app.pluginPanel(form);
                }
                gui.endWindow();gui.endFrame();
            };
            for(const bool separate:{true,false}){
                outputPanel();outputPanel();
                const auto point=textPoint(localized("Separate plugin outputs",language));
                gui::Input input;input.mouse=point;input.buttons[0]=true;input.presses[0]=1;outputPanel(input);
                input.buttons[0]=false;input.presses[0]=0;input.releases[0]=1;outputPanel(input);
                require(!app.document_.channels[0].pluginOutputRoutes.empty()==separate,"Output mode checkbox did not edit the document");
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(4);
                do{
                    app.engine_.process(audio.data(),128);
                    frame();
                    require(app.playing_ && !app.pluginFailure_ && app.engine_.instrument(0)==source &&
                        app.engine_.playbackGeneration()==sourceGeneration && app.engine_.latencyFrames()==sourceLatency,
                        "Output mode checkbox interrupted playback");
                    if(app.preparedDocument_ && *app.preparedDocument_==app.document_ && !app.engine_.playbackUpdatePending())break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }while(std::chrono::steady_clock::now()<deadline);
                require(app.preparedDocument_ && *app.preparedDocument_==app.document_ && !app.engine_.playbackUpdatePending(),
                        "Output mode checkbox update did not reach the audio engine");
            }
            app.stop();
            std::cout<<"PASS auxiliary input and live separate output UI: routing, stable instances, undo/redo, save and playback\n";return 0;
        }
        if(test=="plugin-restart" || test=="plugin-restart-layout" || test=="plugin-restart-latency") {
            const bool layoutRestart=test=="plugin-restart-layout";
            const bool latencyRestart=test=="plugin-restart-latency";
            const bool onlineLatencyRestart=vst3Restart || latencyRestart;
            const bool largeHistoryRestart=vst3Restart && !deviceRestart && !simultaneousRestart &&
                std::getenv("CENTWEAVE_TEST_VST3_HISTORY_GROWTH");
            const auto *sourceSwapOrder=std::getenv("CENTWEAVE_TEST_SOURCE_SWAP_RESTART");
            const bool sourceSwapRestart=vst3Restart && !deviceRestart && !simultaneousRestart && sourceSwapOrder;
            const auto swapOrder=sourceSwapRestart?std::string_view(sourceSwapOrder):std::string_view{};
            const bool supersededRestart=swapOrder.starts_with("same-");
            const bool pluginToPluginSwap=swapOrder.starts_with("same-clap-");
            const bool restartDuringSourceCompile=swapOrder.ends_with("compiling");
            const bool timedSourceSwap=swapOrder.starts_with("timed-");
            const bool cancelBoundarySameSourceSwap=swapOrder=="boundary-same-cancel";
            const bool boundarySameSourceSwap=swapOrder=="boundary-same" || cancelBoundarySameSourceSwap;
            const bool boundaryHardManual=swapOrder.starts_with("boundary-hard-manual");
            const bool boundaryHardManualReference=boundaryHardManual && swapOrder.ends_with("-reference");
            const bool boundaryHardManualDevice=boundaryHardManual && swapOrder.find("-device")!=std::string_view::npos;
            const bool boundaryHardManualDrag=swapOrder.starts_with("boundary-hard-manual-drag");
            const bool boundaryHardManualMulti=swapOrder.starts_with("boundary-hard-manual-drag-multi-device");
            const bool boundaryHardManualPrepublication=boundaryHardManualMulti &&
                swapOrder.find("-prepublication")!=std::string_view::npos;
            const bool boundaryHardManualRepeatGesture=boundaryHardManualMulti &&
                swapOrder.find("-repeat-gesture")!=std::string_view::npos;
            const bool boundaryHardManualLate=swapOrder.starts_with("boundary-hard-manual-drag-device-late");
            const bool boundaryHardManualTailCancel=swapOrder=="boundary-hard-manual-drag-device-late-cancel";
            const bool unprotectedManualDevice=nativeRestart && boundaryHardManualDevice &&
                swapOrder.find("-unprotected")!=std::string_view::npos;
            const bool boundaryOtherHardExtra=swapOrder.starts_with("boundary-other-hard-extra");
            const bool boundaryOtherHardMulti=swapOrder.starts_with("boundary-other-hard-multi") ||
                swapOrder.starts_with("boundary-other-hard-extra-multi");
            const bool boundaryOtherHardDevice=swapOrder.starts_with("boundary-other-hard") &&
                swapOrder.find("-device")!=std::string_view::npos;
            const bool boundaryOtherHard=swapOrder.starts_with("boundary-other-hard");
            const bool boundaryOtherHardReference=boundaryOtherHard && swapOrder.ends_with("-reference");
            const bool boundaryHardDeviceReference=swapOrder=="boundary-hard-device-reference" ||
                (boundaryOtherHardDevice && boundaryOtherHardReference);
            const bool boundaryHardDevice=boundaryOtherHardDevice || boundaryHardDeviceReference || boundaryHardManualDevice ||
                swapOrder=="boundary-hard-device";
            const bool boundaryHardReference=boundaryOtherHardReference || boundaryHardDeviceReference ||
                boundaryHardManualReference || swapOrder=="boundary-hard-pcm-reference";
            const bool boundaryHardPcm=boundaryOtherHard || boundaryHardDevice || boundaryHardManual ||
                boundaryHardReference || swapOrder=="boundary-hard-pcm";
            const bool boundaryHardRestart=swapOrder=="boundary-hard" || boundaryHardPcm;
            const bool tempoRestart=swapOrder.starts_with("tempo-");
            const bool queuedTempoRestart=swapOrder=="tempo-queued" || swapOrder=="tempo-mixed";
            const bool boundaryMixedRestart=swapOrder=="boundary-mixed" || swapOrder=="tempo-mixed";
            const bool boundaryInsertRestart=swapOrder=="boundary-insert" || boundaryMixedRestart;
            const bool boundarySourceSwap=swapOrder=="boundary" || boundarySameSourceSwap || boundaryInsertRestart ||
                boundaryHardRestart || tempoRestart;
#ifdef _WIN32
            if(boundaryHardRestart){
                require(!boundaryHardManualRepeatGesture || !nativeRestart,
                        "The two gesture restart probe needs isolated MIDI receivers");
                require(loopCoverSignal.arm(nativeRestart || boundaryOtherHard || boundaryHardManualDevice,
                                            (boundaryHardManualMulti || boundaryHardManualTailCancel) && !nativeRestart,
                                            boundaryHardManualRepeatGesture,
                                            !boundaryHardReference),"Could not arm a hard same-track restart");
                if((boundaryOtherHard || boundaryHardManualDevice) && !nativeRestart)
                    InterlockedExchange(loopCoverSignal.owner,-1); // The first playing worker claims this signal.
                else if(loopCoverSignal.owner && !boundaryHardDevice)
                    InterlockedExchange(loopCoverSignal.owner,static_cast<LONG>(GetCurrentThreadId()));
                // The waiting loop pool starts at zero. Keep it from taking a
                // signal for the active mid-loop receiver.
                loopCoverSignal.clearMidiChannel=SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",L"11")!=0;
                require(loopCoverSignal.clearMidiChannel &&
                        SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_MIN_FRAME",
                            boundaryHardManualDevice && !nativeRestart?L"4096":L"20000"),
                        "Could not scope the restart signal to the playing receiver and position");
            }
#endif
            const bool cancelTimedSourceSwap=swapOrder=="timed-cancel";
            const bool retimeSourceSwap=swapOrder=="timed-retry";
            const bool ordinaryTouch=vst3Restart && !deviceRestart && !simultaneousRestart &&
                std::getenv("CENTWEAVE_TEST_RESTART_TOUCH");
            require(std::filesystem::is_regular_file(fixture),"Missing restart plugin fixture");
            app.isolatePlugins_=!nativeRestart;
            app.document_.channels[0].kind=vst3Restart?"vst3":"clap";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));
            if(layoutRestart){
                if(nativeRestart)app.document_.channels[0].pluginOutputRoutes={-1,2};
                else {app.document_.channels[0].pluginOutputIds={101,199};app.document_.channels[0].pluginOutputRoutes={2,3};}
                // An unchanged effect with an unavailable legacy send must
                // not block a different plugin from rebuilding its outputs.
                auto seed=makePlugin(fixture,48000,0,{});
                seed->setParameter(0,.25);
                app.document_.mixer[3].muted=true;
                app.document_.mixer[3].effects.push_back({newId(),pathToUtf8(std::filesystem::absolute(fixture)),
                    capturePluginState(*seed),0,true,{{31,2,false}}});
            }
            if(vst3Restart)app.document_.channels[0].pluginOutputRoutes={2,3,-1};
            std::filesystem::path swapAsset;
            std::string incomingClapState;
            if(sourceSwapRestart){
                app.loop_=false;
                app.metronome_=false;
                auto seed=makePlugin(fixture,48000,0,{});
                seed->setParameter(1002,.75);
                app.document_.channels[0].pluginState=capturePluginState(*seed);
                Channel piano;
                piano.id=newId();
                if(pluginToPluginSwap){
                    swapAsset=std::filesystem::absolute(fixture.parent_path()/"CentweaveLatencyRestartSynth.clap");
                    require(std::filesystem::is_regular_file(swapAsset),"Missing CLAP replacement fixture");
                    auto next=makePlugin(swapAsset,48000,0,{});
                    next->setParameter(0,.75); // Requests a new 128-frame activation on its first audio block.
                    incomingClapState=capturePluginState(*next);
                }else if(boundaryHardRestart){
                    if(boundaryHardPcm){
                        // A phase-identifying ramp with audible CC7 and preset
                        // gains distinguishes adjacent samples and loop starts.
                        if(!boundaryOtherHardExtra){
                            seed->setParameter(1007,.96875);
                            seed->setParameter(1008,.4375);
                        }
                        app.document_.channels[0].muted=!boundaryOtherHard;
                        app.document_.masterGain=1;
                    }
                    if(boundaryOtherHard){
                        auto &other=app.document_.channels[0];
                        other.pluginOutputRoutes={2,-1,-1};
                        other.pluginState=capturePluginState(*seed);
                        other.pan=-1;
                        swapAsset=std::filesystem::absolute(fixture.parent_path()/"Centweave-program-voice-32.clap");
                        auto next=makePlugin(swapAsset,48000,0,{});
                        piano.kind="clap";piano.asset=pathToUtf8(swapAsset);piano.pan=1;
                        next->setParameter(0,.6);
                        piano.pluginState=capturePluginState(*next);
                        next->setParameter(0,.3);
                        incomingClapState=capturePluginState(*next);
                    }else{
                        swapAsset=std::filesystem::absolute(fixture);
                        piano.kind="vst3";piano.asset=pathToUtf8(swapAsset);
                        piano.pluginOutputRoutes=boundaryHardManualMulti?std::vector<int>{1,2,3}:std::vector<int>{1,-1,-1};
                        if(boundaryHardManualMulti)seed->setParameter(1015,.53125);
                        piano.pluginState=capturePluginState(*seed);
                        seed->setParameter(1012,.25);
                        incomingClapState=capturePluginState(*seed);
                    }
                    app.loop_=true;
                    app.document_.loopRange=true;app.document_.loopEnd=Beat(2);
                    app.protectDirectVst3Playback_=nativeRestart && !unprotectedManualDevice;
                    if(app.protectDirectVst3Playback_)app.directVst3ProtectionFrames_=4096;
                }else if(boundarySourceSwap){
                    swapAsset=std::filesystem::absolute(fixture.parent_path()/"Centweave-program-voice-32.clap");
                    require(std::filesystem::is_regular_file(swapAsset),"Missing prepared CLAP fixture");
                    auto next=makePlugin(swapAsset,48000,0,{});
                    next->setParameter(0,.6);
                    piano.kind="clap";
                    const auto outgoing=boundarySameSourceSwap?
                        std::filesystem::absolute(fixture.parent_path()/"Centweave-program-callback.clap"):swapAsset;
                    require(std::filesystem::is_regular_file(outgoing),"Missing outgoing CLAP fixture");
                    piano.asset=pathToUtf8(outgoing);
                    if(boundarySameSourceSwap){
                        auto retiring=makePlugin(outgoing,48000,0,{});
                        retiring->setParameter(0,.6);
                        piano.pluginState=capturePluginState(*retiring);
                    }else piano.pluginState=capturePluginState(*next);
                    next->setParameter(0,.3);
                    incomingClapState=capturePluginState(*next);
                    app.loop_=!tempoRestart;
                    app.document_.loopRange=true;
                    app.document_.loopEnd=Beat(2);
                    if(boundaryInsertRestart){
                        PluginSlot insert;
                        insert.id=newId();
                        insert.asset=pathToUtf8(std::filesystem::absolute(fixture));
                        insert.state=app.document_.channels[0].pluginState;
                        insert.inputRoutes={{1,1,false}};
                        app.document_.mixer[2].effects.push_back(std::move(insert));
                    }
                }else{
                    swapAsset=std::filesystem::absolute(output/"restart-swap-piano.sf2");
                    std::filesystem::copy_file(base/pathFromUtf8(piano.asset),swapAsset,
                                               std::filesystem::copy_options::overwrite_existing);
                }
                app.document_.channels.push_back(piano);
                if(supersededRestart)app.document_.patterns.front().notes.clear();
                else app.document_.patterns.front().notes={{newId(),Beat{},Beat(8),
                    Pitch{PitchBinding::AbsoluteHz,440},.8,app.document_.channels[0].id}};
                app.document_.clips.front().length=Beat(8);
                if(boundarySourceSwap){
                    auto &pattern=app.document_.patterns.front();
                    pattern.notes.push_back({newId(),Beat{},Beat(3),Pitch{PitchBinding::AbsoluteHz,434.21},.8,piano.id});
                    const unsigned midiChannel=boundaryOtherHard || boundarySameSourceSwap?2u:boundaryHardRestart?11u:0u;
                    pattern.notes.back().midiChannel=midiChannel;
                    pattern.midiControls={{newId(),Beat{},piano.id,midiChannel,7,32,false},
                        {newId(),Beat(1),piano.id,midiChannel,7,127,false}};
                    // Only the outgoing callback fixture requests a restart
                    // when the loop's raw CC1 reaches its active receiver.
                    if(boundarySameSourceSwap)pattern.midiControls.push_back({newId(),Beat(3,2),piano.id,midiChannel,1,110,false});
                    if(boundaryHardRestart)pattern.midiControls.insert(pattern.midiControls.begin()+1,
                        {newId(),Beat(1,32),piano.id,midiChannel,66,127,false});
                    if(boundaryHardManualMulti){
                        auto healthy=pattern.notes.back();
                        healthy.id=newId();healthy.midiChannel=6;healthy.velocity=.35;
                        healthy.duration=Beat(6,5);
                        pattern.notes.push_back(healthy);
                        pattern.midiControls.push_back({newId(),Beat{},piano.id,6,7,82,false});
                        pattern.midiControls.push_back({newId(),Beat(9,10),piano.id,6,7,48,false});
                        std::ranges::stable_sort(pattern.midiControls,{},[](const auto &event){return event.at.value();});
                        const auto score=compilePlayback(app.document_,48000);
                        require(std::ranges::count_if(score.pluginProgramReceivers,
                            [](const auto &receiver){return receiver.channel==1;})==2,
                            "The waiting-control fixture needs two independent receivers on the replaced track");
                    }
                    if(tempoRestart){
                        app.document_.bpm=120;
                        app.document_.tempo={{newId(),Beat(7),120,false}};
                        app.document_.clips.front().length=Beat(10);
                        pattern.notes.back().duration=Beat(9);
                        pattern.midiControls.back().at=Beat(15,2);
                    }
                    if(boundaryOtherHard){
                        auto &otherNote=pattern.notes.front();
                        otherNote.midiChannel=11;
                        pattern.midiControls.insert(pattern.midiControls.begin()+1,
                            {newId(),Beat{},otherNote.channelId,11,7,57,false});
                        pattern.midiControls.insert(pattern.midiControls.begin()+3,
                            {newId(),Beat(1,32),otherNote.channelId,11,66,127,false});
                        pattern.midiControls.push_back({newId(),Beat(1),otherNote.channelId,11,7,101,false});
                        if(boundaryOtherHardMulti){
                            auto healthy=otherNote;
                            healthy.id=newId();
                            healthy.midiChannel=6;
                            healthy.velocity=.35;
                            pattern.notes.push_back(healthy);
                            pattern.midiControls.push_back({newId(),Beat{},healthy.channelId,6,7,82,false});
                            pattern.midiControls.push_back({newId(),Beat(15,8),healthy.channelId,6,7,48,false});
                            std::ranges::stable_sort(pattern.midiControls,{},[](const auto &event){return event.at.value();});
                            const auto score=compilePlayback(app.document_,48000);
                            require(std::ranges::count_if(score.pluginProgramReceivers,
                                [](const auto &receiver){return receiver.channel==0;})==2,
                                "Late restart fixture did not create two VST3 playback receivers");
                        }
                    }
                }
                if(timedSourceSwap){
                    auto &pattern=app.document_.patterns.front();
                    Note held{newId(),Beat{},Beat(1,4),Pitch{PitchBinding::AbsoluteHz,434.21},.8,piano.id};
                    held.midiChannel=2;
                    pattern.notes.push_back(held);
                    pattern.midiControls={{newId(),Beat{},piano.id,2,7,84,false},
                        {newId(),Beat{},piano.id,2,64,127,false},
                        {newId(),Beat(3,4),piano.id,2,64,0,false}};
                }
            }
            if(largeHistoryRestart){
                app.loop_=false;
                auto seed=makePlugin(fixture,48000,0,{});
                seed->setParameter(1002,.75);
                app.document_.channels[0].pluginState=capturePluginState(*seed);
            }
            app.document_.bpm=99;
            if(ordinaryTouch){
                app.loop_=false;
                auto &track=app.document_.channels.front();
                auto seed=makePlugin(fixture,48000,0,{});
                seed->setParameter(1002,.75);
                seed->setParameter(1006,.6875);
                track.pluginState=capturePluginState(*seed);
                track.pluginOutputRoutes={0,-1,-1};
                app.document_.patterns.front().notes={{newId(),Beat{},Beat(8),Pitch{PitchBinding::AbsoluteHz,440},.8,track.id}};
                app.document_.clips.front().length=Beat(8);
                app.document_.automation.push_back({newId(),track.id,"plugin:1011",true,true,{{newId(),Beat{},.2}}});
            }
            const bool retirementBurst=simultaneousDevice && !mixedDevice &&
                std::getenv("CENTWEAVE_TEST_DEVICE_RETIREMENT_BURST");
            const bool burstPcm=retirementBurst && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_PCM");
            const bool burstHeld=retirementBurst && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_HOLD");
            const bool burstLowerLatency=burstPcm && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_LOWER_LATENCY");
            const bool opposingBurstLatency=burstPcm && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_OPPOSING_LATENCY");
            const unsigned oldBurstLatency=(burstLowerLatency || opposingBurstLatency)?128u:64u;
            auto directBurstPdc=directVst3PlaybackProtectionFrames;
            const auto *protectionSetting=burstPcm && nativeRestart?
                std::getenv("CENTWEAVE_TEST_DEVICE_BURST_DIRECT_PROTECTED"):nullptr;
            const bool protectedDirectBurst=protectionSetting!=nullptr;
            const auto *reserveSetting=burstPcm && nativeRestart && !protectedDirectBurst?
                std::getenv("CENTWEAVE_TEST_DEVICE_BURST_DIRECT_PDC"):nullptr;
            const bool reservedDirectBurst=protectedDirectBurst || reserveSetting;
            if(protectedDirectBurst && std::string_view(protectionSetting)=="3072")
                directBurstPdc=directVst3PlaybackProtectionShortFrames;
            if(reserveSetting){
                char *end=nullptr;
                const auto frames=std::strtoul(reserveSetting,&end,10);
                if(end!=reserveSetting && !*end && frames>=256 && frames<=directVst3PlaybackProtectionFrames)
                    directBurstPdc=unsigned(frames);
            }
            const auto *mixedPaddingSetting=reserveSetting?
                std::getenv("CENTWEAVE_TEST_DEVICE_BURST_DIRECT_MIXED_PADDING"):nullptr;
            const std::string_view mixedPadding=mixedPaddingSetting?mixedPaddingSetting:"";
            require(mixedPadding.empty() || mixedPadding=="first" || mixedPadding=="companion",
                    "Mixed direct padding requires 'first' or 'companion'");
            const bool singlePdcRestart=retirementBurst && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_SINGLE_RESTART");
            require(!singlePdcRestart || !mixedPadding.empty(),
                    "Single direct restart requires a full-budget track in the mixed padding fixture");
            const auto fullPaddingTrack=mixedPadding=="first"?0u:mixedPadding=="companion"?1u:4u;
            const auto oldBurstTrackLatency=[&](std::size_t track){
                if(track==fullPaddingTrack)return directBurstPdc;
                const bool lowers=opposingBurstLatency?track%2==0:burstLowerLatency;
                return lowers?128u:64u;
            };
            const auto newBurstTrackLatency=[&](std::size_t track){
                return oldBurstTrackLatency(track)==64?128u:64u;
            };
            const bool lateBridgeBurst=burstPcm && !nativeRestart && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_LATE_BRIDGE");
            const bool quickDirectBurst=burstPcm && nativeRestart && !reservedDirectBurst &&
                std::getenv("CENTWEAVE_TEST_DEVICE_BURST_DIRECT_QUICK_PRIME");
            const bool nativeRetirementOrder=quickDirectBurst &&
                std::getenv("CENTWEAVE_TEST_DEVICE_BURST_DIRECT_RETIRE_ORDER");
            require(!nativeRetirementOrder || std::getenv("CENTWEAVE_TEST_VST3_SLOW_RESTART_EXIT"),
                    "Direct retirement order requires the existing slow SDK termination fixture");
            const auto *missSetting=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_MISS_PUBLICATION");
            const unsigned missPublishedBurst=burstPcm && (!nativeRestart || quickDirectBurst) && missSetting?
                (std::string_view(missSetting)=="3"?3u:std::string_view(missSetting)=="2"?2u:1u):0u;
            const bool lateDirectRetry=quickDirectBurst && missPublishedBurst==1 &&
                std::getenv("CENTWEAVE_TEST_DEVICE_BURST_MISS_LATE_SERVICE");
            const auto *latePublication=(quickDirectBurst || singlePdcRestart)?
                std::getenv("CENTWEAVE_TEST_DEVICE_BURST_MISS_BEFORE_PUBLICATION"):nullptr;
            const auto latePublicationFrames=!latePublication?0u:
                std::string_view(latePublication)=="overflow"?4352u:128u;
            require(!singlePdcRestart || latePublicationFrames<=128,
                    "The single direct source probe expects a bounded publication miss");
            const bool requirePrimedBurst=reservedDirectBurst || lateBridgeBurst || (missPublishedBurst && !quickDirectBurst) ||
                (retirementBurst && !nativeRestart && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_EXPECT_WARM"));
            const bool burstControls=burstPcm && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_CONTROLS");
            const bool burstLoop=burstPcm && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_LOOP");
            const bool burstLaterLoop=burstLoop && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_LATER_LOOP");
            const bool burstShortLoop=burstLoop && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_SHORT_LOOP");
            const bool strictBurst=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_REQUIRE_CONTINUITY")!=nullptr;
            require(!strictBurst || (burstPcm && nativeRestart && opposingBurstLatency && burstControls &&
                    (!reservedDirectBurst || protectedDirectBurst) && (!burstLoop || burstShortLoop) &&
                    !missPublishedBurst && !latePublicationFrames),
                    "Strict four-track continuity requires opposing VST3 latency, CC7 and Read, with linear or short-loop playback");
            const bool shadowBurst=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_SHADOW")!=nullptr;
            const bool autonomousBurst=shadowBurst || std::getenv("CENTWEAVE_TEST_DEVICE_BURST_AUTONOMOUS_LATENCY")!=nullptr;
            require(!autonomousBurst || (strictBurst && !reservedDirectBurst && (!burstLoop || burstShortLoop)),
                    "Four-track autonomous latency restart needs linear or 768-frame continuity with protection off");
            const bool burstSeek=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_SEEK")!=nullptr;
            require(!burstSeek || autonomousBurst,"The four-track seek requires autonomous continuity");
            const bool lateBurst=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_LATE")!=nullptr;
            require(!lateBurst || (autonomousBurst && !burstLoop),
                    "The four-track late trigger requires linear autonomous continuity");
            const bool ringBurst=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_RING")!=nullptr;
            require(!ringBurst || (autonomousBurst && !lateBurst),
                    "The four-track ring trigger requires its own autonomous continuity run");
            const bool replayBurst=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_REPLAY")!=nullptr;
            require(!replayBurst || autonomousBurst,
                    "The four-track replay requires autonomous continuity");
            const bool repeatBurst=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_REPEAT")!=nullptr;
            const bool repeatTopology=repeatBurst && std::getenv("CENTWEAVE_TEST_DEVICE_BURST_REPEAT_TOPOLOGY");
            require(!repeatBurst || autonomousBurst,
                    "Repeated four-track restart requires autonomous continuity");
            const bool delayedBurst=lateBurst || ringBurst;
            const bool useBurstReference=burstSeek || delayedBurst || replayBurst || repeatBurst;
            constexpr double burstSeekBeat=.125;
            const auto burstOrigin=burstSeek?3000u:0u;
            constexpr unsigned originalShadowFrames=24000,lateTriggerFrames=25600;
            constexpr unsigned ringFrames=96000,ringTriggerFrames=200000,ringCaptureFrames=262144;
            const auto delayedTriggerFloor=burstOrigin+(ringBurst?ringTriggerFrames:lateTriggerFrames);
            constexpr unsigned burstChaseFrame=1500,burstChaseCc=96;
            constexpr double burstChaseRead=.5;
            constexpr unsigned replayEditParameter=1008,replayFirstPassFrames=1024;
            constexpr double replayEditValue=.25;
            const unsigned burstLoopStart=burstShortLoop?6528u:4096u,burstLoopEnd=7296,burstLoopSpan=burstLoopEnd-burstLoopStart;
            const auto autonomousBurstHoldFrames=repeatBurst?1280u:1024u;
            constexpr std::array<std::pair<unsigned,unsigned>,9> linearBurstCc{{
                {0,64},{6848,116},{7424,48},{7456,88},{7680,96},{7936,56},{7968,80},{8192,104},{8448,72}}};
            constexpr std::array<std::pair<unsigned,double>,9> linearBurstAutomation{{
                {0,.25},{6973,.625},{7424,.375},{7456,.5},{7680,.75},{7936,.5},{7968,.625},{8192,.875},{8448,.25}}};
            const std::array<std::pair<unsigned,unsigned>,9> delayedBurstCc{{
                {0,64},{delayedTriggerFloor-1472,116},{delayedTriggerFloor-448,48},
                {delayedTriggerFloor+384,88},{delayedTriggerFloor+896,96},{delayedTriggerFloor+1408,56},
                {delayedTriggerFloor+1920,104},{delayedTriggerFloor+2816,72},{delayedTriggerFloor+4352,96}}};
            const std::array<std::pair<unsigned,double>,9> delayedBurstAutomation{{
                {0,.25},{delayedTriggerFloor-1312,.625},{delayedTriggerFloor-320,.375},
                {delayedTriggerFloor+480,.5},{delayedTriggerFloor+1024,.75},{delayedTriggerFloor+1536,.5},
                {delayedTriggerFloor+2048,.625},{delayedTriggerFloor+2944,.875},{delayedTriggerFloor+4480,.25}}};
            const auto delayedBurstThrough=delayedBurst && !burstLoop?
                delayedBurstAutomation.back().first+oldBurstLatency+512:0u;
            const std::array<std::pair<unsigned,unsigned>,5> loopBurstCc{{
                {0,64},{burstLoopStart,112},{6848,116},{7000,76},{burstLoopEnd-1,48}}};
            const std::array<std::pair<unsigned,double>,4> loopBurstAutomation{{
                {0,.25},{burstLoopStart,.75},{6973,.625},{burstLoopEnd-1,.375}}};
            constexpr std::array<std::pair<unsigned,unsigned>,6> retryBurstCc{{
                {0,64},{5280,80},{5504,96},{5760,112},{6240,72},{6848,116}}};
            constexpr std::array<std::pair<unsigned,double>,6> retryBurstAutomation{{
                {0,.25},{5365,.625},{5573,.375},{5888,.75},{6305,.5},{6973,.625}}};
            const auto burstCc=burstLoop?std::span<const std::pair<unsigned,unsigned>>(loopBurstCc):
                lateDirectRetry?std::span<const std::pair<unsigned,unsigned>>(retryBurstCc):
                delayedBurst?std::span<const std::pair<unsigned,unsigned>>(delayedBurstCc):
                                std::span<const std::pair<unsigned,unsigned>>(linearBurstCc);
            const auto burstAutomation=burstLoop?std::span<const std::pair<unsigned,double>>(loopBurstAutomation):
                lateDirectRetry?std::span<const std::pair<unsigned,double>>(retryBurstAutomation):
                delayedBurst?std::span<const std::pair<unsigned,double>>(delayedBurstAutomation):
                                std::span<const std::pair<unsigned,double>>(linearBurstAutomation);
            const bool deviceSampleClock=simultaneousDevice && !mixedDevice &&
                (burstPcm || std::getenv("CENTWEAVE_TEST_DEVICE_SAMPLE_CLOCK"));
            if(simultaneousRestart){
                app.loop_=false;
                app.document_.channels[0].pluginOutputRoutes={-1,2,-1};
                std::string secondLatencyState,thirdLatencyState,fourthLatencyState;
                if(simultaneousDevice){
                    const auto latencyState=[&](unsigned latency,unsigned track){
                        auto seed=makePlugin(fixture,48000,0,{});
                        seed->setParameter(1002,latency==128?.25:.75);
                        if(latency>128)seed->setParameter(1015,.9921875);
                        if(latency==128 || (repeatBurst && !repeatTopology))
                            seed->setParameter(1006,.6875); // Keep the same ports at both latencies.
                        if(repeatBurst){
                            const auto tag=double(track+1)/16.;
                            require(seed->applyProjectParameter(1013,tag)==tag,"Could not tag a repeated latency source");
                        }
                        if(deviceSampleClock){
                            // This fixture emits its SDK timeline as PCM on
                            // the main port, including after a rebuild.
                            seed->setParameter(1007,.96875);
                            if(burstControls)seed->setParameter(1008,.4375);
                        }
                        return capturePluginState(*seed);
                    };
                    app.document_.channels[0].pluginState=latencyState(oldBurstTrackLatency(0),0);
                    if(opposingBurstLatency || !mixedPadding.empty())secondLatencyState=latencyState(oldBurstTrackLatency(1),1);
                    if(!mixedPadding.empty() || repeatBurst){
                        thirdLatencyState=latencyState(oldBurstTrackLatency(2),2);
                        fourthLatencyState=latencyState(oldBurstTrackLatency(3),3);
                    }
                    if(deviceSampleClock){
                        if(burstControls)app.document_.bpm=120;
                        app.document_.masterGain=1;
                        app.document_.channels[0].pluginOutputRoutes={2,-1,-1};
                    }
                    app.document_.mixer[2].pan=-1;
                    app.document_.mixer[3].pan=1;
                }
                auto second=app.document_.channels[0];
                if(!secondLatencyState.empty())second.pluginState=std::move(secondLatencyState);
                second.id=newId();second.pluginOutputRoutes=deviceSampleClock?
                    std::vector<int>{3,-1,-1}:std::vector<int>{-1,3,-1};
                app.document_.channels.push_back(second);
                if(mixedDevice){
                    PluginSlot effect;
                    effect.id=newId();
                    effect.asset=second.asset;
                    effect.state=second.pluginState;
                    app.document_.mixer[3].effects.push_back(std::move(effect));
                }
                auto &pattern=app.document_.patterns.front();
                auto first=pattern.notes.front();
                const Beat heldLength(ringBurst?12:8);
                first.start=Beat{};first.duration=heldLength;first.velocity=1;
                auto secondNote=first;
                secondNote.id=newId();secondNote.channelId=second.id;
                pattern.notes={first,secondNote};
                if(retirementBurst)for(int bus:{4,5}){
                    auto channel=opposingBurstLatency && bus==4?app.document_.channels.front():second;
                    if(!mixedPadding.empty() || repeatBurst)channel.pluginState=std::move(bus==4?thirdLatencyState:fourthLatencyState);
                    channel.id=newId();
                    channel.pluginOutputRoutes=burstPcm?std::vector<int>{bus,-1,-1}:std::vector<int>{-1,bus,-1};
                    auto note=secondNote;
                    note.id=newId();note.channelId=channel.id;
                    app.document_.channels.push_back(std::move(channel));
                    pattern.notes.push_back(std::move(note));
                }
                app.document_.clips.front().length=heldLength;
                if(burstLoop){
                    app.loop_=true;app.document_.bpm=120;
                    app.document_.loopRange=true;
                    app.document_.loopStart=Beat(burstLoopStart,24000);
                    app.document_.loopEnd=Beat(burstLoopEnd,24000);
                }
                if(burstControls){
                    for(const auto &[frame,value]:burstCc){
                        for(const auto &channel:app.document_.channels)
                            pattern.midiControls.push_back({newId(),Beat(frame,24000),channel.id,11,7,value,false});
                        if(burstSeek && frame==0)for(const auto &channel:app.document_.channels)
                            pattern.midiControls.push_back({newId(),Beat(burstChaseFrame,24000),channel.id,11,7,burstChaseCc,false});
                    }
                    for(const auto &channel:app.document_.channels){
                        AutomationLane lane{newId(),channel.id,"plugin:1012",true,true,{}};
                        for(const auto &[frame,value]:burstAutomation){
                            lane.points.push_back({newId(),Beat(frame,24000),value});
                            if(burstSeek && frame==0)
                                lane.points.push_back({newId(),Beat(burstChaseFrame,24000),burstChaseRead});
                        }
                        app.document_.automation.push_back(std::move(lane));
                    }
                }
                if(burstSeek || replayBurst)app.setPlaybackCursor(burstSeek?burstSeekBeat:0.);
            }
            if(protectedProgramLoop){
                app.protectDirectVst3Playback_=true;
                app.directVst3ProtectionFrames_=programProtectionFrames;
            }
            if(protectedDirectBurst){
                {
                    std::ofstream preferences(user/"audio-settings.txt");
                    preferences<<R"(48000 256 "" 0 1)";
                    if(directBurstPdc!=directVst3PlaybackProtectionFrames)preferences<<' '<<directBurstPdc;
                }
                app.loadAudioSettings();
                app.openAudioSettings();
                require(app.protectDirectVst3Playback_ && app.protectDirectVst3PlaybackDraft_ &&
                        app.directVst3ProtectionFrames_==directBurstPdc &&
                        app.directVst3ProtectionFramesDraft_==directBurstPdc &&
                        !app.isolatePlugins_ && app.document_.channels.size()==4,
                        "Direct playback protection preference was not loaded into the four-track project");
                app.audioSettingsOpen_=false;
            }else if(reservedDirectBurst){
                auto reserve=makePlugin(fixture,48000,0,{});
                reserve->setParameter(1015,.9921875);
                auto channel=app.document_.channels.front();
                channel.id=newId();
                channel.pluginState=capturePluginState(*reserve);
                channel.pluginOutputRoutes={-1,-1,-1};
                channel.muted=true;
                app.document_.channels.push_back(std::move(channel));
            }
            if(deviceRestart){
                if(privateDeviceRestart){
                    app.document_.bpm=120;
                    app.seekBeat_=privateHistoryBeats;
                    app.loop_=privateLoopRestart;
                    app.document_.masterGain=1;
                    if(privateLoopRestart){
                        app.document_.loopRange=true;
                        app.document_.loopStart=Beat(privateHistoryBeats);
                        app.document_.loopEnd=Beat(privateHistoryFrames+loopFixtureLength,24000);
                    }
                    auto &channel=app.document_.channels.front();
                    channel.pluginOutputRoutes={-1,0,-1};
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    channel.pluginState=capturePluginState(*seed);
                    auto &pattern=app.document_.patterns.front();
                    auto &sourceClip=app.document_.clips.front();
                    const auto historyInClip=manualCoverTest?16:privateHistoryBeats;
                    if(manualCoverTest){
                        sourceClip.start=Beat(privateHistoryBeats-historyInClip);
                        if(!nonLaneCoverTest)
                            app.document_.automation.push_back({newId(),channel.id,"plugin:1002",true,true,
                                                                {{newId(),Beat{},.75}}});
                    }
                    auto held=pattern.notes.front();
                    held.start=Beat{};
                    held.duration=Beat(1,16);
                    held.midiChannel=11;
                    held.velocity=1;
                    auto unheld=held;
                    unheld.id=newId();
                    unheld.start=Beat(1,16);
                    unheld.velocity=.5;
                    pattern.notes={held,unheld};
                    pattern.midiControls={{newId(),Beat{},held.channelId,11,7,127,false},
                        {newId(),Beat(1,32),held.channelId,11,66,127,false}};
                    for(int beat=1;beat<=historyInClip;++beat)
                        pattern.midiControls.push_back({newId(),Beat(beat),held.channelId,11,7,beat%2?96u:112u,false});
                    if(coverTest){
                        pattern.midiControls.push_back({newId(),Beat(historyInClip*24000+coverControlOn,24000),held.channelId,11,7,64,false});
                        pattern.midiControls.push_back({newId(),Beat(historyInClip*24000+coverControlOff,24000),held.channelId,11,7,
                            openingLinearCoverTest && !seekOpeningTest?127u:112u,false});
                        if(repeatCoverControls){
                            pattern.midiControls.push_back({newId(),Beat(historyInClip*24000+repeatControlOn,24000),held.channelId,11,7,64,false});
                            pattern.midiControls.push_back({newId(),Beat(historyInClip*24000+repeatControlOff,24000),held.channelId,11,7,112,false});
                        }
                    }
                    if(selectiveCoverTest){
                        auto independent=held;
                        independent.id=newId();
                        independent.midiChannel=6;
                        independent.velocity=.35;
                        independent.duration=Beat(4*(historyInClip+privateReleaseBeat)+3,4);
                        pattern.notes.push_back(independent);
                        pattern.midiControls.insert(pattern.midiControls.begin(),{newId(),Beat{},held.channelId,6,7,82,false});
                        if(openingMultiCcTest){
                            pattern.midiControls.push_back({newId(),Beat(historyInClip*24000+10535,24000),held.channelId,6,7,48,false});
                            pattern.midiControls.push_back({newId(),Beat(historyInClip*24000+13159,24000),held.channelId,6,7,82,false});
                            std::ranges::stable_sort(pattern.midiControls,{},[](const auto &event){return event.at.value();});
                        }
                    }
                    const auto release=shortWrapCover?Beat(historyInClip*8+7,8):Beat(historyInClip+privateReleaseBeat);
                    pattern.midiControls.push_back({newId(),release,held.channelId,11,66,0,false});
                    sourceClip.length=Beat(historyInClip+privateReleaseBeat+1);
                    if(selectiveCoverTest){
                        const auto plan=compilePlayback(app.document_,48000);
                        require(plan.pluginProgramReceivers.size()>=2,"Selective cover fixture needs two scoped receivers");
                    }
                }
                std::uint32_t quadOversampling=0,quadInitialLatency=0;
                const auto pumpVendorMessages=[]{
#ifdef _WIN32
                    MSG message{};
                    // The software-rendered UI fixture does not start SDL video.
                    // Service the plug-in's message-thread timers on this owner.
                    for(unsigned i=0;i<64 && PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++i){
                        if(message.message==WM_QUIT)break;
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
#else
                    SDL_PumpEvents();
#endif
                };
                if(insertDeviceRestart){
                    auto &track=app.document_.channels.front();
                    track.kind="sampler";track.asset.clear();track.pluginOutputRoutes.clear();
                    app.document_.patterns.front().notes.clear();
                    PluginSlot insert;
                    insert.id=newId();
                    insert.asset=pathToUtf8(std::filesystem::absolute(fixture));
                    if(insertDeviceDry){
                        const auto path=std::filesystem::absolute(output/"insert-dry.wav");
                        SF_INFO info{};info.channels=2;info.samplerate=48000;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
                        auto *file=sf_wchar_open(path.c_str(),SFM_WRITE,&info);
#else
                        auto *file=sf_open(path.c_str(),SFM_WRITE,&info);
#endif
                        require(file,"Cannot create Insert dry fixture");
                        const unsigned sourceFrames=quadLong?131072u:1024u;
                        std::vector<float> samples(2*sourceFrames);
                        for(unsigned i=0;i<samples.size();i+=2){
                            if(quadDevice){
                                const auto angle=double(i/2)*6.283185307179586/128.;
                                samples[i]=float(.125*std::sin(angle));
                                samples[i+1]=float(.125*std::cos(angle));
                            }else{samples[i]=.125f;samples[i+1]=-.125f;}
                        }
                        const auto count=sf_writef_float(file,samples.data(),sourceFrames);
                        const auto closed=sf_close(file);
                        require(count==sourceFrames && !closed,"Cannot write Insert dry fixture");
                        track.asset=pathToUtf8(path);
                        track.sampler.loop=!quadLong;
                        track.sampler.attack=track.sampler.decay=track.sampler.release=0;
                        track.sampler.sustain=1;
                        Note dry;dry.id=newId();dry.duration=Beat(4);dry.velocity=1;
                        app.document_.patterns.front().notes.push_back(dry);
                        auto plugin=makePlugin(fixture,48000,0,{});
                        if(quadDevice){
                            const auto params=plugin->parameters();
                            const auto mode=std::ranges::find_if(params,[duskEq](const auto &param){
                                return param.name==(duskEq?"Oversampling":"OS Quality");
                            });
                            require(mode!=params.end() && plugin->supportsParameterAutomation(mode->id),
                                    "Oversampling parameter is unavailable");
                            quadOversampling=mode->id;
                            plugin->setParameter(quadOversampling,0.);
                        }else plugin->setParameter(1002,.75);
                        insert.state=capturePluginState(*plugin);
                        if(quadDevice)
                            quadInitialLatency=makePlugin(fixture,48000,0,insert.state)->latencyFrames();
                    }
                    if(quadProbe){
                        auto source=makePlugin(fixture,48000,0,insert.state);
                        const auto before=source->latencyFrames();
                        std::array<float,512> input{},audio{};
                        for(unsigned i=0;i<256;++i){
                            const auto angle=double(i)*6.283185307179586/128.;
                            input[2*i]=float(.125*std::sin(angle));
                            input[2*i+1]=float(.125*std::cos(angle));
                        }
                        source->setTransport(120.,0.,4,4,true,false,0.,4.);
                        auto render=[&]{
                            require(source->setAudioInputBus(0,input.data()),"QuadMorphFilter did not accept main input");
                            source->render(audio.data(),256);
                            require(!source->takeProcessingError(),"QuadMorphFilter direct processing fault");
                        };
                        const auto controls=[&]{pumpVendorMessages();source->mainThreadTick();};
                        for(unsigned block=0;block<32;++block){render();controls();}
                        auto previousMagnitude=std::hypot(audio[510],audio[511]);
                        require(source->setLiveParameter(quadOversampling,1.),"QuadMorphFilter did not accept 4x");
                        const auto waitUntil=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                        float directStep=0;
                        unsigned frames=0,stepAt=0,leadingSilence=0;
                        while(!source->processingSuspendedForRestart() && std::chrono::steady_clock::now()<waitUntil){
                            render();
                            // Read processor output before pumping the vendor timer.
                            if(!source->processingSuspendedForRestart())for(unsigned i=0;i<256;++i){
                                const auto level=std::hypot(audio[2*i],audio[2*i+1]);
                                if(!frames && i==leadingSilence && level<=1e-6f)++leadingSilence;
                                const auto step=std::abs(level-previousMagnitude);
                                if(step>directStep){directStep=step;stepAt=frames+i;}
                                previousMagnitude=level;
                            }
                            frames+=256;
                            controls();
                            std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        }
                        std::cout<<oversamplingFixture<<" direct PCM peakMagnitudeStep="<<directStep
                                 <<" relativeFrame="<<stepAt<<" noticeAfterFrames="<<frames
                                 <<" leadingSilence="<<leadingSilence<<std::endl;
                        require(source->processingSuspendedForRestart(),"Oversampling did not notify the host of a restart");
                        if(!duskEq)require(directStep>.1f && stepAt<256,"QuadMorphFilter direct transient was not detected before its restart request");
                        source->stopProcessing();
                        const auto state=captureRestartingPluginState(*source,true);
                        const auto announced=source->announcedRestartLatency();
                        const auto params=source->parameters();
                        const auto value=std::ranges::find_if(params,[&](const auto &p){return p.id==quadOversampling;});
                        require(value!=params.end() && value->value>.99,"QuadMorphFilter did not retain the oversampling edit");
                        auto fresh=makePlugin(fixture,48000,0,state);
                        if(duskEq){
                            const std::string prefix="cwv-plugin-state:";
                            auto legacy=nlohmann::json::parse(state.substr(prefix.size()));
                            std::vector<std::uint32_t> readOnly;
                            unsigned meters=0;
                            for(const auto &p:params)if(p.readOnly){
                                readOnly.push_back(p.id);
                                if(p.name.starts_with("Out Peak"))++meters;
                                std::cout<<"4K EQ 2 read-only parameter id="<<p.id<<" name="<<p.name<<'\n';
                                auto &entries=legacy.at("parameters");
                                require(std::ranges::none_of(entries,[&](const auto &entry){return entry.at("id")==p.id;}),
                                        "Read-only meter entered the restart snapshot");
                                entries.push_back({{"id",p.id},{"value",.875}});
                            }
                            require(meters==2,"4K EQ 2 did not expose both read-only meters");
                            const auto oldState=prefix+legacy.dump();
                            for(bool isolated:{false,true}){
                                auto reopened=isolated?makeRemotePlugin(app.pluginWorkerExecutable(true),fixture,48000,0,oldState)
                                                       :makePlugin(fixture,48000,0,oldState);
                                const auto current=reopened->parameters();
                                require(std::ranges::any_of(current,[&](const auto &p){
                                    return p.id==quadOversampling && !p.readOnly && p.value>.99;
                                }),"Reopening a legacy meter snapshot lost oversampling");
                                const auto roundTrip=nlohmann::json::parse(capturePluginState(*reopened).substr(prefix.size()));
                                for(auto id:readOnly){
                                    require(std::ranges::any_of(current,[&](const auto &p){return p.id==id && p.readOnly;}),
                                            "Read-only parameter metadata did not reach the host");
                                    require(std::ranges::none_of(roundTrip.at("parameters"),[&](const auto &entry){return entry.at("id")==id;}),
                                            "Round-trip kept a legacy meter value");
                                }
                            }
                            std::cout<<"PASS 4K EQ 2 legacy meter snapshots: native and isolated, oversampling preserved\n";
                        }
                        const auto activated=fresh->latencyFrames();
                        const bool refreshed=source->refreshStoppedMetadata();
                        const auto reactivated=source->latencyFrames();
                        std::cout<<oversamplingFixture<<" metadata probe off="<<before<<" fresh4x="<<activated
                                 <<" announced4x="<<announced.value_or(UINT32_MAX)<<" retained4x="<<reactivated<<std::endl;
                        require(announced && refreshed && *announced==reactivated && reactivated>before &&
                                (duskEq?before==0 && reactivated==26:activated==before),
                                "Oversampling pending latency and retained reactivation differ");
                        return 0;
                    }
                    if(duskAutomation){
                        app.document_.bpm=120;
                        app.document_.automation.push_back({newId(),insert.id,"plugin:"+std::to_string(quadOversampling),true,true,
                            {{newId(),Beat{},0.},{newId(),Beat(duskGrowFrame,24000),1.},{newId(),Beat(duskShrinkFrame,24000),0.}}});
                    }
                    app.document_.mixer.front().effects.push_back(std::move(insert));
                }
                struct BurstClockTrace {
                    struct Callback {
                        std::uint64_t first=0,end=0;
                        unsigned frames=0;
                        std::int64_t entered=0,beforeEngine=0,afterEngine=0,left=0;
                    };
                    struct Control {
                        const char *stage=nullptr;
                        std::uint64_t frame=0;
                        std::int64_t time=0;
                        bool captureReady=false;
                    };
                    std::atomic<bool> armed{false};
                    std::array<Callback,48> callbacks{};
                    std::array<Control,128> controls{};
                    unsigned callbackCount=0,controlCount=0,callbacksDropped=0,controlsDropped=0;
                    unsigned source=0;

                    static std::int64_t now() noexcept {
#ifdef _WIN32
                        LARGE_INTEGER ticks{};
                        QueryPerformanceCounter(&ticks);
                        return ticks.QuadPart;
#else
                        return 0;
#endif
                    }
                    void control(const char *stage,const AudioEngine &engine) noexcept {
                        if(!armed.load(std::memory_order_relaxed))return;
                        if(controlCount==controls.size()){
                            ++controlsDropped;
                            return;
                        }
                        controls[controlCount++]={stage,engine.capturePosition(),now(),engine.sourceReadyForRestartCapture(source)};
                    }
                } burstClock;
                bool traceBurstClock=false;
#ifdef _WIN32
                if(const auto *value=std::getenv("CENTWEAVE_TEST_DEVICE_BURST_CLOCK_TRACE"))
                    traceBurstClock=singlePdcRestart && std::string_view(value)=="1";
#endif
                static thread_local std::atomic<unsigned> *deviceWakeCounter=nullptr;
                struct Observer final:AudioCallbackObserver {
                    std::atomic<unsigned> signal{0}, invalid{0}, longestGap{0};
                    std::atomic<bool> resetGap{false},measureDry{false};
                    std::atomic<unsigned> dryFrames{0},dryMissing{0};
                    std::atomic<float> maxDryStep{0},minDry{1.f},maxDry{0};
                    float previousDry=0;
                    bool havePreviousDry=false,quadrature=false;
                    std::atomic<unsigned> completedGapStart{0}, completedGapEnd{0}, outputThrough{0};
                    std::atomic<float> lastRight{0};
                    std::vector<float> captured;
                    struct ChannelCapture {
                        std::atomic<unsigned> signal{0},longestGap{0},gapEnd{0};
                        unsigned gap=0,maximumGap=0;
                        bool heard=false;
                    };
                    std::array<ChannelCapture,2> channels;
                    bool captureLast=false,splitChannels=false,captureProjectFrames=false;
                    struct OpeningCallback {
                        unsigned first=0,end=0;
                        std::chrono::steady_clock::time_point began,finished;
                    };
                    std::array<OpeningCallback,128> openingCallbacks{};
                    std::atomic<unsigned> openingCount{0};
                    std::chrono::steady_clock::time_point openingBegan;
                    bool traceOpening=false;
                    const AudioEngine *timeline=nullptr;
                    BurstClockTrace *burstClock=nullptr;
                    BurstClockTrace::Callback burstCallback;
                    std::vector<std::uint8_t> suspendedFrames;
                    bool suspendedAtEntry=false;
                    bool receiverSuspended() const noexcept {
                        const auto *source=timeline->renderInstrument(0);
                        return source && source->processingSuspendedForRestart();
                    }
                    bool heardDuringSuspension(unsigned first,unsigned end,unsigned drain,float expected) const noexcept {
                        const auto capturedEnd=outputThrough.load(std::memory_order_acquire);
                        end=std::min({end,capturedEnd,unsigned(suspendedFrames.size())});
                        while(first<end && !suspendedFrames[first])++first;
                        if(first==end || end-first<=drain)return false;
                        // Check a contiguous supported block after the old bridge
                        // has drained, while the formal processor is still pending.
                        unsigned equal=0;
                        for(unsigned f=first+drain;f<end && suspendedFrames[f];++f){
                            const auto right=captured[2*std::size_t(f)+1];
                            equal=std::abs(right-expected)<1e-5f?equal+1:0;
                            if(equal>=64)return true;
                        }
                        return false;
                    }
                    std::atomic<unsigned> restartWakes{0};
                    bool countRestartWakes=false;
                    unsigned observedFrames=0, completedGapLength=0;
                    unsigned gap=0, maximumGap=0;
                    bool heard=false;
#ifdef _WIN32
                    volatile LONG *restartSignalOwner=nullptr;
                    volatile LONG *burstSignalAudioOwner=nullptr;
                    bool restartOwnerAnnounced=false;
#endif
                    void enter() noexcept override {
                        if(burstClock){
                            burstCallback={};
                            if(burstClock->armed.load(std::memory_order_acquire)){
                                burstCallback.entered=BurstClockTrace::now();
                                burstCallback.first=timeline->capturePosition();
                            }
                        }
#ifdef _WIN32
                        if(burstSignalAudioOwner)
                            InterlockedExchange(burstSignalAudioOwner,static_cast<LONG>(GetCurrentThreadId()));
                        if(restartSignalOwner && !restartOwnerAnnounced){
                            InterlockedExchange(restartSignalOwner,static_cast<LONG>(GetCurrentThreadId()));
                            restartOwnerAnnounced=true;
                        }
#endif
                        if(countRestartWakes)deviceWakeCounter=&restartWakes;
                        if(traceOpening)openingBegan=std::chrono::steady_clock::now();
                        if(!suspendedFrames.empty())suspendedAtEntry=receiverSuspended();
                    }
                    void previewClock(const PreviewClockBlock &,std::uint64_t) noexcept override {
                        if(burstCallback.entered)burstCallback.beforeEngine=BurstClockTrace::now();
                    }
                    void leave(float *output,std::uint32_t frames) noexcept override {
                        if(burstCallback.entered){
                            burstCallback.afterEngine=BurstClockTrace::now();
                            burstCallback.end=timeline->capturePosition();
                            burstCallback.frames=frames;
                        }
                        deviceWakeCounter=nullptr;
                        if(traceOpening){
                            const auto count=openingCount.load(std::memory_order_relaxed);
                            if(count<openingCallbacks.size()){
                                openingCallbacks[count]={observedFrames,observedFrames+frames,openingBegan,
                                                         std::chrono::steady_clock::now()};
                                openingCount.store(count+1,std::memory_order_release);
                            }
                        }
                        if(resetGap.exchange(false,std::memory_order_acq_rel)){
                            gap=maximumGap=completedGapLength=0;
                            completedGapStart.store(0,std::memory_order_relaxed);
                            completedGapEnd.store(0,std::memory_order_release);
                            longestGap.store(0,std::memory_order_relaxed);
                        }
                        const auto dry=measureDry.load(std::memory_order_acquire);
                        unsigned audible=0,nonfinite=0,missing=0;
                        auto maxStep=maxDryStep.load(std::memory_order_relaxed);
                        auto dryMin=minDry.load(std::memory_order_relaxed),dryMax=maxDry.load(std::memory_order_relaxed);
                        for(unsigned i=0;i<frames*2;i+=2){
                            const auto left=output[i], right=output[i+1];
                            nonfinite+=unsigned(!std::isfinite(left))+unsigned(!std::isfinite(right));
                            const bool sounds=std::abs(left)>1e-6f || std::abs(right)>1e-6f;
                            if(dry){
                                // The fixture's mono wet marker cancels in the stereo difference.
                                const float difference=quadrature?std::hypot(left,right):(left-right)*.5f;
                                dryMin=std::min(dryMin,difference);dryMax=std::max(dryMax,difference);
                                missing+=unsigned(difference<=1e-6f);
                                if(havePreviousDry)maxStep=std::max(maxStep,std::abs(difference-previousDry));
                                previousDry=difference;
                                havePreviousDry=true;
                            }
                            if(sounds){
                                ++audible;
                                heard=true;
                                if(gap>completedGapLength){
                                    const auto end=observedFrames+i/2;
                                    completedGapLength=gap;
                                    completedGapStart.store(end-gap,std::memory_order_relaxed);
                                    completedGapEnd.store(end,std::memory_order_release);
                                }
                                gap=0;
                            }else if(heard){
                                maximumGap=std::max(maximumGap,++gap);
                            }
                        }
                        if(dry){
                            dryFrames.fetch_add(frames,std::memory_order_relaxed);
                            minDry.store(dryMin,std::memory_order_relaxed);
                            maxDry.store(dryMax,std::memory_order_relaxed);
                            dryMissing.fetch_add(missing,std::memory_order_relaxed);
                            maxDryStep.store(maxStep,std::memory_order_relaxed);
                        }
                        if(splitChannels)for(unsigned side=0;side<channels.size();++side){
                            auto &channel=channels[side];
                            const auto projectEnd=timeline->capturePosition();
                            const auto projectStart=projectEnd>=frames?projectEnd-frames:0;
                            unsigned audibleOnSide=0;
                            for(unsigned i=side;i<frames*2;i+=2){
                                if(std::abs(output[i])>1e-6f){
                                    ++audibleOnSide;
                                    channel.heard=true;
                                    if(const auto gap=std::exchange(channel.gap,0u);gap>channel.maximumGap){
                                        channel.maximumGap=gap;
                                        channel.gapEnd.store(unsigned(projectStart+i/2),std::memory_order_relaxed);
                                    }
                                }else if(channel.heard)++channel.gap;
                            }
                            channel.longestGap.store(channel.maximumGap,std::memory_order_relaxed);
                            channel.signal.fetch_add(audibleOnSide,std::memory_order_release);
                        }
                        const auto captureEnd=captureProjectFrames?timeline->capturePosition():observedFrames+frames;
                        const auto sampleOffset=std::size_t(captureEnd>=frames?captureEnd-frames:0)*2;
                        if(!captured.empty() && sampleOffset<captured.size())
                            std::copy_n(output,std::min(std::size_t(frames)*2,captured.size()-sampleOffset),
                                        captured.data()+sampleOffset);
                        if(suspendedAtEntry && receiverSuspended() && sampleOffset/2<suspendedFrames.size())
                            std::fill_n(suspendedFrames.data()+sampleOffset/2,
                                        std::min(std::size_t(frames),suspendedFrames.size()-sampleOffset/2),1);
                        observedFrames+=frames;
                        if(captureLast && frames)lastRight.store(output[frames*2-1],std::memory_order_relaxed);
                        outputThrough.store(unsigned(captureEnd),std::memory_order_release);
                        longestGap.store(maximumGap,std::memory_order_relaxed);
                        signal.fetch_add(audible,std::memory_order_release);
                        invalid.fetch_add(nonfinite,std::memory_order_relaxed);
                        std::fill_n(output,frames*2,0.f);
                        if(burstCallback.entered){
                            burstCallback.left=BurstClockTrace::now();
                            if(burstClock->callbackCount<burstClock->callbacks.size())
                                burstClock->callbacks[burstClock->callbackCount++]=burstCallback;
                            else ++burstClock->callbacksDropped;
                        }
                    }
                } observer;
                struct BurstBusCapture final:MixerBusObserver {
                    std::vector<std::array<float,4>> samples,oppositeSamples;
                    std::array<std::uint64_t,4> adopted{},outgoingReleased{};
                    std::array<std::uint64_t,4> repeatedAdopted{},repeatedOutgoingReleased{};
                    std::atomic<unsigned> releasePasses{0};
                    unsigned missPublished=0,missedCount=0;
                    bool lateDirectRetry=false,repeatRestarts=false;
                    std::atomic<std::uint64_t> holdControlThrough{0};
                    const AudioEngine *timeline=nullptr;
                    BurstClockTrace *burstClock=nullptr;
                    unsigned latePublicationFrames=0;
                    std::uint64_t firstPublicationTarget=0,actualPublicationClock=0;
                    void beforePrimedSourceRestartPublication(std::uint64_t target) noexcept override {
                        if(burstClock)burstClock->control("beforePrimedPublication",*timeline);
                        if(firstPublicationTarget || !latePublicationFrames || !timeline)return;
                        firstPublicationTarget=target;
                        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(150);
                        do{
                            actualPublicationClock=timeline->capturePosition();
                            if(actualPublicationClock>=target+latePublicationFrames)break;
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }while(std::chrono::steady_clock::now()<deadline);
                    }
                    std::array<std::uint64_t,3> missedTargets{};
                    bool deferPrimedSourceRestart(std::uint64_t frame,unsigned retry) noexcept override {
                        if(retry>=missPublished)return false;
                        if(retry==missedCount){
                            missedTargets[missedCount++]=frame;
                            if(lateDirectRetry && !retry)holdControlThrough.store(frame+640,std::memory_order_release);
                        }
                        return frame==missedTargets[retry];
                    }
                    void sourceRestart(std::size_t track,SourceRestartStage stage,std::uint64_t frame) noexcept override {
                        if(track>=adopted.size()){lost=true;return;}
                        const bool adopting=stage==SourceRestartStage::Adopted;
                        auto &first=adopting?adopted:outgoingReleased;
                        auto &second=adopting?repeatedAdopted:repeatedOutgoingReleased;
                        const bool repeated=first[track]!=0;
                        if(repeated && (!repeatRestarts || second[track])){lost=true;return;}
                        (repeated?second:first)[track]=frame;
                        if(repeatRestarts && !adopting)
                            releasePasses.fetch_or(1u<<(track+(repeated?4u:0u)),std::memory_order_release);
                    }
                    std::uint64_t origin=0;
                    std::size_t size=0;
                    bool lost=false;
                    void capture(std::uint64_t first,unsigned frames,
                                 std::span<const std::array<float,512>> buses) noexcept override {
                        if(size==samples.size())return;
                        if(first!=origin+size || buses.size()<6){
                            lost=true;
                            return;
                        }
                        // The complete requested window is checked after stopping.
                        // Ignore later callbacks after the fixed capture is full.
                        const auto captured=std::min<std::size_t>(frames,samples.size()-size);
                        for(std::size_t frame=0;frame<captured;++frame)
                            for(unsigned track=0;track<4;++track){
                                const auto monitored=track==1?1u:0u;
                                samples[size+frame][track]=buses[track+2][2*frame+monitored];
                                if(!oppositeSamples.empty())
                                    oppositeSamples[size+frame][track]=buses[track+2][2*frame+(1u-monitored)];
                            }
                        size+=captured;
                    }
                } burstCapture,burstReference;
                burstCapture.origin=burstOrigin;
                if(burstPcm)burstCapture.samples.resize(ringBurst?ringCaptureFrames:nativeRetirementOrder?131072:65536);
                if(strictBurst)burstCapture.oppositeSamples.resize(burstCapture.samples.size());
                burstCapture.missPublished=missPublishedBurst;
                burstCapture.lateDirectRetry=lateDirectRetry;
                burstCapture.repeatRestarts=repeatBurst;
                burstCapture.timeline=&app.engine_;
                burstCapture.latePublicationFrames=latePublicationFrames;
                observer.captureLast=privateDeviceRestart;
                observer.traceOpening=openingLinearCoverTest;
#ifdef _WIN32
                observer.restartSignalOwner=loopCoverSignal.owner;
#endif
                observer.quadrature=quadDevice;
                if(quadDevice || coverTest)observer.captured.resize((loopInheritedHistory || mixedWaitingWrap)?524288:262144);
                if(repeatLoopCommand)observer.suspendedFrames.resize(observer.captured.size()/2);
                if(deviceSampleClock && !burstPcm)observer.captured.resize(262144);
                observer.captureProjectFrames=deviceSampleClock && !burstPcm;
                observer.splitChannels=simultaneousDevice;
                observer.timeline=&app.engine_;
                if(traceBurstClock){
                    burstClock.source=fullPaddingTrack;
                    observer.burstClock=burstCapture.burstClock=&burstClock;
                }
                observer.countRestartWakes=simultaneousDevice && !mixedDevice && !nativeRestart &&
                    std::getenv("CENTWEAVE_TEST_DEVICE_RETIREMENT_WAKE");
                struct WakeProbe {
                    bool active;
                    ~WakeProbe(){if(active)setPluginRestartWakeup(nullptr);}
                } wakeProbe{observer.countRestartWakes};
                if(wakeProbe.active)setPluginRestartWakeup([]() noexcept{
                    if(deviceWakeCounter)deviceWakeCounter->fetch_add(1,std::memory_order_relaxed);
                });
                std::array<float,2> referenceLevels{};
                float manualReference=0,nonLaneReleaseReference=0,waitingFirstReference=0,waitingLastReference=0;
                std::vector<float> coverReference, pedalReference;
                const bool comparePedalPcm=loopCoverKind=="multi-history" && !holdCoverThroughWrap;
                const auto pedalReleaseStart=unsigned(privateReleaseBeat)*24000;
                if(privateDeviceRestart){
                    const auto renderReference=[&](const Document &document,bool captureCover,bool capturePedal=false){
                        auto reference=std::make_unique<AudioEngine>();
                        reference->setLoop(false);
                        reference->prepare(document,base,48000,true);
                        require(reference->hasPreparedProgramSource(0),"Offline reference lost the independent receiver");
                        if(captureCover)coverReference.resize(2*(holdCoverThroughWrap?referenceEnd:
                            std::max(lastCoverControl+512,waitingCoverCheckEnd)));
                        if(capturePedal)pedalReference.resize(2*(privateReleaseProbe-pedalReleaseStart));
                        std::array<float,2> levels{};
                        std::array<float,512> audio{};
                        for(unsigned end=256;end<=privateHistoryFrames+referenceEnd;end+=256){
                            reference->process(audio.data(),256);
                            if(captureCover && end>privateHistoryFrames){
                                const auto offset=2*(end-256-privateHistoryFrames);
                                if(offset<coverReference.size())
                                    std::copy_n(audio.data(),std::min(audio.size(),coverReference.size()-offset),
                                                coverReference.data()+offset);
                            }
                            if(capturePedal && end>privateHistoryFrames+pedalReleaseStart){
                                const auto start=std::max(end-256,privateHistoryFrames+pedalReleaseStart);
                                std::copy_n(audio.data()+2*(start-(end-256)),2*(end-start),
                                            pedalReference.data()+2*(start-privateHistoryFrames-pedalReleaseStart));
                            }
                            if(end==privateHistoryFrames+8192)levels[0]=audio.back();
                            if(end==privateHistoryFrames+privateReleaseProbe)levels[1]=audio.back();
                        }
                        require(!reference->takePluginProcessingError() && levels[0]<-.01f &&
                                levels[1]-levels[0]>1e-3f,
                                "Reference fixture did not isolate the CC66 release on the auxiliary output");
                        return levels;
                    };
                    referenceLevels=renderReference(app.document_,coverTest && !manualCoverTest,comparePedalPcm);
                    if(manualCoverTest){
                        auto reference=app.document_;
                        if(nonLaneCoverTest)
                            reference.automation.push_back({newId(),reference.channels.front().id,"plugin:1002",true,true,
                                                            {{newId(),Beat{},.9}}});
                        else reference.automation.back().points.front().value=.9;
                        const auto manualLevels=renderReference(reference,!waitingCoverTest && !mixedWaitingWrap);
                        manualReference=manualLevels[0];
                        nonLaneReleaseReference=manualLevels[1];
                        require(std::abs(manualReference-referenceLevels[0])>.001,
                                "The manual parameter did not affect the offline reference");
                        if(waitingCoverTest || mixedWaitingWrap){
                            if(mixedWaitingWrap)
                                reference.automation.push_back({newId(),reference.channels.front().id,"plugin:2030",true,true,
                                                                {{newId(),Beat{},.25}}});
                            else reference.automation.back().points.front().value=.82;
                            waitingFirstReference=renderReference(reference,false)[0];
                            reference.automation.back().points.front().value=mixedWaitingWrap?.75:.96;
                            const auto waitingLevels=renderReference(reference,true);
                            waitingLastReference=waitingLevels[0];
                            if(nonLaneWaitingTest || mixedWaitingWrap)nonLaneReleaseReference=waitingLevels[1];
                            require(std::abs(waitingFirstReference-manualReference)>.001 &&
                                    std::abs(waitingLastReference-waitingFirstReference)>.001,
                                    "The waiting control values did not produce distinct audio");
                        }
                    }
                }
                AudioEngine::SourceRestartTiming restartTiming;
                app.device_=std::make_unique<MiniaudioBackend>(app.engine_);
                auto *device=app.device_.get();
                struct Detach {
                    AppShell &app;
                    ~Detach(){
                        app.sourceRestartTiming_=nullptr;
                        if(app.device_ && app.device_->stop())app.device_->attachObserver(nullptr);
                        else app.device_.reset();
                        app.engine_.attachMixerBusObserver(nullptr);
                    }
                } detach{app};
                app.sourceRestartTiming_=&restartTiming;
                device->attachObserver(&observer);
                device->enableTiming(true);
                app.engine_.attachMixerBusObserver(burstPcm || burstHeld?&burstCapture:nullptr);
                const auto bridge=nativeRestart?0u:device->pluginBridgeFrames();
                std::unique_ptr<AudioEngine> burstReferenceEngine;
                if(useBurstReference){
                    require(device->sampleRate()==48000 &&
                            TempoMap(app.document_).secondsAt(app.seekBeat_)*device->sampleRate()==burstOrigin,
                            "The playlist cursor did not select the exact four-track start frame");
                    burstReference.origin=burstOrigin;
                    burstReference.samples.resize(burstCapture.samples.size());
                    burstReference.oppositeSamples.resize(burstCapture.oppositeSamples.size());
                    auto &reference=burstReferenceEngine;
                    reference=std::make_unique<AudioEngine>();
                    reference->setLoop(burstLoop);
                    reference->prepare(app.document_,base,device->sampleRate(),false,{},device->pluginBridgeFrames());
                    reference->setLoop(burstLoop);
                    reference->seek(burstOrigin,device->playbackServiceFrames());
                    require(reference->capturePosition()==burstOrigin && reference->latencyFrames()==oldBurstLatency,
                            "The four-track reference did not start at the sought frame with matching delay");
                }
                const auto renderBurstReference=[&](std::uint64_t editFrame,std::uint64_t firstThrough){
                    auto reference=std::move(burstReferenceEngine);
                    std::array<float,1024> audio{};
                    if(replayBurst){
                        const auto advanceReference=[&](std::uint64_t through){
                            while(reference->capturePosition()<through){
                                const auto cursor=reference->capturePosition();
                                const auto count=std::min<std::uint64_t>(audio.size()/2,through-cursor);
                                reference->process(audio.data(),unsigned(count));
                                require(reference->capturePosition()==cursor+count,
                                        "Replay reference did not advance by the requested block");
                            }
                        };
                        std::array<IInstrument *,4> original{};
                        advanceReference(editFrame);
                        for(unsigned track=0;track<original.size();++track){
                            original[track]=reference->instrument(track);
                            require(original[track]->logicalVoices()==1,"Replay reference did not start a held note");
                        }
                        require(original.front()->applyProjectParameter(replayEditParameter,replayEditValue)==replayEditValue,
                                "Replay reference rejected its author parameter");
                        advanceReference(firstThrough);
                        require(!reference->takePluginProcessingError(),"Replay reference failed before its stop");
                        reference->reset();
                        for(unsigned track=0;track<original.size();++track)
                            require(reference->instrument(track)==original[track] && !original[track]->logicalVoices(),
                                    "Replay reference did not release its notes on the same graph");
                        reference->reset(); // AppShell::play also stops before seeking.
                        reference->seek(burstOrigin,device->playbackServiceFrames());
                    }
                    reference->attachMixerBusObserver(&burstReference);
                    for(std::size_t frame=0;frame<burstReference.samples.size();frame+=audio.size()/2)
                        reference->process(audio.data(),unsigned(audio.size()/2));
                    reference->attachMixerBusObserver(nullptr);
                    require(!reference->takePluginProcessingError() && !burstReference.lost &&
                            burstReference.size==burstReference.samples.size(),"Incomplete four-track PCM reference");
                    const auto checkLevel=[&](unsigned frame,unsigned at,unsigned cc,double read){
                        const auto ramp=float(double(at)/65536.);
                        const auto controlled=ramp*float(.5+.25*(cc/127.)+.25*read);
                        const auto &measured=burstReference.samples[frame-burstOrigin+oldBurstLatency];
                        for(unsigned track=0;track<measured.size();++track){
                            const auto expected=replayBurst && track==0?ramp:controlled;
                            require(std::abs(measured[track]-expected)<1e-6f,
                                    "The four-track reference did not apply its authored CC7 and Read values");
                        }
                    };
                    checkLevel(burstOrigin+256,burstOrigin+256,burstSeek?burstChaseCc:burstCc.front().second,
                               burstSeek?burstChaseRead:burstAutomation.front().second);
                    if(delayedBurst && !burstLoop){
                        const auto before=delayedTriggerFloor-256;
                        checkLevel(before,before,burstCc[2].second,burstAutomation[2].second);
                        const auto afterCc=burstCc.back().first+64;
                        checkLevel(afterCc,afterCc,burstCc.back().second,
                                   burstAutomation[burstAutomation.size()-2].second);
                        const auto afterRead=burstAutomation.back().first+64;
                        checkLevel(afterRead,afterRead,burstCc.back().second,burstAutomation.back().second);
                    }else if(ringBurst){
                        const auto seam=burstLoopEnd+(delayedTriggerFloor-burstLoopEnd)/burstLoopSpan*burstLoopSpan;
                        checkLevel(seam+32,burstLoopStart+32,loopBurstCc[1].second,loopBurstAutomation[1].second);
                        checkLevel(seam+burstLoopSpan-2,burstLoopEnd-2,loopBurstCc[3].second,loopBurstAutomation[2].second);
                        checkLevel(seam+burstLoopSpan+32,burstLoopStart+32,loopBurstCc[1].second,loopBurstAutomation[1].second);
                    }
                    for(unsigned track=0;track<4;++track)
                        require(reference->instrument(track)->logicalVoices()==1,
                                "The four-track reference did not establish its held note");
                };
                if(useBurstReference && !replayBurst)renderBurstReference(0,0);
#ifdef _WIN32
                struct DuskEditorOwner {
                    HWND window=nullptr;
                    ~DuskEditorOwner(){if(window){setApplicationWindowOwner(nullptr);DestroyWindow(window);}}
                } duskOwner;
                if(duskEditor){
                    duskOwner.window=CreateWindowExW(0,L"STATIC",L"Centweave 4K EQ 2 playback probe",
                        WS_OVERLAPPEDWINDOW|WS_VISIBLE,100,100,800,600,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
                    require(duskOwner.window,"Could not create 4K EQ 2 editor owner");
                    setApplicationWindowOwner(duskOwner.window);
                    app.prepareMainAudio(device->sampleRate(),device->pluginBridgeFrames());
                    require(app.openPluginEditor(app.engine_.effect(0,0)),"Could not open 4K EQ 2 native editor");
                    pumpVendorMessages();
                }
#else
                require(!duskEditor,"Native 4K EQ 2 playback probe needs Win32");
#endif
#ifdef _WIN32
                struct BurstLatencyBank {
                    HANDLE mapping=nullptr;
                    volatile LONG *owners=nullptr;
                    std::array<HANDLE,4> signals{},receipts{};
                    unsigned acknowledged=0;
                    bool published=false;
                    void clear() noexcept {
                        if(published){
                            SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_LATENCY_BANK",nullptr);
                            published=false;
                        }
                    }
                    ~BurstLatencyBank(){
                        clear();
                        for(auto handle:signals)if(handle)CloseHandle(handle);
                        for(auto handle:receipts)if(handle)CloseHandle(handle);
                        if(owners)UnmapViewOfFile(const_cast<LONG *>(owners));
                        if(mapping)CloseHandle(mapping);
                    }
                    bool arm(bool repeat){
                        const auto base=L"Local\\CentweaveBurstLatency-"+std::to_wstring(GetCurrentProcessId())+
                            L"-"+std::to_wstring(GetTickCount64());
                        const auto slots=repeat?6u:1u;
                        const auto bytes=slots*sizeof(LONG);
                        const auto suffix=repeat?L"-repeat":L"-owners";
                        mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,DWORD(bytes),(base+suffix).c_str());
                        if(!mapping)return false;
                        owners=static_cast<volatile LONG *>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,bytes));
                        if(!owners)return false;
                        for(unsigned i=0;i<slots;++i)InterlockedExchange(owners+i,0);
                        for(std::size_t i=0;i<signals.size();++i){
                            const auto name=base+L"-"+std::to_wstring(i);
                            signals[i]=CreateEventW(nullptr,FALSE,FALSE,name.c_str());
                            receipts[i]=CreateEventW(nullptr,FALSE,FALSE,(name+L"-ack").c_str());
                            if(!signals[i] || !receipts[i])return false;
                        }
                        published=SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_LATENCY_BANK",base.c_str())!=0;
                        return published;
                    }
                    bool received() noexcept {
                        for(std::size_t i=0;i<receipts.size();++i)
                            if(WaitForSingleObject(receipts[i],0)==WAIT_OBJECT_0)acknowledged|=1u<<i;
                        return acknowledged==15;
                    }
                    std::array<LONG,4> consumers() const noexcept {
                        std::array<LONG,4> result{};
                        for(std::size_t track=0;track<result.size();++track)
                            result[track]=InterlockedCompareExchange(owners+2+track,0,0);
                        return result;
                    }
                } latencyBank;
                struct DetachBurstAudioOwner {
                    AppShell &app;
                    Observer &observer;
                    ~DetachBurstAudioOwner(){
                        if(!observer.burstSignalAudioOwner)return;
                        if(app.device_ && !app.device_->stop())app.device_.reset();
                        observer.burstSignalAudioOwner=nullptr;
                    }
                } detachBurstAudioOwner{app,observer};
                if(autonomousBurst)require(latencyBank.arm(repeatBurst),"Could not create the four autonomous VST3 latency signals");
                if(repeatBurst)observer.burstSignalAudioOwner=latencyBank.owners;
#else
                require(!autonomousBurst,"Autonomous VST3 latency signals require Windows");
#endif
                const bool directRestartReserve=singlePdcRestart && std::getenv("CENTWEAVE_TEST_DEVICE_DIRECT_RESTART_RESERVE");
                app.engine_.setDirectVst3RestartReserve(directRestartReserve);
                app.coverDirectVst3OpeningRestarts_=shadowBurst;
                app.play();
#ifdef _WIN32
                if(autonomousBurst){
                    require(InterlockedCompareExchange(latencyBank.owners+(repeatBurst?1:0),0,0)>=4,
                            "The four live VST3 instances did not claim their restart signals");
                    if(!repeatBurst)latencyBank.clear();
                }
#endif
                const auto initialLatency=reservedDirectBurst?directBurstPdc:protectedProgramLoop?programProtectionFrames:
                    ((quadDevice?quadInitialLatency:oldBurstLatency)+bridge)*(mixedDevice?2u:1u);
                require(app.playing_ && app.engine_.latencyFrames()==initialLatency,
                        "Device restart fixture initial latency incorrect");
                if(replayBurst){
                    auto &engine=app.engine_;
                    const auto firstGeneration=engine.playbackGeneration();
                    const auto prepared=app.preparedDocument_;
                    require(prepared && *prepared==app.document_,"Replay did not begin with a prepared graph");
                    std::array<IInstrument *,4> original{};
                    for(unsigned track=0;track<original.size();++track)original[track]=engine.instrument(track);
                    auto &edited=*original.front();
                    const auto priorWatermark=directVst3ProjectEditWatermark(edited);
                    const auto firstDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    const auto waitFirstPass=[&](auto ready){
                        while(!ready() && std::chrono::steady_clock::now()<firstDeadline){
                            app.tick();
                            require(app.playing_ && app.device_.get()==device && device->running() &&
                                    !app.pluginFailure_ && !app.pluginRestartRecoveries_ &&
                                    engine.playbackGeneration()==firstGeneration,"Replay first device pass was interrupted");
                            std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        }
                        require(ready(),"Replay first device pass timed out");
                    };
                    waitFirstPass([&]{return engine.capturePosition()>=burstOrigin+replayFirstPassFrames;});
                    const auto editFrame=engine.capturePosition();
                    require(priorWatermark &&
                            edited.applyProjectParameter(replayEditParameter,replayEditValue)==replayEditValue,
                            "The running replay source did not accept its author parameter");
                    const auto editWatermark=directVst3ProjectEditWatermark(edited);
                    require(editWatermark && *editWatermark==*priorWatermark+1,
                            "The replay author parameter did not advance its watermark");
                    waitFirstPass([&]{return app.pluginStateUnsaved_ &&
                        engine.capturePosition()>=editFrame+replayFirstPassFrames+initialLatency+256;});
                    require(device->stop() && !device->running(),"Could not stop the first replay device pass");
                    const auto events=device->deviceEvents();
                    require(events.started==1 && events.stopped==1 && !events.streamDisrupted(),
                            "The first replay pass did not have one clean device start and stop");
                    const auto firstThrough=burstCapture.origin+burstCapture.size;
                    require(!burstCapture.lost && firstThrough>=editFrame+replayFirstPassFrames+initialLatency+256,
                            "The first replay pass did not capture the authored parameter");
                    const auto firstProbe=burstOrigin+256;
                    const auto initialCc=burstSeek?burstChaseCc:burstCc.front().second;
                    const auto initialRead=burstSeek?burstChaseRead:burstAutomation.front().second;
                    const auto expectedBefore=float(double(firstProbe)/65536.)*float(.5+.25*(initialCc/127.)+.25*initialRead);
                    const auto unfolded=firstThrough-64-initialLatency;
                    const auto at=burstLoop && unfolded>=burstLoopEnd?
                        burstLoopStart+(unfolded-burstLoopEnd)%burstLoopSpan:unfolded;
                    const auto before=burstCapture.samples[firstProbe+initialLatency-burstOrigin][0];
                    const auto after=burstCapture.samples[firstThrough-64-burstOrigin][0];
                    require(std::abs(before-expectedBefore)<1e-6f && std::abs(after-float(double(at)/65536.))<1e-6f,
                            "The first replay pass did not render distinct PCM after the author edit");
                    for(unsigned track=0;track<original.size();++track)
                        require(engine.instrument(track)==original[track] && original[track]->logicalVoices()==1,
                                "The first replay pass did not hold its original four notes");
                    app.stopAtPlaybackAnchor();
                    require(!app.playing_ && app.device_.get()==device && !device->running() &&
                            engine.playbackGeneration()!=firstGeneration && app.preparedDocument_==prepared &&
                            app.document_==*prepared && app.pluginStateUnsaved_ &&
                            directVst3ProjectEditWatermark(edited)==editWatermark,
                            "Stop did not retain the prepared graph and unsaved author parameter");
                    for(unsigned track=0;track<original.size();++track)
                        require(engine.instrument(track)==original[track] && !original[track]->logicalVoices(),
                                "Stop did not release the first pass's held notes");
                    renderBurstReference(editFrame,firstThrough);
                    burstCapture.size=0;
                    observer.signal.store(0,std::memory_order_relaxed);
                    observer.outputThrough.store(0,std::memory_order_relaxed);
                    observer.observedFrames=0;
                    observer.heard=false;
                    observer.resetGap.store(true,std::memory_order_relaxed);
                    device->enableTiming(true);
                    app.play();
                    require(app.playing_ && app.device_.get()==device && device->running() &&
                            engine.latencyFrames()==initialLatency && app.preparedDocument_==prepared &&
                            directVst3ProjectEditWatermark(edited)==editWatermark,
                            "Play did not restart the same prepared graph with the author parameter intact");
                    for(unsigned track=0;track<original.size();++track)
                        require(engine.instrument(track)==original[track],"Replay replaced an original processor");
                    std::cout<<"CT01_CONTINUITY_REPLAY origin="<<burstOrigin<<" firstThrough="<<firstThrough
                             <<" editFrame="<<editFrame<<" parameter="<<replayEditParameter
                             <<" value="<<replayEditValue<<" watermarkBefore="<<*priorWatermark
                             <<" watermarkAfter="<<*editWatermark<<" sameProcessors="<<original.size()
                             <<" releasedNotes="<<original.size()
                             <<" beforeSample="<<before<<" afterSample="<<after<<std::endl;
                }
                const auto generation=app.engine_.playbackGeneration();
                const auto *originalInsert=insertDeviceRestart?app.engine_.effect(0,0):nullptr;
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                std::uint64_t previous=0;
                unsigned signalAfterAdoption=0;
                bool adopted=false,triggered=!insertDeviceDry;
                std::uint64_t adoptedFrame=0;
                unsigned wakeEvents=0;
                const auto waitForTick=[&]{
                    if(burstRestartWake){
                        SDL_Event event{};
                        if(SDL_WaitEventTimeout(&event,2) && event.type==restartWake->type()){
                            ++wakeEvents;
                            if(traceBurstClock)burstClock.control("wake",app.engine_);
                        }
                        return;
                    }
#ifdef _WIN32
                    if(app.eventWaitSeconds()<=.002){
                        SDL_Delay(2);
                        return;
                    }
#endif
                    if(compareRestartWait){
                        SDL_Event event{};
                        if(SDL_WaitEventTimeout(&event,16) && restartWake && event.type==restartWake->type())
                            ++wakeEvents;
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                };
                if(retirementBurst){
                    auto &engine=app.engine_;
                    const auto progress=[&]{return burstLoop?engine.capturePosition():engine.position();};
                    const auto wait=[&](auto ready,auto tick){
                        while(!ready() && std::chrono::steady_clock::now()<deadline){
                            tick();
                            require(app.playing_ && app.device_.get()==device && device->running() &&
                                    !app.pluginFailure_ && !app.pluginRestartRecoveries_ &&
                                    engine.playbackGeneration()==generation && progress()>=previous,
                                    ("Isolated retirement burst interrupted playback: "+app.status_).c_str());
                            previous=progress();
                            waitForTick();
                        }
                        require(ready(),"Isolated retirement burst timed out");
                    };
                    const auto restartAfter=delayedBurst?delayedTriggerFloor:
                        burstShortLoop?burstLoopEnd+64+(burstLaterLoop?2*burstLoopSpan:0):
                        burstLaterLoop?8960u:burstSeek?4352u:0u;
                    wait([&]{return observer.signal.load(std::memory_order_acquire)>=4096 &&
                        progress()>=restartAfter;},[&]{app.tick();});
                    const auto triggerFrame=engine.capturePosition();
                    if(delayedBurst)require(triggerFrame>=delayedTriggerFloor && (burstLoop ||
                            (triggerFrame<burstCc.back().first && triggerFrame<burstAutomation.back().first)),
                            "The delayed restart missed its authored CC7 and Read window");
                    if(traceBurstClock){
                        burstClock.armed.store(true,std::memory_order_release);
                        burstClock.control("trigger",engine);
                    }
                    std::array<IInstrument *,4> outgoing{};
                    const auto restartMask=singlePdcRestart?1u<<fullPaddingTrack:15u;
                    const auto restartsTrack=[&](std::size_t track){return (restartMask&(1u<<track))!=0;};
                    for(std::size_t track=0;track<outgoing.size();++track){
                        outgoing[track]=engine.instrument(track);
                        require(outgoing[track]->latencyFrames()==oldBurstTrackLatency(track)+bridge,"Burst instrument had the wrong starting latency");
                        if(!restartsTrack(track))continue;
#ifdef _WIN32
                        if(autonomousBurst){
                            require(SetEvent(latencyBank.signals[track]),"Could not signal an audio-owned VST3 latency change");
                            continue;
                        }
#endif
                        require(outgoing[track]->setLiveParameter(1006,mixedPadding.empty()?.8125:.875),
                                "Could not trigger burst restart");
                    }
                    wait([&]{
                        const auto requested=engine.observePluginRestartRequests().sources;
#ifdef _WIN32
                        if(autonomousBurst)
                            return latencyBank.received() && (requested&restartMask)==restartMask &&
                                engine.capturePosition()>=triggerFrame+autonomousBurstHoldFrames;
#endif
                        return singlePdcRestart?requested==restartMask:(requested&restartMask)==restartMask;
                    },[&]{
                        if(traceBurstClock)burstClock.control("engineMainThreadTickEnter",engine);
                        engine.mainThreadTick();
                        if(traceBurstClock)burstClock.control("engineMainThreadTickExit",engine);
                    });
                    std::array<std::optional<std::uint64_t>,4> restartCuts;
                    if(burstPcm && (!nativeRestart || reservedDirectBurst || quickDirectBurst))for(std::size_t track=0;track<outgoing.size();++track){
                        if(!restartsTrack(track))continue;
                        restartCuts[track]=nativeRestart?directVst3RestartTransportCut(*outgoing[track]):
                            isolatedRestartTransportCut(*outgoing[track]);
                        require(restartCuts[track] && *restartCuts[track]>=triggerFrame,
                                "The worker did not publish its final transport frame");
                    }
                    if(lateBridgeBurst){
                        const auto lastCut=*std::ranges::max_element(restartCuts);
                        require(lastCut.has_value(),"Missing final cut for the late bridge fixture");
                        wait([&]{return progress()>=*lastCut+bridge+128;},[&]{engine.mainThreadTick();});
                        std::cout<<"FOUR_TRACK_BRIDGE_EXHAUSTED lastCut="<<*lastCut
                                 <<" prepareAfter="<<progress()<<std::endl;
                    }
                    double slowestMs=0;
                    bool observedDeferredRetirement=false;
                    const auto initialRetirements=engine.nativeRestartRetirementsServiced();
                    std::uint64_t maxRetirementsPerTick=0;
                    unsigned retirementTicks=0;
                    const auto serviceTick=[&]{
                        const auto previousRetirements=engine.nativeRestartRetirementsServiced();
                        const auto start=std::chrono::steady_clock::now();
                        if(traceBurstClock)burstClock.control("appTickEnter",engine);
                        app.tick();
                        if(traceBurstClock)burstClock.control("appTickExit",engine);
                        slowestMs=std::max(slowestMs,
                            std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
                        if(nativeRetirementOrder){
                            observedDeferredRetirement|=engine.deferredNativeRestartRetirementPending();
                            const auto retired=engine.nativeRestartRetirementsServiced()-previousRetirements;
                            maxRetirementsPerTick=std::max(maxRetirementsPerTick,retired);
                            retirementTicks+=retired!=0;
                            require(retired<=1,"One GUI service tick destroyed multiple stopped native VST3 instances");
                        }
                    };
                    std::array<AudioEngine::SourceRestartTiming,4> restartPhases{};
                    std::array<AudioEngine::SourceRestartTiming,4> repeatedPhases{};
                    struct ClearBurstTimings {
                        AppShell &app;
                        ~ClearBurstTimings(){app.sourceRestartTimings_={};}
                    } clearBurstTimings{app};
                    if(burstPcm || burstHeld)app.sourceRestartTimings_=restartPhases;
                    wait([&]{
                        for(std::size_t track=0;track<outgoing.size();++track)
                            if(restartsTrack(track) && engine.instrument(track)==outgoing[track])return false;
                        return !engine.playbackUpdatePending();
                    },[&]{
                        // Keep the device clock running while the control
                        // owner is deliberately late acknowledging the miss.
                        const auto hold=burstCapture.holdControlThrough.load(std::memory_order_acquire);
                        if(hold && progress()<hold)return;
                        serviceTick();
                    });
                    const auto handedOff=engine.capturePosition();
                    if(traceBurstClock){
                        burstClock.control("handoffObserved",engine);
                        burstClock.armed.store(false,std::memory_order_release);
                    }
                    if(!mixedPadding.empty()){
                        const auto cursor=engine.playbackCursorSnapshot();
                        require(cursor && cursor->loop==burstLoop && (!burstLoop ||
                                (cursor->loopStart==burstLoopStart && cursor->loopEnd==burstLoopEnd &&
                                 cursor->transportIteration>=burstLoopSpan)),
                                "Mixed direct padding did not play the requested timeline");
                        std::cout<<"FOUR_TRACK_MIXED_PDC_SCOPE fullTrack="<<fullPaddingTrack+1
                                 <<" loop="<<burstLoop<<" loopSpan="<<(burstLoop?burstLoopSpan:0)
                                 <<" completedLoopFrames="<<cursor->transportIteration
                                 <<" deviceRate="<<device->sampleRate()
                                 <<" devicePeriod="<<device->period()<<" restartMask="<<restartMask<<std::endl;
                    }
                    for(std::size_t track=0;track<outgoing.size();++track){
                        const auto target=restartsTrack(track)?newBurstTrackLatency(track):oldBurstTrackLatency(track);
                        require(engine.instrument(track)->latencyFrames()==target+bridge,
                                "Burst instrument reported an unexpected latency after the handoff");
                        if(opposingBurstLatency && restartsTrack(track))std::cout<<"FOUR_TRACK_OPPOSING_LATENCY track="<<track+1
                            <<" from="<<oldBurstTrackLatency(track)<<" to="<<target<<std::endl;
                    }
                    require(engine.latencyFrames()==(reservedDirectBurst?directBurstPdc:128+bridge),
                            "Burst changed global PDC incorrectly");
                    const auto postHandoffWait=mixedPadding.empty()?0u:directBurstPdc;
                    wait([&]{return progress()>=std::max<std::uint64_t>(
                        handedOff+2*bridge+2048+postHandoffWait,delayedBurstThrough);},serviceTick);
                    std::uint64_t repeatedTrigger=0,repeatedHandoff=0;
                    std::array<std::uint64_t,4> firstRoundShadow{};
                    std::array<long,4> firstConsumers{},repeatedConsumers{};
#ifdef _WIN32
                    if(repeatBurst){
                        wait([&]{return (burstCapture.releasePasses.load(std::memory_order_acquire)&15)==15;},serviceTick);
                        // Replacement sources must render a fresh matching audible prefix
                        // after the last outgoing source releases, before the second notice.
                        const auto recheckFrom=engine.capturePosition();
                        wait([&]{return engine.capturePosition()>=recheckFrom+512;},serviceTick);
                        firstConsumers=latencyBank.consumers();
                        std::array<IInstrument *,4> current{};
                        for(unsigned track=0;track<current.size();++track){
                            current[track]=engine.instrument(track);
                            firstRoundShadow[track]=engine.directVst3ShadowFrames(track);
                            require(firstConsumers[track]>0 && current[track]!=outgoing[track],
                                    "The first autonomous round did not adopt a distinct processor for each track");
                        }
                        latencyBank.acknowledged=0;
                        app.sourceRestartTimings_=repeatedPhases;
                        repeatedTrigger=engine.capturePosition();
                        for(auto signal:latencyBank.signals)
                            require(SetEvent(signal),"Could not signal the replacement's autonomous latency change");
                        wait([&]{
                            const auto requested=engine.observePluginRestartRequests().sources;
                            return latencyBank.received() && (requested&restartMask)==restartMask &&
                                engine.capturePosition()>=repeatedTrigger+autonomousBurstHoldFrames;
                        },[&]{engine.mainThreadTick();});
                        repeatedConsumers=latencyBank.consumers();
                        for(unsigned track=0;track<current.size();++track)
                            require(repeatedConsumers[track]>0 && repeatedConsumers[track]!=firstConsumers[track],
                                    "The second autonomous round did not reach a new audio-owned processor");
                        wait([&]{
                            for(unsigned track=0;track<current.size();++track)
                                if(engine.instrument(track)==current[track])return false;
                            return !engine.playbackUpdatePending();
                        },serviceTick);
                        repeatedHandoff=engine.capturePosition();
                        wait([&]{return (burstCapture.releasePasses.load(std::memory_order_acquire)&255)==255 &&
                            progress()>=repeatedHandoff+2048;},serviceTick);
                        for(unsigned track=0;track<current.size();++track)
                            require(engine.instrument(track)->latencyFrames()==oldBurstTrackLatency(track),
                                    "The repeated VST3 restart did not restore the track's original native latency");
                        require(engine.latencyFrames()==128,"The second autonomous round changed graph PDC");
                    }
#endif
                    for(std::size_t bus=2;bus<6;++bus)
                        require(engine.busPeak(bus)>.001f,"Burst failed to restore a sustained track on its routed bus");
                    if(nativeRetirementOrder){
                        const auto first=*std::ranges::min_element(burstCapture.adopted);
                        const auto last=*std::ranges::max_element(burstCapture.adopted);
                        const auto retirementStart=std::chrono::steady_clock::now();
                        wait([&]{return !engine.deferredNativeRestartRetirementPending();},serviceTick);
                        const auto idleCleanupMs=std::chrono::duration<double,std::milli>(
                            std::chrono::steady_clock::now()-retirementStart).count();
                        const auto retired=engine.nativeRestartRetirementsServiced()-initialRetirements;
                        const auto retirementPeak=engine.nativeRestartRetirementPeak();
                        const auto retirementCapacity=engine.nativeRestartRetirementCapacity();
                        std::cout<<"FOUR_TRACK_DIRECT_RETIRE_ORDER firstAdopted="<<first
                                 <<" lastAdopted="<<last<<" spread="<<last-first
                                 <<" observedDeferred="<<observedDeferredRetirement
                                 <<" retired="<<retired<<" retirementTicks="<<retirementTicks
                                 <<" maxRetiredPerTick="<<maxRetirementsPerTick
                                 <<" peak="<<retirementPeak<<" capacity="<<retirementCapacity
                                 <<" slowestControlMs="<<slowestMs<<" idleCleanupMs="<<idleCleanupMs<<std::endl;
                        require(first && observedDeferredRetirement && last-first<device->sampleRate()/4 &&
                                retired==outgoing.size() && retirementTicks==outgoing.size() &&
                                retirementPeak>1 && retirementPeak<=retirementCapacity &&
                                maxRetirementsPerTick==1 && slowestMs>=250.,
                                "Slow native VST3 termination delayed a waiting source or escaped single-instance service");
                    }
                    const auto stopped=device->stop();
                    const auto timing=device->callbackTiming();
#ifdef _WIN32
                    if(traceBurstClock && stopped){
                        LARGE_INTEGER frequency{};
                        QueryPerformanceFrequency(&frequency);
                        std::cout<<"FOUR_TRACK_BURST_CLOCK_SCOPE qpcHz="<<frequency.QuadPart
                                 <<" nativePeriod="<<device->period()<<" nativeRate="<<device->nativeSampleRate()
                                 <<" engineRate="<<device->sampleRate()<<" track="<<burstClock.source+1
                                 <<" wakeEnabled="<<burstRestartWake
                                 <<" nativePeriodId=unavailable callbackScope=miniaudioAppCallback"
                                 <<" callbacksDropped="<<burstClock.callbacksDropped
                                 <<" controlsDropped="<<burstClock.controlsDropped<<'\n';
                        for(unsigned i=0;i<burstClock.callbackCount;++i){
                            const auto &c=burstClock.callbacks[i];
                            std::cout<<"FOUR_TRACK_BURST_CLOCK_CALLBACK first="<<c.first<<" end="<<c.end
                                     <<" frames="<<c.frames<<" enterQpc="<<c.entered<<" beforeEngineQpc="<<c.beforeEngine
                                     <<" afterEngineQpc="<<c.afterEngine<<" leaveQpc="<<c.left<<'\n';
                        }
                        for(unsigned i=0;i<burstClock.controlCount;++i){
                            const auto &c=burstClock.controls[i];
                            std::cout<<"FOUR_TRACK_BURST_CLOCK_CONTROL stage="<<c.stage<<" frame="<<c.frame
                                     <<" qpc="<<c.time<<" captureReady="<<c.captureReady<<'\n';
                        }
                    }
#endif
                    if(burstHeld || burstShortLoop || useBurstReference)for(std::size_t track=0;track<outgoing.size();++track)
                        require(engine.instrument(track)->logicalVoices()==1,"Grouped handoff lost a held note");
                    if(singlePdcRestart)for(std::size_t track=0;track<outgoing.size();++track){
                        require(engine.instrument(track)->logicalVoices()==1,
                                "The single-source restart lost a held note");
                        if(restartsTrack(track))continue;
                        require(engine.instrument(track)==outgoing[track] &&
                                !engine.instrument(track)->processingSuspendedForRestart(),
                                "The single-source restart affected an untouched instrument");
                    }
                    unsigned postponedTracks=0;
                    if(burstPcm || burstHeld)for(std::size_t track=0;track<restartPhases.size();++track){
                        if(!restartsTrack(track))continue;
                        const auto &phase=restartPhases[track];
                        const auto adopted=burstCapture.adopted[track];
                        const auto released=burstCapture.outgoingReleased[track];
                        require(phase.channel==track && phase.quiescedFrame>=triggerFrame &&
                                phase.quiescedFrame<=phase.prepareStartFrame && phase.prepareStartFrame<=phase.publishFrame &&
                                phase.publishFrame<=adopted && adopted<released && released<=handedOff,
                                "Missing or out-of-order four-track restart markers");
                        std::cout<<"FOUR_TRACK_RESTART_PHASE track="<<track+1<<" quiesced="<<phase.quiescedFrame
                                 <<" prep="<<phase.prepareStartFrame<<" published="<<phase.publishFrame
                                 <<" queue="<<phase.queueFrame<<" adopted="<<adopted<<" outgoingReleased="<<released
                                 <<" captureMs="<<phase.captureMs<<" instanceMs="<<phase.instanceMs
                                 <<" prepareMs="<<phase.prepareMs<<" staged="<<phase.preparedDuringPreviousHandoff
                                 <<" asyncWorker="<<phase.preloadedWorker
                                 <<" directReserve="<<phase.preloadedDirectVst3
                                 <<" primedFrame="<<phase.primedFrame.value_or(0)
                                 <<" workerLaunchMs="<<phase.worker.launchMs<<'\n';
                        if(directRestartReserve && track==fullPaddingTrack)
                            require(phase.preloadedDirectVst3,"The zero-margin source did not use its preinitialized receiver");
                        if(traceBurstClock && (phase.directVst3.constructionAttempts || phase.preloadedDirectVst3)){
                            const auto &sdk=phase.directVst3;
                            std::cout<<"FOUR_TRACK_VST3_PREPARATION track="<<track+1
                                     <<" moduleMs="<<sdk.moduleMs<<" objectsMs="<<sdk.objectsMs
                                     <<" stateMs="<<sdk.stateMs<<" activationMs="<<sdk.activationMs
                                     <<" metadataMs="<<sdk.metadataMs<<" hostRestoreMs="<<sdk.restoreMs
                                     <<" cachedAutomation="<<phase.cachedDirectVst3Automation
                                     <<" automationMetadataMs="<<phase.automationMetadataMs
                                     <<" parameterFlushMs="<<sdk.parameterFlushMs<<" flushBuffersMs="<<sdk.flushBuffersMs
                                     <<" flushRoundTripMs="<<sdk.flushRoundTripMs<<" flushProcessMs="<<sdk.flushProcessMs
                                     <<" compatibilityMs="<<sdk.compatibilityMs<<" attempts="<<sdk.constructionAttempts
                                     <<" compatibilityFallbacks="<<sdk.compatibilityFallbacks<<'\n';
                        }
                        if(missPublishedBurst && phase.primedFrame==burstCapture.missedTargets.front()){
                            require(burstCapture.missedCount==missPublishedBurst &&
                                    adopted>burstCapture.missedTargets[missPublishedBurst-1],
                                    "A VST3 retry did not move past every forced missed publication");
                            ++postponedTracks;
                            std::cout<<"FOUR_TRACK_RETRY_PUBLICATION track="<<track+1
                                     <<" rejected="<<burstCapture.missedTargets.front()
                                     <<" lastRejected="<<burstCapture.missedTargets[missPublishedBurst-1]
                                     <<" count="<<burstCapture.missedCount<<" adopted="<<adopted<<std::endl;
                        }else if(requirePrimedBurst && track!=fullPaddingTrack)require(phase.primedFrame && *phase.primedFrame==adopted,
                            "A four-track replacement missed its primed adoption boundary");
                    }
                    if(repeatBurst){
                        for(unsigned track=0;track<repeatedPhases.size();++track){
                            const auto &phase=repeatedPhases[track];
                            const auto adopted=burstCapture.repeatedAdopted[track];
                            const auto released=burstCapture.repeatedOutgoingReleased[track];
                            require(burstCapture.adopted[track]>=triggerFrame+autonomousBurstHoldFrames &&
                                    burstCapture.outgoingReleased[track]<repeatedTrigger &&
                                    phase.channel==track && phase.quiescedFrame>=repeatedTrigger &&
                                    phase.quiescedFrame<=phase.prepareStartFrame &&
                                    phase.prepareStartFrame<=phase.publishFrame && phase.publishFrame<=adopted &&
                                    adopted>=repeatedTrigger+autonomousBurstHoldFrames && adopted<released,
                                    "The two autonomous rounds did not have separate holds and processor retirements");
                            const auto frames=engine.directVst3ShadowFrames(track);
                            require(frames>=firstRoundShadow[track],"The repeated shadow frame counter went backwards");
                            std::cout<<"CT01_CONTINUITY_REPEAT_TRACK track="<<track+1
                                     <<" firstConsumer="<<firstConsumers[track]<<" secondConsumer="<<repeatedConsumers[track]
                                     <<" adopted="<<adopted<<" released="<<released
                                     <<" firstShadowFrames="<<firstRoundShadow[track]
                                     <<" secondShadowFrames="<<frames-firstRoundShadow[track]<<std::endl;
                        }
                        std::cout<<"CT01_CONTINUITY_REPEAT firstTrigger="<<triggerFrame<<" firstHandoff="<<handedOff
                                 <<" secondTrigger="<<repeatedTrigger<<" secondHandoff="<<repeatedHandoff
                                 <<" holdFrames="<<autonomousBurstHoldFrames<<" graphDelay="<<engine.latencyFrames()<<std::endl;
                    }
                    if(missPublishedBurst)require(postponedTracks!=0,"The fixture did not miss a queued VST3 publication");
                    std::cout<<"RETIREMENT_BURST tracks="<<outgoing.size()<<" slowestControlMs="<<slowestMs
                             <<" trigger="<<triggerFrame<<" handedOff="<<handedOff
                             <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget
                             <<" restartWakes="<<wakeEvents<<" outputMuted=1"<<std::endl;
                    const auto events=device->deviceEvents();
                    require(stopped && timing.coherent && timing.callbacks && !timing.overBudget &&
                            !observer.invalid.load() && events.started==(replayBurst?2u:1u) &&
                            (!replayBurst || events.stopped==2) && !events.unexpectedStops &&
                            !events.rerouted && !events.interruptionBegan && (nativeRetirementOrder || slowestMs<150.),
                            "Four-track restart failed the callback or device session check");
                    if(burstPcm){
                        const auto oldDelay=reservedDirectBurst?directBurstPdc:bridge+oldBurstLatency;
                        // The transport retains its established compensation on a latency decrease.
                        const auto newDelay=reservedDirectBurst?directBurstPdc:bridge+128;
                        const auto firstOld=burstOrigin+oldDelay+256;
                        const auto firstNew=std::max(handedOff,repeatedHandoff)+2*bridge+256+postHandoffWait;
                        const auto through=std::max<std::uint64_t>(firstNew+512,delayedBurstThrough);
                        require(!burstCapture.lost && burstCapture.origin+burstCapture.size>=through &&
                                (!useBurstReference || burstReference.origin+burstReference.size>=through) &&
                                triggerFrame>=firstOld+512,"Missing four-track mixer capture");
                        const auto compare=[&](unsigned track,std::uint64_t first,unsigned delay,unsigned count=512){
                            float error=0;
                            for(auto frame=first;frame<first+count;++frame){
                                const auto index=frame-burstOrigin;
                                const auto measured=burstCapture.samples[index][track];
                                const auto unfolded=frame-delay;
                                const auto at=burstLoop && unfolded>=burstLoopEnd?
                                    burstLoopStart+(unfolded-burstLoopEnd)%burstLoopSpan:unfolded;
                                auto expected=useBurstReference?burstReference.samples[index][track]:float(double(at)/65536.);
                                if(burstControls && !useBurstReference){
                                    const auto cc=std::upper_bound(burstCc.begin(),burstCc.end(),at,
                                        [](auto cursor,const auto &edge){return cursor<edge.first;});
                                    const auto automation=std::upper_bound(burstAutomation.begin(),burstAutomation.end(),at,
                                        [](auto cursor,const auto &edge){return cursor<edge.first;});
                                    expected*=float(.5+.25*(std::prev(cc)->second/127.)+.25*std::prev(automation)->second);
                                }
                                require(std::isfinite(measured) && std::isfinite(expected),"Non-finite four-track mixer sample");
                                auto delta=std::abs(measured-expected);
                                if(strictBurst){
                                    const auto opposite=burstCapture.oppositeSamples[index][track];
                                    // Tracks 1 and 2 are hard-panned to separate monitor channels.
                                    const auto expectedOpposite=useBurstReference?burstReference.oppositeSamples[index][track]:
                                        (track<2?0.f:expected);
                                    require(std::isfinite(opposite) && std::isfinite(expectedOpposite),
                                            "Non-finite four-track opposite-channel sample");
                                    delta=std::max(delta,std::abs(opposite-expectedOpposite));
                                }
                                if(burstControls && error<=1e-6f && delta>1e-6f)
                                    std::cout<<"FOUR_TRACK_CONTROL_DIFFERENCE track="<<track+1<<" frame="<<frame
                                             <<" sourceFrame="<<at<<" expected="<<expected<<" got="<<measured<<std::endl;
                                error=std::max(error,delta);
                            }
                            return error;
                        };
                        unsigned quickDirectTracks=0;
                        bool continuousBurst=true;
                        if(strictBurst){
                            require(device->sampleRate()==48000 && oldDelay==newDelay &&
                                    initialLatency==oldDelay && app.engine_.latencyFrames()==newDelay,
                                    "Strict continuity requires 48 kHz and a stable graph delay");
                            if(autonomousBurst && burstShortLoop){
                                const auto firstSeam=std::uint64_t(burstLoopEnd)+newDelay;
                                auto heldSeam=firstSeam;
                                if(triggerFrame>=firstSeam)
                                    heldSeam+=((triggerFrame-firstSeam)/burstLoopSpan+1)*burstLoopSpan;
                                const auto holdEnd=triggerFrame+autonomousBurstHoldFrames;
                                require(firstOld<firstSeam && through>firstSeam+burstLoopSpan &&
                                        heldSeam<through && heldSeam<holdEnd && handedOff>=holdEnd,
                                        "Strict autonomous short-loop capture missed multiple wraps or a seam during the hold");
                                std::cout<<"CT01_CONTINUITY_LOOP firstSeam="<<firstSeam
                                         <<" heldSeam="<<heldSeam<<" holdEnd="<<holdEnd
                                         <<" comparedWraps="<<(through-1-firstSeam)/burstLoopSpan+1<<std::endl;
                            }
                            std::cout<<"CT01_CONTINUITY_SCOPE protection="<<protectedDirectBurst
                                     <<" loop="<<burstLoop<<" loopSpan="<<(burstLoop?burstLoopSpan:0)
                                     <<" graphDelay="<<newDelay<<" devicePeriod="<<device->period()
                                     <<" autonomous="<<autonomousBurst<<" shadow="<<shadowBurst
                                     <<" first="<<firstOld<<" end="<<through<<std::endl;
                            if(burstSeek)std::cout<<"CT01_CONTINUITY_SEEK beat="<<burstSeekBeat
                                <<" origin="<<burstOrigin<<" chasedFrame="<<burstChaseFrame<<std::endl;
                            if(delayedBurst){
                                const auto originalBound=burstOrigin+originalShadowFrames;
                                const auto holdEnd=triggerFrame+autonomousBurstHoldFrames;
                                const auto firstAdopted=*std::ranges::min_element(burstCapture.adopted);
                                const auto lastAdopted=*std::ranges::max_element(burstCapture.adopted);
                                const auto elapsed=triggerFrame-burstOrigin;
                                require(triggerFrame>originalBound && firstAdopted>=holdEnd &&
                                        (!ringBurst || elapsed/ringFrames>=2),
                                        "The delayed restart did not cross the previous shadow bound and full hold");
                                std::cout<<(ringBurst?"CT01_CONTINUITY_RING":"CT01_CONTINUITY_LATE");
                                if(ringBurst)std::cout<<" ringFrames="<<ringFrames<<" ringWraps="<<elapsed/ringFrames
                                    <<" captureCapacity="<<burstCapture.samples.size();
                                std::cout<<" origin="<<burstOrigin<<" originalBound="<<originalBound
                                         <<" trigger="<<triggerFrame<<" triggerElapsed="<<elapsed<<" holdEnd="<<holdEnd
                                         <<" firstAdopted="<<firstAdopted<<" lastAdopted="<<lastAdopted
                                         <<" comparedThrough="<<through<<std::endl;
                            }
                        }
                        for(unsigned track=0;track<outgoing.size();++track){
                            unsigned gap=0,longestGap=0,gapEnd=0;
                            for(auto frame=std::uint64_t(firstOld);frame<firstNew;++frame){
                                const auto value=burstCapture.samples[frame-burstOrigin][track];
                                require(std::isfinite(value),"Non-finite four-track mixer sample");
                                if(std::abs(value)<=1e-6f){++gap;continue;}
                                if(gap>longestGap){longestGap=gap;gapEnd=unsigned(frame);}
                                gap=0;
                            }
                            if(gap>longestGap){longestGap=gap;gapEnd=unsigned(firstNew);}
                            const auto oldError=compare(track,firstOld,oldDelay);
                            const auto newError=compare(track,firstNew,newDelay);
                            std::cout<<"FOUR_TRACK_RESTART_PCM isolated="<<!nativeRestart<<" track="<<track+1
                                     <<" gap="<<longestGap<<" gapEnd="<<gapEnd<<" oldError="<<oldError
                                     <<" newError="<<newError<<" comparedFrames=1024"<<std::endl;
                            if(strictBurst){
                                const auto error=compare(track,firstOld,newDelay,unsigned(through-firstOld));
                                const auto shadowFrames=engine.directVst3ShadowFrames(track);
                                const bool continuous=!longestGap && error<1e-6f &&
                                    burstCapture.adopted[track] && burstCapture.outgoingReleased[track] &&
                                    (!shadowBurst || (shadowFrames>0 && (!repeatBurst ||
                                        (firstRoundShadow[track]>0 && shadowFrames>firstRoundShadow[track]))));
                                continuousBurst&=continuous;
                                std::cout<<"CT01_CONTINUITY_TRACK track="<<track+1
                                         <<" comparedFrames="<<through-firstOld<<" channels=2"
                                         <<" gap="<<longestGap<<" gapEnd="<<gapEnd<<" shadowFrames="<<shadowFrames
                                         <<" maxError="<<error<<" continuous="<<continuous<<std::endl;
                                continue;
                            }
                            require(oldError<1e-6 && newError<1e-6,"Four-track restart shifted a mixer path");
                            if(!restartsTrack(track)){
                                const auto count=unsigned(firstNew+512-firstOld);
                                const auto error=compare(track,firstOld,newDelay,count);
                                require(!burstCapture.adopted[track] && !burstCapture.outgoingReleased[track] &&
                                        !longestGap && error<1e-6f,
                                        "The untouched instrument lost PCM during the single-source restart");
                                std::cout<<"SINGLE_TRACK_RESTART_UNCHANGED track="<<track+1<<" gap="<<longestGap
                                         <<" comparedFrames="<<count<<" error="<<error<<std::endl;
                                continue;
                            }
                            if(track==fullPaddingTrack){
                                const auto adopted=burstCapture.adopted[track];
                                const bool primed=restartPhases[track].primedFrame==adopted;
                                const auto first=adopted+(primed?0u:newDelay+64);
                                require(first+1024<=burstCapture.size && (singlePdcRestart || longestGap>0) && gapEnd<=first,
                                        "The exhausted direct source did not recover at its expected sample");
                                const auto error=compare(track,first,newDelay,1024);
                                std::cout<<"FOUR_TRACK_MIXED_PDC track="<<track+1<<" cut="<<*restartCuts[track]
                                         <<" adopted="<<adopted<<" first="<<first<<" gap="<<longestGap
                                         <<" primed="<<primed<<" error="<<error<<std::endl;
                                require(error<1e-6f,"The exhausted direct source did not recover aligned PCM");
                                if(singlePdcRestart){
                                    require(primed && (!longestGap || gapEnd==adopted),
                                            "The single full-budget source did not resume on its primed adoption frame");
                                    if(latePublicationFrames){
                                        const auto missed=burstCapture.firstPublicationTarget;
                                        const auto attempted=burstCapture.actualPublicationClock;
                                        require(missed && attempted>=missed+latePublicationFrames && adopted>missed,
                                                "A stale single-source publication did not move to a new boundary");
                                        std::cout<<"SINGLE_TRACK_RESTART_RETRY track="<<track+1<<" missed="<<missed
                                                 <<" attempted="<<attempted<<" adopted="<<adopted<<std::endl;
                                    }
                                }
                                continue;
                            }
                            if(requirePrimedBurst && !lateBridgeBurst && !missPublishedBurst && !quickDirectBurst)
                                require(!longestGap,"The primed four-track handoff left a silent interval");
                            if(lateBridgeBurst || (missPublishedBurst && !quickDirectBurst)){
                                const auto adopted=burstCapture.adopted[track];
                                const auto cut=*restartCuts[track];
                                const bool postponed=restartPhases[track].primedFrame==burstCapture.missedTargets.front();
                                const bool cold=missPublishedBurst==3 && postponed;
                                const auto first=adopted+64+(cold?newDelay:0);
                                require((!(lateBridgeBurst || postponed) || (longestGap && adopted>cut+bridge)) &&
                                        (!longestGap || (gapEnd>=adopted+(cold?newDelay:0) &&
                                            gapEnd<=first && gapEnd-longestGap>=cut+bridge)) &&
                                        first+1024<=burstCapture.size,
                                        "Late bridge replay shifted the start of the resumed output");
                                const auto error=compare(track,first,newDelay,1024);
                                std::cout<<"FOUR_TRACK_LATE_BRIDGE track="<<track+1<<" cut="<<cut
                                         <<" adopted="<<adopted<<" firstAudio="<<gapEnd<<" cold="<<cold
                                         <<" gap="<<longestGap<<" comparedFrames=1024 error="<<error<<std::endl;
                                require(error<1e-6f,"Late bridge replay shifted notes or controls after resuming");
                                continue;
                            }
                            if(quickDirectBurst){
                                const auto adopted=burstCapture.adopted[track];
                                const bool warmed=longestGap?gapEnd>=adopted && gapEnd<=adopted+64:
                                    restartPhases[track].primedFrame==adopted;
                                const auto firstAudio=longestGap?gapEnd:adopted;
                                if(latePublicationFrames && track==0){
                                    const auto missed=burstCapture.firstPublicationTarget;
                                    const auto attemptedAt=burstCapture.actualPublicationClock;
                                    const auto publishedTarget=restartPhases[track].primedFrame;
                                    require(missed && attemptedAt>=missed+latePublicationFrames,
                                            "The device did not expire the VST3 replay before queueing");
                                    const bool exhausted=latePublicationFrames>1024;
                                    require(exhausted?(!publishedTarget && !warmed && gapEnd==adopted+newDelay):
                                        (publishedTarget && *publishedTarget>missed && *publishedTarget==adopted && warmed),
                                        "Pre-publication VST3 miss did not use the expected warmed or cold recovery");
                                    std::cout<<"FOUR_TRACK_LATE_PUBLICATION track="<<track+1<<" missed="<<missed
                                             <<" attempted="<<attemptedAt<<" updatedTarget="<<publishedTarget.value_or(0)
                                             <<" adopted="<<adopted<<" firstAudio="<<gapEnd<<" exhausted="<<exhausted<<std::endl;
                                }
                                if(lateDirectRetry && restartPhases[track].primedFrame==burstCapture.missedTargets.front()){
                                    const auto missed=burstCapture.missedTargets.front();
                                    const auto heldThrough=burstCapture.holdControlThrough.load(std::memory_order_relaxed);
                                    const auto replayed=[&](const auto &edge){return edge.first>missed && edge.first<adopted;};
                                    require(adopted>=heldThrough && warmed,
                                            "Late direct VST3 retry discarded its warmed replacement");
                                    require(burstControls && std::ranges::any_of(burstCc,replayed) &&
                                            std::ranges::any_of(burstAutomation,replayed),
                                            "Late VST3 retry did not replay real control and automation edges");
                                    std::cout<<"FOUR_TRACK_LATE_WARM_RETRY track="<<track+1<<" missed="<<missed
                                             <<" heldThrough="<<heldThrough<<" adopted="<<adopted<<std::endl;
                                }
                                if(missPublishedBurst==2 && restartPhases[track].primedFrame==burstCapture.missedTargets.front())
                                    require(!warmed && gapEnd==adopted+newDelay,"Direct VST3 did not use its bounded ordinary fallback");
                                const auto first=adopted+(warmed && oldBurstTrackLatency(track)==128?0u:64u)+(warmed?0:newDelay);
                                require(first+1024<=burstCapture.size && firstAudio>=adopted && firstAudio<=first,
                                        "Direct VST3 did not resume within its latency and adoption fade");
                                if(warmed)++quickDirectTracks;
                                const auto error=compare(track,first,newDelay,1024);
                                std::cout<<"FOUR_TRACK_DIRECT_QUICK_PRIME track="<<track+1<<" cut="<<*restartCuts[track]
                                         <<" adopted="<<adopted<<" firstAudio="<<firstAudio<<" warmed="<<warmed
                                         <<" gap="<<longestGap<<" comparedFrames=1024 error="<<error<<std::endl;
                                require(error<1e-6f,"Direct restart shifted notes or controls after resuming");
                                continue;
                            }
                            if(reservedDirectBurst || ((burstLowerLatency || opposingBurstLatency) &&
                               !nativeRestart && requirePrimedBurst && !burstLoop)){
                                const auto adopted=burstCapture.adopted[track];
                                const auto first=std::uint64_t(firstOld),end=firstNew+512;
                                const auto error=compare(track,first,newDelay,unsigned(end-first));
                                std::cout<<(reservedDirectBurst?"FOUR_TRACK_DIRECT_PDC":
                                           opposingBurstLatency?"FOUR_TRACK_ISOLATED_OPPOSING":"FOUR_TRACK_ISOLATED_DECREASE")
                                         <<" track="<<track+1<<" cut="<<*restartCuts[track]
                                         <<" adopted="<<adopted<<" first="<<first<<" end="<<end
                                         <<" pdc="<<newDelay<<" error="<<error<<std::endl;
                                const auto runway=reservedDirectBurst?directBurstPdc-oldBurstTrackLatency(track):bridge;
                                require((reservedDirectBurst?adopted+64:adopted)<=*restartCuts[track]+runway && error<1e-6f,
                                    "VST3 handoff lost content while the mixer still had compensated audio");
                                continue;
                            }
                            if(burstLoop){
                                const auto adopted=burstCapture.adopted[track];
                                std::uint64_t seam=burstLoopEnd+(burstLaterLoop?burstLoopSpan:0u);
                                if(burstShortLoop){
                                    require(adopted>=burstLoopEnd && adopted>=newDelay && restartCuts[track],
                                            "Short-loop source did not publish a wrapped handoff");
                                    seam=burstLoopEnd+(adopted-burstLoopEnd)/burstLoopSpan*burstLoopSpan;
                                    const auto warmStart=adopted-newDelay;
                                    require(warmStart<seam && adopted<=*restartCuts[track]+bridge &&
                                            (!burstLaterLoop || (seam>burstLoopEnd && warmStart<seam-burstLoopSpan)),
                                            "Short-loop replay missed its earlier loop pass or DSP deadline");
                                }else{
                                    const auto offset=burstLaterLoop?burstLoopSpan:0u;
                                    require(adopted==seam-1 && restartCuts[track] && *restartCuts[track]>=offset &&
                                            *restartCuts[track]+bridge>=seam,
                                            "The pre-wrap handoff did not use the expected loop pass and DSP deadline");
                                }
                                // Opposing changes keep the graph's starting delay
                                // on every track, including the increasing ones.
                                const auto first=burstLowerLatency || opposingBurstLatency?
                                    std::uint64_t(firstOld):adopted+64;
                                const auto through=seam+newDelay+512;
                                require(through<=burstCapture.size,"Loop handoff PCM window is incomplete");
                                const auto error=compare(track,first,newDelay,unsigned(through-first));
                                std::cout<<"FOUR_TRACK_RESTART_WRAP track="<<track+1<<" cut="<<*restartCuts[track]
                                         <<" adopted="<<adopted<<" seam="<<seam<<" first="<<first
                                         <<" end="<<through<<" error="<<error<<std::endl;
                                require(error<1e-6,"The primed loop handoff changed the buffered tail or next-pass controls");
                                continue;
                            }
                            if(burstControls){
                                const auto adopted=burstCapture.adopted[track];
                                require(restartCuts[track] && *restartCuts[track]<burstCc[1].first && adopted>burstAutomation[1].first &&
                                        std::ranges::any_of(burstCc,[&](const auto &point){return point.first==adopted;}),
                                        "Control fixture missed either the worker replay window or the adoption sample");
                                const auto first=adopted+64;
                                const auto through=burstAutomation.back().first+newDelay+128;
                                const auto error=compare(track,first,newDelay,unsigned(through-first));
                                std::cout<<"FOUR_TRACK_RESTART_CONTROLS track="<<track+1<<" cut="<<*restartCuts[track]
                                         <<" adopted="<<adopted<<" first="<<first<<" end="<<through<<" error="<<error<<std::endl;
                                require(error<1e-6,"Primed source changed the rendered MIDI CC or automation timing");
                                continue;
                            }
                            if(!restartCuts[track] || !longestGap)continue;
                            const auto missingAt=std::uint64_t(gapEnd)-longestGap;
                            const auto cut=*restartCuts[track];
                            require(cut<=restartPhases[track].quiescedFrame && missingAt>=cut+bridge &&
                                    missingAt<cut+bridge+128 && missingAt>=newDelay,
                                    "The worker cut disagrees with the drained old audio and its fade");

                            // Validate the missing interval on a private replacement before
                            // attempting timed adoption of a primed instance in the live graph.
                            const auto &channel=app.document_.channels[track];
                            const auto rate=device->sampleRate();
                            auto warmed=makeRemotePlugin(app.pluginWorkerExecutable(true),fixture,rate,channel.preset,
                                                         channel.pluginState,bridge);
                            require(warmed->latencyFrames()==newDelay,"Warm replay restored the wrong DSP latency");
                            const auto bpm=app.document_.bpm;
                            const auto render=[&](std::uint64_t frame,unsigned frames,float *pcm){
                                warmed->setEventProjectFrame(std::int64_t(frame));
                                warmed->setTransportSamplePosition(std::int64_t(frame));
                                warmed->setTransport(bpm,double(frame)*bpm/(60*rate),4,4,true,false,0,0);
                                warmed->render(pcm,int(frames));
                            };
                            std::array<float,512> pcm{};
                            const auto primeStart=missingAt-newDelay;
                            const auto primeBegan=std::chrono::steady_clock::now();
                            warmed->setPlaybackPreparation(true,{},true);
                            require(warmed->noteOn(1,440,1),"Warm replay rejected the held note");
                            for(auto frame=primeStart;frame<missingAt;){
                                const auto frames=unsigned(std::min<std::uint64_t>(256,missingAt-frame));
                                render(frame,frames,pcm.data());
                                frame+=frames;
                            }
                            warmed->setPlaybackPreparation(false);
                            require(!warmed->takeProcessingError(),"Could not pre-render the missing interval");
                            const auto primeMs=std::chrono::duration<double,std::milli>(
                                std::chrono::steady_clock::now()-primeBegan).count();
                            float warmError=0;
                            std::exception_ptr warmErrorState;
                            std::thread audioOwner([&]{
                                try{
                                    const auto start=std::chrono::steady_clock::now();
                                    for(auto frame=missingAt;frame<gapEnd;){
                                        std::this_thread::sleep_until(start+std::chrono::microseconds(
                                            std::int64_t(double(frame-missingAt)*1e6/rate)));
                                        const auto frames=unsigned(std::min<std::uint64_t>(256,gapEnd-frame));
                                        render(frame,frames,pcm.data());
                                        require(!warmed->takeProcessingError() && warmed->copyOutputBus(0,pcm.data(),int(frames)),
                                                "A prepared bridge could not continue on the audio owner");
                                        for(unsigned i=0;i<frames;++i){
                                            const auto expected=float(double(frame+i-newDelay)/65536.);
                                            require(std::isfinite(pcm[2*i]) && std::isfinite(pcm[2*i+1]),
                                                    "Invalid pre-rendered audio");
                                            warmError=std::max({warmError,std::abs(pcm[2*i]-expected),std::abs(pcm[2*i+1]-expected)});
                                        }
                                        frame+=frames;
                                    }
                                }catch(...){warmErrorState=std::current_exception();}
                            });
                            audioOwner.join();
                            if(warmErrorState)std::rethrow_exception(warmErrorState);
                            require(warmError<1e-6 && warmed->logicalVoices()==1,
                                    "The primed bridge shifted PCM or lost the held voice");
                            std::cout<<"FOUR_TRACK_RESTART_WARM track="<<track+1<<" cut="<<cut
                                     <<" firstMissing="<<missingAt<<" warmStart="<<primeStart
                                     <<" comparedFrames="<<longestGap<<" error="<<warmError
                                     <<" primeMs="<<primeMs<<'\n';
                        }
                        if(strictBurst)
                            require(continuousBurst,"Four-track VST3 restart failed full-window zero-silence PCM continuity");
                        if(!strictBurst && quickDirectBurst && missPublishedBurst<2)
                            require(quickDirectTracks!=0,"The direct fixture never heard a warmed receiver");
                    }
                    return 0;
                }
                if(simultaneousDevice){
                    auto &engine=app.engine_;
                    const bool activationOnly=deviceSampleClock || (!mixedDevice && std::getenv("CENTWEAVE_TEST_DEVICE_ACTIVATION_ONLY"));
                    auto wait=[&](auto ready,auto tick){
                        while(!ready() && std::chrono::steady_clock::now()<deadline){
                            tick();
                            const auto position=engine.position();
                            require(app.playing_ && !app.pluginFailure_ && app.device_.get()==device && device->running() &&
                                    engine.playbackGeneration()==generation && position>=previous && !app.pluginRestartRecoveries_,
                                    ("Simultaneous device restart interrupted playback: "+app.status_).c_str());
                            previous=position;
                            waitForTick();
                        }
                        require(ready(),("Simultaneous device restart did not complete: "+app.status_).c_str());
                    };
                    const auto heard=[&](unsigned frames){
                        return std::all_of(observer.channels.begin(),observer.channels.end(),[&](const auto &channel){
                            return channel.signal.load(std::memory_order_acquire)>=frames;
                        });
                    };
                    wait([&]{return heard(4096);},[&]{app.tick();});
                    const auto original=app.document_;
                    const std::array<IInstrument *,2> outgoing{engine.instrument(0),engine.instrument(1)};
                    const auto triggerPosition=engine.position();
                    const auto *oldEffect=mixedDevice?engine.effect(3,0):nullptr;
                    auto *other=mixedDevice?engine.effect(3,0):outgoing[1];
                    const auto parameter=activationOnly?1006u:1002u;
                    const double parameterValue=activationOnly?.8125:.25;
                    require(outgoing[0]->setLiveParameter(parameter,parameterValue) && other &&
                            other->setLiveParameter(parameter,parameterValue),
                            "Could not queue a simultaneous device latency change");
                    // Observe both requests before allowing the UI to recover either.
                    wait([&]{
                        const auto requests=engine.observePluginRestartRequests();
                        return mixedDevice?(requests.sources==1u && requests.effects[3]==1u):((requests.sources&3u)==3u);
                    },[&]{engine.mainThreadTick();});
                    std::array<AudioEngine::SourceRestartTiming,2> phases{};
                    std::array<std::uint64_t,2> adoptedFrames{};
                    unsigned published=0, paints=0, controlTicks=0;
                    const auto recordAdoption=[&]{
                        if(published && !adoptedFrames[published-1]){
                            const auto frame=engine.sourceRestartAdoptedFrame();
                            if(frame>=phases[published-1].publishFrame)adoptedFrames[published-1]=frame;
                        }
                    };
                    using FrameClock=PluginRestartFrameSchedule::Clock;
                    PluginRestartFrameSchedule paintSchedule(FrameClock::now());
                    if(paintScenario){
                        using namespace std::chrono_literals;
                        const auto firstFrame=FrameClock::time_point{}+32ms;
                        PluginRestartFrameSchedule rules(firstFrame);
                        require(!rules.defer(firstFrame,true,false),"Initial paint was deferred");
                        rules.frameCompleted(firstFrame);
                        require(!rules.defer(firstFrame+2ms,true,true) && !rules.defer(firstFrame+2ms,false,false),
                                "Restart priority swallowed UI activity or idle work");
                        require(rules.defer(firstFrame+2ms,true,false) && !rules.overdue(firstFrame+15ms) &&
                                rules.waitLimit(firstFrame+15ms,.016)<.002,
                                "Restart did not leave time for the next paint");
                        require(rules.overdue(firstFrame+16ms) && !rules.defer(firstFrame+16ms,true,false),
                                "Busy restart starved the next paint");
                    }
                    wait([&]{
                        const bool otherRecovered=mixedDevice?engine.effect(3,0)!=oldEffect:engine.instrument(1)!=outgoing[1];
                        return engine.instrument(0)!=outgoing[0] && otherRecovered && !engine.effectReplacementPending() &&
                               !engine.playbackUpdatePending() && !app.liveSourceRestartPending_;
                    },[&]{
                        recordAdoption();
                        if(!paintScenario)app.tick();
                        else if(paintPriority && paintSchedule.defer(FrameClock::now(),
                                    app.eventWaitSeconds()<=.002,gui.anyActive())){
                            app.tick();
                            ++controlTicks;
                        }else{
                            frame();
                            ++paints;
                            SDL_Delay(12); // Controlled presenter cost, identical in both runs.
                            paintSchedule.frameCompleted(FrameClock::now());
                        }
                        if(restartTiming.queueFrame && (!published || phases[published-1].queueFrame!=restartTiming.queueFrame)){
                            require(published<phases.size(),"More than two simultaneous restart publications");
                            phases[published++]=restartTiming;
                        }
                    });
                    recordAdoption();
                    require(published==(mixedDevice?1u:2u),"Expected device source restart phases were not observed");
                    if(wakeProbe.active)require(phases[1].preparedDuringPreviousHandoff && observer.restartWakes.load()==3,
                        "Already-acknowledged second track did not receive the separate retirement wake");
                    const auto otherLatency=mixedDevice?engine.effect(3,0)->latencyFrames():engine.instrument(1)->latencyFrames();
                    require(engine.latencyFrames()==(128+bridge)*(mixedDevice?2u:1u) &&
                            engine.instrument(0)->latencyFrames()==128+bridge && otherLatency==128+bridge &&
                            (!mixedDevice || engine.instrument(1)==outgoing[1]),
                            "Simultaneous device restart retained the old latency or replaced an unrelated source");
                    const std::array<unsigned,2> recovered{observer.channels[0].signal.load(),observer.channels[1].signal.load()};
                    wait([&]{return observer.channels[0].signal.load()>=recovered[0]+2048 &&
                                    observer.channels[1].signal.load()>=recovered[1]+2048;},[&]{app.tick();});
                    const auto timing=device->callbackTiming();
                    const auto events=device->deviceEvents();
                    if(!timing.coherent || !timing.callbacks || timing.overBudget || observer.invalid.load() ||
                       events.started!=1 || events.unexpectedStops || events.rerouted || events.interruptionBegan){
                        std::cerr<<"RESTART_DEVICE_FAILURE coherent="<<timing.coherent<<" callbacks="<<timing.callbacks
                                 <<" overBudget="<<timing.overBudget<<" maxLoad="<<timing.maxLoad
                                 <<" invalid="<<observer.invalid.load()<<" started="<<events.started
                                 <<" unexpectedStops="<<events.unexpectedStops<<" rerouted="<<events.rerouted
                                 <<" interruptions="<<events.interruptionBegan<<std::endl;
                        throw std::runtime_error("Simultaneous restart failed the callback or device session check");
                    }
                    auto expected=original;
                    for(std::size_t i=0;i<(mixedDevice?1u:outgoing.size());++i){
                        expected.channels[i].pluginState=app.document_.channels[i].pluginState;
                        if(!activationOnly)
                            std::swap(expected.channels[i].pluginOutputRoutes[1],expected.channels[i].pluginOutputRoutes[2]);
                    }
                    if(activationOnly)for(const auto &phase:phases)
                        require(phase.initializedFromActivatedState,"Device replacement did not start at the activated latency");
                    if(mixedDevice)expected.mixer[3].effects.front().state=app.document_.mixer[3].effects.front().state;
                    require(expected==app.document_ && *app.preparedDocument_==expected &&
                            engine.busPeak(2)>.001f && engine.busPeak(3)>.001f,
                            "Simultaneous device restart lost the authored notes or mixer routes");
                    if(deviceSampleClock){
                        const auto oldDelay=bridge+64;
                        const auto newDelay=engine.latencyFrames();
                        const auto capturedEnd=observer.outputThrough.load(std::memory_order_acquire);
                        for(unsigned side=0;side<observer.channels.size();++side){
                            const auto gapEnd=observer.channels[side].gapEnd.load(std::memory_order_relaxed);
                            const auto gap=observer.channels[side].longestGap.load(std::memory_order_relaxed);
                            const auto adoption=adoptedFrames[side];
                            const auto stableFrame=gap?std::uint64_t(gapEnd)+64:adoption+newDelay+64;
                            require(adoption && (!gap || gapEnd>=adoption) &&
                                    stableFrame+512<=capturedEnd && 2*std::size_t(stableFrame+512)<=observer.captured.size() &&
                                    oldDelay+768<=triggerPosition,
                                    "Missing captured audio around a source's restart");
                            const auto compare=[&](unsigned from,unsigned count,unsigned delay){
                                float error=0;
                                for(unsigned f=from;f<from+count;++f){
                                    const auto expectedSample=float(double(f-delay)/65536.);
                                    error=std::max(error,std::abs(observer.captured[std::size_t(f)*2+side]-expectedSample));
                                }
                                return error;
                            };
                            const auto oldError=compare(oldDelay+256,512,oldDelay);
                            const auto newError=compare(unsigned(stableFrame),512,newDelay);
                            std::cout<<"RESTART_DEVICE_PCM_CLOCK channel="<<side+1
                                     <<" oldDelay="<<oldDelay<<" newDelay="<<newDelay
                                     <<" gap="<<gap<<" adoptToAudio="<<(gap?gapEnd-adoption:0)
                                     <<" gapStartRelativeToAdoption="
                                     <<(gap?std::int64_t(gapEnd)-gap-std::int64_t(adoption):0)
                                     <<" oldError="<<oldError<<" newError="<<newError
                                     <<" comparedFrames=1024"<<std::endl;
                            require(oldError<1e-6 && newError<1e-6,"Device restart shifted its plugin's sample timeline");
                        }
                    }
                    if(mixedDevice)require(!observer.channels[1].longestGap.load(),
                                           "Unchanged source lost dry audio while the Insert restarted");
                    std::cout<<(mixedDevice?"PASS mixed device latency restart isolated=":
                                           "PASS simultaneous device latency restart isolated=")<<!nativeRestart
                             <<" rate="<<device->sampleRate()<<" period="<<device->period()<<" bridge="<<bridge
                             <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget
                             <<" leftGap="<<observer.channels[0].longestGap.load()
                             <<" rightGap="<<observer.channels[1].longestGap.load()
                             <<" masterGap="<<observer.longestGap.load()
                             <<" leftGapEnd="<<observer.channels[0].gapEnd.load()
                             <<" rightGapEnd="<<observer.channels[1].gapEnd.load()
                             <<" deviceRestartWakes="<<observer.restartWakes.load()
                             <<" advancedFrames="<<engine.position()-triggerPosition<<" outputMuted=1"<<std::endl;
                    if(paintScenario){
                        require(paints && (!paintPriority || controlTicks),"Paint priority path was not exercised");
                        std::cout<<"RESTART_PAINT priority="<<paintPriority<<" paints="<<paints
                                 <<" controlTicks="<<controlTicks<<" simulatedPresenterMs=12"<<std::endl;
                    }
                    for(unsigned i=0;i<published;++i){
                        const auto &phase=phases[i];
                        std::cout<<"SIMULTANEOUS_RESTART_PHASE index="<<i+1<<" trigger="<<triggerPosition
                                 <<" quiesced="<<phase.quiescedFrame<<" captureStart="<<phase.prepareStartFrame
                                 <<" queue="<<phase.queueFrame<<" adopted="<<adoptedFrames[i]<<" captureMs="<<phase.captureMs
                                 <<" instanceMs="<<phase.instanceMs<<" prepareMs="<<phase.prepareMs
                                 <<" workerLaunchMs="<<phase.worker.launchMs<<" workerPluginMs="<<phase.worker.pluginMs
                                 <<" workerReplyMs="<<phase.worker.replyMs<<" workerSetupMs="<<phase.worker.workerSetupMs
                                 <<" workerClientMs="<<phase.worker.clientMs
                                 <<" workerBridgeMs="<<phase.worker.bridgeSetupMs
                                 <<" stagedWhileDraining="<<phase.preparedDuringPreviousHandoff
                                 <<" activatedStateInitialization="<<phase.initializedFromActivatedState<<std::endl;
                    }
                    return 0;
                }
                if(privateDeviceRestart){
                    std::optional<DelayedRestartTrace> slowTrace;
                    const bool slowLoopConstruction=privateLoopRestart && std::getenv("CENTWEAVE_TEST_SLOW_LOOP_CONSTRUCTION");
                    if(slowLoopConstruction)
                        slowTrace.emplace("HARD_LOOP_CONSTRUCTION",std::chrono::milliseconds(2100));
                    else if(privateDeviceRetry && std::getenv("CENTWEAVE_TEST_DELAY_RESTART_LOG"))
                        slowTrace.emplace("PROGRAM_RESTART_WINDOW",std::chrono::milliseconds(220));
                    const auto authored=app.document_;
                    const auto initialLatency=app.engine_.latencyFrames();
                    require(!protectedProgramLoop || (initialLatency==programProtectionFrames &&
                            app.engine_.renderInstrument(0)->latencyFrames()==initialLatency),
                            "Protection must be reserved inside the independent VST3 playback receiver");
                    const auto protectionShift=protectedProgramLoop?initialLatency-64u:0u;
                    const auto referenceDelay=bridge+protectionShift;
                    require(device->sampleRate()==48000 && app.engine_.hasPreparedProgramSource(0),
                            "Prepared device fixture did not start the 48 kHz independent receiver");
                    const auto wait=[&](auto ready,std::source_location location=std::source_location::current()){
                        while(!ready() && std::chrono::steady_clock::now()<deadline){
                            app.tick();
                            require(app.playing_ && !app.pluginFailure_ &&
                                    app.engine_.playbackGeneration()==generation,
                                    ("Prepared device restart changed transport: "+app.status_).c_str());
                            waitForTick();
                        }
                        require(ready(),("Prepared device restart timed out at fixture line "+
                            std::to_string(location.line())+": "+app.status_).c_str());
                    };
                    if(preRestartManualTest){
                        if(stableLoopPrefix){
                            wait([&]{return app.engine_.position()>=privateHistoryFrames+16000;});
                            require(app.engine_.previewTimelineParameter(0,1002,.82,true),
                                    "Could not queue a second stable history group before VST3 restart");
                        }
                        wait([&]{return app.engine_.position()>=privateHistoryFrames+20000;});
                        require(app.engine_.previewTimelineRead(0,1002,false) &&
                                app.engine_.previewTimelineParameter(0,1002,.9,true),
                                "Could not start a manual override before the VST3 restart");
                    }
                    if(loopInheritedHistory)wait([&]{
                        return app.engine_.capturePosition()>=privateHistoryFrames+loopFixtureLength+4096;
                    });
                    const auto triggerFrame=privateHistoryFrames+((linearCoverTest && !openingLinearCoverTest) || loopManualHistory?32768:shortWrapCover?12800:8192);
                    const auto readyForSignal=[&]{return app.engine_.position()>=triggerFrame && observer.signal.load()>4096;};
                    if(openingLinearCoverTest){
                        // The recovery spare must exist even if this is the
                        // first control visit since transport start.
                        while(!readyForSignal() && std::chrono::steady_clock::now()<deadline)SDL_Delay(1);
                        require(readyForSignal(),"WASAPI did not reach the early restart position");
                    }else wait(readyForSignal);
                    const auto before=observer.lastRight.load(std::memory_order_relaxed);
                    require(std::abs(before-(preRestartManualTest?manualReference:referenceLevels[0]))<1e-5f,
                            "Prepared device fixture did not match the reference auxiliary output");
                    if(privateDeviceNativeWake)SDL_FlushEvent(restartWake->type());
                    // The direct wake case requests the restart from process(),
                    // before a controller feedback tick could run on this thread.
                    bool signalled=false;
                    std::uint64_t signalFrame=0,acknowledgedFrame=0;
                    std::chrono::steady_clock::time_point signalTime,acknowledgedTime;
#ifdef _WIN32
                    if(loopCoverSignal.event){
                        if(linearCoverTest){
                            // Let the reserve finish its last requested batch.
                            // Keep it parked until the live processor has consumed the signal.
                            const auto parkedUntil=app.engine_.position()+2048;
                            while(app.engine_.position()<parkedUntil && std::chrono::steady_clock::now()<deadline)
                                SDL_Delay(1);
                            require(app.engine_.position()>=parkedUntil,"The audio device did not advance while the spare was parked");
                        }
                        if(manualCoverTest || openingLinearCoverTest || shortWrapCover)observer.resetGap.store(true,std::memory_order_release);
                        signalFrame=app.engine_.capturePosition();
                        signalTime=std::chrono::steady_clock::now();
                        require(SetEvent(loopCoverSignal.event),"Prepared device restart signal was not queued");
                        require(WaitForSingleObject(loopCoverSignal.ack,500)==WAIT_OBJECT_0,
                                "The playing VST3 processor did not acknowledge the restart signal");
                        acknowledgedTime=std::chrono::steady_clock::now();
                        acknowledgedFrame=app.engine_.capturePosition();
                        signalled=true;
                    }
#endif
                    const auto firstRestartOutput=observer.outputThrough.load(std::memory_order_acquire);
                    unsigned stalledLoopThrough=0;
                    if(stalledOpeningLoop){
                        const auto through=firstRestartOutput+1536;
                        while(observer.outputThrough.load(std::memory_order_acquire)<through &&
                              std::chrono::steady_clock::now()<deadline)SDL_Delay(1);
                        stalledLoopThrough=observer.outputThrough.load(std::memory_order_acquire);
                        require(signalled && stalledLoopThrough>=through && stalledLoopThrough<loopFixtureLength &&
                                stalledLoopThrough>coverControlOn+64,
                                "The loop did not cross its CC step while the control owner was parked");
                    }
                    if(!signalled)require(app.engine_.previewTimelineParameter(0,1005,privateDeviceNativeWake?.9375:.875,true),
                                         "Prepared device restart trigger was not queued");
                    if(privateDeviceNativeWake){
                        SDL_Event event;
                        while(!wakeEvents && std::chrono::steady_clock::now()<deadline){
                            if(SDL_WaitEventTimeout(&event,16) && event.type==restartWake->type())++wakeEvents;
                        }
                        require(wakeEvents && !app.engine_.linearRestartNeedsService(),
                                "Direct audio restart did not wake SDL before the control tick");
                    }
                    const auto firstControlFrame=app.engine_.capturePosition();
                    const auto firstControlTime=std::chrono::steady_clock::now();
                    const auto firstWrap=privateHistoryFrames+coverCaptureBase+loopFixtureLength;
                    wait([&]{
                        // The whole suspension may begin and end during the
                        // deliberately blocked control visit.
                        return app.engine_.renderInstrument(0)->processingSuspendedForRestart() ||
                            (slowLoopConstruction && slowTrace->delayed &&
                             app.engine_.capturePosition()>=firstWrap);
                    });
                    if(delayedLinearCoverTest){
                        // Cross the first spare frame without a GUI tick. The
                        // prepared instance must continue to a later boundary.
                        const auto resumeAt=app.engine_.position()+1536;
                        while(app.engine_.position()<resumeAt && std::chrono::steady_clock::now()<deadline)
                            SDL_Delay(1);
                        require(app.engine_.position()>=resumeAt && app.engine_.linearRestartNeedsService(),
                                "WASAPI did not cross the first standby handoff frame");
                    }
                    const bool waitForWrap=privateLoopRestart &&
                        (shortWrapCover || mixedWaitingWrap || std::getenv("CENTWEAVE_TEST_WAIT_FOR_LOOP_RESTART"));
                    if(waitForWrap && !holdCoverThroughWrap){
                        wait([&]{return app.engine_.linearRestartNeedsService();});
                        while(app.engine_.capturePosition()<firstWrap+512 && std::chrono::steady_clock::now()<deadline)
                            SDL_Delay(1);
                        require(app.engine_.capturePosition()>=firstWrap+512,
                                "WASAPI did not reach the prewarmed loop fallback without a control tick");
                    }
                    unsigned releaseOutputFrame=0;
                    if(privateDeviceRetry){
                        // Withhold the control tick while the real device crosses both original windows.
                        const auto pauseUntil=app.engine_.position()+bridge*5+256;
                        while(app.engine_.position()<pauseUntil && std::chrono::steady_clock::now()<deadline)SDL_Delay(1);
                        require(app.engine_.position()>=pauseUntil && app.engine_.linearRestartNeedsService(),
                                "WASAPI did not cross the original restart windows");
                        releaseOutputFrame=observer.outputThrough.load(std::memory_order_acquire);
                    }
                    const auto suspendedOutputFrame=observer.outputThrough.load(std::memory_order_acquire);
                    unsigned waitingControlAudibleAt=0;
                    if(waitingCoverTest || mixedWaitingWrap){
                        const unsigned parameter=mixedWaitingWrap?2030:1002;
                        if(mixedWaitingWrap)wait([&]{
                            return app.engine_.linearRestartNeedsService() &&
                                observer.outputThrough.load(std::memory_order_acquire)>=suspendedOutputFrame+bridge+128 &&
                                std::abs(observer.lastRight.load(std::memory_order_relaxed)-manualReference)<1e-5f;
                        });
                        auto waitForTemporaryValue=[&](float expected){
                            const auto queuedThrough=observer.outputThrough.load(std::memory_order_acquire);
                            const auto heard=[&]{
                                require(app.engine_.renderInstrument(0)->processingSuspendedForRestart(),
                                        "The replacement was accepted before the standby rendered the waiting control");
                                // Each waiting value is distinct from the outgoing sound.
                                // It can arrive without any preceding silent segment.
                                return observer.outputThrough.load(std::memory_order_acquire)>=queuedThrough+64 &&
                                    std::abs(observer.lastRight.load(std::memory_order_relaxed)-expected)<1e-5f;
                            };
                            if(mixedWaitingWrap){
                                // Keep the device advancing with the audible cover.
                                // The control owner must not publish the formal
                                // replacement before we exercise the wrap fallback.
                                while(!heard() && std::chrono::steady_clock::now()<deadline)SDL_Delay(1);
                                require(heard(),"The verified cover did not render the waiting edit");
                            }else wait(heard);
                        };
                        require((preRestartManualTest || app.engine_.previewTimelineRead(0,1002,false)) &&
                                app.engine_.previewTimelineParameter(0,parameter,mixedWaitingWrap?.25:.82,true),
                                "Could not queue a control while the receiver was suspended");
                        waitForTemporaryValue(waitingFirstReference);
                        if(mixedWaitingWrap)require(app.engine_.previewTimelineRead(0,1002,true),
                                "Could not release the verified hold before the wrap");
                        require(app.engine_.previewTimelineParameter(0,parameter,mixedWaitingWrap?.75:.96,true),
                                "Could not change the control on the audible standby");
                        waitForTemporaryValue(waitingLastReference);
                        waitingControlAudibleAt=observer.outputThrough.load(std::memory_order_acquire);
                    }
                    bool manualBeforeAdoption=waitingControlAudibleAt!=0;
                    bool selectiveBeforeAdoption=(selectiveWaitingCoverTest || mixedWaitingWrap) && manualBeforeAdoption;
                    wait([&]{
                        const bool suspended=app.engine_.renderInstrument(0)->processingSuspendedForRestart();
                        const auto gapEnd=observer.completedGapEnd.load(std::memory_order_acquire);
                        // For a value already present before suspension, wait
                        // until the old bridge and delay prefix has cleared.
                        if(preRestartManualTest && !waitingCoverTest && suspended &&
                           observer.outputThrough.load(std::memory_order_acquire)>=
                               (gapEnd?gapEnd+64:suspendedOutputFrame+bridge+128) &&
                           std::abs(observer.lastRight.load(std::memory_order_relaxed)-manualReference)<1e-5f)
                            manualBeforeAdoption=true;
                        if(selectiveCoverTest && !selectiveWaitingCoverTest && suspended &&
                           observer.outputThrough.load(std::memory_order_acquire)>=suspendedOutputFrame+bridge+128 &&
                           std::abs(observer.lastRight.load(std::memory_order_relaxed)-
                                    (preRestartManualTest?manualReference:referenceLevels[0]))<1e-5f)
                            selectiveBeforeAdoption=true;
                        return !suspended || (holdCoverThroughWrap && selectiveBeforeAdoption);
                    });
                    // Plugin construction can block the control owner while
                    // several correct device callbacks have already played.
                    if(repeatLoopCommand && !(manualBeforeAdoption && selectiveBeforeAdoption) &&
                       observer.heardDuringSuspension(firstRestartOutput,coverControlOn+referenceDelay,bridge+128,manualReference)){
                        manualBeforeAdoption=true;
                        selectiveBeforeAdoption=true;
                    }
                    if(manualCoverTest)require(manualBeforeAdoption,
                        "The standby did not render the manual override while the formal replacement was still preparing");
                    if(selectiveCoverTest && !openingMultiReceiverTest)require(selectiveBeforeAdoption,
                        "The old and standby receivers did not restore the full mix before formal adoption");
                    if(holdCoverThroughWrap){
                        if(!shortWrapCover)require(app.engine_.linearRestartNeedsService(),
                                                  "Formal replay ended before the loop fallback test");
                        while(app.engine_.capturePosition()<firstWrap+initialLatency+512 && std::chrono::steady_clock::now()<deadline)
                            SDL_Delay(1);
                        require(app.engine_.capturePosition()>=firstWrap+initialLatency+512,
                                "The device did not cross the wrap while the prewarmed cover was active");
                        wait([&]{return !app.engine_.renderInstrument(0)->processingSuspendedForRestart();});
                    }
                    const auto signals=observer.signal.load();
                    wait([&]{return observer.signal.load()>signals+1024;});
                    if(shortWrapCover)wait([&]{return observer.outputThrough.load(std::memory_order_acquire)>=
                        loopFixtureLength+initialLatency+768;});
                    if(selectiveWaitingCoverTest && !holdCoverThroughWrap)require(observer.outputThrough.load(std::memory_order_acquire)+initialLatency+512
                            <=waitingCoverCheckEnd+bridge,"Selective handoff occurred outside the PCM comparison");
                    if(coverTest)wait([&]{return app.engine_.position()>=privateHistoryFrames+waitingCoverCheckEnd+referenceDelay+320;});
                    bool repeatBeforeAdoption=false;
                    unsigned secondRestartOutput=0;
                    if(repeatLoopCommand){
                        // Exercise both controller feedback and a restart raised
                        // directly from a second DSP replay. Give the regular loop
                        // standby time to finish refilling in the latter case.
                        const auto secondCommandFrame=repeatDspRestart?59096u:55000u;
                        wait([&]{return app.engine_.position()>=privateHistoryFrames+secondCommandFrame;});
                        secondRestartOutput=observer.outputThrough.load(std::memory_order_acquire);
                        require(app.engine_.previewTimelineParameter(0,1005,repeatDspRestart?.9375:.875,true),
                                "The second command was not accepted after the first handoff");
                        wait([&]{return app.engine_.renderInstrument(0)->processingSuspendedForRestart();});
                        const auto clearedThrough=observer.outputThrough.load(std::memory_order_acquire)+bridge+128;
                        wait([&]{
                            const bool suspended=app.engine_.renderInstrument(0)->processingSuspendedForRestart();
                            if(suspended && observer.outputThrough.load(std::memory_order_acquire)>=clearedThrough &&
                               std::abs(observer.lastRight.load(std::memory_order_relaxed)-manualReference)<1e-5f)
                                repeatBeforeAdoption=true;
                            return !suspended;
                        });
                        repeatBeforeAdoption|=observer.heardDuringSuspension(secondRestartOutput,
                            repeatControlOn+referenceDelay,bridge+128,manualReference);
                        require(repeatBeforeAdoption && app.engine_.capturePosition()<firstWrap,
                                "The second restart lost the first verified value or waited for wrap");
                        wait([&]{return app.engine_.position()>=privateHistoryFrames+repeatControlOff+referenceDelay+576;});
                    }
#ifdef _WIN32
                    if(repeatWaitingCoverTest){
                        wait([&]{return app.engine_.position()>=privateHistoryFrames+55000;});
                        const auto parkedUntil=app.engine_.position()+2048;
                        while(app.engine_.position()<parkedUntil && std::chrono::steady_clock::now()<deadline)
                            SDL_Delay(1);
                        require(app.engine_.position()>=parkedUntil && SetEvent(loopCoverSignal.event) &&
                                WaitForSingleObject(loopCoverSignal.ack,500)==WAIT_OBJECT_0,
                                "The playing VST3 processor did not acknowledge the second restart");
                        wait([&]{return app.engine_.renderInstrument(0)->processingSuspendedForRestart();});
                        const auto outgoingThrough=observer.outputThrough.load(std::memory_order_acquire)+bridge+128;
                        wait([&]{
                            const bool suspended=app.engine_.renderInstrument(0)->processingSuspendedForRestart();
                            if(suspended && observer.outputThrough.load(std::memory_order_acquire)>=outgoingThrough &&
                               std::abs(observer.lastRight.load(std::memory_order_relaxed)-waitingLastReference)<1e-5f)
                                repeatBeforeAdoption=true;
                            return !suspended;
                        });
                        require(repeatBeforeAdoption,"The second standby did not reproduce the previously adopted waiting control");
                        wait([&]{return app.engine_.position()>=privateHistoryFrames+repeatControlOff+referenceDelay+576;});
                    }
#endif
                    const bool restoredBeforeWrap=app.engine_.capturePosition()<firstWrap;
                    if(privateLoopRestart){
                        require(!(waitForWrap || slowLoopConstruction) || !restoredBeforeWrap,
                                "The loop fallback was not exercised");
                        std::cout<<"Prepared loop restoration beforeWrap="<<restoredBeforeWrap
                                 <<" capture="<<app.engine_.capturePosition()
                                 <<" wrap="<<firstWrap<<" forcedWait="<<waitForWrap<<'\n';
                    }
                    unsigned retryFrames=0;
                    if(privateDeviceRetry){
                        const auto resumed=observer.completedGapEnd.load(std::memory_order_acquire);
                        require(resumed>releaseOutputFrame,"WASAPI retry produced no completed output gap");
                        retryFrames=resumed-releaseOutputFrame;
                        require(retryFrames<bridge*3,("WASAPI output did not return within the shortened retry window: "+
                                                      std::to_string(retryFrames)+" frames").c_str());
                    }
                    const auto held=shortWrapCover?observer.captured[2*(loopFixtureLength+8192+bridge)+1]:
                        repeatCoverControls?observer.captured[2*(repeatControlOff+referenceDelay+192)+1]:
                        observer.lastRight.load(std::memory_order_relaxed);
                    const auto heldReference=(waitingCoverTest || mixedWaitingWrap)?waitingLastReference:before;
                    require(std::abs(held-heldReference)<1e-5f,
                            ("Prepared device restart lost the held note or auxiliary route: "+
                             std::to_string(held)+" vs "+std::to_string(heldReference)).c_str());
                    if(manualCoverTest)
                        require(app.engine_.previewTimelineRead(0,1002,true),"Could not end the manual override after restart");
                    float released=0;
                    if(comparePedalPcm){
                        // The playhead can advance before the callback publishes its samples.
                        // Wait for the actual output and compare authored frames, including the release edge.
                        const auto first=pedalReleaseStart+referenceDelay;
                        const auto end=privateReleaseProbe+referenceDelay;
                        require(2*std::size_t(end)<=observer.captured.size(),"CC66 comparison exceeded the device capture");
                        wait([&]{return observer.outputThrough.load(std::memory_order_acquire)>=end;});
                        for(std::size_t i=0;i<pedalReference.size();++i){
                            const auto actual=observer.captured[2*std::size_t(first)+i];
                            if(std::abs(actual-pedalReference[i])>=1e-6f)
                                throw std::runtime_error("Prepared device CC66 PCM differs at output frame "+
                                    std::to_string(first+i/2)+": "+std::to_string(actual)+
                                    " vs "+std::to_string(pedalReference[i]));
                        }
                        released=observer.captured[2*std::size_t(end)-1];
                        std::cout<<"PREPARED_PEDAL_PCM first="<<first<<" frames="<<end-first<<std::endl;
                    }else{
                        wait([&]{return app.engine_.position()>=privateHistoryFrames+privateReleaseProbe+protectionShift-128;});
                        released=observer.lastRight.load(std::memory_order_relaxed);
                        const auto releaseReference=nonLaneCoverTest?nonLaneReleaseReference:referenceLevels[1];
                        require(std::abs(released-releaseReference)<1e-5f,
                                ("Prepared device CC66 release differs from reference: "+
                                 std::to_string(released)+" vs "+std::to_string(releaseReference)).c_str());
                    }
                    if(mixedWaitingWrap)wait([&]{
                        // The first seam used the restart fallback. The next
                        // seam transfers the held voices in ordinary playback.
                        return app.engine_.capturePosition()>=firstWrap+loopFixtureLength+initialLatency+256;
                    });
                    const auto events=device->deviceEvents();
                    const auto timing=device->callbackTiming();
                    require(app.document_==authored && device->running() && events.started==1 &&
                            !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
                            !observer.invalid.load() && !timing.overBudget,
                            "Prepared device restart changed the score or failed real-time playback");
                    require(!slowTrace || slowTrace->delayed,"Slow diagnostic sink was not exercised");
                    if(linearCoverTest)require(app.engine_.latencyFrames()==initialLatency,
                            "Cover scheduling changed the graph latency");
                    if(signalled || rejectedLoopCover){
                        require(observer.longestGap.load()<(openingLinearCoverTest?1536u:6000u),
                                "The warmed position did not shorten the restart gap");
                        require(observer.outputThrough.load(std::memory_order_acquire)>coverCaptureBase+lastCoverControl+referenceDelay+256,
                                "The warmed restart audio capture ended before the control events");
                        for(const unsigned control:{coverControlOn,coverControlOff,
                                repeatCoverControls?repeatControlOn:0u,repeatCoverControls?repeatControlOff:0u}){
                            if(!control)continue;
                            const auto transition=control+64; // Native fixture delay, before the isolation bridge.
                            require(std::abs(coverReference[2*transition+1]-coverReference[2*transition-1])>.005f,
                                    "The offline reference lacks the expected controller step");
                            for(unsigned frame=transition-64;frame<transition+64;++frame)
                                for(unsigned side=0;side<2;++side){
                                    const auto expected=coverReference[2*frame+side];
                                    const auto actual=observer.captured[2*(coverCaptureBase+frame+referenceDelay)+side];
                                    if(std::abs(expected-actual)>=1e-6f)
                                        throw std::runtime_error("Warmed controller PCM differs at frame "+std::to_string(frame)+
                                            " expected "+std::to_string(expected)+" got "+std::to_string(actual));
                                }
                        }
                        if(holdCoverThroughWrap){
                            const auto nativeLatency=initialLatency-bridge;
                            const auto end=loopFixtureLength+nativeLatency+256;
                            const auto seams=mixedWaitingWrap?2u:1u;
                            require(observer.outputThrough.load(std::memory_order_acquire)>=(seams-1)*loopFixtureLength+end+bridge,
                                    "The wrapped standby signal was not captured");
                            for(unsigned seam=0;seam<seams;++seam){
                                for(unsigned frame=loopFixtureLength-256;frame<end;++frame){
                                    const auto target=frame<loopFixtureLength+nativeLatency?frame:frame-loopFixtureLength;
                                    for(unsigned side=0;side<2;++side){
                                        const auto expected=coverReference[2*target+side];
                                        const auto actual=observer.captured[2*(seam*loopFixtureLength+frame+bridge)+side];
                                        if(std::abs(expected-actual)>=1e-6f)
                                            throw std::runtime_error("Loop PCM differs at seam "+std::to_string(seam+1)+
                                                " frame "+std::to_string(frame)+" expected "+std::to_string(expected)+
                                                " got "+std::to_string(actual));
                                    }
                                }
                            }
                        }
                        if(waitingCoverTest && !holdCoverThroughWrap){
                            const auto start=waitingControlAudibleAt-bridge;
                            const auto end=waitingCoverCheckEnd;
                            require(start<coverControlOn && observer.outputThrough.load(std::memory_order_acquire)>=end+bridge,
                                    "The waiting control capture did not span the handoff");
                            for(unsigned frame=start;frame<end;++frame)
                                for(unsigned side=0;side<2;++side){
                                    const auto expected=coverReference[2*frame+side];
                                    const auto actual=observer.captured[2*(frame+bridge)+side];
                                    if(std::abs(expected-actual)>=1e-6f)
                                        throw std::runtime_error("Waiting control PCM differs at frame "+std::to_string(frame)+
                                            " expected "+std::to_string(expected)+" got "+std::to_string(actual));
                                }
                        }
                    }
                    unsigned openingComparedFrames=0;
                    if(stalledOpeningLoop){
                        const auto first=unsigned(signalFrame)-privateHistoryFrames-128;
                        require(signalFrame>=privateHistoryFrames+128 && first<coverControlOn+64 &&
                                2*std::size_t(stalledLoopThrough)<=coverReference.size(),
                                "The first loop reserve comparison did not span the restart and CC step");
                        float difference=0;
                        for(unsigned frame=first;frame<stalledLoopThrough;++frame)
                            for(unsigned side=0;side<2;++side)
                                difference=std::max(difference,std::abs(coverReference[2*frame+side]-
                                    observer.captured[2*(frame+bridge)+side]));
                        openingComparedFrames=stalledLoopThrough-first;
                        std::cout<<"RESTART_LOOP_OPENING_PCM first="<<first<<" through="<<stalledLoopThrough
                                 <<" cc="<<coverControlOn+64<<" maxError="<<difference<<std::endl;
                        require(difference<1e-6f,"First loop PCM changed while the control owner was parked");
                    }
                    if(openingLinearCoverTest){
                        const auto gapEnd=observer.completedGapEnd.load(std::memory_order_acquire);
                        const auto gapStart=observer.completedGapStart.load(std::memory_order_relaxed);
                        require(!observer.longestGap.load() || gapEnd-gapStart==observer.longestGap.load(),
                                "Opening restart did not capture the complete measured gap");
                        const auto callbacks=std::span(observer.openingCallbacks).first(observer.openingCount.load(std::memory_order_acquire));
                        const auto atOutput=[&](unsigned frame){
                            return std::find_if(callbacks.begin(),callbacks.end(),[&](const auto &entry){
                                return entry.first<=frame && frame<entry.end;
                            });
                        };
                        const auto micros=[&](auto stamp){
                            return std::chrono::duration_cast<std::chrono::microseconds>(stamp-signalTime).count();
                        };
                        require(signalled && signalTime<=acknowledgedTime && acknowledgedTime<=firstControlTime,
                                "Opening restart signal timing was not captured");
                        require(acknowledgedFrame>=privateHistoryFrames && signalFrame>=privateHistoryFrames+128,
                                "Opening restart preceded its playback start");
                        const auto acknowledgedIn=atOutput(unsigned(acknowledgedFrame)-privateHistoryFrames);
                        require(acknowledgedIn!=callbacks.end(),"Opening restart acknowledgement has no captured callback");
                        if(gapEnd>gapStart){
                            const auto missingIn=atOutput(gapStart),returnedIn=atOutput(gapEnd);
                            require(missingIn!=callbacks.end() && returnedIn!=callbacks.end(),
                                    "Opening restart gap crosses the captured callback window");
                            std::cout<<"RESTART_OPENING_CALLBACKS ackFirst="<<acknowledgedIn->first<<" ackEnd="<<acknowledgedIn->end
                                     <<" gapFirst="<<missingIn->first<<" gapThrough="<<missingIn->end<<" returnFirst="<<returnedIn->first
                                     <<" returnThrough="<<returnedIn->end<<" signalUs=0 ackUs="<<micros(acknowledgedTime)
                                     <<" firstControlUs="<<micros(firstControlTime)<<" ackCallbackBeginUs="<<micros(acknowledgedIn->began)
                                     <<" ackCallbackEndUs="<<micros(acknowledgedIn->finished)<<" gapCallbackBeginUs="<<micros(missingIn->began)
                                     <<" gapCallbackEndUs="<<micros(missingIn->finished)<<std::endl;
                        }
                        std::cout<<"RESTART_OPENING_WINDOW wake="<<privateDeviceNativeWake
                                 <<" signalFrame="<<signalFrame<<" acknowledgedFrame="<<acknowledgedFrame
                                 <<" firstControlFrame="<<firstControlFrame
                                 <<" gapStart="<<gapStart<<" gapEnd="<<gapEnd<<std::endl;
                        const auto signalOffset=unsigned(signalFrame)-privateHistoryFrames;
                        const auto first=signalOffset-128;
                        const auto end=signalOffset+1024;
                        require(2*std::size_t(end)<=coverReference.size() &&
                                end+bridge<=observer.outputThrough.load(std::memory_order_acquire),
                                "Opening restart PCM reference window was not captured");
                        float difference=0;
                        for(unsigned frame=first;frame<end;++frame)
                            for(unsigned side=0;side<2;++side)
                                difference=std::max(difference,std::abs(coverReference[2*frame+side]-
                                    observer.captured[2*(frame+bridge)+side]));
                        openingComparedFrames=end-first;
                        std::cout<<"RESTART_OPENING_PCM multi="<<openingMultiReceiverTest<<" concurrentCc="<<openingMultiCcTest
                                 <<" first="<<first<<" end="<<end<<" error="<<difference<<std::endl;
                        require(!observer.longestGap.load() && difference<1e-6f,
                                "Opening restart interrupted or shifted the sample-aligned audio");
                    }
                    if(repeatLoopCommand){
                        const auto end=repeatControlOff+referenceDelay+256;
                        require(firstRestartOutput<secondRestartOutput && secondRestartOutput<end &&
                                end<=observer.outputThrough.load(std::memory_order_acquire) &&
                                2*std::size_t(end)<=observer.captured.size(),
                                "The device did not capture both loop restart windows");
                        const auto longestGapBetween=[&](unsigned first,unsigned stop){
                            unsigned length=0,gapBegin=0,gapEnd=0;
                            for(unsigned frame=first;frame<stop;++frame){
                                const auto index=2*std::size_t(frame);
                                const bool audible=std::max(std::abs(observer.captured[index]),
                                                            std::abs(observer.captured[index+1]))>1e-6f;
                                length=audible?0:length+1;
                                if(length>gapEnd-gapBegin){
                                    gapEnd=frame+1;
                                    gapBegin=gapEnd-length;
                                }
                            }
                            return std::pair{gapBegin,gapEnd};
                        };
                        const auto [firstBegin,firstEnd]=longestGapBetween(firstRestartOutput,secondRestartOutput);
                        const auto [secondBegin,secondEnd]=longestGapBetween(secondRestartOutput,end);
                        std::cout<<"REPEAT_RESTART_GAPS first="<<firstEnd-firstBegin
                                 <<" second="<<secondEnd-secondBegin<<" secondOutputFrame="<<secondRestartOutput
                                 <<" firstBegin="<<firstBegin<<" firstEnd="<<firstEnd
                                 <<" secondBegin="<<secondBegin<<" secondEnd="<<secondEnd<<'\n';
                        if(protectedProgramLoop){
                            require(firstRestartOutput>=referenceDelay &&
                                    2*std::size_t(end-referenceDelay)<=coverReference.size(),
                                    "Protected restart comparison exceeded the authored reference");
                            float maxDifference=0;
                            unsigned firstDifference=end;
                            for(auto frame=firstRestartOutput;frame<end;++frame)
                                for(unsigned side=0;side<2;++side){
                                    const auto difference=std::abs(observer.captured[2*frame+side]-
                                        coverReference[2*(frame-referenceDelay)+side]);
                                    maxDifference=std::max(maxDifference,difference);
                                    if(difference>=1e-6f)firstDifference=std::min(firstDifference,frame);
                                }
                            std::cout<<"PROTECTED_PROGRAM_RESTART budget="<<initialLatency
                                     <<" comparedFrames="<<end-firstRestartOutput<<" maxError="<<maxDifference
                                     <<" firstDifference="<<firstDifference<<std::endl;
                            require(firstEnd==firstBegin && secondEnd==secondBegin && maxDifference<1e-6f,
                                    "Protected independent receiver interrupted or shifted audio during restart");
                        }
                    }
                    std::cout<<"PASS prepared device restart isolated="<<privateDeviceIsolated
                             <<" rate="<<device->sampleRate()<<" period="<<device->period()<<" bridge="<<bridge
                             <<" historyFrames="<<privateHistoryFrames<<" graphLatency="<<initialLatency
                             <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget
                             <<" longestPostSignalGapFrames="<<observer.longestGap.load()
                             <<" held="<<held<<" released="<<released<<" wakeEvents="<<wakeEvents
                             <<" forcedRetry="<<privateDeviceRetry<<" retryFrames="<<retryFrames
                             <<" coverComparedFrames="<<((signalled || rejectedLoopCover)?(repeatCoverControls?512:256):0)
                             <<" openingComparedFrames="<<openingComparedFrames
                             <<" manualBeforeAdoption="<<manualBeforeAdoption
                             <<" repeatBeforeAdoption="<<repeatBeforeAdoption
                             <<" selectiveBeforeAdoption="<<selectiveBeforeAdoption
                             <<" wrapComparedFrames="<<(holdCoverThroughWrap?(mixedWaitingWrap?2:1)*(initialLatency-bridge+512):0)
                             <<" waitingControlAudibleAt="<<waitingControlAudibleAt
                             <<" outputMuted=1"<<std::endl;
                    return 0;
                }
                if(quadDevice){
                    auto &engine=app.engine_;
                    const auto authored=app.document_;
                    const char *stage="warmup";
                    auto tick=[&]{
                        pumpVendorMessages();
                        app.tick();
                        const auto position=engine.position();
                        require(app.playing_ && !app.pluginFailure_ && device->running() && !app.pluginRestartRecoveries_ &&
                                position>=previous && engine.playbackGeneration()==generation,
                                (std::string(oversamplingFixture)+" "+stage+" interrupted playback at "+std::to_string(position)+
                                 " frames: "+app.status_).c_str());
                        previous=position;
                    };
                    auto wait=[&](auto condition,const char *message){
                        while(!condition() && std::chrono::steady_clock::now()<deadline){tick();waitForTick();}
                        require(condition(),message);
                    };
                    auto through=[&]{return observer.outputThrough.load(std::memory_order_acquire);};
                    unsigned nativeClicks=0;
                    auto clickOversampling=[&]{
#ifdef _WIN32
                        struct EditorSearch { HWND owner; HWND found=nullptr; } search{duskOwner.window};
                        EnumWindows([](HWND window,LPARAM value)->BOOL{
                            auto &search=*reinterpret_cast<EditorSearch *>(value);
                            wchar_t name[48]{};
                            if(GetWindow(window,GW_OWNER)==search.owner && IsWindowVisible(window) &&
                               GetClassNameW(window,name,48) && !std::wcscmp(name,L"CentweavePluginEditor")){
                                search.found=window;return FALSE;
                            }
                            return TRUE;
                        },reinterpret_cast<LPARAM>(&search));
                        RECT bounds{};
                        require(search.found && GetClientRect(search.found,&bounds) && bounds.right==960 &&
                                bounds.bottom==640 && GetDpiForWindow(search.found)==96,
                                "Native 4K EQ 2 editor fixture needs the verified 960x640 client");
                        // Native OS button observed in the real v1.0.6 editor.
                        POINT at{565,24};
                        require(ClientToScreen(search.found,&at),"Could not locate 4K EQ 2 oversampling control");
                        auto target=search.found;
                        for(unsigned depth=0;depth<16;++depth){
                            auto local=at;
                            require(ScreenToClient(target,&local),"Could not map native editor input");
                            const auto child=ChildWindowFromPointEx(target,local,CWP_SKIPINVISIBLE|CWP_SKIPDISABLED|CWP_SKIPTRANSPARENT);
                            if(!child || child==target)break;
                            target=child;
                        }
                        require(ScreenToClient(target,&at),"Could not map native oversampling button");
                        const auto packed=MAKELPARAM(at.x,at.y);
                        require(PostMessageW(target,WM_MOUSEMOVE,0,packed) &&
                                PostMessageW(target,WM_LBUTTONDOWN,MK_LBUTTON,packed) &&
                                PostMessageW(target,WM_LBUTTONUP,0,packed),"Could not click native 4K EQ 2 oversampling");
                        ++nativeClicks;
#endif
                    };
                    wait([&]{return observer.signal.load()>=8192;},"QuadMorphFilter preset did not produce steady input audio");
                    observer.measureDry.store(true,std::memory_order_release);
                    const auto offBaseline=through();
                    wait([&]{return through()>=offBaseline+8192;},"QuadMorphFilter baseline was not captured");
                    const auto growStart=through();
                    auto *initial=engine.effect(0,0);
                    const auto originalLatency=initial->latencyFrames();
                    const auto initialParameters=initial->parameterSnapshot();
                    const auto control=std::ranges::find_if(initialParameters,[&](const auto &parameter){
                        return parameter.id==quadOversampling;
                    });
                    require(control!=initialParameters.end(),"Could not find the live mixer oversampling control");
                    std::cout<<oversamplingFixture<<" starting delay="<<originalLatency-bridge
                             <<" graph="<<engine.latencyFrames()<<" at="<<engine.position()<<std::endl;
                    stage="switch to 4x";
                    if(duskEditor){
                        for(unsigned click=0;click<3 && engine.effect(0,0)->latencyFrames()!=bridge+26;++click){
                            const auto start=through();
                            clickOversampling();
                            wait([&]{return through()>=start+8192 && !engine.effectControlEditPending() &&
                                   !engine.effectReplacementPending();},"Native editor oversampling click did not settle");
                        }
                    }else if(duskAutomation){
                        require(growStart<duskGrowFrame,"4x automation edge arrived before baseline capture");
                    }else require(engine.editLiveEffectParameter(0,0,*control,1.) && engine.effectControlEditPending(),
                                  "Mixer did not stage the 4x choice");
                    wait([&]{return !engine.effectReplacementPending() && engine.effect(0,0)->latencyFrames()>originalLatency;},
                         "QuadMorphFilter latency increase never completed");
                    auto *withOversampling=engine.effect(0,0);
                    const auto grown=withOversampling->latencyFrames();
                    std::cout<<oversamplingFixture<<" replacement after 4x delay="<<grown-bridge
                             <<" graph="<<engine.latencyFrames()<<" at="<<engine.position()<<std::endl;
                    require(grown>originalLatency && engine.latencyFrames()==grown &&
                            (!duskEq || (originalLatency==bridge && grown==bridge+26)),
                            "Oversampling increase did not update graph compensation");
                    const auto grownAt=through();
                    wait([&]{return through()>=grownAt+bridge+512;},"QuadMorphFilter warm interval was not captured");
                    const auto oversampledBaseline=through();
                    wait([&]{return through()>=oversampledBaseline+8192;},"QuadMorphFilter did not resume sustained output");
                    wait([&]{return !engine.effectControlEditPending();},"Mixer did not deliver the 4x choice");
                    const auto shrinkStart=through();
                    stage="switch to Off";
                    if(duskEditor){
                        for(unsigned click=0;click<3 && engine.effect(0,0)->latencyFrames()!=originalLatency;++click){
                            const auto start=through();
                            clickOversampling();
                            wait([&]{return through()>=start+8192 && !engine.effectControlEditPending() &&
                                   !engine.effectReplacementPending();},"Native editor Off click did not settle");
                        }
                    }else if(duskAutomation){
                        require(shrinkStart<duskShrinkFrame,"Off automation edge arrived before 4x capture");
                    }else require(engine.editLiveEffectParameter(0,0,*control,0.) && engine.effectControlEditPending(),
                                  "Mixer did not stage the Off choice");
                    wait([&]{return !engine.effectReplacementPending() && engine.effect(0,0)->latencyFrames()==originalLatency;},
                         "QuadMorphFilter latency decrease never completed");
                    require(engine.latencyFrames()==grown && (duskEq || (engine.effect(0,0)==initial && withOversampling==initial)),
                            "Oversampling decrease did not retain established compensation");
                    const auto shrunkAt=through();
                    wait([&]{return through()>=shrunkAt+bridge+512;},"QuadMorphFilter return warm interval was not captured");
                    const auto returnedBaseline=through();
                    wait([&]{return through()>=returnedBaseline+4096;},"QuadMorphFilter did not resume after decreasing delay");
                    observer.measureDry.store(false,std::memory_order_release);
                    const auto end=through();
                    require(end<=observer.captured.size()/2,"QuadMorphFilter capture buffer exhausted");
                    std::ofstream capture(output/"quad-output.f32",std::ios::binary);
                    capture.write(reinterpret_cast<const char *>(observer.captured.data()),
                                  std::streamsize(2*std::size_t(end)*sizeof(float)));
                    require(bool(capture),"Could not save QuadMorphFilter PCM capture");
                    auto reportWindow=[&](const char *label,unsigned first,unsigned last){
                        float step=0,channelStep=0;
                        unsigned at=first,channelAt=first;
                        for(unsigned i=std::max(1u,first);i<last;++i){
                            const auto *now=observer.captured.data()+2*i;
                            const auto delta=std::abs(std::hypot(now[0],now[1])-std::hypot(now[-2],now[-1]));
                            const auto channelDelta=std::max(std::abs(now[0]-now[-2]),std::abs(now[1]-now[-1]));
                            if(delta>step){step=delta;at=i;}
                            if(channelDelta>channelStep){channelStep=channelDelta;channelAt=i;}
                        }
                        if(duskEditor && (std::string_view(label)=="Grow" || std::string_view(label)=="Shrink"))
                            require(step<=.01f && channelStep<=.015f,"4K EQ 2 editor transition left an audible step");
                        std::cout<<oversamplingFixture<<" PCM "<<label<<" first="<<first<<" end="<<last
                                 <<" magnitudeStep="<<step<<" at="<<at<<" channelStep="<<channelStep
                                 <<" channelAt="<<channelAt<<std::endl;
                    };
                    reportWindow("OffBaseline",offBaseline,growStart);
                    reportWindow("Grow",growStart,oversampledBaseline);
                    reportWindow("4xBaseline",oversampledBaseline,shrinkStart);
                    reportWindow("Shrink",shrinkStart,returnedBaseline);
                    reportWindow("OffReturned",returnedBaseline,end);
                    auto expected=authored;
                    expected.mixer[0].effects[0].state=app.document_.mixer[0].effects[0].state;
                    const auto events=device->deviceEvents();
                    const auto timing=device->callbackTiming();
                    std::cout<<oversamplingFixture<<" isolated="<<!nativeRestart<<" rate="<<device->sampleRate()
                             <<" period="<<device->period()<<" bridge="<<bridge<<" callbacks="<<timing.callbacks
                             <<" overBudget="<<timing.overBudget<<" latencyOff="<<originalLatency-bridge
                             <<" latency4x="<<grown-bridge<<" dryFrames="<<observer.dryFrames.load()
                             <<" dryMissing="<<observer.dryMissing.load()<<" maxDryStep="<<observer.maxDryStep.load()
                             <<" masterGap="<<observer.longestGap.load()<<" read="<<duskAutomation
                             <<" nativeEditorClicks="<<nativeClicks<<" outputMuted=1"<<std::endl;
                    require(app.document_==expected && app.preparedDocument_ && *app.preparedDocument_==expected &&
                            events.started==1 && !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
                            !observer.longestGap.load() && !observer.invalid.load() && !timing.overBudget &&
                            !observer.dryMissing.load() && observer.dryFrames.load()>=12288,
                            "Oversampling transition lost audible output, project state or device continuity");
                    std::cout<<"PASS "<<oversamplingFixture<<" live delay and compensation"<<std::endl;
                    return 0;
                }
                if(insertDeviceRepeat){
                    auto &engine=app.engine_;
                    const auto authored=app.document_;
                    auto service=[&](bool onlyPlugin){
                        if(onlyPlugin)engine.mainThreadTick();else app.tick();
                        const auto position=engine.position();
                        require(position>=previous && app.playing_ && !app.pluginFailure_ && device->running() &&
                                engine.playbackGeneration()==generation && !app.pluginRestartRecoveries_,
                                ("Repeated Insert change interrupted device playback: "+app.status_).c_str());
                        previous=position;
                    };
                    auto wait=[&](auto ready,bool onlyPlugin=false){
                        while(!ready() && std::chrono::steady_clock::now()<deadline){
                            service(onlyPlugin);
                            waitForTick();
                        }
                        require(ready(),("Repeated Insert device change timed out: "+app.status_).c_str());
                    };
                    wait([&]{return observer.signal.load()>=2048;});
                    observer.measureDry.store(true,std::memory_order_release);
                    require(engine.effect(0,0)->setLiveParameter(1002,.25),"Could not grow Insert delay during device playback");
                    wait([&]{return !engine.effectReplacementPending() && engine.effect(0,0)!=originalInsert;});
                    auto *first=engine.effect(0,0);
                    const auto firstQueue=app.insertRestartRecoveredAt_[0][0];
                    const auto cooldown=app.insertRestartReadyAt_[0][0];
                    const auto warmed=firstQueue+256;
                    require(first->latencyFrames()==128+bridge && engine.latencyFrames()==128+bridge &&
                            warmed<cooldown,"First Insert delay or retry window differs from the reference");
                    require(first->setLiveParameter(1002,.75),"Could not restore Insert delay during device playback");
                    // Let the device and plug-in run normally while the control
                    // owner deliberately services the request inside the window.
                    wait([&]{return engine.capturePosition()>=cooldown ||
                                    (engine.capturePosition()>=warmed && (engine.observePluginRestartRequests().effects[0]&1u));},true);
                    const auto probe=engine.capturePosition();
                    require(probe>=warmed && probe<cooldown,
                            ("Device Insert repeat missed its cooldown window: probe="+std::to_string(probe)+
                             " warm="+std::to_string(warmed)+" cooldown="+std::to_string(cooldown)).c_str());
                    service(false);
                    require((app.quiescingPluginRestart_.effects[0]&1u) && app.quiescingInsertRequiresChange_,
                            "Device Insert repeat was not selected with the cooldown guard");
                    wait([&]{return !engine.effectReplacementPending() && engine.effect(0,0)!=first;});
                    require(engine.effect(0,0)->latencyFrames()==64+bridge && engine.latencyFrames()==128+bridge,
                            "Second Insert change did not restore its delay and preserve compensation");
                    const auto signal=observer.signal.load();
                    wait([&]{return observer.signal.load()>=signal+2048;});
                    observer.measureDry.store(false,std::memory_order_release);
                    auto expected=authored;
                    expected.mixer[0].effects[0].state=app.document_.mixer[0].effects[0].state;
                    const auto events=device->deviceEvents();
                    const auto timing=device->callbackTiming();
                    const auto frames=observer.dryFrames.load();
                    const auto missing=observer.dryMissing.load();
                    const auto low=observer.minDry.load(),high=observer.maxDry.load(),step=observer.maxDryStep.load();
                    std::cout<<"Device Insert repeat isolated="<<!nativeRestart<<" rate="<<device->sampleRate()
                             <<" period="<<device->period()<<" bridge="<<bridge<<" callbacks="<<timing.callbacks
                             <<" overBudget="<<timing.overBudget<<" beforeCooldownFrames="<<cooldown-probe
                             <<" dryFrames="<<frames<<" dryMissing="<<missing<<" dryMin="<<low<<" dryMax="<<high
                             <<" maxDryStep="<<step<<" masterGap="<<observer.longestGap.load()
                             <<" outputMuted=1"<<std::endl;
                    require(app.document_==expected && app.preparedDocument_ && *app.preparedDocument_==expected &&
                            events.started==1 && !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
                            frames>=2048 && !missing && !observer.longestGap.load() && !observer.invalid.load() &&
                            !timing.overBudget && low>.01f && high>low && step<.01f,
                            "Repeated Insert device change lost dry audio, document state or device continuity");
                    std::cout<<"PASS repeated device Insert delay and compensation"<<std::endl;
                    return 0;
                }
                while(app.playing_ && std::chrono::steady_clock::now()<deadline){
                    app.tick();
                    const auto position=app.engine_.position();
                    require(position>=previous && app.engine_.playbackGeneration()==generation,
                            "Device restart moved the playback position or replaced the transport");
                    previous=position;
                    if(!triggered && observer.signal.load()>=2048){
                        observer.measureDry.store(true,std::memory_order_release);
                        require(app.engine_.effect(0,0)->setLiveParameter(1002,.25),"Could not trigger Insert latency change");
                        triggered=true;
                    }
                    const bool completed=insertDeviceRestart?
                        !app.engine_.effectReplacementPending() && app.engine_.effect(0,0)!=originalInsert:
                        !app.engine_.playbackUpdatePending();
                    if(completed && app.engine_.latencyFrames()==128+bridge){
                        if(!adopted){
                            adopted=true;
                            adoptedFrame=position;
                            signalAfterAdoption=observer.signal.load();
                        }
                        if(observer.signal.load()>signalAfterAdoption+1024)break;
                    }
                    waitForTick();
                }
                require(adopted && observer.signal.load()>signalAfterAdoption+1024 &&
                        app.playing_ && app.device_.get()==device && device->running() &&
                        !app.pluginFailure_ && !observer.invalid.load(),
                        ("Device restart did not recover: "+app.status_).c_str());
                if(insertDeviceRestart){
                    const auto worker=isolatedStartupTiming(*app.engine_.effect(0,0));
                    require(worker.launchMs==0 && worker.pluginMs>0 && (insertDeviceDry || observer.longestGap.load()>0),
                            "Device Insert fixture did not exercise standby and the wet output gap");
                    std::cout<<"PASS device Insert restart rate="<<device->sampleRate()
                             <<" bridge="<<bridge<<" workerReplyMs="<<worker.replyMs
                             <<" wetGapFrames="<<observer.longestGap.load()
                             <<" overBudget="<<device->callbackTiming().overBudget
                             <<" outputMuted=1"<<std::endl;
                    if(insertDeviceDry){
                        observer.measureDry.store(false,std::memory_order_release);
                        const auto frames=observer.dryFrames.load();
                        const auto missing=observer.dryMissing.load();
                        const auto step=observer.maxDryStep.load();
                        const auto low=observer.minDry.load(),high=observer.maxDry.load();
                        std::cout<<"Insert dry frames="<<frames<<" missingFrames="<<missing
                                 <<" minimum="<<low<<" maximum="<<high<<" maxStep="<<step<<std::endl;
                        require(frames>=2048 && !missing && observer.longestGap.load()==0 &&
                                low>.01f && high>low && step<.01f,
                                "Insert lost continuous dry audio during restart");
                    }
                }else{
                    require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>{2,-1,3},
                            "Device restart changed the auxiliary routing identity");
                }
                const auto events=device->deviceEvents();
                require(events.started==1 && !events.unexpectedStops && !events.rerouted &&
                        !events.interruptionBegan,"Device was interrupted during the restart");
                const auto timing=device->callbackTiming();
                auto verifyRestartFrames=[&](const AudioEngine::SourceRestartTiming &phase){
                    const auto adopted=app.engine_.sourceRestartAdoptedFrame();
                    require(phase.requestFrame<=phase.quiescedFrame &&
                            phase.quiescedFrame<=phase.prepareStartFrame &&
                            phase.prepareStartFrame<=phase.publishFrame &&
                            phase.publishFrame<=adopted && adopted<=app.engine_.capturePosition(),
                            "Device restart frame boundaries were not ordered");
                    return adopted;
                };
                const auto adoptedOnAudio=verifyRestartFrames(restartTiming);
                std::cout<<"PASS device latency restart isolated="<<!nativeRestart
                         <<" rate="<<device->sampleRate()<<" period="<<device->period()
                         <<" bridge="<<bridge<<" callbacks="<<timing.callbacks
                         <<" overBudget="<<timing.overBudget<<" position="<<previous
                         <<" nonfinite="<<observer.invalid.load()
                         <<" audibleFrames="<<observer.signal.load()
                         <<" longestPostSignalGapFrames="<<observer.longestGap.load()
                         <<" captureMs="<<restartTiming.captureMs
                         <<" instanceMs="<<restartTiming.instanceMs
                         <<" workerLaunchMs="<<restartTiming.worker.launchMs
                         <<" workerReplyMs="<<restartTiming.worker.replyMs
                         <<" workerPluginMs="<<restartTiming.worker.pluginMs
                         <<" workerSetupMs="<<restartTiming.worker.workerSetupMs
                         <<" workerClientMs="<<restartTiming.worker.clientMs
                         <<" prepareMs="<<restartTiming.prepareMs
                         <<" restartRequestFrame="<<restartTiming.requestFrame
                         <<" quiescedFrame="<<restartTiming.quiescedFrame
                         <<" prepareStartFrame="<<restartTiming.prepareStartFrame
                         <<" publishFrame="<<restartTiming.publishFrame
                         <<" adoptedOnAudioFrame="<<adoptedOnAudio
                         <<" queueFrame="<<restartTiming.queueFrame
                         <<" observedAdoptFrame="<<adoptedFrame
                         <<" deviceGapEnd="<<observer.completedGapEnd.load(std::memory_order_acquire)
                         <<" deviceGapStart="<<observer.completedGapStart.load(std::memory_order_relaxed)
                         <<" outputMuted=1"<<std::endl;
                if(repeatedDeviceRestart){
                    require(restartTiming.worker.launchMs==0 && restartTiming.worker.pluginMs>0,
                        "First WASAPI restart did not use standby");
                    auto &engine=app.engine_;
                    const auto deadline2=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    const auto wait=[&](auto ready){
                        while(!ready() && std::chrono::steady_clock::now()<deadline2){
                            app.tick();
                            require(app.playing_ && !app.pluginFailure_ && engine.playbackGeneration()==generation,
                                ("Second WASAPI restart interrupted playback: "+app.status_).c_str());
                            waitForTick();
                        }
                        require(ready(),"Second WASAPI restart timed out");
                    };
                    const auto readyAt=app.sourceRestartReadyAt_[0];
                    require(readyAt>engine.capturePosition(),"Repeat restart guard was not armed");
                    wait([&]{return engine.capturePosition()>=readyAt;});
                    observer.resetGap.store(true,std::memory_order_release);
                    const auto *previousInstance=engine.instrument(0);
                    const auto routes=app.document_.channels[0].pluginOutputRoutes;
                    AudioEngine::SourceRestartTiming second;
                    app.sourceRestartTiming_=&second;
                    require(engine.instrument(0)->setLiveParameter(1005,.625),"Second WASAPI restart trigger was rejected");
                    wait([&]{return !engine.playbackUpdatePending() && engine.instrument(0)!=previousInstance;});
                    app.sourceRestartTiming_=&restartTiming;
                    require(second.worker.launchMs==0 && second.worker.pluginMs>0,"Second WASAPI restart used a cold worker");
                    const auto resumedSignal=observer.signal.load();
                    wait([&]{return observer.signal.load()>resumedSignal+1024;});
                    const auto finalEvents=device->deviceEvents();
                    require(device->running() && finalEvents.started==1 && !finalEvents.unexpectedStops &&
                            !finalEvents.rerouted && !finalEvents.interruptionBegan && !observer.invalid.load() &&
                            engine.position()>previous && app.document_.channels[0].pluginOutputRoutes==routes,
                        "Second WASAPI restart changed the device or route");
                    std::cout<<"PASS second device restart workerLaunchMs="<<second.worker.launchMs
                             <<" instanceMs="<<second.instanceMs<<" longestPostSignalGapFrames="<<observer.longestGap.load()
                             <<" deviceGapEnd="<<observer.completedGapEnd.load(std::memory_order_acquire)
                             <<" deviceGapStart="<<observer.completedGapStart.load(std::memory_order_relaxed)
                             <<" restartRequestFrame="<<second.requestFrame
                             <<" quiescedFrame="<<second.quiescedFrame
                             <<" prepareStartFrame="<<second.prepareStartFrame<<" publishFrame="<<second.publishFrame
                             <<" adoptedOnAudioFrame="<<verifyRestartFrames(second)
                             <<" queueFrame="<<second.queueFrame
                             <<" overBudget="<<device->callbackTiming().overBudget<<" outputMuted=1"<<std::endl;
                    if(wakeRestart)require(wakeEvents>=2,"Isolated restart did not wake the SDL event wait twice");
                    if(compareRestartWait)std::cout<<"PASS restart wake events="<<wakeEvents<<std::endl;
                }
                return 0;
            }
#ifdef _WIN32
            struct OutputFixtureControl {
                HANDLE mapping=nullptr;
                volatile LONG *mode=nullptr;
                bool bound=false;
                ~OutputFixtureControl(){
                    if(bound)SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_OUTPUT_CONTROL",nullptr);
                    if(mode)UnmapViewOfFile(const_cast<LONG *>(mode));
                    if(mapping)CloseHandle(mapping);
                }
                void set(LONG value){InterlockedExchange(mode,value);}
            } outputControl;
            if(vst3Restart){
                const auto name=L"Local\\CentweaveVst3Output-"+pathFromUtf8(newId()).wstring();
                outputControl.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(LONG),name.c_str());
                require(outputControl.mapping,"Could not create the VST3 output fixture mapping");
                outputControl.mode=static_cast<volatile LONG *>(MapViewOfFile(outputControl.mapping,FILE_MAP_WRITE,0,0,sizeof(LONG)));
                require(outputControl.mode,"Could not map the VST3 output fixture control");
                outputControl.set(0);
                outputControl.bound=SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_OUTPUT_CONTROL",name.c_str())!=0;
                require(outputControl.bound,"Could not bind the VST3 output fixture control");
            }
#endif
#ifdef _WIN32
            struct BoundaryDeviceCapture final:AudioCallbackObserver,MixerBusObserver {
                std::vector<float> pcm;
                std::array<std::vector<float>,3> routed;
                std::uint64_t routedThrough=0;
                bool routedInvalid=false;
                std::atomic<std::size_t> written{0};
                std::shared_ptr<const LoopPlaybackPublication> publication;
                std::atomic<const LoopPlaybackPublication *> receipt{nullptr};
                std::optional<std::pair<std::size_t,std::size_t>> adoption;
                volatile LONG *owner=nullptr;
                HANDLE trigger=nullptr;
                std::atomic<std::size_t> triggerAfter{SIZE_MAX},triggeredAt{SIZE_MAX};
                std::atomic<std::size_t> triggerWithoutPreset{SIZE_MAX};
                std::atomic<std::size_t> wrongPrepublicationFrame{SIZE_MAX};
                std::atomic<std::size_t> lastPositionParkedAt{SIZE_MAX},manualSubmittedAt{SIZE_MAX};
                AudioEngine *manualEngine=nullptr;
                bool manualDrag=false,manualReference=false,manualFailed=false,requiresQueuedPreset=false;
                bool prepublicationRestart=false;
                bool auditTailCancel=false;
                unsigned readyPositions=0,totalPositions=0; // Control owner, before publication.
                std::size_t lastPositionReleasedAt=SIZE_MAX;
                std::size_t manualReferenceFrame=0,manualTriggerFrame=24576,firstManualFrame=16384;
                std::size_t firstManualAt=SIZE_MAX,waitingManualAt=SIZE_MAX;
                bool rendered=false;
                void capture(std::uint64_t first,unsigned frames,std::span<const std::array<float,512>> buses)noexcept override{
                    if(routed.front().empty())return;
                    if(buses.size()<routed.size()+1 || first!=routedThrough || first+frames>routed.front().size()/2){
                        routedInvalid=true;
                        return;
                    }
                    for(std::size_t bus=0;bus<routed.size();++bus)
                        std::copy_n(buses[bus+1].data(),2*frames,routed[bus].data()+2*first);
                    routedThrough+=frames;
                }
                void observe(std::shared_ptr<const LoopPlaybackPublication> next){
                    publication=std::move(next);
                    receipt.store(publication.get(),std::memory_order_release);
                }
                bool deferLastLoopSourcePosition(std::uint32_t sources,unsigned ready,unsigned total)noexcept override{
                    if(!prepublicationRestart || sources!=(1u<<1))return false;
                    if(lastPositionParkedAt.load(std::memory_order_relaxed)==SIZE_MAX){
                        readyPositions=ready;
                        totalPositions=total;
                        lastPositionParkedAt.store(manualEngine->capturePosition(),std::memory_order_release);
                    }
                    if(manualSubmittedAt.load(std::memory_order_acquire)==SIZE_MAX)return true;
                    if(lastPositionReleasedAt==SIZE_MAX)lastPositionReleasedAt=manualEngine->capturePosition();
                    return false;
                }
                void enter()noexcept override{
                    rendered=false;
                    if(owner){InterlockedExchange(owner,static_cast<LONG>(GetCurrentThreadId()));owner=nullptr;}
                    const auto at=written.load(std::memory_order_relaxed);
                    if(trigger && at>=triggerAfter.load(std::memory_order_acquire)){
                        const bool published=manualEngine && manualEngine->hasUnappliedPlaybackUpdate(true);
                        if(prepublicationRestart && (published || lastPositionParkedAt.load(std::memory_order_acquire)==SIZE_MAX)){
                            wrongPrepublicationFrame.store(at,std::memory_order_release);
                            trigger=nullptr;
                        }else if(requiresQueuedPreset && !published){
                            triggerWithoutPreset.store(at,std::memory_order_release);
                            trigger=nullptr;
                        }else if(SetEvent(trigger)){
                            triggeredAt.store(at,std::memory_order_release);
                            trigger=nullptr;
                        }
                    }
                }
                void previewClock(const PreviewClockBlock &clock,std::uint64_t)noexcept override{
                    rendered=true;
                    if(!manualEngine || manualFailed)return;
                    const auto at=written.load(std::memory_order_relaxed);
                    // Here the observer is the sole producer feeding the real preview queue.
                    if(firstManualAt==SIZE_MAX && at>=firstManualFrame){
                        firstManualAt=at;
                        manualFailed=!manualEngine->previewTimelineParameter(1,1012,.5,true,clock.ns);
                    }
                    if(waitingManualAt!=SIZE_MAX || at<manualTriggerFrame+256 || manualFailed ||
                       (!prepublicationRestart && !(requiresQueuedPreset?manualEngine->hasUnappliedPlaybackUpdate(true):
                          receipt.load(std::memory_order_acquire)!=nullptr)))return;
                    if(manualReference?(at<manualReferenceFrame):
                        !manualEngine->renderInstrument(1)->processingSuspendedForRestart())return;
                    waitingManualAt=at;
                    manualFailed=!manualEngine->previewTimelineParameter(1,1012,.75,true,clock.ns) ||
                        (manualDrag && !manualEngine->previewTimelineParameter(1,1012,.625,true,clock.advanced(64).ns));
                    if((prepublicationRestart || auditTailCancel) && !manualFailed)
                        manualSubmittedAt.store(at,std::memory_order_release);
                }
                void leave(float *out,std::uint32_t frames)noexcept override{
                    if(rendered){
                        const auto at=written.load(std::memory_order_relaxed);
                        const auto *pending=receipt.load(std::memory_order_acquire);
                        if(pending && !adoption && pending->phase()==LoopPlaybackPublication::Phase::Adopted)
                            adoption=std::pair{at,at+frames};
                        const auto take=std::min<std::size_t>(frames,pcm.size()/2-at);
                        std::copy_n(out,take*2,pcm.data()+at*2);
                        written.store(at+take,std::memory_order_release);
                    }
                    std::fill_n(out,std::size_t(frames)*2,0.f);
                }
            } boundaryDeviceCapture;
            struct DetachBoundaryDevice {
                AppShell &app;
                bool attached=false;
                ~DetachBoundaryDevice(){
                    if(!attached)return;
                    if(app.device_){
                        if(app.device_->stop())app.device_->attachObserver(nullptr);
                        else app.device_.reset();
                    }
                    app.engine_.attachMixerBusObserver(nullptr);
                }
            } detachBoundaryDevice{app};
            const auto *deviceRestartAt=swapOrder=="boundary-hard-device"?
                std::getenv("CENTWEAVE_TEST_WRAP_RESTART_AT"):nullptr;
            const auto deviceRestartFrame=deviceRestartAt?std::optional<std::size_t>(std::stoull(deviceRestartAt)):std::nullopt;
            if(boundaryHardDevice){
                boundaryDeviceCapture.pcm.resize((boundaryOtherHardExtra?160000:96000)*2);
                boundaryDeviceCapture.owner=nativeRestart?loopCoverSignal.owner:nullptr;
                if((boundaryOtherHardDevice || boundaryHardManualDevice || deviceRestartFrame) && !boundaryHardReference)
                    boundaryDeviceCapture.trigger=loopCoverSignal.event;
                if(boundaryHardManualDevice){
                    boundaryDeviceCapture.manualEngine=&app.engine_;
                    boundaryDeviceCapture.manualDrag=boundaryHardManualDrag;
                    boundaryDeviceCapture.manualReference=boundaryHardReference;
                    boundaryDeviceCapture.requiresQueuedPreset=boundaryHardManualMulti && !boundaryHardManualPrepublication;
                    boundaryDeviceCapture.prepublicationRestart=boundaryHardManualPrepublication;
                    boundaryDeviceCapture.auditTailCancel=boundaryHardManualTailCancel;
                    if(boundaryHardManualPrepublication)boundaryDeviceCapture.manualTriggerFrame=25088;
                    if(boundaryHardManualLate){
                        boundaryDeviceCapture.manualTriggerFrame=54016;
                        boundaryDeviceCapture.firstManualFrame=53248;
                    }
                    if(const auto *frame=std::getenv("CENTWEAVE_TEST_WRAP_MANUAL_RESTART_AT"))
                        boundaryDeviceCapture.manualTriggerFrame=std::stoull(frame);
                    require(boundaryDeviceCapture.manualTriggerFrame>=(boundaryHardManualLate?49152u:24576u) &&
                            boundaryDeviceCapture.manualTriggerFrame<=(boundaryHardManualLate?55296u:32768u),
                            "The manual restart must arrive within the test's outgoing pass");
                    if(const auto *frame=std::getenv("CENTWEAVE_TEST_WRAP_MANUAL_FIRST_AT"))
                        boundaryDeviceCapture.firstManualFrame=std::stoull(frame);
                    require(boundaryDeviceCapture.firstManualFrame>=(boundaryHardManualLate?48000u:16384u) &&
                            boundaryDeviceCapture.firstManualFrame<=boundaryDeviceCapture.manualTriggerFrame-256,
                            "The first manual gesture must precede the restart by at least one test block");
                    if(boundaryHardReference){
                        const auto *frame=std::getenv("CENTWEAVE_TEST_WRAP_MANUAL_FRAME");
                        require(frame,"Supply the captured waiting-control frame for the device reference");
                        boundaryDeviceCapture.manualReferenceFrame=std::stoull(frame);
                    }
                }
                AudioDeviceSettings settings;
                if(const auto *buffer=std::getenv("CENTWEAVE_TEST_WRAP_DEVICE_BUFFER"))
                    settings.bufferFrames=unsigned(std::stoul(buffer));
                app.device_=std::make_unique<MiniaudioBackend>(app.engine_,settings);
                require(app.device_->sampleRate()==48000,"Device PCM fixture requires 48 kHz");
                app.device_->enableTiming(true);
                app.device_->attachObserver(&boundaryDeviceCapture);
                if(boundaryHardManualMulti){
                    for(auto &output:boundaryDeviceCapture.routed)output.resize(boundaryDeviceCapture.pcm.size());
                    app.engine_.attachMixerBusObserver(&boundaryDeviceCapture);
                }
                detachBoundaryDevice.attached=true;
            }
#endif
            const auto original=app.document_;app.play();require(app.playing_,"Restart fixture playback did not start");
            const TempoMap restartTempo(original);
            const auto stageLatency=64u+(nativeRestart?0u:boundaryHardDevice?app.device_->pluginBridgeFrames():512u);
            if(layoutRestart)require(app.engine_.instrument(0)->outputBusCount()==2,"Original fixture layout not loaded");
            if(latencyRestart){
                const auto expectedLatency=boundaryHardRestart && app.protectDirectVst3Playback_?4096u:
                    boundaryInsertRestart?2*stageLatency:stageLatency;
                require(app.engine_.latencyFrames()==expectedLatency,
                        ("Initial plugin latency incorrect: "+std::to_string(app.engine_.latencyFrames())).c_str());
                if(unprotectedManualDevice)
                    std::cout<<"DIRECT_MANUAL_LATENCY protection=0 plugin="<<stageLatency
                             <<" graph="<<app.engine_.latencyFrames()<<std::endl;
            }
            std::array<float,1024> audio{};
            auto processRestartAudio=[&](unsigned count){
                // Headless playback has a 512-frame bridge. Use a device period
                // that fits it while retaining the requested exact final frame.
                if(nativeRestart){app.engine_.process(audio.data(),count);return;}
                for(unsigned offset=0;offset<count;){
                    const auto frames=std::min(128u,count-offset);
                    app.engine_.process(audio.data()+2*offset,frames);
                    offset+=frames;
                    if(offset<count)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
            };
            if(boundarySourceSwap){
                const auto generation=app.engine_.playbackGeneration();
                auto *const oldPlugin=boundaryInsertRestart?app.engine_.effect(2,0):app.engine_.instrument(0);
                require(oldPlugin && oldPlugin->latencyFrames()==stageLatency,"Unexpected initial VST3 latency");
                require(app.engine_.hasPreparedProgramSource(0)==boundaryOtherHard && app.engine_.hasPreparedProgramSource(1),
                        "Unexpected independent receiver setup for the boundary fixture");
                const auto loopFrames=std::uint64_t(std::llround(restartTempo.secondsAt(2)*48000));
                const auto passStart=boundaryOtherHardExtra?loopFrames:0;
                const auto loopEnd=passStart+loopFrames;
                const auto captureStart=passStart+24576;
                std::uint64_t presetRequestedAt=UINT64_MAX,presetRequestReturnedAt=UINT64_MAX;
                std::uint64_t presetQueueVisitAt=UINT64_MAX,presetQueueVisitThrough=UINT64_MAX,maxPresetVisitFrames=0;
                unsigned presetVisits=0;
                const auto advance=[&](bool serviceUi=true){
                    const auto before=app.engine_.capturePosition();
                    const bool pendingPreset=boundaryHardManualMulti && presetRequestedAt!=UINT64_MAX && !app.pendingSourceReplay_;
                    if(!boundaryHardDevice)processRestartAudio(128);
                    std::this_thread::sleep_for(std::chrono::milliseconds(boundaryHardDevice || nativeRestart?1:4));
                    if(serviceUi)app.tick();else app.engine_.mainThreadTick();
                    const auto after=app.engine_.capturePosition();
                    if(pendingPreset){
                        ++presetVisits;
                        if(after>=before)maxPresetVisitFrames=std::max(maxPresetVisitFrames,after-before);
                        if(app.pendingSourceReplay_){presetQueueVisitAt=before;presetQueueVisitThrough=after;}
                    }
                    const bool progressing=boundaryHardDevice?app.device_->running() && after>=before:after==before+128;
                    require(app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==0 &&
                            progressing && app.engine_.playbackGeneration()==generation,
                            ("Loop-source edit and independent restart interrupted transport: "+app.status_).c_str());
                };
                const auto requestPreset=[&]{
                    presetRequestedAt=app.engine_.capturePosition();
                    const auto beforePreset=app.document_;
                    app.document_.channels[1].asset=pathToUtf8(swapAsset);
                    app.document_.channels[1].pluginState=incomingClapState;
                    app.changed(beforePreset);
                    presetRequestReturnedAt=app.engine_.capturePosition();
#ifdef _WIN32
                    if(boundaryHardManualMulti && !boundaryHardReference){
                        require(app.playbackCompileTicket_ && !app.engine_.hasUnappliedPlaybackUpdate(true),
                                "The preset request did not enter private preparation");
                        boundaryDeviceCapture.triggerAfter.store(boundaryDeviceCapture.manualTriggerFrame,std::memory_order_release);
                    }
#endif
                    return beforePreset;
                };
                const auto warmFrames=std::uint64_t(boundaryHardRestart?6144:2048);
                const auto warmDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                const auto &installed=app.document_.channels[1].pluginState;
                require(!installed.empty() && incomingClapState!=installed,"Fixture did not install distinct presets");
                std::optional<Document> earlyPreset;
                if(boundaryHardManualMulti){
                    // The two-receiver preset stages twice as many worker
                    // instances per wrap position. Start the normal request
                    // on the first device block, while the old sound warms.
                    while(!app.engine_.capturePosition() && std::chrono::steady_clock::now()<warmDeadline)advance();
                    require(app.engine_.capturePosition()>0,"The device did not start before the preset request");
                    earlyPreset=requestPreset();
                }
                while(app.engine_.capturePosition()<warmFrames && std::chrono::steady_clock::now()<warmDeadline)advance();
                require(app.engine_.capturePosition()>=warmFrames,"Could not warm the loop restart fixture");
                require(app.engine_.busPeak(1)>1e-5f,"Fixture did not start the controlled replacement track");
                if(tempoRestart){
                    app.document_.tempo.back().bpm=150;
                    app.changed(original);
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
                    if(queuedTempoRestart)
                        while(!app.pendingSourceReplay_ && std::chrono::steady_clock::now()<deadline)advance();
                    auto priorReceipt=app.pendingSourceReplay_?app.pendingSourceReplay_->loopPublication:nullptr;
                    require(queuedTempoRestart?(priorReceipt && app.pendingSourceReplay_->tempoMapOnly &&
                            priorReceipt->phase()==LoopPlaybackPublication::Phase::Queued):
                            (app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending()),
                        "Tempo fixture did not reach the requested compilation stage");
                    auto *oldSource=app.engine_.instrument(0);
                    require(oldSource->setLiveParameter(1006,.8125),"Could not trigger concurrent instrument restart");
                    if(boundaryMixedRestart)
                        require(oldPlugin->setLiveParameter(1006,.8125),"Could not trigger concurrent Insert restart");
                    const auto notified=[&]{
                        const auto requests=app.engine_.observePluginRestartRequests();
                        return (requests.sources&1u) && (!boundaryMixedRestart || (requests.effects[2]&1u));
                    };
                    while(!notified() && std::chrono::steady_clock::now()<deadline)advance(false);
                    require(notified(),"The restart did not reach the already playing graph");
                    app.tick();
                    if(priorReceipt)
                        require(priorReceipt->phase()==LoopPlaybackPublication::Phase::Cancelled,
                            "The pending tempo update did not yield to a restart");
                    else require(app.playbackRecompilePending_ && !app.playbackCompileTicket_,
                        "The compiling tempo edit did not yield to a restart");
                    const auto recovered=[&]{
                        const auto target=stageLatency+64;
                        return app.engine_.instrument(0)!=oldSource && app.engine_.instrument(0)->latencyFrames()==target &&
                            (!boundaryMixedRestart || ((app.recoveredPluginRestarts_.effects[2]&1u) &&
                             app.engine_.effect(2,0)->latencyFrames()==target));
                    };
                    std::uint64_t recoveredAt=0,adoptedAt=0;
                    const auto cutoff=std::uint64_t(std::llround(restartTempo.secondsAt(7)*48000));
                    while(!adoptedAt && std::chrono::steady_clock::now()<deadline &&
                          app.engine_.capturePosition()<cutoff){
                        advance();
                        require(app.engine_.busPeak(1)>1e-5f,"Restart and tempo preparation broke the held CLAP audio");
                        if(!recoveredAt && recovered())recoveredAt=app.engine_.capturePosition();
                        if(!app.pendingSourceReplay_ && !app.engine_.playbackUpdatePending() &&
                           app.preparedDocument_ && *app.preparedDocument_==app.document_)
                            adoptedAt=app.engine_.capturePosition();
                    }
                    require(recoveredAt && adoptedAt>=recoveredAt && adoptedAt<cutoff && recovered() &&
                        app.document_.tempo.back().bpm==150 && app.playing_,
                        ("Tempo edit did not apply after the plugin restart: "+app.status_+" / "+app.playbackCompileError_+
                        " source="+std::to_string(app.engine_.instrument(0)->latencyFrames())+
                        " insert="+std::to_string(boundaryMixedRestart?app.engine_.effect(2,0)->latencyFrames():0)+
                        " generation="+std::to_string(app.engine_.playbackGeneration())+
                        " recovered="+std::to_string(recoveredAt)+" adopted="+std::to_string(adoptedAt)+
                        " bpm="+std::to_string(app.document_.tempo.back().bpm)).c_str());
                    const auto ccAt=std::uint64_t(std::llround(TempoMap(app.document_).secondsAt(7.5)*48000))+
                        app.engine_.latencyFrames();
                    float beforeCc=0,afterCc=0;
                    const auto audioDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(25);
                    while(app.engine_.capturePosition()<ccAt+1536 && std::chrono::steady_clock::now()<audioDeadline){
                        advance();
                        const auto at=app.engine_.capturePosition();
                        if(at+256<ccAt && at+1024>=ccAt)
                            beforeCc=std::max(beforeCc,app.engine_.busPeak(1));
                        if(at>ccAt+512)afterCc=std::max(afterCc,app.engine_.busPeak(1));
                    }
                    const auto scheduledCC=app.engine_.playbackCompileContext().midi;
                    const auto ccEvent=std::ranges::find_if(scheduledCC->events,[](const auto &e){
                        return e.channel==1 && e.kind==0 && e.controller==7 && e.value==127;
                    });
                    require(ccEvent!=scheduledCC->events.end() && ccEvent->frame+app.engine_.latencyFrames()==ccAt &&
                            beforeCc>1e-5f && afterCc>beforeCc*3,
                        ("The held CLAP track did not receive CC7 at the retimed point target="+std::to_string(ccAt)+
                        " observed="+std::to_string(ccEvent!=scheduledCC->events.end()?ccEvent->frame:0)+
                        " transport="+std::to_string(app.engine_.capturePosition())+
                        " peaks="+std::to_string(beforeCc)+"/"+std::to_string(afterCc)).c_str());
                    std::cout<<"PASS tempo after live VST3 restart isolated="<<!nativeRestart
                             <<" queued="<<queuedTempoRestart<<" mixed="<<boundaryMixedRestart
                             <<" recovered="<<recoveredAt<<" adopted="<<adoptedAt<<" cutoff="<<cutoff
                             <<" ccAt="<<ccAt<<" CLAP peaks="<<beforeCc<<'/'<<afterCc<<std::endl;
                    app.stop();
                    return 0;
                }
#ifdef _WIN32
                if(boundaryOtherHardExtra){
                    const auto layoutDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                    while(app.engine_.capturePosition()<24576 && std::chrono::steady_clock::now()<layoutDeadline)advance();
                    require(app.engine_.capturePosition()>=24576,"The layout fixture did not reach the first playing receiver");
                    outputControl.set(2);
                    require(SetEvent(loopCoverSignal.event),"Could not request the initial VST3 output rescan");
                    std::vector<PluginOutputBus> additional;
                    bool received=false;
                    while(std::chrono::steady_clock::now()<layoutDeadline){
                        advance();
                        received|=WaitForSingleObject(loopCoverSignal.ack,0)==WAIT_OBJECT_0;
                        additional=app.engine_.renderInstrument(0)->unassignedOutputBusInfo();
                        if(received && !additional.empty() && !app.engine_.renderInstrument(0)->processingSuspendedForRestart())break;
                    }
                    require(received && additional.size()==1 && additional.front().name=="New auxiliary output",
                            "VST3 did not adopt the added physical output");
                    const auto beforeRoute=app.document_;
                    auto &track=app.document_.channels.front();
                    track=assignVst3OutputRoute(track,app.engine_.renderInstrument(0)->outputBusInfo(),additional,0,2);
                    std::fill(track.pluginOutputRoutes.begin(),track.pluginOutputRoutes.end()-1,-1);
                    app.changed(beforeRoute);
                    while(std::chrono::steady_clock::now()<layoutDeadline && app.engine_.capturePosition()<passStart+loopFrames/3 &&
                          (!app.preparedDocument_ || *app.preparedDocument_!=app.document_ ||
                           app.engine_.playbackUpdatePending() || !app.engine_.busPeak(2)))advance();
                    require(app.preparedDocument_ && *app.preparedDocument_==app.document_ && app.engine_.busPeak(2)>1e-5f,
                            ("The added physical output did not reach Insert 2: "+app.status_+" "+app.playbackCompileError_).c_str());
                    const auto oldDrainEnd=passStart+app.engine_.latencyFrames()+256;
                    while(app.engine_.capturePosition()<oldDrainEnd && std::chrono::steady_clock::now()<layoutDeadline)advance();
                    require(app.engine_.capturePosition()>=oldDrainEnd,"The routed output did not reach the second pass");
                    if(!nativeRestart)InterlockedExchange(loopCoverSignal.owner,-1);
                    std::cout<<"EXTRA_OUTPUT_ASSIGNED frame="<<app.engine_.capturePosition()
                             <<" peak="<<app.engine_.busPeak(2)<<std::endl;
                }
#endif
                const auto beforePreset=earlyPreset?std::move(*earlyPreset):requestPreset();
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                const auto queueDeadline=boundaryHardManualPrepublication?loopEnd-stageLatency:passStart+loopFrames/2;
                bool prepublicationNotified=false,prepublicationSuspended=false;
                const auto reportDualPreset=[&]{
#ifdef _WIN32
                    if(boundaryHardManualMulti)
                        std::cout<<"MULTI_MANUAL_PRESET requested="<<presetRequestedAt<<" requestReturned="<<presetRequestReturnedAt
                                 <<" queueVisit=["<<presetQueueVisitAt<<','<<presetQueueVisitThrough<<") now="<<app.engine_.capturePosition()
                                 <<" queueDeadline="<<queueDeadline<<" trigger="<<boundaryDeviceCapture.manualTriggerFrame
                                 <<" visits="<<presetVisits<<" maxVisitFrames="<<maxPresetVisitFrames
                                 <<" pending="<<bool(app.pendingSourceReplay_)<<" compileTicket="<<app.playbackCompileTicket_
                                 <<" readySlots="<<boundaryDeviceCapture.readyPositions<<'/'<<boundaryDeviceCapture.totalPositions
                                 <<" lastSlotParked="<<boundaryDeviceCapture.lastPositionParkedAt.load(std::memory_order_acquire)
                                 <<" lastSlotReleased="<<boundaryDeviceCapture.lastPositionReleasedAt
                                 <<" status="<<app.status_<<" error="<<app.playbackCompileError_<<std::endl;
#endif
                };
                while(!app.pendingSourceReplay_ && std::chrono::steady_clock::now()<deadline){
                    if(app.engine_.capturePosition()>=queueDeadline)reportDualPreset();
                    require(app.engine_.capturePosition()<queueDeadline,
                            ("Source edit did not queue before its fixture deadline at "+
                             std::to_string(app.engine_.capturePosition())+": "+app.status_+" "+app.playbackCompileError_).c_str());
                    advance();
#ifdef _WIN32
                    if(boundaryHardManualPrepublication){
                        if(boundaryDeviceCapture.wrongPrepublicationFrame.load(std::memory_order_acquire)!=SIZE_MAX){
                            reportDualPreset();
                            throw std::runtime_error("The device reached the restart frame without an unpublished two-of-three preset");
                        }
                        prepublicationNotified|=WaitForSingleObject(loopCoverSignal.ack,0)==WAIT_OBJECT_0;
                        prepublicationSuspended|=app.engine_.renderInstrument(1)->processingSuspendedForRestart();
                    }
#endif
                }
                reportDualPreset();
                require(app.pendingSourceReplay_ && app.pendingSourceReplay_->loopSourceEdit,
                        ("Could not publish a loop-boundary source edit: "+app.status_+" "+app.playbackCompileError_).c_str());
                const auto superseded=app.pendingSourceReplay_->loopPublication;
#ifdef _WIN32
                if(boundaryHardRestart){
                    if(boundaryHardManualMulti){
                        const auto queued=app.engine_.capturePosition();
                        require(queued<queueDeadline,"The dual-receiver preset missed its queue deadline");
                        std::cout<<"MULTI_MANUAL_PRESET_QUEUED frame="<<queued<<'\n';
                    }
                    if(boundaryHardManualDevice && !boundaryHardManualMulti && !boundaryHardReference)
                        boundaryDeviceCapture.triggerAfter.store(boundaryDeviceCapture.manualTriggerFrame,std::memory_order_release);
                    if(boundaryHardDevice)boundaryDeviceCapture.observe(superseded);
                    if(deviceRestartFrame){
                        require(*deviceRestartFrame>=captureStart && *deviceRestartFrame<loopEnd,
                                "The device restart must arrive within the captured outgoing pass");
                        boundaryDeviceCapture.triggerAfter.store(*deviceRestartFrame,std::memory_order_release);
                    }
                    if(boundaryOtherHardDevice && !boundaryHardReference){
                        auto lead=std::size_t(768);
                        if(const auto *value=std::getenv("CENTWEAVE_TEST_WRAP_RESTART_LEAD"))lead=std::stoul(value);
                        require(lead && lead<loopEnd/2,"The restart lead must place the trigger in the second half of the loop");
                        boundaryDeviceCapture.triggerAfter.store(loopEnd-lead,std::memory_order_release);
                    }
                    while(app.engine_.capturePosition()<captureStart && std::chrono::steady_clock::now()<deadline){
                        if(boundaryHardManual && !boundaryHardManualDevice && app.engine_.capturePosition()==16384)
                            require(app.engine_.previewTimelineParameter(1,1012,.5,true),
                                    "Could not hold the manual gain before restart");
                        advance();
                    }
                    require(app.engine_.capturePosition()>=captureStart && superseded->phase()==LoopPlaybackPublication::Phase::Queued &&
                            (boundaryHardReference || boundaryOtherHard || boundaryHardManualDevice || deviceRestartFrame ||
                             SetEvent(loopCoverSignal.event)),
                            "Hard restart must occur while the loop edit is queued");
                    if(boundaryHardManualTailCancel){
                        auto &capture=boundaryDeviceCapture;
                        const auto period=app.device_->period();
                        const auto bridge=app.device_->pluginBridgeFrames();
                        require(!nativeRestart && period==256 && bridge==1536,
                                "The VST3 tail cancellation requires the isolated 256-frame WASAPI fixture");
                        bool workerAcknowledged=false;
                        const auto waitBeforeWrap=[&](auto ready,const char *message){
                            bool reached=ready();
                            while(!reached && app.engine_.capturePosition()<loopEnd &&
                                  std::chrono::steady_clock::now()<deadline){
                                advance();
                                reached=ready();
                            }
                            if(!reached || app.engine_.capturePosition()>=loopEnd)
                                std::cerr<<"TAIL_CANCEL_WAIT triggerAt="<<capture.triggeredAt.load(std::memory_order_acquire)
                                         <<" waitingAt="<<capture.manualSubmittedAt.load(std::memory_order_acquire)
                                         <<" workerAck="<<workerAcknowledged<<" rendered="<<app.engine_.capturePosition()
                                         <<" captured="<<capture.written.load(std::memory_order_acquire)
                                         <<" wrap="<<loopEnd<<" wallExpired="<<(std::chrono::steady_clock::now()>=deadline)
                                         <<std::endl;
                            require(reached && app.engine_.capturePosition()<loopEnd,message);
                        };
                        waitBeforeWrap([&]{
                            // The acknowledgement event resets as it is read.
                            // Retain it while the device dispatches both controls.
                            workerAcknowledged|=WaitForSingleObject(loopCoverSignal.ack,0)==WAIT_OBJECT_0;
                            return workerAcknowledged &&
                                capture.manualSubmittedAt.load(std::memory_order_acquire)!=SIZE_MAX;
                        },
                            "The bound old worker did not restart and receive both waiting controls");
                        const auto activeOrdinal=InterlockedCompareExchange(loopCoverSignal.owner,0,0);
                        const auto ackOrdinal=InterlockedCompareExchange(loopCoverSignal.owner+3,0,0);
                        require(activeOrdinal>0 && ackOrdinal==activeOrdinal,
                                "The tail cancellation restart did not come from the bound old receiver");
                        const auto trigger=capture.triggeredAt.load(std::memory_order_acquire);
                        const auto waiting=capture.manualSubmittedAt.load(std::memory_order_acquire);
                        const auto firstEdge=capture.firstManualFrame+stageLatency;
                        const auto waitingEdge=waiting+stageLatency;
                        const auto lastEdge=waitingEdge+64;
                        // The last possible old bridge reply ends before
                        // both controls become audible on the isolated cover.
                        const auto coverStart=trigger+bridge+period;
                        require(trigger==capture.manualTriggerFrame && waitingEdge>=coverStart,
                                "The waiting controls did not reach the isolated backup interval");
                        waitBeforeWrap([&]{return capture.written.load(std::memory_order_acquire)>=lastEdge+period;},
                            "The cancellation probe did not capture the backup's waiting controls before wrap");
                        const auto cancelledAt=capture.written.load(std::memory_order_acquire);
                        const auto sample=[&](std::uint64_t frame,unsigned side){return capture.pcm[2*frame+side];};
                        const auto matchesRamp=[&](std::uint64_t first,std::uint64_t last,std::uint64_t origin,double gain){
                            for(auto frame=first;frame<last;++frame)for(unsigned side=0;side<2;++side){
                                const auto expected=gain*double(frame-origin)/65536.;
                                const auto actual=sample(frame,side);
                                if(!(std::abs(actual-expected)<1e-6)){
                                    std::cerr<<"TAIL_CANCEL_PCM frame="<<frame<<" side="<<side<<" actual="<<actual
                                             <<" expected="<<expected<<" interval=["<<first<<','<<last<<")\n";
                                    return false;
                                }
                            }
                            return true;
                        };
                        require(matchesRamp(firstEdge,firstEdge+64,stageLatency,.875) &&
                                matchesRamp(waitingEdge,waitingEdge+64,stageLatency,.9375) &&
                                matchesRamp(lastEdge,cancelledAt,stageLatency,.90625),
                                "The isolated backup did not output the three audited control values before cancellation");
                        require(superseded->phase()==LoopPlaybackPublication::Phase::Queued &&
                                app.engine_.renderInstrument(1)->processingSuspendedForRestart(),
                                "The pending preset or old worker had already left the audited cancellation window");
                        app.restoreHistory(false);
                        const auto cancellationThrough=capture.written.load(std::memory_order_acquire);
                        require(superseded->phase()==LoopPlaybackPublication::Phase::Cancelled &&
                                superseded->keepsOutgoingPlayback() &&
                                cancellationThrough<loopEnd && app.document_==beforePreset,
                                "Undo did not cancel the original preset in the old pass");
                        const auto captureEnd=loopEnd+8192;
                        while(capture.written.load(std::memory_order_acquire)<captureEnd &&
                              std::chrono::steady_clock::now()<deadline)advance();
                        const auto through=capture.written.load(std::memory_order_acquire);
                        const auto timing=app.device_->callbackTiming();
                        const auto events=app.device_->deviceEvents();
                        require(through>=captureEnd && timing.coherent && !timing.overBudget && events.started==1 &&
                                !events.unexpectedStops && !events.rerouted && !events.interruptionBegan,
                                "The device did not complete the cancellation capture in its original session");
                        const auto restoredAt=loopEnd+stageLatency;
                        const auto restoredGain=.5+.25*(32./127)+.25*.625;
                        require(matchesRamp(cancelledAt,restoredAt,stageLatency,.90625),
                                "Undo interrupted the covered old pass or its queued bridge audio");
                        require(matchesRamp(restoredAt,captureEnd,restoredAt,restoredGain),
                                "The recovered old preset did not keep the last waiting gesture from its first loop sample");
                        require(superseded->phase()==LoopPlaybackPublication::Phase::Cancelled &&
                                !app.pendingSourceReplay_ && !app.engine_.hasUnappliedPlaybackUpdate() &&
                                app.preparedDocument_ && *app.preparedDocument_==beforePreset &&
                                app.engine_.sourceMatches(1,beforePreset.channels[1]) &&
                                !app.engine_.latePreviewEvents() && !app.engine_.droppedPreviewEvents(),
                                "The cancelled preset left stale state or dropped a control");
                        unsigned quiet=0,longestQuiet=0;
                        for(auto frame=cancelledAt;frame<captureEnd;++frame){
                            const auto reference=frame<restoredAt?.90625*double(frame-stageLatency)/65536.:
                                restoredGain*double(frame-restoredAt)/65536.;
                            const bool missing=reference>=1e-5 &&
                                std::max(std::abs(sample(frame,0)),std::abs(sample(frame,1)))<1e-5f;
                            quiet=missing?quiet+1:0;
                            longestQuiet=std::max(longestQuiet,quiet);
                        }
                        app.stop();
                        require(!capture.adoption,"The cancelled receipt was adopted");
                        std::ofstream pcm(output/"hard-loop.f32",std::ios::binary);
                        pcm.write(reinterpret_cast<const char *>(capture.pcm.data()+2*captureStart),
                                  (captureEnd-captureStart)*2*sizeof(float));
                        require(bool(pcm),"Could not write cancellation PCM");
                        std::cout<<"PASS queued VST3 tail cancellation triggerAt="<<trigger<<" waitingAt="<<waiting
                                 <<" activeReceiver="<<activeOrdinal<<" ackReceiver="<<ackOrdinal
                                 <<" previousBridgeEnd="<<coverStart<<" undoWindow=["<<cancelledAt<<','<<cancellationThrough
                                 <<"] wrap="<<loopEnd<<" oldDrainThrough="<<restoredAt
                                 <<" comparedRecoveredFrames="<<captureEnd-restoredAt<<" at="<<restoredAt
                                 <<" longestUnexpectedQuiet="<<longestQuiet<<" callbacks="<<timing.callbacks
                                 <<" captureStart="<<captureStart<<" capturedThrough="<<captureEnd<<std::endl;
                        return 0;
                    }
                    bool notified=prepublicationNotified,suspended=prepublicationSuspended;
                    if(boundaryHardManualPrepublication && !boundaryHardReference)
                        suspended|=boundaryDeviceCapture.manualSubmittedAt.load(std::memory_order_acquire)!=SIZE_MAX;
                    unsigned quietRun=0,longestQuiet=0;
                    const auto restartedChannel=boundaryOtherHard?0u:1u;
                    std::uint64_t adoptedAt=0,publicationAt=0;
                    bool issued=boundaryHardReference || !boundaryOtherHard || boundaryOtherHardDevice;
                    std::vector<float> captured;
                    if(boundaryHardPcm)captured.reserve(2*(loopEnd+8192-captureStart+128));
                    while(app.engine_.capturePosition()<2*loopEnd+2048 && std::chrono::steady_clock::now()<deadline &&
                          (app.pendingSourceReplay_ || (boundaryHardPcm && app.engine_.capturePosition()<loopEnd+8192))){
                        if(!issued && app.engine_.capturePosition()>=loopEnd-768){
                            require(superseded->phase()==LoopPlaybackPublication::Phase::Queued && SetEvent(loopCoverSignal.event),
                                    "Could not request restart of the unchanged receiver just before the wrap");
                            issued=true;
                        }
                        const auto position=app.engine_.capturePosition();
                        if(!boundaryHardManualDevice &&
                           ((boundaryHardManual && position==24960) || (boundaryHardManualDrag && position==25088))){
                            require(boundaryHardReference || app.engine_.renderInstrument(1)->processingSuspendedForRestart(),
                                    "The manual gain must arrive while the receiver is suspended");
                            const double value=position==24960?.75:.625;
                            require(app.engine_.previewTimelineParameter(1,1012,value,true),
                                    "Could not change the held manual gain during restart");
                        }
                        advance();
                        notified|=WaitForSingleObject(loopCoverSignal.ack,0)==WAIT_OBJECT_0;
                        suspended|=app.engine_.renderInstrument(restartedChannel)->processingSuspendedForRestart();
                        if(!publicationAt && superseded->phase()==LoopPlaybackPublication::Phase::Adopted)
                            publicationAt=app.engine_.capturePosition();
                        if(!adoptedAt && !app.pendingSourceReplay_)adoptedAt=app.engine_.capturePosition();
                        if(boundaryHardPcm && !boundaryHardDevice)captured.insert(captured.end(),audio.begin(),audio.begin()+256);
                        if(!boundaryHardDevice && app.engine_.capturePosition()<loopEnd){
                            quietRun=app.engine_.busPeak(1)>1e-5f?0:quietRun+128;
                            longestQuiet=std::max(longestQuiet,quietRun);
                        }
                    }
                    // The device may already have wrapped by the next UI
                    // poll. Its bound fixture acknowledges only kIoChanged.
                    if(boundaryHardManualMulti){
                        const auto triggeredAt=boundaryDeviceCapture.triggeredAt.load(std::memory_order_acquire);
                        const auto missedAt=boundaryDeviceCapture.triggerWithoutPreset.load(std::memory_order_acquire);
                        std::cout<<"MULTI_MANUAL_RESTART trigger="<<triggeredAt<<" missedPresetAt="<<missedAt
                                 <<" notified="<<notified<<" suspended="<<suspended;
                        if(loopCoverSignal.oldestReceiver){
                            const auto active=InterlockedCompareExchange(loopCoverSignal.owner,0,0);
                            const auto shadow=InterlockedCompareExchange(loopCoverSignal.owner+2,0,0);
                            const auto ack=InterlockedCompareExchange(loopCoverSignal.owner+3,0,0);
                            std::cout<<" active="<<active<<" shadow="<<shadow<<" ack="<<ack<<std::endl;
                            require(active>0 && shadow>active && (boundaryHardReference?ack==0:ack==active),
                                    "The scoped restart did not identify the active and shadow MIDI receivers");
                            if(boundaryHardManualRepeatGesture){
                                const auto second=InterlockedCompareExchange(loopCoverSignal.owner+4,0,0);
                                const auto gestureFrame=InterlockedCompareExchange(loopCoverSignal.owner+5,0,0);
                                const auto firstEnd=InterlockedCompareExchange(loopCoverSignal.owner+6,0,0);
                                const auto requests=InterlockedCompareExchange(loopCoverSignal.owner+7,0,0);
                                const auto waiting=boundaryDeviceCapture.waitingManualAt;
                                std::cout<<"SECOND_GESTURE_RESTART requests="<<requests<<" firstOwner="<<ack
                                         <<" firstBlockEnd="<<firstEnd<<" secondOwner="<<second<<" secondParameterAt="
                                         <<gestureFrame<<" firstGestureAt="<<waiting<<std::endl;
                                require(boundaryHardReference?(requests==0 && second==0):
                                        (requests==2 && second==shadow && second!=ack && firstEnd>0 &&
                                         std::uint64_t(firstEnd)<=waiting &&
                                         waiting!=SIZE_MAX && gestureFrame>0 && std::uint64_t(gestureFrame)==waiting+64),
                                        "The second waiting gesture did not make the live standby request a distinct SDK restart");
                            }
                        }else std::cout<<std::endl;
                        require(missedAt==SIZE_MAX,"The preset was unqueued at the actual device restart callback");
                        if(boundaryHardManualPrepublication){
                            const auto parked=boundaryDeviceCapture.lastPositionParkedAt.load(std::memory_order_acquire);
                            const auto gestures=boundaryDeviceCapture.manualSubmittedAt.load(std::memory_order_acquire);
                            const auto released=boundaryDeviceCapture.lastPositionReleasedAt;
                            std::cout<<"MULTI_MANUAL_PREPUBLICATION requested="<<presetRequestReturnedAt
                                     <<" ready="<<boundaryDeviceCapture.readyPositions<<'/'<<boundaryDeviceCapture.totalPositions
                                     <<" parked="<<parked<<" gesture="<<gestures<<" lastSlotReleased="<<released
                                     <<" queueObserved="<<presetQueueVisitThrough<<std::endl;
                            require(boundaryDeviceCapture.readyPositions==2 && boundaryDeviceCapture.totalPositions==3 &&
                                    parked<gestures && gestures<=released && released<=presetQueueVisitThrough &&
                                    !app.engine_.hasUnappliedPlaybackUpdate(true) &&
                                    (boundaryHardReference?triggeredAt==SIZE_MAX:
                                     (presetRequestReturnedAt<triggeredAt && parked<=triggeredAt && triggeredAt<gestures &&
                                      triggeredAt>=boundaryDeviceCapture.manualTriggerFrame &&
                                      triggeredAt-boundaryDeviceCapture.manualTriggerFrame<app.device_->period())),
                                    "The hard restart and both waiting edits must precede the final preset position and publication");
                            require(app.document_.channels[1].pluginState==incomingClapState,
                                    "The private preset request was lost during the restart");
                        }
                    }
                    require(boundaryHardReference?(!notified && !suspended):(notified && (suspended || boundaryOtherHardDevice)),
                            "The fixture did not exercise the requested restart behavior");
                    require(superseded->phase()==LoopPlaybackPublication::Phase::Adopted && !app.pendingSourceReplay_ &&
                            app.preparedDocument_ && *app.preparedDocument_==app.document_ &&
                            app.engine_.sourceMatches(1,app.document_.channels[1]) && app.engine_.busPeak(1)>1e-5f,
                            ("Loop edit did not adopt after the hard restart: "+app.status_).c_str());
                    bool otherTrackContinued=true;
                    if(boundaryOtherHard){
                        auto expected=beforePreset;
                        expected.channels[1].asset=pathToUtf8(swapAsset);
                        expected.channels[1].pluginState=incomingClapState;
                        const bool documentMatches=app.document_==expected;
                        const auto peak=app.engine_.busPeak(2);
                        otherTrackContinued=(boundaryOtherHardDevice || (publicationAt>=loopEnd && publicationAt<loopEnd+128)) &&
                            documentMatches && peak>1e-5f;
                        if(boundaryOtherHardExtra){
                            const auto *receiver=app.engine_.renderInstrument(0);
                            std::cout<<"EXTRA_OUTPUT_AFTER_WRAP frame="<<app.engine_.capturePosition()
                                     <<" peak="<<peak<<" documentMatches="<<documentMatches
                                     <<" missing="<<receiver->missingOutputBusMask()
                                     <<" additional="<<receiver->unassignedOutputBusMask()<<std::endl;
                        }
                    }
                    app.stop();
                    bool manualEdgesMatch=true;
                    if(boundaryHardDevice){
                        const auto timing=app.device_->callbackTiming();
                        const auto events=app.device_->deviceEvents();
                        const auto through=boundaryDeviceCapture.written.load(std::memory_order_acquire);
                        require(!app.device_->running() && through>=loopEnd+8192 && timing.coherent && timing.callbacks &&
                                !timing.invalid && events.started==1 && !events.unexpectedStops &&
                                !events.rerouted && !events.interruptionBegan,"Invalid WASAPI loop capture");
                        const auto adoption=boundaryDeviceCapture.adoption.value_or(std::pair<std::size_t,std::size_t>{});
                        require(adoption.first<=loopEnd && loopEnd<adoption.second,
                                "WASAPI did not adopt the new preset in the callback containing the first wrap");
                        const auto triggeredAt=boundaryDeviceCapture.triggeredAt.load(std::memory_order_acquire);
                        require(!(boundaryOtherHardDevice || boundaryHardManualDevice || deviceRestartFrame) || boundaryHardReference ||
                                triggeredAt<loopEnd,
                                "The WASAPI restart signal missed the old pass");
                        if(deviceRestartFrame)
                            require(triggeredAt>=*deviceRestartFrame && triggeredAt-*deviceRestartFrame<app.device_->period(),
                                    "The restart signal missed the first requested device callback");
                        const auto &pcm=boundaryDeviceCapture.pcm;
                        captured.assign(pcm.begin()+captureStart*2,pcm.begin()+2*(loopEnd+8192));
                        std::cout<<"HARD_LOOP_WASAPI device="<<app.device_->name()<<" period="<<app.device_->period()
                                 <<" bridge="<<app.device_->pluginBridgeFrames()<<" callbacks="<<timing.callbacks
                                 <<" overBudget="<<timing.overBudget<<" captured="<<through
                                 <<" adoptedCallback=["<<adoption.first<<','<<adoption.second<<')';
                        if(triggeredAt!=SIZE_MAX)std::cout<<" triggerAt="<<triggeredAt;
                        std::cout<<" outputMuted=1"<<std::endl;
                        if(boundaryHardManualDevice){
                            const auto &manual=boundaryDeviceCapture;
                            std::cout<<"MANUAL_DEVICE firstAt="<<manual.firstManualAt
                                     <<" waitingAt="<<manual.waitingManualAt
                                     <<" dragOffset="<<(manual.manualDrag?64:0)
                                     <<" late="<<app.engine_.latePreviewEvents()
                                     <<" dropped="<<app.engine_.droppedPreviewEvents()<<std::endl;
                            require(!manual.manualFailed && manual.firstManualAt==manual.firstManualFrame &&
                                    manual.waitingManualAt>=manual.manualTriggerFrame+256 &&
                                    manual.waitingManualAt<manual.manualTriggerFrame+8192 &&
                                    (!manual.manualReference || manual.waitingManualAt==manual.manualReferenceFrame) &&
                                    !app.engine_.latePreviewEvents() && !app.engine_.droppedPreviewEvents(),
                                    "Device manual preview did not run at the audited frames");
                        }
                        if(boundaryHardManualMulti){
                            const auto &capture=boundaryDeviceCapture;
                            require(!capture.routedInvalid && capture.routedThrough>=loopEnd+8192,
                                    "The three routed outputs did not cover the full device interval");
                            const std::array<std::uint64_t,4> edges{
                                std::uint64_t(std::llround(restartTempo.secondsAt(Beat(9,10).value())*48000))+stageLatency,
                                std::uint64_t(std::llround(restartTempo.secondsAt(1)*48000))+stageLatency,
                                capture.waitingManualAt+stageLatency,capture.waitingManualAt+64+stageLatency};
                            for(std::size_t bus=0;bus<capture.routed.size();++bus){
                                const auto &samples=capture.routed[bus];
                                for(const auto edge:edges)
                                    if(edge<=captureStart || edge>=loopEnd ||
                                       std::abs(samples[2*edge]-samples[2*(edge-1)])<=1e-3f){
                                        if(boundaryHardManualRepeatGesture)
                                            std::cout<<"SECOND_GESTURE_EDGE_MISSING output="<<bus+1<<" frame="<<edge<<std::endl;
                                        manualEdgesMatch=false;
                                    }
                                std::ofstream routed(output/("hard-loop-output-"+std::to_string(bus+1)+".f32"),std::ios::binary);
                                routed.write(reinterpret_cast<const char *>(samples.data()+2*captureStart),
                                             (loopEnd+8192-captureStart)*2*sizeof(float));
                                require(bool(routed),"Could not write a routed receiver output capture");
                            }
                            std::cout<<"MULTI_MANUAL_DEVICE ch6="<<edges[0]<<" ch11="<<edges[1]
                                     <<" shared="<<edges[2]<<','<<edges[3]<<" outputs=3\n";
                        }
                    }
                    if(boundaryHardPcm){
                        std::ofstream pcm(output/"hard-loop.f32",std::ios::binary);
                        pcm.write(reinterpret_cast<const char *>(captured.data()),
                                  static_cast<std::streamsize>(captured.size()*sizeof(float)));
                        require(bool(pcm),"Could not write the captured loop PCM");
                    }
                    require(manualEdgesMatch,"An independent CC7 or shared waiting gesture missed its output sample");
                    require(otherTrackContinued,"The unchanged receiver delayed the preset or did not resume its own loop");
                    std::cout<<"PASS same-track hard VST3 restart before loop source replacement isolated="<<!nativeRestart
                             <<" reference="<<boundaryHardReference<<" manual="<<boundaryHardManual
                             <<" captureStart="<<captureStart<<" samples="<<captured.size()
                             <<" cutoff="<<loopEnd<<" adoption="<<adoptedAt<<" publication="<<publicationAt;
                    if(!boundaryHardDevice)std::cout<<" quietBlockFrames="<<longestQuiet;
                    std::cout<<std::endl;
                    return 0;
                }
#endif
                if(boundarySameSourceSwap){
                    const auto requestAt=std::uint64_t(std::llround(restartTempo.secondsAt(1.5)*48000));
                    while(app.engine_.capturePosition()<requestAt+1024)advance();
                    require(superseded->phase()==LoopPlaybackPublication::Phase::Queued &&
                            !app.engine_.renderInstrument(1)->processingSuspendedForRestart() && app.engine_.busPeak(1)>.005f,
                            "The active CLAP did not continue playing after requesting a restart");
                    if(cancelBoundarySameSourceSwap){
                        app.restoreHistory(false);
                        require(superseded->phase()==LoopPlaybackPublication::Phase::Cancelled,
                                "Undo did not cancel the unclaimed loop publication");
                        bool retainedRestart=false;
                        while(app.engine_.capturePosition()<loopEnd+2048){
                            advance();
                            retainedRestart|=app.engine_.renderInstrument(1)->processingSuspendedForRestart();
                            require(app.engine_.busPeak(1)>1e-5f,"Undo interrupted the outgoing CLAP audio");
                        }
                        require(retainedRestart && !app.engine_.renderInstrument(1)->processingSuspendedForRestart() &&
                                !app.pendingSourceReplay_ && !app.engine_.playbackUpdatePending() &&
                                app.document_==original && app.preparedDocument_ && *app.preparedDocument_==original,
                                "The original CLAP did not process its preserved restart after Undo");
                        app.stop();
                        std::cout<<"PASS same-track CLAP request resumes after cancelling loop source isolated="<<!nativeRestart<<std::endl;
                        return 0;
                    }
                    while(app.pendingSourceReplay_ && app.engine_.capturePosition()<loopEnd+2048)advance();
                    require(superseded->phase()==LoopPlaybackPublication::Phase::Adopted && !app.pendingSourceReplay_ &&
                            app.preparedDocument_ && *app.preparedDocument_==app.document_ &&
                            app.engine_.sourceMatches(1,app.document_.channels[1]) && !app.deferredPluginRestarts_,
                            ("The outgoing CLAP restart blocked the new source at the first seam: "+app.status_).c_str());
                    const auto adoptedAt=app.engine_.capturePosition();
                    while(app.engine_.capturePosition()<loopEnd+requestAt+1024)advance();
                    require(app.engine_.busPeak(1)>.002f && app.engine_.busPeak(1)<.006f &&
                            !app.engine_.renderInstrument(1)->processingSuspendedForRestart(),
                            "The incoming CLAP did not keep its gain and authored CC7");
                    app.stop();
                    std::cout<<"PASS same-track CLAP request retired with loop source isolated="<<!nativeRestart
                             <<" request="<<requestAt<<" cutoff="<<loopEnd<<" adoption="<<adoptedAt<<std::endl;
                    return 0;
                }
                require(superseded->phase()==LoopPlaybackPublication::Phase::Queued &&
                        oldPlugin->setLiveParameter(1006,.8125),"Could not trigger the independent VST3 restart");
                if(boundaryMixedRestart){
                    require(app.engine_.instrument(0)->setLiveParameter(1006,.8125),"Could not trigger the concurrent instrument restart");
                    const auto bothRequested=[&]{
                        const auto requests=app.engine_.observePluginRestartRequests();
                        return (requests.sources&1u) && (requests.effects[2]&1u);
                    };
                    while(!bothRequested() && app.engine_.capturePosition()<loopEnd/2 &&
                          std::chrono::steady_clock::now()<deadline)advance(false);
                    require(bothRequested() && superseded->phase()==LoopPlaybackPublication::Phase::Queued,
                            "Both plugins must notify before the GUI consumes either request");
                    app.tick();
                    require(superseded->phase()==LoopPlaybackPublication::Phase::Cancelled,
                            "Combined restarts did not cancel the unclaimed loop edit");
                }
                const auto restarted=[&]{
                    const auto target=nativeRestart?128u:640u;
                    const bool sourceReady=(app.recoveredPluginRestarts_.sources&1u) &&
                        app.engine_.instrument(0)->latencyFrames()==target;
                    const bool insertReady=boundaryInsertRestart && (app.recoveredPluginRestarts_.effects[2]&1u) &&
                        !app.engine_.effectReplacementPending() && app.engine_.effect(2,0)->latencyFrames()==target;
                    return boundaryMixedRestart?(sourceReady && insertReady):boundaryInsertRestart?insertReady:sourceReady;
                };
                while(!restarted() && std::chrono::steady_clock::now()<deadline){
                    require(app.engine_.capturePosition()<loopEnd,"Independent restart waited for the loop seam");
                    advance();
                    require(app.engine_.busPeak(1)>1e-5f,"Independent restart interrupted the unchanged CLAP voice");
                    if(boundaryInsertRestart && !boundaryMixedRestart)
                        require(app.engine_.busPeak(2)>1e-5f,"Insert restart muted the routed signal");
                }
                require(restarted() && superseded->phase()==LoopPlaybackPublication::Phase::Cancelled,
                        "Loop-source publication did not give way to the independent restart");
                const auto restartFrame=app.engine_.capturePosition();
                std::shared_ptr<LoopPlaybackPublication> rebased;
                while((!rebased || rebased->phase()!=LoopPlaybackPublication::Phase::Adopted ||
                       app.engine_.playbackUpdatePending() || app.pendingSourceReplay_) &&
                      std::chrono::steady_clock::now()<deadline){
                    advance();
                    if(app.pendingSourceReplay_)rebased=app.pendingSourceReplay_->loopPublication;
                    require(app.engine_.capturePosition()<2*loopEnd,"Rebased preset did not settle at the first loop seam");
                }
                auto expected=original;
                expected.channels[1].pluginState=incomingClapState;
                if(boundaryInsertRestart){
                    const auto &saved=app.document_.mixer[2].effects[0].state;
                    require(saved!=original.mixer[2].effects[0].state,"Insert restart did not capture the changed state");
                    expected.mixer[2].effects[0].state=saved;
                }
                if(!boundaryInsertRestart || boundaryMixedRestart){
                    const auto &saved=app.document_.channels[0].pluginState;
                    require(saved!=original.channels[0].pluginState,"Source restart did not capture the changed state");
                    expected.channels[0].pluginState=saved;
                }
                require(rebased && rebased!=superseded && rebased->phase()==LoopPlaybackPublication::Phase::Adopted &&
                        app.engine_.capturePosition()>=loopEnd && app.preparedDocument_ &&
                        *app.preparedDocument_==expected && app.document_==expected && restarted(),
                        ("Loop-source rebase lost an authored preset or restarted latency: "+app.status_).c_str());
                const auto adoptionFrame=app.engine_.capturePosition();
                const auto loopPeak=[&](std::uint64_t begin,std::uint64_t end){
                    float peak=0;
                    while(app.engine_.capturePosition()<loopEnd+end){
                        advance();
                        if(app.engine_.capturePosition()>=loopEnd+begin)peak=std::max(peak,app.engine_.busPeak(1));
                    }
                    return peak;
                };
                const auto soft=loopPeak(loopEnd/8,loopEnd/4);
                const auto loud=loopPeak(loopEnd*5/8,loopEnd*3/4);
                require(soft>1e-5f && loud>soft*3,"The rebased loop lost its authored CC7 change");
                if(boundaryMixedRestart)require(app.engine_.busPeak(2)>1e-5f,
                                               "Recovered instrument and Insert did not output to their mixer bus");
                app.stop();
                std::cout<<"PASS independent VST3 restart before a rebased loop-source replacement isolated="<<!nativeRestart
                         <<" insert="<<boundaryInsertRestart<<" mixed="<<boundaryMixedRestart
                         <<" restart="<<restartFrame<<" cutoff="<<loopEnd<<" adoption="<<adoptionFrame
                         <<" CLAP peaks="<<soft<<'/'<<loud<<std::endl;
                return 0;
            }
            if(timedSourceSwap){
                const auto generation=app.engine_.playbackGeneration();
                auto *const oldPlugin=app.engine_.instrument(0);
                auto *const oldPiano=app.engine_.instrument(1);
                const auto advance=[&](bool tick){
                    const auto before=app.engine_.position();
                    processRestartAudio(128);
                    if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(4));
                    if(tick)app.tick();else app.engine_.mainThreadTick();
                    require(app.playing_ && app.engine_.position()==before+128 &&
                            app.engine_.playbackGeneration()==generation &&
                            !app.pluginFailure_ && app.pluginRestartRecoveries_==0,
                            ("Timed source edit stopped or moved playback: "+app.status_).c_str());
                };
                for(unsigned i=0;i<12;++i)advance(true);
                require(app.engine_.busPeak(1)>1e-5f && oldPiano->logicalVoices()==1,
                        "The authored SF2 note or CC did not reach the playing source");
                auto before=app.document_;
                app.document_.channels[1].asset=pathToUtf8(swapAsset);
                app.changed(before);
                const auto compileDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(!app.playbackReady_ && std::chrono::steady_clock::now()<compileDeadline){
                    if(auto result=app.playbackCompiler_.take())if(result->ticket==app.playbackCompileTicket_)
                        app.playbackReady_=std::move(result);
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                require(app.playbackReady_ && app.playbackReady_->error.empty() && app.playbackReady_->update &&
                        app.playbackReady_->update->replaySourceMask==2 && app.playbackReady_->update->adoptionTime,
                        "The controlled SF2 asset edit did not prepare an exact handoff");
                const auto target=app.playbackReady_->update->adoptionTime->frame;
                app.pollPlaybackCompilation();
                require(app.pendingSourceReplay_ && app.engine_.hasUnappliedPlaybackUpdate(true),
                        "The timed source edit did not queue");
                const auto receipt=app.pendingSourceReplay_->loopPublication;
                require(oldPlugin->setLiveParameter(1006,.8125),"Could not trigger VST3 latency restart");
                while(!app.engine_.pluginRestartNeedsService() && app.engine_.position()+128<target)
                    advance(false);
                require(app.engine_.pluginRestartNeedsService() && app.engine_.position()<target,
                        "The plugin restart arrived after the timed transition");
                app.tick();
                require(app.playing_ && app.deferredPluginRestarts_.sources==1 &&
                        receipt->phase()==LoopPlaybackPublication::Phase::Queued,
                        "A plugin restart interrupted the scheduled SF2 adoption");
                if(cancelTimedSourceSwap)app.restoreHistory(false);
                if(retimeSourceSwap){app.loop_=true;app.engine_.setLoop(true);}
                const auto pedalRelease=std::uint64_t(TempoMap(app.document_).secondsAt(.75)*48000);
                const auto recoveryDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                while((app.engine_.instrument(0)==oldPlugin || app.engine_.playbackUpdatePending() ||
                       app.pendingSourceReplay_ || (retimeSourceSwap && app.engine_.instrument(1)==oldPiano)) &&
                      std::chrono::steady_clock::now()<recoveryDeadline){
                    advance(true);
                    if(app.engine_.position()<pedalRelease)
                        require(app.engine_.busPeak(1)>1e-5f,"Waiting for restart interrupted the controlled SF2 source");
                    if(app.engine_.position()<=target && !cancelTimedSourceSwap && !retimeSourceSwap)
                        require(receipt->phase()==LoopPlaybackPublication::Phase::Queued,
                                "SF2 applied before the scheduled source frame");
                }
                require(app.engine_.instrument(0)!=oldPlugin && !app.engine_.playbackUpdatePending() &&
                        app.preparedDocument_ && *app.preparedDocument_==app.document_,
                        ("VST3 restart did not settle after the source transaction: "+app.status_).c_str());
                require(cancelTimedSourceSwap?
                            (receipt->phase()!=LoopPlaybackPublication::Phase::Adopted &&
                             app.engine_.instrument(1)==oldPiano && app.document_.channels[1].asset==before.channels[1].asset):
                            (receipt->phase()==(retimeSourceSwap?LoopPlaybackPublication::Phase::Rejected:
                                                LoopPlaybackPublication::Phase::Adopted) &&
                             app.engine_.instrument(1)!=oldPiano && app.document_.channels[1].asset==pathToUtf8(swapAsset)),
                        "Restart used a source snapshot that did not win publication");
                while(app.engine_.position()<pedalRelease+1024)advance(true);
                require(app.engine_.instrument(1)->logicalVoices()==0,
                        "A sustained SF2 note remained held after the authored pedal release");
                app.stop();
                std::cout<<"PASS timed SF2 and VST3 restart isolated="<<!nativeRestart
                         <<" cancelled="<<cancelTimedSourceSwap<<" recompiled="<<retimeSourceSwap
                         <<" target="<<target<<"\n";
                return 0;
            }
            if(sourceSwapRestart){
                constexpr std::uint64_t pianoNote=0xf0000001,retiringNote=0xf0000002;
                const auto replacedTrack=supersededRestart?0u:1u;
                const auto generation=app.engine_.playbackGeneration();
                auto *const oldPlugin=app.engine_.instrument(0);
                auto *const oldPiano=app.engine_.instrument(1);
                const auto advance=[&]{
                    const auto before=app.engine_.position();
                    processRestartAudio(128);
                    if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(4));
                    app.tick();
                    require(app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==0 &&
                            app.engine_.position()==before+128 && app.engine_.playbackGeneration()==generation,
                            ("Concurrent source swap and plugin restart interrupted transport: "+app.status_).c_str());
                };
                require(app.engine_.previewControlChange(1,2,7,84) &&
                        app.engine_.previewNote(pianoNote,1,434.21,.8,true,2),
                        "Could not queue the SF2 CC and held note");
                if(supersededRestart)require(app.engine_.previewNote(retiringNote,0,440,.8,true,3),
                        "Could not queue a held note on the retiring plugin");
                for(unsigned i=0;i<12;++i)advance();
                // The activation-only command used by the other cases does
                // not persist its requested latency in a project snapshot.
                const bool restart=pluginToPluginSwap?oldPlugin->setLiveParameter(1002,.25):
                    oldPlugin->setLiveParameter(1006,.8125);
                require(oldPiano->logicalVoices()==1 && app.engine_.busPeak(1)>1e-5f && restart,
                        "Could not trigger the parallel plugin restart");
                // The request has reached the plugin, but the GUI has not
                // serviced it. Start an immediately adoptable edit.
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(!app.engine_.pluginRestartNeedsService() && std::chrono::steady_clock::now()<deadline){
                    processRestartAudio(128);
                    if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(4));
                    app.engine_.mainThreadTick();
                }
                require(app.engine_.pluginRestartNeedsService(),"Plugin did not announce a restart");
                auto edited=app.document_;
                if(supersededRestart){
                    Channel replacement;
                    replacement.id=edited.channels[0].id;
                    replacement.mixer=2;
                    if(pluginToPluginSwap){
                        replacement.kind="clap";
                        replacement.pluginState=incomingClapState;
                    }
                    app.document_.channels[0]=std::move(replacement);
                }
                app.document_.channels[replacedTrack].asset=pathToUtf8(swapAsset);
                app.changed(edited);
                if(restartDuringSourceCompile){
                    require(app.playbackCompileTicket_ && !app.engine_.hasUnappliedPlaybackUpdate(true),
                            "Fixture must have an unpublished source edit");
                    app.tick();
                    require(app.playing_ && app.engine_.instrument(0)==oldPlugin &&
                            app.engine_.instrument(1)==oldPiano &&
                            app.document_.channels[replacedTrack].asset==pathToUtf8(swapAsset),
                            "Handling the restart lost the compiling source edit");
                    if(supersededRestart)
                        require(app.deferredPluginRestarts_.sources==1 && !app.quiescingPluginRestart_,
                                "The old plugin restart took priority over its own replacement");
                    else require(app.playbackRecompilePending_ && !app.playbackCompileTicket_,
                                 "The independent restart did not postpone compilation");
                }else{
                    const auto compilationDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    while(!app.engine_.hasUnappliedPlaybackUpdate(true) &&
                          std::chrono::steady_clock::now()<compilationDeadline){
                        app.pollPlaybackCompilation();
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                    require(app.engine_.hasUnappliedPlaybackUpdate(true),
                            ("Could not publish the concurrent source edit: "+app.status_+" "+app.playbackCompileError_).c_str());
                    app.tick();
                    require(app.playing_ && app.deferredPluginRestarts_.sources==1 &&
                            app.engine_.hasUnappliedPlaybackUpdate(true),
                            "GUI dropped a published source handoff or the independent restart request");
                }
                const auto clapRestarted=[&]{
                    return (app.recoveredPluginRestarts_.sources&1u) &&
                        app.engine_.instrument(0)->latencyFrames()==(nativeRestart?128u:640u);
                };
                const auto firstTrackSettled=[&]{
                    // A second worker may reuse the retired VST3 proxy's memory.
                    if(pluginToPluginSwap)return clapRestarted() &&
                        app.engine_.sourceMatches(0,app.document_.channels[0]);
                    return app.engine_.instrument(0)!=oldPlugin;
                };
                const auto handoffDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                while((!firstTrackSettled() ||
                       (!supersededRestart && app.engine_.instrument(1)==oldPiano) ||
                       app.engine_.playbackUpdatePending()) &&
                      std::chrono::steady_clock::now()<handoffDeadline){
                    advance();
                    require(app.engine_.busPeak(1)>1e-5f,"Independent restart interrupted the held SF2 note");
                }
                require(firstTrackSettled() && !app.engine_.playbackUpdatePending() && app.preparedDocument_ &&
                        *app.preparedDocument_==app.document_ &&
                        app.document_.channels[replacedTrack].asset==pathToUtf8(swapAsset) &&
                        app.engine_.instrument(1)->logicalVoices()==1,
                        ("Concurrent source handoffs did not settle: "+app.status_).c_str());
                if(supersededRestart){
                    const auto latency=pluginToPluginSwap?(nativeRestart?128u:640u):0u;
                    require(app.engine_.instrument(1)==oldPiano && app.engine_.instrument(0)->latencyFrames()==latency &&
                            app.engine_.instrument(0)->logicalVoices()==1,"Same-track replacement lost the held note");
                    if(pluginToPluginSwap)
                        require(clapRestarted() && app.document_.channels[0].kind=="clap" &&
                                app.document_.channels[0].pluginState!=incomingClapState,
                                "The replacement CLAP's own restart notification was lost");
                    for(unsigned i=0;i<5;++i)advance();
                    require(app.engine_.busPeak(2)>1e-5f && !app.deferredPluginRestarts_ && !app.quiescingPluginRestart_,
                            "An old restart affected the replacement or its route");
                    require(app.engine_.previewNote(retiringNote,0,440,0,false,3),"Could not release the migrated plugin key");
                    advance();
                    require(app.engine_.instrument(0)->logicalVoices()==0,"The new receiver retained the released key");
                }else require(app.engine_.instrument(1)!=oldPiano &&
                        app.engine_.instrument(0)->latencyFrames()==(nativeRestart?128:640) &&
                        app.document_.channels[0].pluginState!=original.channels[0].pluginState,
                        "Independent plugin restart did not keep its new state and latency");
                require(app.engine_.previewNote(pianoNote,1,434.21,0,false,2),"Could not release the carried SF2 note");
                advance();
                require(app.engine_.instrument(1)->logicalVoices()==0,"The SF2 receiver retained the released note");
                app.stop();
                if(supersededRestart){
                    app.restoreHistory(false);
                    require(app.document_.channels[0].kind=="vst3" &&
                            app.document_.channels[0].asset==original.channels[0].asset &&
                            !app.document_.channels[0].pluginState.empty(),
                            "Undo did not retain the outgoing plugin");
                    if(pluginToPluginSwap){
                        auto restored=makePlugin(fixture,48000,0,app.document_.channels[0].pluginState);
                        require(restored->latencyFrames()==128,
                                "Undo used the incoming CLAP state instead of the outgoing VST3 state");
                    }
                }
                std::cout<<"PASS concurrent source edit and VST3 latency restart isolated="<<!nativeRestart
                         <<" restartBeforePublication="<<restartDuringSourceCompile
                         <<" supersededRestart="<<supersededRestart
                         <<" clapReplacement="<<pluginToPluginSwap<<"\n";
                return 0;
            }
            if(largeHistoryRestart){
                const auto generation=app.engine_.playbackGeneration();
                auto *retiring=app.engine_.instrument(0);
                const unsigned oldBudget=nativeRestart?64:576,newBudget=oldBudget-64+4096;
                const auto advance=[&]{
                    const auto from=app.engine_.position();
                    processRestartAudio(512);
                    if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(4));
                    app.tick();
                    require(app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==0 &&
                            app.engine_.position()==from+512 && app.engine_.playbackGeneration()==generation,
                            ("Large VST3 latency stopped or restarted transport: "+app.status_).c_str());
                };
                for(unsigned i=0;i<8;++i)advance();
                require(app.engine_.latencyFrames()==oldBudget && retiring->setLiveParameter(1015,.9921875),
                        "Could not trigger the large VST3 latency change in the app");
                unsigned waitingBlocks=0;
                for(unsigned i=0;i<32 && (app.engine_.instrument(0)==retiring ||
                        app.engine_.latencyFrames()!=newBudget || app.engine_.playbackUpdatePending());++i){
                    advance();
                    if(app.engine_.sourceRestartHistoryPending(0))++waitingBlocks;
                }
                require(waitingBlocks>1 && app.engine_.instrument(0)!=retiring &&
                        app.engine_.latencyFrames()==newBudget && !app.engine_.playbackUpdatePending() &&
                        app.preparedDocument_ && *app.preparedDocument_==app.document_ &&
                        app.document_.channels[0].pluginState!=original.channels[0].pluginState,
                        "The app lost the VST3 restart while waiting for latency history");
                app.stop();
                std::cout<<"PASS app VST3 latency history isolated="<<!nativeRestart
                         <<" waitingBlocks="<<waitingBlocks<<" latency="<<oldBudget<<"->"<<newBudget<<"\n";
                return 0;
            }
            if(ordinaryTouch){
                const auto generation=app.engine_.playbackGeneration();
                const auto *before=app.engine_.instrument(0);
                require(!app.engine_.hasPreparedProgramSource(0),"Touch fixture must use an ordinary VST3 instrument");
                const auto advance=[&]{
                    const auto at=app.engine_.position();
                    processRestartAudio(512);
                    if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    app.tick();
                    require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==at+512 &&
                            app.engine_.playbackGeneration()==generation,
                            ("VST3 Touch interrupted playback: "+app.status_).c_str());
                };
                const auto level=[&]{
                    double total=0;
                    for(const auto sample:audio)total+=sample;
                    return total/audio.size();
                };
                for(unsigned i=0;i<8;++i)advance();
                const auto authored=level();
                app.pluginRecordOutput_=false;
                app.pluginWriteMode_=0;
                app.startPluginAutomationTake();
                app.capturePluginAutomation(0,PluginEditKind::Begin,1011);
                app.capturePluginAutomation(0,PluginEditKind::Value,1011,.8);
                require(app.engine_.instrument(0)->setLiveParameter(1011,.8) &&
                        app.forwardPluginInputParameter(0,1011,.8),"Could not start host Touch");
                for(unsigned i=0;i<8;++i)advance();
                const auto held=level();
                require(held>authored+.02,"Host Touch did not reach the rendered audio");
                require(app.engine_.instrument(0)->setAutomationParameter(1006,.8125),"Could not request latency-only restart");
                for(unsigned i=0;i<40 && (app.engine_.instrument(0)==before || app.engine_.playbackUpdatePending());++i)
                    advance();
                require(app.engine_.instrument(0)!=before && !app.engine_.playbackUpdatePending() &&
                        !app.pluginRestartRecoveries_ && app.pluginTake_ && !app.pluginTake_->failed() &&
                        app.pluginTake_->touchingParameter(1011),"Source recovery did not keep the host Touch take");
                const auto shift=app.document_.masterGain*.05;
                for(unsigned i=0;i<8;++i)advance();
                require(std::abs(level()-(held-shift))<1e-6,"Touch did not control the rebuilt source");
                app.capturePluginAutomation(0,PluginEditKind::End,1011);
                for(unsigned i=0;i<8;++i)advance();
                require(std::abs(level()-(authored-shift))<1e-6,"Rebuilt source did not resume the authored curve");
                app.finishPluginAutomationTake(true);
                require(!app.pluginTake_ && std::any_of(app.document_.automation.back().points.begin(),
                        app.document_.automation.back().points.end(),[](const auto &p){return p.value==.8;}),
                        "Could not commit the Touch take after restart");
                std::cout<<"PASS host Touch through ordinary VST3 latency rebuild isolated="<<!nativeRestart
                         <<" generation="<<generation<<" held="<<held<<" readAfter="<<level()<<std::endl;
                app.stop();
                return 0;
            }
            if(simultaneousRestart){
                const auto generation=app.engine_.playbackGeneration();
                const std::array<IInstrument *,2> outgoing{app.engine_.instrument(0),app.engine_.instrument(1)};
                const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(6);
                // Let both DSP instances request the change before the UI handles either.
                while(!std::all_of(outgoing.begin(),outgoing.end(),[](auto *plugin){return plugin->processingSuspendedForRestart();}) &&
                      std::chrono::steady_clock::now()<until){
                    processRestartAudio(512);
                    app.engine_.mainThreadTick(); // Deliver VST3 parameter feedback without recovering in the UI.
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                }
                require((app.engine_.observePluginRestartRequests().sources&3u)==3u,
                        "Fixture did not produce two pending source restarts");
                // A control-thread notice can arrive after the previous render. Let
                // the audio owner observe both suspended sources before any UI recovery.
                if(!app.engine_.sourceReadyForRestartCapture(0) && !app.engine_.sourceReadyForRestartCapture(1))
                    processRestartAudio(128);
                const bool firstReady=app.engine_.sourceReadyForRestartCapture(0);
                const bool secondReady=app.engine_.sourceReadyForRestartCapture(1);
                require(firstReady!=secondReady,
                        "Concurrent restarts needed a GUI visit or quiesced more than one source");
                if(nativeRestart)require(firstReady,"A simultaneous native restart did not select the first track");
                const auto waiting=firstReady?1u:0u;
                frame();
                require(app.liveSourceRestartPending_ && app.engine_.playbackUpdatePending(),
                        "Could not queue the first of two simultaneous source restarts");
                unsigned audioOnlyFrames=0;
                while(!app.engine_.sourceReadyForRestartCapture(waiting) && audioOnlyFrames<4096){
                    processRestartAudio(512);
                    audioOnlyFrames+=512;
                }
                require(app.engine_.sourceReadyForRestartCapture(waiting) &&
                        !app.engine_.sourceReadyForRestartCapture(1u-waiting) && app.engine_.playbackUpdatePending(),
                        "The second suspended source needed the GUI to reclaim the first transition");
                const auto ready=[&]{
                    return app.engine_.instrument(0)!=outgoing[0] && app.engine_.instrument(1)!=outgoing[1] &&
                           !app.engine_.playbackUpdatePending();
                };
                while(!ready() && std::chrono::steady_clock::now()<until){
                    const auto start=app.engine_.position();
                    frame();
                    require(app.playing_ && !app.pluginFailure_ && app.engine_.playbackGeneration()==generation &&
                            app.engine_.position()==start && !app.pluginRestartRecoveries_,
                            ("Concurrent latency restarts interrupted playback: "+app.status_).c_str());
                    processRestartAudio(512);
                    require(app.engine_.position()==start+512,"Concurrent latency restarts skipped samples");
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                }
                const auto latency=nativeRestart?128u:640u;
                require(ready() && app.engine_.latencyFrames()==latency &&
                        app.engine_.instrument(0)->latencyFrames()==latency && app.engine_.instrument(1)->latencyFrames()==latency,
                        ("Concurrent latency restarts did not adopt both sources: "+app.status_).c_str());
                auto expected=original;
                for(std::size_t i=0;i<outgoing.size();++i){
                    expected.channels[i].pluginState=app.document_.channels[i].pluginState;
                    std::swap(expected.channels[i].pluginOutputRoutes[1],expected.channels[i].pluginOutputRoutes[2]);
                    require(!expected.channels[i].pluginState.empty(),"Concurrent restart lost plugin state");
                }
                require(app.document_==expected && *app.preparedDocument_==expected,
                        "Concurrent restart changed arrangement or output identities");
                for(unsigned block=0;block<4;++block){
                    processRestartAudio(512);frame();
                    std::this_thread::sleep_for(std::chrono::milliseconds(8));
                }
                require(app.engine_.busPeak(2)>.001f && app.engine_.busPeak(3)>.001f,
                        "Recovered channels did not resume held notes through both routed buses");
                const auto saved=output/"simultaneous-latency-restart.cwv";
                app.saveTo(saved);
                require(loadProject(saved)==expected,"Concurrent latency changes did not survive save and reopen");
                std::cout<<"PASS simultaneous latency restart isolated="<<!nativeRestart
                         <<" latency="<<latency<<" bus2="<<app.engine_.busPeak(2)<<" bus3="<<app.engine_.busPeak(3)
                         <<" generation="<<generation<<" earlySource="<<(firstReady?0:1)
                         <<" secondReadyWithoutReclaim=1 audioOnlyFrames="<<audioOnlyFrames<<std::endl;
                app.stop();
                return 0;
            }
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
            std::uint64_t resumedAt=0;
            const auto restartSave=output/"after-plugin-restart.cwv";
            bool saveWasBlocked=false;
            if(layoutRestart)saveProject(original,restartSave);
            const auto firstGeneration=app.engine_.playbackGeneration();
            const auto *firstSource=app.engine_.instrument(0);
            auto restarted=[&]{
                return onlineLatencyRestart
                    ? app.engine_.latencyFrames()==(nativeRestart?128u:640u) && !app.engine_.playbackUpdatePending()
                    : app.engine_.instrument(0)!=firstSource && !app.engine_.playbackUpdatePending();
            };
            while(app.playing_ && !restarted() && std::chrono::steady_clock::now()<deadline){
                // Force a restart on a frame that truncating a double beat
                // round trip would round down by one sample.
                const auto start=app.engine_.position();
                auto count=512u;
                for(;count>256;--count){
                    const auto target=start+count;
                    if(std::uint64_t(restartTempo.secondsAt(restartTempo.beatAt(double(target)/48000))*48000)<target)break;
                }
                require(count>256,"No lossy beat round trip in restart fixture");
                processRestartAudio(count);const auto before=app.engine_.position();
                require(before==start+count,"Online source restart skipped transport frames");
                if(layoutRestart && !saveWasBlocked){
                    app.engine_.mainThreadTick();
                    if(app.engine_.observePluginRestartRequests()){
                        const auto unchanged=app.document_;
                        try{app.saveTo(restartSave);}
                        catch(const std::runtime_error &e){
                            saveWasBlocked=std::string_view(e.what()).find("Retry saving after the restart")!=std::string_view::npos;
                        }
                        require(saveWasBlocked && loadProject(restartSave)==original && app.document_==unchanged,
                                "Save wrote new plugin state with the old port layout");
                    }
                }
                frame();
                if(restarted()){resumedAt=before;require(app.engine_.position()==before,"Automatic restart moved the playback position");}
                std::this_thread::sleep_for(std::chrono::milliseconds(12));
            }
            require(app.playing_ && !app.pluginFailure_ && app.preparedDocument_ &&
                    app.pluginRestartRecoveries_==0 && resumedAt>0,
                    ("Restart did not automatically rebuild ordinary playback: "+app.status_).c_str());
            require(!layoutRestart || saveWasBlocked,"Recovery did not receive the restart observed during Save");
            require(app.engine_.playbackGeneration()==firstGeneration,"Online source restart rebuilt the transport");
            auto expected=original;expected.channels[0].pluginState=app.document_.channels[0].pluginState;
            if(layoutRestart){
                auto &routes=expected.channels[0];
                if(nativeRestart){routes.pluginOutputIds={100,101,102};routes.pluginOutputRoutes={-1,2,-1};}
                else{routes.pluginOutputIds={101,199,100,102};routes.pluginOutputRoutes={2,3,-1,-1};}
            }
            if(vst3Restart)expected.channels[0].pluginOutputRoutes={2,-1,3};
            require(!expected.channels[0].pluginState.empty() && app.document_==expected,"Restart lost state or changed musical data/routing");
            require(*app.preparedDocument_==expected,"Automatic restart prepared a different document");
            double peak=0;
            if(layoutRestart){const auto ports=app.engine_.instrument(0)->outputBusInfo();require(ports.size()==3 && ports[1].id==102 && ports[2].id==101,"Rebuilt GUI source did not expose changed layout");}
            if(latencyRestart)require(app.engine_.latencyFrames()==(nativeRestart?128:640),"GUI rebuild retained old compensation latency");
            if(vst3Restart){
                const auto outputs=app.engine_.instrument(0)->outputBusInfo();
                require(outputs.size()==3 && outputs[2].name=="Auxiliary output","VST3 did not reorder the routed auxiliary output");
            }
            for(unsigned block=0;block<24;++block){
                processRestartAudio(512);frame();
                require(app.playing_ && !app.pluginFailure_,("Rebuilt playback stopped again: "+app.status_).c_str());
                for(auto value:audio){require(std::isfinite(value),"Rebuilt playback nonfinite");peak=std::max(peak,std::abs(double(value)));}
                std::this_thread::sleep_for(std::chrono::milliseconds(12));
            }
            require(peak>1e-5,"Rebuilt playback silent");
            if(layoutRestart){
                app.document_.mixer[2].muted=true;app.engine_.updateMix(app.document_);
                for(unsigned block=0;block<8;++block){processRestartAudio(512);frame();std::this_thread::sleep_for(std::chrono::milliseconds(12));}
                for(auto value:audio)require(value==0,"New output bypassed restored stable-ID routing");
                app.document_.mixer[2].muted=false;app.engine_.updateMix(app.document_);
            }
            app.saveTo(restartSave);require(loadProject(restartSave)==expected,"Restart project did not roundtrip");
            if(vst3Restart){
                const auto compensated=app.engine_.latencyFrames();
                const auto bridge=compensated-128;
                const auto changeLatency=[&](double value,unsigned pluginLatency,const std::vector<int> &routes){
                    const auto previousPosition=app.engine_.capturePosition();
                    require(previousPosition<app.sourceRestartReadyAt_[0],
                            "Repeat latency test started outside the guarded recovery window");
                    require(app.engine_.instrument(0)->setLiveParameter(1002,value),
                            "Repeat latency parameter edit rejected");
                    const auto replaced=[&]{
                        return !app.engine_.playbackUpdatePending() &&
                            app.engine_.instrument(0)->latencyFrames()==pluginLatency+bridge;
                    };
                    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    while(app.playing_ && !replaced() && std::chrono::steady_clock::now()<limit){
                        const auto before=app.engine_.position();
                        processRestartAudio(512);
                        frame();
                        require(app.engine_.position()==before+512 &&
                                app.engine_.playbackGeneration()==firstGeneration,
                                "Repeat latency change rebuilt or moved the transport");
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.playing_ && replaced() && !app.pluginFailure_ && app.pluginRestartRecoveries_==0 &&
                            app.engine_.latencyFrames()==compensated && app.document_.channels[0].pluginOutputRoutes==routes,
                            ("Repeat latency change did not preserve playback and compensation: "+app.status_).c_str());
                    for(unsigned i=0;i<4;++i){
                        processRestartAudio(512);
                        frame();
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.playing_ && app.engine_.busPeak(3)>1e-5f,"Repeated restart lost the routed hold");
                    auto roundTrip=original;
                    roundTrip.channels[0].pluginState=app.document_.channels[0].pluginState;
                    roundTrip.channels[0].pluginOutputRoutes=routes;
                    app.saveTo(restartSave);
                    require(loadProject(restartSave)==roundTrip,"Repeated latency change was not saved");
                    std::cout<<"PASS repeated latency isolated="<<!nativeRestart<<" plugin="<<pluginLatency+bridge
                             <<" compensated="<<compensated<<" generation="<<firstGeneration<<std::endl;
                };
                changeLatency(.75,64,{2,3,-1});
                changeLatency(.25,128,{2,-1,3});
                // This command issues a restart with unchanged I/O and latency.
                require(app.engine_.instrument(0)->setAutomationParameter(1006,.9375),"Unchanged-metadata restart command rejected");
            }else{
                require(app.engine_.instrument(0)->setLiveParameter(0,.75),"Second restart parameter edit rejected");
            }
            const auto retryDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
            while(app.playing_ && std::chrono::steady_clock::now()<retryDeadline){processRestartAudio(512);frame();std::this_thread::sleep_for(std::chrono::milliseconds(12));}
            require(!app.playing_ && !app.pluginFailure_ && !app.preparedDocument_ &&
                    app.pluginRestartRecoveries_==0,"Repeated restart bypassed the bounded recovery guard");
            require(app.status_.find("Plugin restart requested")!=std::string::npos,"Repeated restart lost the manual recovery message");
            if(!layoutRestart && !latencyRestart && !vst3Restart){
                app.stop();app.document_=original;app.preparedDocument_.reset();app.setPlaybackCursor(0);
                auto seed=makePlugin(fixture,48000,0,{});
                seed->setParameter(0,.25);
                const auto readyState=capturePluginState(*seed);
                auto second=original.channels[0];
                second.id=newId();second.mixer=2;second.pluginState=readyState;
                app.document_.channels.push_back(second);
                app.document_.mixer[2].effects.push_back({newId(),second.asset,readyState,0,true,{}});
                app.play();
                require(app.playing_ && app.pluginRestartRecoveries_==0,"Multi-plugin recovery fixture did not start");
                auto awaitRecovery=[&](std::size_t slot,bool insert){
                    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    const auto generation=app.engine_.playbackGeneration();
                    const auto *outgoing=insert?app.engine_.effect(2,slot):app.engine_.instrument(slot);
                    auto adopted=[&]{
                        const auto *incoming=insert?app.engine_.effect(2,slot):app.engine_.instrument(slot);
                        return incoming!=outgoing && !app.engine_.playbackUpdatePending() && !app.engine_.effectReplacementPending();
                    };
                    while(app.playing_ && !adopted() && std::chrono::steady_clock::now()<until){
                        const auto at=app.engine_.position();
                        processRestartAudio(512);
                        frame();
                        require(app.engine_.position()==at+512,"Independent plugin recovery moved the playback cursor");
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.playing_ && !app.pluginFailure_ && adopted() && app.pluginRestartRecoveries_==0 &&
                            app.engine_.playbackGeneration()==generation,
                            ("Independent recovery did not adopt the requested slot: "+app.status_).c_str());
                };
                awaitRecovery(0,false);
                require(app.engine_.instrument(1)->setLiveParameter(0,.75),"Second source did not accept restart edit");
                awaitRecovery(1,false);
                require(app.engine_.effect(2,0)->setLiveParameter(0,.75),"Insert did not accept restart edit");
                awaitRecovery(0,true);
                require(app.engine_.instrument(0)->setLiveParameter(0,.75),"Repeated first source restart edit rejected");
                const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(app.playing_ && std::chrono::steady_clock::now()<until){
                    processRestartAudio(512);frame();std::this_thread::sleep_for(std::chrono::milliseconds(12));
                }
                require(!app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==0,
                        "Previously recovered source restarted again after two independent recoveries");
                std::cout<<"PASS independent restart slots: two sources and one insert recovered at their exact frames; repeated source stopped\n";
            }
            for(bool recording:{false,true}){
                app.stop();app.midiInputHistory_.clear();app.document_=original;app.preparedDocument_.reset();app.seekBeat_=0;app.play();
                require(app.pluginRestartRecoveries_==0,"Explicit Play did not reset the recovery budget");
                std::size_t oldNotes=0;for(const auto &pattern:app.document_.patterns)oldNotes+=pattern.notes.size();
                if(recording){app.midiCountInBars_=0;app.startMidiRecording();app.handleMidi(144|(69<<8)|(100<<16));require(bool(app.midiTake_),"Restart recording fixture did not begin a take");}
                else app.startInputSession(nullptr,true);
                const auto protectedDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                while(app.playing_ && std::chrono::steady_clock::now()<protectedDeadline){processRestartAudio(512);frame();std::this_thread::sleep_for(std::chrono::milliseconds(12));}
                require(!app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==0 && !app.preparedDocument_,"Recording/input restart resumed without explicit user action");
                require(!app.midiTake_,"Restart left an unfinished MIDI take");
                if(recording){std::size_t keptNotes=0;for(const auto &pattern:app.document_.patterns)keptNotes+=pattern.notes.size();require(keptNotes>oldNotes,"Restart discarded captured MIDI notes");}
                else app.closeInputSession();
            }
            app.stop();shot("plugin-restart-recovered");
            if(latencyRestart && !vst3Restart){
                const auto sample=std::filesystem::absolute(output/"insert-transition.wav");
                SF_INFO info{};
                info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
                auto *file=sf_wchar_open(sample.c_str(),SFM_WRITE,&info);
#else
                auto *file=sf_open(sample.c_str(),SFM_WRITE,&info);
#endif
                require(file,"Cannot write Insert transition sample");
                std::vector<float> signal(48000*2);
                for(std::size_t i=0;i<signal.size();i+=2){
                    signal[i]=.25f;signal[i+1]=-.125f;
                }
                const auto written=sf_writef_float(file,signal.data(),48000);
                const auto closed=sf_close(file);
                require(written==48000 && !closed,"Insert transition sample write failed");

                for(const std::size_t bus:{0u,2u}){
                    app.document_=Document{};
                    app.document_.masterGain=1;
                    app.preparedDocument_.reset();app.seekBeat_=0;app.loop_=false;
                    auto &channel=app.document_.channels[0];
                    channel.kind="sampler";channel.asset=pathToUtf8(sample);channel.mixer=int(bus);
                    channel.sampler.loop=true;channel.sampler.attack=channel.sampler.decay=0;
                    auto &notes=app.document_.patterns[0].notes;
                    Note note;
                    note.id=newId();note.duration=Beat(4);note.velocity=1;
                    notes.push_back(note);
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(0,.625);
                    app.document_.mixer[bus].effects.push_back({newId(),
                        pathToUtf8(std::filesystem::absolute(fixture)),capturePluginState(*seed),0,true,{}});
                    app.play();
                    auto *old=app.engine_.effect(bus,0);
                    const auto generation=app.engine_.playbackGeneration();
                    const auto bridge=nativeRestart?0u:512u;
                    require(app.playing_ && old && app.engine_.latencyFrames()==64+bridge,
                            "CLAP Insert transition fixture did not start at 64 frames");
                    unsigned checked=0;
                    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    auto renderChecked=[&]{
                        const auto position=app.engine_.position();
                        processRestartAudio(512);frame();
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==position+512 &&
                                app.engine_.playbackGeneration()==generation,
                                ("CLAP Insert growth interrupted playback: "+app.status_).c_str());
                        if(position<1536)return;
                        ++checked;
                        // The effect applies a gain of .625 before restart,
                        // .25 afterwards, with unity dry while it warms up.
                        for(std::size_t i=0;i<audio.size();i+=2){
                            if(audio[i]<.0624f || audio[i]>.2501f || std::abs(audio[i]+2.f*audio[i+1])>=1e-6f)
                                throw std::runtime_error("CLAP Insert transition bus "+std::to_string(bus)+
                                    " frame "+std::to_string(position+i/2)+" L/R "+std::to_string(audio[i])+
                                    "/"+std::to_string(audio[i+1])+" total latency "+
                                    std::to_string(app.engine_.latencyFrames()));
                        }
                    };
                    while(app.engine_.effect(bus,0)==old && std::chrono::steady_clock::now()<until){
                        renderChecked();
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                    require(checked && app.engine_.effect(bus,0)!=old && !app.pluginRestartRecoveries_ &&
                            app.engine_.latencyFrames()==128+bridge,"CLAP Insert did not grow compensation online");
                    for(unsigned block=0;block<5;++block)renderChecked();
                    for(std::size_t i=0;i<audio.size();i+=2)
                        require(std::abs(audio[i]-.0625f)<1e-6f,"CLAP Insert did not settle at the new wet gain");
                    const auto fileSaved=output/(bus?"after-clap-insert-growth.cwv":"after-clap-master-growth.cwv");
                    auto reopened=std::make_unique<AudioEngine>();
                    reopened->prepare(app.document_,base,48000,true,app.pluginWorkerExecutable(),512);
                    require(reopened->latencyFrames()==128+bridge,"Rebuilt CLAP Insert lost its new latency");
                    std::array<float,1024> reference{};
                    while(reopened->position()<app.engine_.position())reopened->process(reference.data(),512);
                    reopened->process(reference.data(),512);
                    renderChecked();
                    for(std::size_t i=0;i<audio.size();++i)
                        require(std::abs(audio[i]-reference[i])<1e-6f,"Live CLAP Insert differs from rebuilt project");
                    require(!reopened->takePluginProcessingError(),"Rebuilt CLAP Insert processing failed");
                    // Queue an explicit edit without an intervening audio
                    // callback. Reapplying the same gain isolates save's
                    // effect on the queued PCM from the parameter itself.
                    require(app.engine_.effect(bus,0)->setLiveParameter(0,.25),
                            "Could not queue pending CLAP edit before save");
                    app.saveTo(fileSaved);
                    require(loadProject(fileSaved)==app.document_,"CLAP Insert growth did not survive save and reopen");
                    for(unsigned block=0;block<3;++block){
                        reopened->process(reference.data(),512);
                        renderChecked();
                        for(std::size_t i=0;i<audio.size();++i)
                            require(std::abs(audio[i]-reference[i])<1e-6f,
                                    "Saving interrupted the CLAP Insert output");
                    }
                    reopened->stopProcessing();
                    app.stop();
                }
            }
            if(vst3Restart){
                if(nativeRestart){
                    auto project=original;
                    project.masterGain=1;
                    project.channels[0].pluginOutputRoutes={0,-1,-1};
                    project.automation.clear();
                    for(auto &pattern:project.patterns){pattern.notes.clear();pattern.midiControls.clear();}
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    project.channels[0].pluginState=capturePluginState(*seed);
                    auto engine=std::make_unique<AudioEngine>();
                    engine->prepare(project,base,48000,true);
                    std::array<float,512> pcm{};
                    engine->process(pcm.data(),256);
                    const float before=pcm.back();
                    require(before>.01f,"Restart PCM fixture did not warm up");
                    require(engine->instrument(0)->setAutomationParameter(1005,.9375),
                            "Could not request an I/O restart from inside process()");
                    engine->process(pcm.data(),256);
                    require(engine->instrument(0)->processingSuspendedForRestart() &&
                            !engine->takePluginProcessingError(),"DSP did not request an I/O restart");
                    require(std::abs(pcm[0]-before)<1e-6 && std::abs(pcm[1]-before)<1e-6,
                            "Mixer discarded the first valid stereo frame of the restart callback");
                    require(std::abs(pcm.back()-before)<1e-6,
                            "Mixer discarded the last valid frame of the restart callback");
                    engine->process(pcm.data(),256);
                    require(std::abs(pcm.back())<1e-6,"First unavailable callback did not fade to silence");
                }
                // Run the same driver CC sequence without a note first. The
                // private input receiver can emit preset audio even with no keys.
                std::array<float,16> controllerOnly{};
                for(const unsigned pedalMode:{0u,1u,2u,3u,4u,5u,6u,7u,8u,9u,10u}){
#ifndef _WIN32
                    if(pedalMode==3 || pedalMode==4 || pedalMode>=7)continue;
#endif
                    const bool loopPedal=pedalMode>=2,deferLoopPreparation=pedalMode==4,driverMidi=pedalMode>=5;
                    const bool driverNote=pedalMode>=6 && pedalMode%2==0,controllerBaseline=driverMidi && !driverNote;
                    const bool removeOutput=pedalMode>=9;
                    const bool loopPortChange=pedalMode==3 || deferLoopPreparation || pedalMode>=7;
                    auto pedal=original;
                    if(driverMidi){
                        auto named=pedal;
                        auto &channel=named.channels[0];
                        channel.vst3OutputIdentities={{"Main",2,true},{"Absent",2,false},{"Aux",2,false}};
                        channel.pluginOutputRoutes={0,1,2};
                        const std::vector<PluginOutputBus> ports={{0,"Aux",2,false,false},{1,"Main",2,true,false},{2,"New",2,false,false}};
                        require(resolveVst3OutputRoutes(channel,ports)==std::vector<int>{2,0,-1},
                                "Named VST3 route followed the physical ordinal");
                        if(pedalMode==5){
                            auto routed=assignVst3OutputRoute(original.channels[0],ports,
                                std::array<PluginOutputBus,1>{{{3,"Added",2,false,false}}},0,1);
                            require(routed.pluginOutputRoutes.size()==4 &&
                                    routed.vst3OutputIdentities.back()==Vst3OutputIdentity{"Added",2,false} &&
                                    routed.pluginOutputRoutes.back()==1,
                                    "Assigning the new VST3 output did not preserve its destination");
                            auto reordered=ports;
                            reordered.insert(reordered.begin(),{3,"Added",2,false,false});
                            require(resolveVst3OutputRoutes(routed,reordered).front()==1,
                                    "New VST3 route did not resolve on the next preparation");
                            auto duplicate=ports;
                            duplicate.push_back(ports.front());
                            bool rejected=false;
                            try{(void)resolveVst3OutputRoutes(channel,duplicate);}catch(const std::runtime_error &){rejected=true;}
                            require(rejected,"Ambiguous named VST3 route was accepted");
                            const auto saved=output/"named-vst3-routes.cwv";
                            saveProject(named,saved);
                            require(loadProject(saved)==named,"VST3 output identities did not survive save and reopen");
                        }
                    }
                    pedal.bpm=120;pedal.tempo.clear();pedal.automation.clear();
                    if(loopPortChange){
                        pedal.masterGain=1;
                        pedal.channels[0].pluginOutputRoutes=removeOutput?std::vector<int>{-1,-1,0}:std::vector<int>{-1,0,-1};
                    }
                    auto &pattern=pedal.patterns[0];
                    auto first=pattern.notes.front();first.start=Beat{};first.duration=Beat(3,32);first.midiChannel=11;first.velocity=1;
                    auto second=first;second.id=newId();second.start=Beat(1,16);second.velocity=.5;
                    pattern.notes={first,second};
                    pattern.midiControls={{newId(),Beat{},first.channelId,11,7,127,false},
                        {newId(),Beat(1,32),first.channelId,11,66,127,false},
                        {newId(),Beat(1,4),first.channelId,11,66,0,false}};
                    if(loopPedal){
                        pedal.loopRange=true;
                        pedal.loopStart=Beat(64,375); // 4096 frames, after both key releases.
                        pedal.loopEnd=Beat(128,375);
                    }
                    auto seed=makePlugin(fixture,48000,0,{});seed->setParameter(1002,.75);
                    pedal.channels[0].pluginState=capturePluginState(*seed);
                    if(pedalMode==3){
                        auto latencyTrack=pedal.channels[0];
                        latencyTrack.id=newId();
                        latencyTrack.pluginOutputRoutes={-1,-1,-1};
                        seed->setParameter(1002,.25);
                        latencyTrack.pluginState=capturePluginState(*seed);
                        pedal.channels.push_back(std::move(latencyTrack));
                        pedal.mixer[1].gain=.5;
                    }
                    auto localEngine=pedalMode==3?nullptr:std::make_unique<AudioEngine>();
                    auto *engine=localEngine?localEngine.get():&app.engine_;
                    engine->setLoop(loopPedal);
                    engine->prepare(pedal,base,48000,true,app.pluginWorkerExecutable(),512);
                    require(engine->hasPreparedProgramSource(0),"VST3 sostenuto did not select independent history replay");
                    if(pedalMode==3)
                        require(engine->playbackCompileContext().sourceLatencyBudget==
                                engine->renderInstrument(0)->latencyFrames()+64,
                                "New VST3 output fixture requires 64 frames of source compensation");
                    const auto start=pedalMode?4096u:0u;
                    engine->seek(start);
                    std::array<float,1024> out{};
                    double held=0,released=0;
                    const auto end=loopPedal?16384u:8192u;
                    for(unsigned at=start;at<end;at+=512){
                        engine->process(out.data(),512);
                        require(!engine->takePluginProcessingError(),"VST3 sostenuto playback or chase failed");
                        if(at==5120)held=out.back();
                        if(at==7680)released=out.back();
                        if(loopPedal && (at==9216 || at==13312))
                            require(std::abs(out.back()-held)<1e-6,"VST3 loop lost the captured key");
                        if(loopPedal && (at==11776 || at==15872))
                            require(std::abs(out.back()-released)<1e-6,"VST3 loop kept a key after pedal-up");
                    }
                    require(std::abs(held-released)>.005 && std::abs(held-released)<.02,
                            "VST3 sostenuto did not preserve exactly the pre-pedal key through release");
                    if(pedalMode==1){
                        require(engine->previewTimelineParameter(0,1005,.875,true),
                                "Could not request a metadata rescan on the independent receiver");
                        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
                        PluginRestartRequests requests;
                        do {
                            engine->process(out.data(),512);
                            if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(12));
                            engine->mainThreadTick();
                            requests=engine->observePluginRestartRequests();
                            require(!engine->takePluginProcessingError(),"Independent rescan surfaced as a processing failure");
                        }while(!requests && std::chrono::steady_clock::now()<deadline);
                        require(requests.replaySources==1 && !requests.sources,"Independent rescan was not attributed to the playback receiver");
                        const auto frameBefore=engine->position();
                        engine->process(out.data(),512);
                        require(engine->position()==frameBefore+512 && !engine->takePluginProcessingError(),
                                "Independent receiver failed before the control owner could rebuild");
                        engine->takePluginRestartRequests();
                        require(!engine->observePluginRestartRequests(),"Independent rescan was reported twice");
                    }
                    engine->stopProcessing();
                    if(loopPedal){
                        engine->seek(start);
                        if(driverMidi){
                            std::array<double,128> keyHz{};
                            keyHz[69]=440;
                            engine->configureMidiInput(0,keyHz,MidiPerformance{},0);
                        }
                        const auto sendMidi=[&](unsigned status,unsigned key,unsigned value){
                            const auto ns=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch()).count());
                            return engine->enqueueMidiInput({status|(key<<8)|(value<<16),0,ns});
                        };
                        const auto generation=engine->playbackGeneration();
#ifdef _WIN32
                        struct LoopFixtureMode {
                            OutputFixtureControl &control;
                            bool enabled;
                            ~LoopFixtureMode(){if(enabled)control.set(0);}
                        } fixtureMode{outputControl,loopPortChange};
                        if(loopPortChange)outputControl.set(removeOutput?3:2);
#endif
                        require(engine->previewTimelineParameter(0,1005,.875,false),
                                "Could not trigger a rescan before the loop handoff");
                        bool suspendedBeforeWrap=false;
                        bool auditionDuringSuspension=false;
                        bool auditionAcrossWrap=false;
                        double auditionWithControl=0, routedHeld=0;
                        constexpr auto auditionKey=(1ULL<<62)+31;
                        const unsigned restartEnd=deferLoopPreparation?16384:12288;
                        const auto queuePanelEdit=[&]{
                            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
                            do{
                                frame();
                                require(app.playing_ && !app.pluginFailure_,"VST3 output panel stopped playback");
                                if(app.engine_.playbackUpdatePending())return;
                                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                            }while(std::chrono::steady_clock::now()<deadline);
                            throw std::runtime_error("VST3 output panel edit was not queued");
                        };
                        std::array<float,2048> newOutputAtWrap{};
                        for(unsigned at=4096;at<restartEnd;at+=512){
                            if(pedalMode==3 && at>=8192 && at<9216){
                                const Vst3OutputIdentity identity{"New auxiliary output",2,false};
                                for(unsigned sample=0;sample<512;++sample){
                                    engine->process(out.data()+2*sample,1);
                                    engine->renderInstrument(0)->copyAdditionalVst3Output(
                                        identity,newOutputAtWrap.data()+2*(at-8192+sample),1);
                                }
                                if(at==8704){
                                    const float level=newOutputAtWrap.back();
                                    const auto first=std::find_if(newOutputAtWrap.begin(),newOutputAtWrap.end(),
                                        [](float sample){return std::abs(sample)>1e-6f;});
                                    const auto onset=std::size_t(first-newOutputAtWrap.begin());
                                    require(onset%2==0 && onset+128<=newOutputAtWrap.size(),
                                            "New VST3 output never completed the wrap fade");
                                    // A bridged wrap can still contain pre-roll from before CC66
                                    // chase settled. Use the first sample to recover that level,
                                    // and verify the settled level independently below.
                                    const float rampLevel=64.f*newOutputAtWrap[onset];
                                    require(std::abs(level+2*held)<1e-6 && std::abs(rampLevel-level)<.006f,
                                            "New VST3 output had an unexpected gain");
                                    for(std::size_t i=onset;i<onset+128;++i){
                                        const float expected=rampLevel*float((i-onset)/2+1)/64.f;
                                        require(std::abs(newOutputAtWrap[i]-expected)<1e-6f,
                                                ("New VST3 output ramp at "+std::to_string(i/2)+" from "+std::to_string(onset/2)+": expected "+std::to_string(expected)+", got "+std::to_string(newOutputAtWrap[i])).c_str());
                                    }
                                    std::cout<<"PASS new VST3 output stereo ramp at wrap offset "<<onset/2<<'\n';
                                }
                            }else engine->process(out.data(),512);
                            if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(12));
                            // Once the request is observed, withhold publication
                            // until the first wrap has used the prewarmed spare.
                            if(!deferLoopPreparation || !suspendedBeforeWrap || at>=8192)
                                engine->mainThreadTick();
                            require(!engine->takePluginProcessingError() && !engine->observePluginRestartRequests() &&
                                    engine->playbackGeneration()==generation,"Independent rescan stopped or rebuilt the transport");
                            if(at<8192 && engine->renderInstrument(0)->processingSuspendedForRestart()){
                                if(!suspendedBeforeWrap){
                                    if(loopPortChange && !deferLoopPreparation){
                                        const auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
                                        do{
                                            engine->mainThreadTick();
                                            std::this_thread::sleep_for(std::chrono::milliseconds(2));
                                        }while(std::chrono::steady_clock::now()<until);
                                    }
                                    if(!loopPortChange || driverMidi){
                                        const bool queued=driverMidi?sendMidi(0xb6,7,64) && (!driverNote || sendMidi(0x96,69,127)):
                                            engine->previewControlChange(0,6,7,64) && engine->previewNote(auditionKey,0,440,1,true,6);
                                        require(queued,"Could not queue live CC7 and audition during independent suspension");
                                    }
                                }
                                else if((driverMidi || engine->instrument(0)->isNoteHeld(auditionKey)) && std::abs(out.back())>.01f){
                                    auditionDuringSuspension=true;
                                    if(at==7680)auditionWithControl=out.back();
                                }
                                suspendedBeforeWrap=true;
                            }
                            if((!loopPortChange || driverMidi) && at==8192){
                                auditionAcrossWrap=driverMidi?engine->midiInputTiming().dispatched==(driverNote?2u:1u):
                                    engine->instrument(0)->isNoteHeld(auditionKey);
                                require(driverMidi?sendMidi(0xb6,7,96):engine->previewControlChange(0,6,7,96),
                                        "Could not change live CC7 after the loop wrap");
                            }
                            if(controllerBaseline)controllerOnly[(at-4096)/512]=out.back();
                            if((!loopPortChange || driverNote) && !controllerBaseline && at==9216){
                                const auto beforeControl=std::abs(auditionWithControl-(driverNote?controllerOnly[(7680-4096)/512]:0.f));
                                const auto afterControl=std::abs(out.back()-(driverNote?controllerOnly[(at-4096)/512]:held));
                                require(beforeControl>1e-3 && afterControl>beforeControl+1e-3,
                                        "Live CC7 did not raise the audition level across the wrap");
                                require(driverMidi?sendMidi(0x86,69,0):engine->previewNote(auditionKey,0,440,0,false,6),
                                        "Could not release the audition key after the loop wrap");
                            }
                            const auto gainRatio=removeOutput?0.:loopPortChange && !deferLoopPreparation?2.5:1.;
                            if(loopPortChange && at==9216 && !deferLoopPreparation){
                                const auto *playback=engine->renderInstrument(0);
                                require(playback->missingOutputBusMask()==(removeOutput?4u:0u),
                                        "Playback reported the wrong missing logical output slots");
                                require(playback->unassignedOutputBusMask()==(removeOutput?0u:8u),
                                        "Playback reported the wrong new physical output slots");
                                const auto newPorts=playback->unassignedOutputBusInfo();
                                require(removeOutput?newPorts.empty():
                                        newPorts.size()==1 && newPorts.front().name=="New auxiliary output" &&
                                        newPorts.front().channels==2 && !newPorts.front().main,
                                        "Playback reported the wrong new output identity");
                            }
                            if(controllerBaseline && loopPortChange && at==9216)routedHeld=out.back();
                            if(controllerBaseline && loopPortChange && at==11776)
                                require(std::abs(routedHeld-out.back()-(held-released)*gainRatio)<1e-6,
                                        "Auxiliary route produced the wrong CC66 signal after its topology changed");
                            if(at==9216 && loopPortChange && !driverMidi)require(std::abs(out.back()-held*gainRatio)<1e-6,"Rescan handoff lost the captured CC66 note or routed the wrong output");
                            if(at==10240 && !loopPortChange && !driverMidi)require(std::abs(out.back()-released)<1e-6 &&
                                    !engine->instrument(0)->isNoteHeld(auditionKey),
                                    "Audition or the independent CC66 note remained after release");
                            if(driverNote && (at==10240 || at==11776))
                                require(std::abs(out.back()-controllerOnly[(at-4096)/512])<1e-6,
                                        "Driver audition remained audible after Note Off");
                            if(pedalMode==3 && at==9216){
                                app.document_=pedal;
                                app.preparedDocument_=std::make_shared<Document>(pedal);
                                app.channelIndex_=0;
                                app.playing_=true;
                                app.loop_=true;
                                app.channelSettingsOpen_=true;
                                frame();frame();
                                click(textPoint(localized("Unassigned",language)));
                                click(textPoint(std::string(localized("Insert",language))+" 1"));
                                const auto &routed=app.document_.channels[0];
                                require(routed.pluginOutputRoutes==std::vector<int>{-1,0,-1,1} &&
                                        routed.vst3OutputIdentities.back().name=="New auxiliary output",
                                        "Actual VST3 output combo did not assign Insert 1");
                                queuePanelEdit();
                            }
                            if(pedalMode==3 && at==9728){
                                for(unsigned sample=0;sample<64;++sample)
                                    require(std::abs(out[2*sample]-held*2.5)<1e-6,
                                            "New VST3 Insert output bypassed source delay compensation");
                                require(std::abs(out[128]-held*1.5)<1e-6 &&
                                        std::abs(out[256]-held*1.5)<1e-6 && engine->busPeak(1)>.001f,
                                        "New VST3 output did not pass through the selected Insert gain");
                            }
                            if(pedalMode==3 && at==10752){
                                key(gui::Key::Z,gui::ModCtrl);
                                require(app.document_==pedal,"Output assignment Undo did not restore the project routes");
                                queuePanelEdit();
                            }
                            if(at==11776 && !driverMidi)require(std::abs(out.back()-released*gainRatio)<1e-6,"Rescan handoff lost pedal-up or routed the wrong output");
                            if(deferLoopPreparation && at==9216){
                                const auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
                                do{
                                    engine->mainThreadTick();
                                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                                }while(std::chrono::steady_clock::now()<until);
                            }
                            if(deferLoopPreparation && at==13312)
                                require(std::abs(out.back()-held*2.5)<1e-6,"Second wrap discarded the delayed replacement output");
                            if(deferLoopPreparation && at==15872)
                                require(std::abs(out.back()-released*2.5)<1e-6,"Delayed replacement lost CC66 release or output routing");
                        }
                        require(suspendedBeforeWrap && !engine->renderInstrument(0)->processingSuspendedForRestart(),
                                "Loop recovery fixture did not suspend and replace the outgoing receiver");
                        if((!loopPortChange || driverNote) && !controllerBaseline)require(auditionDuringSuspension && auditionAcrossWrap &&
                                                  !engine->instrument(0)->isNoteHeld(auditionKey),
                                                  "Independent rescan lost the editable audition key or its release at the wrap");
                        if(driverMidi)require(engine->midiInputTiming().dispatched==(driverNote?4u:2u) && !engine->takeMidiInputFailure(),
                                              "Loop restart lost a driver MIDI message or invalidated its route");
                        if(pedalMode==3){
#ifdef _WIN32
                            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
                            require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>{-1,0,-1,1},
                                    "Redo did not restore the assigned output");
                            queuePanelEdit();
                            engine->process(out.data(),512);
                            frame();
                            const auto assigned=app.document_;
                            const auto rescanOutput=[&](LONG mode,bool present){
                                outputControl.set(mode);
                                require(engine->previewTimelineParameter(0,1005,.875,false),
                                        "Could not request a repeat rescan after assigning the output");
                                bool suspended=false,verified=false;
                                bool sawOutgoing=false,sawGap=false;
                                unsigned mixedTaperFrames=0;
                                float lastMixed=0;
                                const Vst3OutputIdentity extraPort{"New auxiliary output",2,false};
                                const auto retainedLevel=held*(present?2.5:1.5);
                                const auto extraLevel=present?-2*held:0.;
                                const auto masterLevel=retainedLevel+extraLevel*assigned.mixer[1].gain;
                                unsigned verifiedPasses=0;

                                for(unsigned block=0;block<32 && !verified;++block){
                                    std::array<float,1024> extra{},reference{};
                                    std::array<bool,512> validExtra{};
                                    const bool capture=!present && mixedTaperFrames<128 && engine->position()+512<8192;
                                    if(capture){
                                        constexpr unsigned chunk=1;
                                        for(unsigned i=0;i<512;i+=chunk){
                                            engine->process(out.data()+2*i,chunk);
                                            auto *playback=engine->renderInstrument(0);
                                            playback->copyAdditionalVst3Output(extraPort,extra.data()+2*i,int(chunk));
                                            validExtra[i]=playback->additionalOutputRestartPrefix(int(chunk)).value_or(chunk)==chunk;
                                            require(playback->copyOutputBus(1,reference.data()+2*i,int(chunk)),
                                                    "Could not read the retained VST3 reference bus");
                                        }
                                    }else if(engine->position()==5120){
                                        engine->process(out.data(),511);
                                        engine->process(out.data()+1022,1);
                                    }else engine->process(out.data(),512);
                                    if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(12));
                                    engine->mainThreadTick();
                                    require(!engine->takePluginProcessingError() && !engine->observePluginRestartRequests() &&
                                            engine->playbackGeneration()==generation,
                                            "Repeat output rescan interrupted playback");
                                    const auto *playback=engine->renderInstrument(0);
                                    if(playback->processingSuspendedForRestart()){
                                        if(capture){
                                            for(unsigned i=0;i<512;++i){
                                                const auto left=extra[2*i],right=extra[2*i+1];
                                                if(validExtra[i] && (std::abs(left)>1e-6f || std::abs(right)>1e-6f)){
                                                    if(sawGap || std::abs(left+.8f*reference[2*i])>=1e-6f ||
                                                       std::abs(right+.8f*reference[2*i+1])>=1e-6f){
                                                        std::cerr<<"VST3_OUTPUT_RESCAN isolated="<<!nativeRestart
                                                                 <<" frame="<<engine->position()-512+i
                                                                 <<" resumedAfterGap="<<sawGap<<" mixedTaper="<<mixedTaperFrames
                                                                 <<" extra="<<left<<','<<right<<" retained="<<reference[2*i]
                                                                 <<','<<reference[2*i+1]<<" mix="<<out[2*i]<<','<<out[2*i+1]<<'\n';
                                                    }
                                                    require(!sawGap && std::abs(left+.8f*reference[2*i])<1e-6f &&
                                                            std::abs(right+.8f*reference[2*i+1])<1e-6f,
                                                            "Old auxiliary output lost alignment or resumed after a restart gap");
                                                    sawOutgoing=true;
                                                    lastMixed=out[2*i];
                                                }else if(sawOutgoing){
                                                    sawGap=true;
                                                    if(mixedTaperFrames<128){
                                                        require(std::abs(left+.8f*reference[2*i])<1e-6f &&
                                                                std::abs(right+.8f*reference[2*i+1])<1e-6f,
                                                                "Auxiliary and retained VST3 tapers lost alignment before the mixer");
                                                        // Both routes have 64 frames of source compensation.
                                                        const auto elapsed=mixedTaperFrames++;
                                                        const float gain=elapsed<64?1.f:float(127-elapsed)/64.f;
                                                        const float expected=lastMixed*gain;
                                                        require(std::abs(lastMixed)>.01f && std::abs(out[2*i]-expected)<1e-6f &&
                                                                std::abs(out[2*i+1]-expected)<1e-6f,
                                                                "Auxiliary Insert and retained Master output did not taper together");
                                                    }
                                                }
                                            }
                                        }
                                        if(!suspended){
                                            const auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
                                            do{
                                                engine->mainThreadTick();
                                                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                                            }while(std::chrono::steady_clock::now()<until);
                                        }
                                        suspended=true;
                                    }else if(suspended && engine->position()==5632){
                                        std::array<float,2> retained{},added{};
                                        require(playback->copyOutputBus(1,retained.data(),1),
                                                "Could not read settled VST3 auxiliary output");
                                        playback->copyAdditionalVst3Output(extraPort,added.data(),1);
                                        // A prewarmed receiver can cover the first wrap while the
                                        // replacement prepares. Identify it by the physical output
                                        // and the raw retained bus, independently of mixer output.
                                        const bool matchingLayout=playback->unassignedOutputBusMask()==(present?8u:0u) &&
                                            std::abs(retained[0]-retainedLevel)<1e-6;
                                        if(!matchingLayout && !verifiedPasses)continue;
                                        require(matchingLayout && std::abs(retained[1]-retainedLevel)<1e-6 &&
                                                std::abs(added[0]-extraLevel)<1e-6 && std::abs(added[1]-extraLevel)<1e-6,
                                                ("Repeat rescan did not keep the adopted VST3 output layout: retained "+
                                                std::to_string(retained[0])+", expected "+std::to_string(retainedLevel)+
                                                ", pass="+std::to_string(verifiedPasses+1)).c_str());
                                        require(std::abs(out[1022]-masterLevel)<1e-6 && std::abs(out.back()-masterLevel)<1e-6,
                                                ("Repeat output rescan changed the retained Master route: expected "+
                                                std::to_string(masterLevel)+", actual "+std::to_string(out.back())+
                                                (present?" (expanded)":" (contracted)")).c_str());
                                        require(present?engine->busPeak(1)>.001f:engine->busPeak(1)<1e-6f,
                                                "Assigned Insert did not follow the reappearing VST3 output");
                                        verified=++verifiedPasses==2;
                                    }
                                }
                                require(verified && app.document_==assigned,
                                        "Repeat rescan did not settle or changed the saved route");
                                if(!present){
                                    require(sawOutgoing && sawGap && mixedTaperFrames==128,
                                            "Could not observe the old auxiliary output and a smooth mixer taper");
                                    std::cout<<"PASS assigned VST3 output matched both channels of the outgoing reference until the restart gap\n";
                                }
                            };
                            rescanOutput(1,false);
                            rescanOutput(2,true);
#endif
                            app.channelSettingsOpen_=false;
                            app.stop();
                        }else engine->stopProcessing();
                    }
                }
                for(unsigned restartMode=0;restartMode<(nativeRestart?3u:4u);++restartMode){
                    const bool missDeadline=restartMode==1,ordinaryRetry=restartMode==3;
                    const bool retryDeadline=restartMode==2 || ordinaryRetry;
#ifdef _WIN32
                    const bool swapOutputs=restartMode==0;
#else
                    const bool swapOutputs=false;
#endif
                    app.document_=original;app.document_.bpm=120;app.document_.tempo.clear();
                    app.document_.masterGain=1;
                    app.document_.channels[0].pluginOutputRoutes=swapOutputs?std::vector<int>{-1,0,-1}:std::vector<int>{0,-1,-1};
                    app.document_.automation.clear();app.preparedDocument_.reset();
                    app.seekBeat_=0;app.loop_=false;app.midiInputHistory_.clear();
                    auto &pattern=app.document_.patterns.front();
                    auto captured=pattern.notes.front();captured.start=Beat{};captured.duration=Beat(1,16);
                    captured.midiChannel=11;captured.velocity=1;
                    auto uncaptured=captured;uncaptured.id=newId();uncaptured.start=Beat(1,16);uncaptured.velocity=.5;
                    pattern.notes={captured,uncaptured};
                    pattern.midiControls={{newId(),Beat{},captured.channelId,11,7,127,false},
                        {newId(),Beat(1,32),captured.channelId,11,66,127,false},
                        {newId(),Beat(3),captured.channelId,11,66,0,false}};
                    app.document_.clips.front().length=Beat(4);
                    app.document_.automation.push_back({newId(),captured.channelId,"plugin:1002",true,true,
                        {{newId(),Beat{},.75}}});
                    auto seed=makePlugin(fixture,48000,0,{});seed->setParameter(1002,.75);
                    app.document_.channels[0].pluginState=capturePluginState(*seed);
                    const auto authored=app.document_;
                    app.play();
                    require(app.engine_.hasPreparedProgramSource(0),"Recovery fixture did not use independent playback");
                    for(unsigned i=0;i<12;++i){processRestartAudio(512);frame();}
                    require(app.engine_.previewTimelineParameter(0,1002,.9,true),
                            "Could not set a manual lane override before independent rescan");
                    processRestartAudio(512);frame();
                    const auto generation=app.engine_.playbackGeneration();
#ifdef _WIN32
                    struct SwapPreparedOutputs {
                        OutputFixtureControl &control;
                        bool enabled;
                        ~SwapPreparedOutputs(){if(enabled)control.set(0);}
                    } swap{outputControl,swapOutputs};
#endif
                    constexpr float replacementGains[]{-.375f,-.625f,-.75f};
                    for(unsigned rescan=0;rescan<(restartMode?1u:3u);++rescan){
#ifdef _WIN32
                    if(swap.enabled)outputControl.set(LONG(1+rescan));
#endif
                    require(app.engine_.previewTimelineParameter(0,1005,retryDeadline?.9375:.875,true),
                            "Could not request independent playback rescan");
                    if(retryDeadline){
                        // Let the receiver suspend while the control owner
                        // is still unaware. Process a distinct lane edit in
                        // that window so later queued edits cannot mask it.
                        for(unsigned i=0;i<6;++i){
                            processRestartAudio(512);
                            if(!nativeRestart)std::this_thread::sleep_for(std::chrono::milliseconds(12));
                        }
                        require(!app.engine_.renderInstrument(0)->processingSuspendedForRestart() &&
                                std::abs(audio.back())<1e-6f,
                                "Receiver did not suspend before control-thread notification");
                        require(app.engine_.previewTimelineParameter(0,1002,.8,true),
                                "Could not queue an edit before restart notification");
                        processRestartAudio(512);
                    }
                    bool suspended=false,adopted=false;
                    std::uint64_t suspendedAt=0;
                    unsigned silentFrames=0,longestSilence=0;
                    float previousMaster=audio.back(),restartOnsetStep=0,restartFadeOutStep=0;
                    unsigned fallingFrames=0,longestFall=0;
                    auto measureRestartOutput=[&](unsigned frames){
                        for(unsigned i=0;i<frames;++i){
                            const bool silent=std::abs(audio[2*i])<1e-6f && std::abs(audio[2*i+1])<1e-6f;
                            const auto sample=audio[2*i+1];
                            const auto drop=std::abs(previousMaster)-std::abs(sample);
                            fallingFrames=drop>1e-6f && drop<.005f?fallingFrames+1:0;
                            longestFall=std::max(longestFall,fallingFrames);
                            if(silent && !silentFrames)restartFadeOutStep=std::max(restartFadeOutStep,std::abs(previousMaster));
                            if(!silent && silentFrames>64)
                                restartOnsetStep=std::max(restartOnsetStep,std::abs(audio[2*i+1]-previousMaster));
                            silentFrames=silent?silentFrames+1:0;
                            longestSilence=std::max(longestSilence,silentFrames);
                            previousMaster=audio[2*i+1];
                        }
                    };
                    while(!adopted && app.engine_.position()<60000){
                        const auto cursor=app.engine_.position();
                        processRestartAudio(509);
                        measureRestartOutput(509);
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                        frame();
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==cursor+509,
                                ("Independent rescan moved the cursor: "+app.status_).c_str());
                        const bool waiting=app.engine_.renderInstrument(0)->processingSuspendedForRestart();
                        if(waiting && !suspended){
                            require(app.engine_.linearRestartNeedsService() && app.eventWaitSeconds()<=.002,
                                    "Independent rescan preparation did not request prompt control service");
                            suspendedAt=app.engine_.position();
                            require(app.engine_.previewTimelineParameter(0,1011,.25,true) &&
                                    app.engine_.previewTimelineParameter(0,1011,.5,true),
                                    "Could not queue successive manual edits during independent rescan");
                            if(missDeadline || rescan==2)
                                require(app.engine_.previewTimelineRead(0,1002,true),
                                        "Could not release the manual override during rescan");
                        }
                        if(missDeadline && waiting && !suspended){
                            // Hold the control owner: the candidate cannot be
                            // published before the callback crosses its target.
                            for(unsigned i=0;i<25;++i)processRestartAudio(509);
                            const auto stopped=app.engine_.position();
                            frame();
                            require(app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==1 &&
                                    app.engine_.position()==stopped && app.engine_.playbackGeneration()!=generation,
                                    ("Missed restart did not resume at the stopped frame: "+app.status_).c_str());
                            adopted=true;
                            break;
                        }
                        if(retryDeadline && waiting && !suspended){
                            // Miss the first adoption frame without publishing the replay.
                            if(ordinaryRetry){
                                const auto replay=compileProgramClipReplayPlan(authored,compilePlayback(authored,48000),48000);
                                const auto history=(suspendedAt+replay.prefixFrames)/8;
                                const auto ordinaryLead=1920+history;
                                const auto earlyLead=std::max(std::uint64_t(2048),1200+history);
                                require(earlyLead+1<ordinaryLead,"The prepared retry has no room between boundaries");
                                for(auto remaining=earlyLead+1;remaining;){
                                    const auto frames=unsigned(std::min<std::uint64_t>(509,remaining));
                                    processRestartAudio(frames);
                                    remaining-=frames;
                                }
                            }else{
                                if(!nativeRestart){
                                    // Let the worker reach its old target, but withhold publication.
                                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                                }
                                for(unsigned i=0;i<10;++i)processRestartAudio(509);
                            }
                            frame();
                            if(ordinaryRetry){
                                const auto ready=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
                                while(app.engine_.linearRestartNeedsService() && std::chrono::steady_clock::now()<ready){
                                    frame();
                                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                                }
                                require(!app.engine_.linearRestartNeedsService(),"The ordinary frame replay never published");
                            }
                            require(app.playing_ && app.engine_.playbackGeneration()==generation &&
                                    app.engine_.renderInstrument(0)->processingSuspendedForRestart(),
                                    "Early deadline miss stopped playback instead of scheduling a retry");
                        }
                        require(!app.pluginRestartRecoveries_ && app.engine_.playbackGeneration()==generation,
                                "Independent rescan unexpectedly rebuilt the transport");
                        adopted=suspended && !waiting;
                        if(adopted && rescan==0 && !retryDeadline)
                            require(app.engine_.position()-suspendedAt<6500,
                                    "Early independent rescan exceeded its shortened handoff window");
                        if(adopted && retryDeadline){
                            const auto elapsed=app.engine_.position()-suspendedAt;
                            const auto retryLimit=ordinaryRetry?4096u:nativeRestart?11000u:7000u;
                            require(elapsed<retryLimit,
                                    "Independent rescan waited beyond the intended retry window");
                            std::cout<<"PASS independent VST3 "<<(ordinaryRetry?"ordinary-frame ":"")
                                     <<"retry adopted after "<<elapsed<<" frames\n";
                        }
                        suspended|=waiting;
                    }
                    require(adopted && app.engine_.hasPreparedProgramSource(0) && app.document_==authored,
                            "Independent rescan did not adopt a prepared playback receiver");
                    if(!missDeadline){
                        for(unsigned i=0;i<4;++i){
                            processRestartAudio(512);measureRestartOutput(512);frame();
                        }
                        const auto expected=(rescan==2?.185f:retryDeadline?.19f:.2f)*
                                            (swapOutputs?replacementGains[rescan]:1.f);
                        require(std::abs(audio.back()-expected)<1e-5 && !silentFrames,
                                "Prepared output was crossed, summed or lost after independent rescan");
                        require(longestSilence>64 && restartOnsetStep>0 && restartOnsetStep<.005f,
                                "Independent rescan replacement entered with a discontinuous Master sample");
                        if(swapOutputs)require(longestFall>=60 && restartFadeOutStep<.005f,
                                               "Independent rescan did not taper into Master silence");
                        if(!retryDeadline){
                            require(longestSilence<6500,"Online rescan left 6500 or more silent Master frames");
                            std::cout<<"PASS independent VST3 rescan "<<(nativeRestart?"native":"isolated")
                                     <<" pass="<<rescan+1<<" longestSilentMasterFrames="<<longestSilence<<'\n';
                        }
                    }
                    }
                    for(unsigned i=0;i<4;++i){processRestartAudio(512);frame();}
                    const auto held=audio.back();
                    while(app.engine_.position()<73600){processRestartAudio(512);frame();}
                    const auto gain=swapOutputs?replacementGains[2]:1.f;
                    const auto expectedHeldDelta=.01f*gain;
                    require(app.playing_ && !app.pluginFailure_ && std::abs((held-audio.back())-expectedHeldDelta)<1e-5,
                            ("Independent rescan did not restore exactly the CC66-captured key until pedal-up: "+
                                std::to_string(held)+" vs "+std::to_string(audio.back())+"; "+app.status_).c_str());
                    const auto releasedLevel=retryDeadline?.18f:.175f;
                    require(std::abs(audio.back()-releasedLevel*gain)<1e-5,
                            "Recovery lost the manual lane override or routed the wrong SDK output");
                    app.stop();
                    if(retryDeadline && !ordinaryRetry){
                        const auto plan=compilePlayback(app.document_,48000);
                        const auto replay=compileProgramClipReplayPlan(app.document_,plan,48000);
                        const auto end=replay.plan->length-replay.prefixFrames;
                        require(end>4096,"Independent tail rescan fixture is too short");
                        app.seekBeat_=plan.tempo.beatAt(double(end-4096)/48000);
                        app.play();
                        const auto tailGeneration=app.engine_.playbackGeneration();
                        require(app.engine_.hasPreparedProgramSource(0) &&
                                app.engine_.previewTimelineParameter(0,1005,.875,true),
                                "Could not request an independent rescan near the end");
                        for(unsigned block=0;block<4 && !app.engine_.linearRestartNeedsService();++block){
                            processRestartAudio(512);
                            std::this_thread::sleep_for(std::chrono::milliseconds(12));
                            frame();
                        }
                        require(app.engine_.linearRestartNeedsService() && app.engine_.position()<end-1,
                                "Tail rescan fell back before attempting online preparation");
                        // Give the candidate time to replay while holding the
                        // simulated device before the last available frame.
                        const auto tailDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                        while(app.engine_.linearRestartNeedsService() && std::chrono::steady_clock::now()<tailDeadline){
                            std::this_thread::sleep_for(std::chrono::milliseconds(2));
                            frame();
                        }
                        require(!app.engine_.linearRestartNeedsService() &&
                                app.engine_.renderInstrument(0)->processingSuspendedForRestart(),
                                "Tail rescan did not publish its candidate");
                        auto adoptedThrough=end;
                        while(app.engine_.position()<end && app.engine_.renderInstrument(0)->processingSuspendedForRestart()){
                            const auto remaining=end-app.engine_.position();
                            processRestartAudio(unsigned(remaining==1?1:std::min<std::uint64_t>(512,remaining-1)));
                            adoptedThrough=app.engine_.position();
                        }
                        while(app.engine_.position()<end)
                            processRestartAudio(unsigned(std::min<std::uint64_t>(512,end-app.engine_.position())));
                        require(!app.engine_.renderInstrument(0)->processingSuspendedForRestart() &&
                                app.engine_.position()==end && app.engine_.playbackGeneration()==tailGeneration &&
                                !app.engine_.takePluginProcessingError(),
                                "Tail rescan did not adopt by the final available frame");
                        std::cout<<"PASS independent VST3 song-end restart observed by "<<adoptedThrough<<" of "<<end<<"\n";
                        app.stop();
                    }
                }
                for(const bool growBudget:{false,true}){
                    app.midiInputHistory_.clear();
                    app.document_=original;app.preparedDocument_.reset();app.seekBeat_=0;
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    app.document_.channels[0].pluginState=capturePluginState(*seed);
                    seed->setParameter(1002,.25);
                    auto anchor=app.document_.channels[0];
                    anchor.id=newId();
                    if(growBudget)seed->setParameter(1002,.75);
                    anchor.pluginState=capturePluginState(*seed);
                    anchor.pluginOutputRoutes={0,-1,-1};
                    // Measure the changing source alone with and without spare PDC.
                    anchor.muted=true;
                    if(growBudget){
                        // Put CC events on both tracks at every callback
                        // boundary during this handoff.
                        for(unsigned frame=1536;frame<=8192;frame+=512){
                            const auto beat=Beat(frame*99,48000*60);
                            app.document_.patterns[0].midiControls.push_back(
                                {newId(),beat,anchor.id,11,7,96,false});
                            app.document_.patterns[0].midiControls.push_back(
                                {newId(),beat,app.document_.channels[0].id,11,7,0,false});
                        }
                    }
                    app.document_.channels.push_back(std::move(anchor));
                    const auto notes=app.document_.patterns;
                    app.play();
                    auto *old=app.engine_.instrument(0);
                    const auto generation=app.engine_.playbackGeneration();
                    const auto latency=app.engine_.latencyFrames();
                    const auto bridge=nativeRestart?0u:512u;
                    const auto finalLatency=128+bridge;
                    require(app.playing_ && old && old->latencyFrames()==64+bridge && latency==(growBudget?64:128)+bridge,
                            "Latency restart fixture did not prepare its compensation budget");
                    processRestartAudio(512);
                    processRestartAudio(512); // Fill the unchanged source's bridge before triggering restart.
                    float previous=audio[audio.size()-2];
                    unsigned silent=0,longestSilence=0;
                    bool parameterEdge=false;
                    require(previous>.01f,"Transition fixture did not isolate an audible source");
                    require(old->setAutomationParameter(1002,.25),"Source rejected the latency change");
                    bool observedFastRestartPoll=false;
                    bool observedFastPollBeforeTick=false;
                    bool observedCaptureBeforeTick=false;
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    while(app.engine_.instrument(0)==old && std::chrono::steady_clock::now()<deadline){
                        const auto position=app.engine_.position();
                        processRestartAudio(512);
                        if(!app.quiescingPluginRestart_ && !app.liveSourceRestartPending_ && old->processingSuspendedForRestart()){
                            require(app.eventWaitSeconds()<=.002,
                                    "Suspended source did not shorten the event wait before the first recovery tick");
                            observedFastPollBeforeTick=true;
                            observedCaptureBeforeTick|=app.engine_.sourceReadyForRestartCapture(0);
                        }
                        frame();
                        if(app.quiescingPluginRestart_){
                            require(app.eventWaitSeconds()<=.002,"Restart capture was left on the normal GUI polling interval");
                            observedFastRestartPoll=true;
                        }
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==position+512 &&
                                app.engine_.playbackGeneration()==generation &&
                                (app.engine_.latencyFrames()==latency || app.engine_.latencyFrames()==finalLatency),
                                ("Source latency change interrupted playback: "+app.status_).c_str());
                        {
                            for(std::size_t i=0;i<audio.size();i+=2){
                                const auto sample=audio[i];
                                // The fixture parameter itself lowers the generated
                                // signal before the DSP reports its new latency.
                                const bool authoredEdge=!parameterEdge && sample>.008f &&
                                    std::abs((previous-sample)-.02625f)<1e-5f;
                                parameterEdge|=authoredEdge;
                                if(!std::isfinite(sample) || std::abs(sample-audio[i+1])>=1e-6f ||
                                   (!authoredEdge && std::abs(sample-previous)>=.01f))
                                    throw std::runtime_error("Restarted source discontinuity at "+
                                        std::to_string(position+i/2)+": "+std::to_string(previous)+
                                        " to "+std::to_string(sample));
                                silent=std::abs(sample)<1e-6f?silent+1:0;
                                longestSilence=std::max(silent,longestSilence);
                                previous=sample;
                            }
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.engine_.instrument(0)!=old && !app.pluginRestartRecoveries_ &&
                            app.engine_.instrument(0)->latencyFrames()==finalLatency && app.engine_.latencyFrames()==finalLatency &&
                            app.document_.channels[0].pluginOutputRoutes==std::vector<int>{2,-1,3} &&
                            app.document_.patterns==notes,"Source latency change did not adopt the compensated route");
                    require((observedFastRestartPoll || observedCaptureBeforeTick) && app.eventWaitSeconds()>.002,
                            "Fast restart polling did not settle after the quiescence handshake");
                    std::cout<<"PASS restart wait before first tick observed="<<observedFastPollBeforeTick
                             <<" captureReadyBeforeTick="<<observedCaptureBeforeTick<<'\n';
                    if(growBudget)require(app.engine_.position()<8192,
                            "Boundary CC events postponed replacement until the MIDI stream ended");
                    require(previous>.01f && longestSilence>0 && longestSilence<4096,
                            "Replacement did not recover its own audible signal within the test budget");
                    std::cout<<"PASS solo source transition gap="<<longestSilence
                             <<" budgetGrowth="<<growBudget<<" bridge="<<bridge<<" frames\n";
                    const auto save=output/(growBudget?"after-online-source-growth.cwv":"after-online-source-latency.cwv");
                    app.saveTo(save);
                    const auto reopened=loadProject(save);
                    auto reference=std::make_unique<AudioEngine>();
                    reference->prepare(reopened,base,48000,true,app.pluginWorkerExecutable(),512);
                    require(reference->latencyFrames()==finalLatency,"Restored project lost its latency");
                    std::array<float,1024> expected{};
                    while(reference->position()<app.engine_.position())reference->process(expected.data(),512);
                    double peak=0;
                    for(unsigned block=0;block<8;++block){
                        processRestartAudio(512);frame();
                        reference->process(expected.data(),512);
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==reference->position(),
                                "Source latency comparison lost its timeline");
                        if(block<4)continue;
                        for(std::size_t i=0;i<audio.size();++i){
                            peak=std::max(peak,std::abs(double(expected[i])));
                            require(std::abs(audio[i]-expected[i])<1e-6f,"Live source audio differs from rebuilt compensation");
                        }
                    }
                    require(peak>1e-4 && !reference->takePluginProcessingError(),"Latency comparison did not exercise audio");
                    reference->stopProcessing();
                    app.stop();
                }
                for(const unsigned mode:{0u,1u,2u,3u,4u,5u,6u}){
                    const bool restartAtWrap=mode==4;
                    const bool boundaryPedal=mode==5;
                    const bool releaseAtHandoff=mode==6;
                    const bool withControllers=mode!=0 && !boundaryPedal && !releaseAtHandoff, looping=mode==2 || restartAtWrap, sustain=mode==3;
                    const bool delayedCapture=mode==1;
                    const Beat futureBeat=delayedCapture?Beat(1,2):looping || sustain?Beat(3,8):Beat(1,4);
                    const auto previousLoop=app.loop_;
                    app.midiInputHistory_.clear();
                    app.document_=original;app.preparedDocument_.reset();app.seekBeat_=0;
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    app.document_.channels[0].pluginState=capturePluginState(*seed);
                    if(withControllers){
                        const auto id=app.document_.channels[0].id;
                        app.document_.patterns[0].midiControls.push_back({newId(),Beat(1,128),id,11,7,42,false});
                        app.document_.patterns[0].midiControls.push_back({newId(),futureBeat,id,11,7,103,false});
                        if(delayedCapture){
                            auto &controls=app.document_.patterns[0].midiControls;
                            controls.insert(controls.begin()+1,{newId(),Beat(1,4),id,11,7,79,false});
                        }
                        if(sustain){
                            auto &pattern=app.document_.patterns[0];
                            pattern.midiControls.push_back({newId(),Beat{},id,11,64,127,false});
                            pattern.midiControls.push_back({newId(),Beat(1,4),id,11,64,0,false});
                            auto note=pattern.notes.front();
                            note.start=Beat{};note.duration=Beat(1,128);note.midiChannel=11;note.velocity=1;
                            pattern.notes={note};
                            std::ranges::stable_sort(pattern.midiControls,{},[](const auto &event){return event.at.value();});
                        }
                    }
                    if(looping){
                        app.document_.loopRange=true;
                        app.document_.loopStart=Beat(1,8);
                        app.document_.loopEnd=Beat(5,8);
                        app.seekBeat_=app.document_.loopStart.value();
                        app.loop_=true;
                    }
                    if(boundaryPedal){
                        Channel other;
                        other.id=newId();
                        app.document_.channels.push_back(other);
                        auto note=app.document_.patterns[0].notes.front();
                        note.id=newId();note.channelId=other.id;note.midiChannel=0;
                        note.start=Beat(1,4);note.duration=Beat(1,16);
                        auto &pattern=app.document_.patterns[0];
                        pattern.notes.push_back(note);
                        pattern.midiControls.push_back({newId(),note.start,other.id,0,66,127,false});
                    }
                    if(releaseAtHandoff){
                        auto &pattern=app.document_.patterns.front();
                        auto note=pattern.notes.front();
                        note.start=Beat{};note.duration=Beat(1,16);note.midiChannel=11;note.velocity=1;
                        auto fresh=note;fresh.id=newId();fresh.start=Beat(1,4);fresh.duration=Beat(1,4);fresh.velocity=.75;
                        pattern.notes={note,fresh};
                        pattern.midiControls={{newId(),Beat{},note.channelId,11,64,127,false},
                            {newId(),fresh.start,note.channelId,11,64,0,false},
                            {newId(),fresh.start,note.channelId,11,7,103,false}};
                        app.document_.automation.push_back({newId(),note.channelId,"plugin:1011",true,true,
                            {{newId(),Beat{},.2},{newId(),fresh.start,.6}}});
                    }
                    const TempoMap tempo(app.document_);
                    const auto secondFrame=std::uint64_t(std::llround(tempo.secondsAt(futureBeat.value())*48000));
                    const auto checkpointFrame=std::uint64_t(std::llround(tempo.secondsAt(.25)*48000));
                    const auto loopStart=std::uint64_t(std::llround(tempo.secondsAt(.125)*48000));
                    const auto loopEnd=std::uint64_t(std::llround(tempo.secondsAt(.625)*48000));
                    const auto notes=app.document_.patterns;
                    app.play();
                    require(app.playing_ && !app.engine_.hasPreparedProgramSource(0),"Online source fixture did not start");
                    app.keyboardOff();
                    app.keyboardMain_=false;
                    const auto generation=app.engine_.playbackGeneration();
                    auto *old=app.engine_.instrument(0);
                    constexpr auto releasedPreview=(1ULL<<62)+17, heldPreview=(1ULL<<62)+18;
                    constexpr auto newPreview=(1ULL<<62)+19, shortPreview=(1ULL<<62)+20;
                    gui::Input pianoGesture;
                    std::uint64_t pianoKey=0;
                    if(releaseAtHandoff){
                        app.channelIndex_=0;
                        app.showPianoRoll();
                        frame();frame();
                        const auto roll=app.rollDropRect_;
                        pianoGesture.mouse={roll.x+24,roll.y+90};
                        frame(pianoGesture);
                        pianoGesture.buttons[0]=true;
                        pianoGesture.presses[0]=1;
                        frame(pianoGesture);
                        pianoGesture.presses[0]=0;
                        pianoKey=app.keyboardId_;
                        require(pianoKey && app.keyboardMain_,"Roll key did not start audition on the playing engine");
                        require(app.engine_.previewControlChange(0,6,7,58) &&
                                app.engine_.previewNote(releasedPreview,0,330,.5,true) &&
                                app.engine_.previewNote(heldPreview,0,440,.5,true,6),"Could not queue preview input before restart");
                    }
                    processRestartAudio(512);
                    if(releaseAtHandoff)require(old->isNoteHeld(releasedPreview) && old->isNoteHeld(heldPreview) &&
                            old->isNoteHeld(pianoKey),"Preview keys were not down before restart");
                    require(old->setAutomationParameter(1005,.875),"Online source fixture rejected the restart command");
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    while(app.engine_.instrument(0)==old && std::chrono::steady_clock::now()<deadline){
                        const auto position=app.engine_.position();
                        processRestartAudio(512);
                        if(restartAtWrap && app.engine_.sourceReadyForRestartCapture(0) &&
                           !app.engine_.playbackUpdatePending()){
                            require(app.engine_.position()<loopEnd,"Missed the outgoing loop");
                            while(app.engine_.position()<loopEnd)
                                processRestartAudio(unsigned(std::min<std::uint64_t>(512,loopEnd-app.engine_.position())));
                            frame();
                            require(app.engine_.playbackUpdatePending(),"Restart was not queued at the loop end");
                            processRestartAudio(1);
                            require(app.engine_.sourceReadyForRestartCapture(0) && app.engine_.position()==loopStart+1,
                                    "Restart applied outgoing state before the loop wrapped");
                        }else if((boundaryPedal || releaseAtHandoff) && app.engine_.sourceReadyForRestartCapture(0) &&
                                 !app.engine_.playbackUpdatePending()){
                            require(app.engine_.position()<checkpointFrame,"Missed the pedal boundary");
                            if(releaseAtHandoff){
                                require(app.engine_.previewNote(releasedPreview,0,330,0,false) &&
                                        app.engine_.previewControlChange(0,0,7,37) &&
                                        app.engine_.previewNote(newPreview,0,523.25,.625,true) &&
                                        app.engine_.previewNote(shortPreview,0,660,.5,true),
                                        "Could not queue preview input while the old plugin was quiescent");
                                processRestartAudio(32);
                                require(app.engine_.previewControlChange(0,0,7,91) &&
                                        app.engine_.previewControlChange(0,11,7,19) &&
                                        app.engine_.previewNote(shortPreview,0,660,0,false),
                                        "Could not release a new preview key before handoff");
                            }
                            while(app.engine_.position()<checkpointFrame)
                                processRestartAudio(unsigned(std::min<std::uint64_t>(512,checkpointFrame-app.engine_.position())));
                        }else if(delayedCapture && app.engine_.sourceReadyForRestartCapture(0) &&
                           !app.engine_.playbackUpdatePending()){
                            require(app.engine_.position()<=checkpointFrame,"Checkpoint event was consumed before quiescence");
                            while(app.engine_.position()<=checkpointFrame)processRestartAudio(512);
                            require(app.engine_.instrument(0)==old && !app.engine_.takePluginProcessingError(),
                                    "Control during the quiescent interval failed the old graph");
                        }else require(app.engine_.position()==position+512,"Online source restart moved the playhead");
                        frame(pianoGesture);
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.playbackGeneration()==generation,
                                ("Online source restart interrupted playback: "+app.status_).c_str());
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.engine_.instrument(0)!=old && !app.pluginRestartRecoveries_ &&
                            app.document_.channels[0].pluginOutputRoutes==std::vector<int>{2,-1,3} &&
                            app.document_.patterns==notes,"Online source did not keep its output destinations or notes");
                    if(releaseAtHandoff){
                        const auto &clip=app.document_.clips.front();
                        const auto &keys=app.document_.patterns.front().notes;
                        auto *replacement=app.engine_.instrument(0);
                        require(!replacement->isNoteHeld(midiRuntimeId(clip,{&keys[0],0,0,0,0})) &&
                                replacement->isNoteHeld(midiRuntimeId(clip,{&keys[1],0,0,0,0})),
                                "Replacement did not distinguish the released key from a fresh onset at pedal-up");
                        require(!replacement->isNoteHeld(releasedPreview) && replacement->isNoteHeld(heldPreview),
                                "Replacement revived a released preview key or lost the other held preview key");
                        require(replacement->isNoteHeld(newPreview) && !replacement->isNoteHeld(shortPreview),
                                "Replacement lost a new held preview key or replayed a completed tap");
                        require(app.keyboardId_==pianoKey && replacement->isNoteHeld(pianoKey),
                                "Replacement lost the active Piano Roll audition key");
                        require(app.engine_.previewNote(heldPreview,0,440,0,false) &&
                                app.engine_.previewNote(newPreview,0,523.25,0,false),"Could not release the restored preview keys");
                        processRestartAudio(512);
                        require(!replacement->isNoteHeld(heldPreview) && !replacement->isNoteHeld(newPreview),
                                "Restored preview key did not release");
                        for(unsigned block=0;block<3;++block){processRestartAudio(512);frame(pianoGesture);}
                        const auto pianoHeldLevel=audio.back();
                        pianoGesture.buttons[0]=false;
                        pianoGesture.releases[0]=1;
                        frame(pianoGesture);
                        require(!app.keyboardId_,"Releasing the roll key did not clear its audition ID");
                        for(unsigned block=0;block<2;++block)processRestartAudio(512);
                        require(!replacement->isNoteHeld(pianoKey) && app.engine_.playbackGeneration()==generation &&
                                std::abs(audio.back()-pianoHeldLevel)>1e-4f,
                                "Roll audition did not release audibly on the running replacement");
                        const auto parameters=replacement->parameters();
                        const auto onsetValue=std::ranges::find_if(parameters,[](const auto &p){return p.id==1015;});
                        require(onsetValue!=parameters.end() && std::abs(onsetValue->value-103./127)<1e-9,
                                "The first note saw automation instead of the same-frame CC");
                        const auto previewValue=std::ranges::find_if(parameters,[](const auto &p){return p.id==1013;});
                        require(previewValue!=parameters.end() && std::abs(previewValue->value-91./127)<1e-9,
                                "The restored preview note did not see the latest controller sent during capture");
                        const auto previousValue=std::ranges::find_if(parameters,[](const auto &p){return p.id==1012;});
                        require(previousValue!=parameters.end() && std::abs(previousValue->value-58./127)<1e-9,
                                "The restored preview note lost the controller sent before capture");
                        std::cout<<"PASS Piano Roll key held and released across VST3 handoff, isolated="
                                 <<!nativeRestart<<" held="<<pianoHeldLevel<<" released="<<audio.back()<<'\n';
                    }else if(withControllers){
                        auto parameter=[&]{
                            const auto values=app.engine_.instrument(0)->parameters();
                            const auto found=std::ranges::find_if(values,[](const auto &p){return p.id==1011;});
                            require(found!=values.end(),"Missing mapped CC parameter");
                            return found->value;
                        };
                        for(unsigned block=0;block<4;++block){processRestartAudio(512);frame();}
                        const double expectedCc=(delayedCapture?79.:42.)/127;
                        require(app.engine_.position()<secondFrame && std::abs(parameter()-expectedCc)<1e-9,
                                "Replacement did not restore the CC value at the actual handoff cursor");
                        const auto advanceTo=[&](std::uint64_t target){
                            while(app.engine_.capturePosition()<target){
                                processRestartAudio(512);frame();
                                require(app.playing_ && !app.pluginFailure_ && app.engine_.playbackGeneration()==generation,
                                        ("CC continuation interrupted playback: "+app.status_).c_str());
                            }
                        };
                        if(sustain){
                            const auto held=audio[1022];
                            const auto release=std::uint64_t(std::llround(tempo.secondsAt(.25)*48000));
                            advanceTo(release+1536);
                            require(held-audio[1022]>1e-3f,"Released key did not sound until pedal up after the restart");
                        }
                        const auto loopLength=loopEnd-loopStart;
                        const auto cycleOffset=restartAtWrap?loopLength:0;
                        advanceTo(secondFrame+cycleOffset+2048);
                        require(std::abs(parameter()-103./127)<1e-9,"Future CC did not reach the replacement");
                        if(looping){
                            advanceTo(loopEnd+cycleOffset+2048);
                            require(app.engine_.position()<secondFrame && std::abs(parameter()-42./127)<1e-9,
                                    "Loop restart did not restore the earlier CC value");
                            advanceTo(secondFrame+cycleOffset+loopLength+2048);
                            require(std::abs(parameter()-103./127)<1e-9,"Second pass did not receive the future CC");
                        }
                    }
                    if(boundaryPedal){
                        const auto noteOff=std::uint64_t(std::llround(tempo.secondsAt(.3125)*48000));
                        while(app.engine_.position()<=noteOff){processRestartAudio(512);frame();}
                        auto *other=dynamic_cast<Sf2Instrument *>(app.engine_.instrument(1));
                        const auto &clip=app.document_.clips.front();
                        const auto &note=app.document_.patterns[0].notes.back();
                        Sf2NoteRecipe voice;
                        require(other && other->captureNoteRecipe(midiRuntimeId(clip,{&note,0,0,0,0}),0,voice) &&
                                voice.releasing && voice.noteOffSent && !voice.sostenuto,
                                "Unchanged SF2 note was captured before its same-frame pedal");
                    }
                    const auto save=output/(releaseAtHandoff?"after-online-source-boundary-release.cwv":boundaryPedal?"after-online-source-boundary-pedal.cwv":
                        restartAtWrap?"after-online-source-exact-wrap.cwv":
                        sustain?"after-online-source-sustain.cwv":looping?"after-online-source-loop-cc.cwv":
                        withControllers?"after-online-source-reorder-cc.cwv":"after-online-source-reorder.cwv");
                    app.saveTo(save);
                    const auto reopened=loadProject(save);
                    require(reopened.channels[0].pluginOutputRoutes==std::vector<int>{2,-1,3} &&
                            reopened.patterns==notes && (!looping || (reopened.loopRange &&
                            reopened.loopStart==Beat(1,8) && reopened.loopEnd==Beat(5,8))),
                            "Online source routes did not survive saving and loading");
                    app.stop();
                    app.loop_=previousLoop;
                }
                {
                    app.midiInputHistory_.clear();
                    app.document_=original;app.preparedDocument_.reset();app.seekBeat_=0;
                    const auto id=app.document_.channels[0].id;
                    app.document_.automation.push_back({newId(),id,"plugin:1001",true,true,
                        {{newId(),Beat{},.2},{newId(),Beat(3,8),.6}}});
                    app.document_.patterns[0].midiControls.push_back({newId(),Beat(1,8),id,11,7,96,false});
                    const auto authored=app.document_.patterns;
                    auto pianoTrack=Document{}.channels.front();
                    pianoTrack.id=newId();
                    pianoTrack.asset="resources/soundfonts/UprightPianoKW-small.sf2";
                    pianoTrack.mixer=1;
                    const auto pianoIndex=app.document_.channels.size();
                    app.document_.channels.push_back(pianoTrack);
                    app.channelIndex_=pianoIndex;
                    app.midiInput_=MidiInputPort::createLoopback();
                    app.midiConnectedName_="VST3 restart MIDI loopback";
                    app.play();
                    require(app.playing_ && !app.engine_.hasPreparedProgramSource(0),
                            "Ordinary restart automation fixture did not start");
                    app.refreshMidiAudio();
                    auto *piano=app.engine_.instrument(pianoIndex);
                    const auto midiEpoch=app.midiAudioEpoch_;
                    require(app.midiAudioEngine_==&app.engine_ && app.midiAudioTrack_==pianoTrack.id && piano,
                            "MIDI loopback was not attached to the separate piano track");
                    const auto sendMidi=[&](unsigned status,unsigned key,unsigned value){
                        const auto at=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
                        require(app.midiInput_ && app.midiInput_->inject({status|(key<<8)|(value<<16),0,at}),
                                "VST3 restart MIDI loopback packet failed");
                    };
                    sendMidi(0x90,69,96);
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    while(!app.engine_.observePluginRestartRequests() && std::chrono::steady_clock::now()<deadline){
                        processRestartAudio(512);
                        app.engine_.mainThreadTick();
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.engine_.instrument(0)->processingSuspendedForRestart() && app.engine_.position()<3500,
                            "Source did not suspend before the scheduled controller");
                    auto *old=app.engine_.instrument(0);
                    const auto generation=app.engine_.playbackGeneration();
                    require(piano->logicalVoices()==1 && app.engine_.midiInputTiming().dispatched==1,
                            "The separate piano was not sounding before restart");
                    sendMidi(0xb0,7,88);
                    const auto automationFrame=std::uint64_t(std::llround(TempoMap(app.document_).secondsAt(.375)*48000));
                    // Withhold the UI recovery tick across both authored events,
                    // even if the callback has already acknowledged capture.
                    while(app.engine_.position()<=automationFrame){
                        processRestartAudio(512);
                        require(app.engine_.instrument(0)==old && !app.engine_.takePluginProcessingError(),
                                "Scheduled CC or automation treated source suspension as failure");
                    }
                    frame();
                    const auto adoptionDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    while(app.engine_.instrument(0)==old && std::chrono::steady_clock::now()<adoptionDeadline){
                        const auto cursor=app.engine_.position();
                        processRestartAudio(512);
                        require(app.engine_.position()==cursor+512,"Ordinary source recovery moved the playhead");
                        frame();
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.playbackGeneration()==generation,
                                ("Ordinary source recovery lost the timeline: "+app.status_).c_str());
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.engine_.instrument(0)!=old && !app.pluginRestartRecoveries_ &&
                            app.engine_.latencyFrames()==(nativeRestart?128u:640u) && app.document_.patterns==authored,
                            "Ordinary source recovery lost the delayed controller or rebuilt the transport");
                    const auto values=app.engine_.instrument(0)->parameters();
                    const auto mapped=std::ranges::find_if(values,[](const auto &parameter){return parameter.id==1011;});
                    require(mapped!=values.end() && std::abs(mapped->value-96./127)<1e-9,
                            "Replacement did not restore the controller consumed while suspended");
                    // Give the new receiver time to return DSP parameter feedback
                    // and the UI owner time to publish it to the controller.
                    for(unsigned block=0;block<3;++block){processRestartAudio(512);frame();}
                    const auto automated=app.engine_.instrument(0)->parameters();
                    const auto automation=std::ranges::find_if(automated,[](const auto &parameter){return parameter.id==1001;});
                    require(automation!=automated.end() && std::abs(automation->value-.6)<1e-9,
                            ("Replacement automation value: "+std::to_string(automation==automated.end()?-1:automation->value)).c_str());
                    require(app.playing_ && !app.pluginFailure_,("Recovered source rejected resumed automation: "+app.status_).c_str());
                    require(app.midiAudioEpoch_==midiEpoch && app.midiAudioTrack_==pianoTrack.id &&
                            app.engine_.instrument(pianoIndex)==piano && piano->logicalVoices()==1 &&
                            app.midiPerformance_.voices()==1 && app.engine_.midiInputTiming().dispatched==2 &&
                            app.engine_.busPeak(1)>1e-5f,
                            "Latency handoff interrupted the other track's MIDI session or sound");
                    sendMidi(0x80,69,0);
                    for(unsigned block=0;block<2;++block){processRestartAudio(512);frame();}
                    require(!piano->logicalVoices() && !app.midiPerformance_.voices() &&
                            app.engine_.midiInputTiming().dispatched==3 &&
                            app.midiAudioEpoch_==midiEpoch && app.engine_.playbackGeneration()==generation,
                            "Note Off did not reach the unchanged piano after the latency handoff");
                    std::cout<<"PASS routed MIDI on separate piano across VST3 delay growth, isolated="
                             <<!nativeRestart<<" audioEvents="<<app.engine_.midiInputTiming().dispatched<<'\n';
                    app.stop();
                    app.replaceMidiInput(nullptr);
                    app.channelIndex_=0;
                }
                for(const unsigned layoutMode:{0u,1u,2u}){
                    const bool reorder=layoutMode!=0,resizePorts=layoutMode==2;
#ifndef _WIN32
                    if(resizePorts)continue;
#endif
                    const auto previousMidiControls=app.midiControlInput_;
                    app.document_=original;
                    app.preparedDocument_.reset();
                    app.seekBeat_=0;
                    app.document_.automation.clear();
                    app.document_.patterns.front().notes.clear();
                    app.document_.patterns.front().midiControls.clear();
                    app.document_.mixer.assign(3,MixerStrip{});
                    app.document_.mixer[1].pan=-1;
                    app.document_.mixer[2].pan=1;
                    app.document_.masterGain=1;
                    auto &track=app.document_.channels.front();
                    const auto initialRoutes=reorder?std::vector<int>{-1,1,2}:std::vector<int>{0,-1,-1};
                    track.pluginOutputRoutes=initialRoutes;
                    track.gain=1;track.pan=0;
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    if(!reorder || resizePorts)seed->setParameter(1006,.6875); // No automatic port reorder on latency alone.
                    track.pluginState=capturePluginState(*seed);
                    app.midiInput_=MidiInputPort::createLoopback();
                    app.midiConnectedName_="Same-track VST3 restart";
                    app.play();
                    app.refreshMidiAudio();
                    auto &engine=app.engine_;
                    auto *old=engine.instrument(0);
                    const auto generation=engine.playbackGeneration();
                    const auto midiEpoch=app.midiAudioEpoch_;
                    const auto inputEpoch=engine.pluginInputParameterEpoch(0);
                    const auto oldLatency=engine.latencyFrames();
                    require(app.playing_ && old && inputEpoch && app.midiAudioEngine_==&engine &&
                            engine.canCarryLiveProgramInput(0),"Separate MIDI receiver was not attached to the rebuilt track");
                    const auto send=[&](unsigned status,unsigned number,unsigned value){
                        const auto now=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
                        require(app.midiInput_ && app.midiInput_->inject({status|(number<<8)|(value<<16),0,now}),
                                "Same-track MIDI input enqueue failed");
                    };
                    send(0xbb,7,127);
                    send(0xbb,64,127);
                    send(0x9b,69,104);
                    const auto heard=[&](std::size_t sample){
                        // Aux is -1/4 on the left, Second is +1/2 on the right.
                        // Check the smaller signed contribution so swapped or
                        // missing ports cannot pass as a summed signal.
                        return reorder?std::min(-4.f*audio[sample],2.f*audio[sample+1]):
                            std::min(audio[sample],audio[sample+1]);
                    };
                    const auto lastSample=audio.size()-2;
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
                    while((app.midiPerformance_.voices()!=1 || heard(lastSample)<.27f) &&
                          std::chrono::steady_clock::now()<deadline){
                        processRestartAudio(512);frame();
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(app.midiPerformance_.voices()==1 && heard(lastSample)>=.27f,
                            ("Same-track input did not produce a steady held note: "+std::to_string(heard(lastSample))+" "+app.status_).c_str());
                    if(resizePorts){
#ifdef _WIN32
                        outputControl.set(3); // Remove the routed second auxiliary in the next processor.
#endif
                    }
                    require(old->setAutomationParameter(resizePorts?1005:1002,resizePorts?.625:.25),
                            "Same-track source rejected the configuration change");
                    float lowest=1.f;
                    const auto advance=[&]{
                        const auto started=engine.position();
                        processRestartAudio(512);
                        for(std::size_t i=0;i<audio.size();i+=2)lowest=std::min(lowest,heard(i));
                        require(engine.position()==started+512 && engine.playbackGeneration()==generation &&
                                !engine.takePluginProcessingError(),"Same-track audition moved the timeline or failed audio");
                    };
                    while(!engine.sourceReadyForRestartCapture(0) && std::chrono::steady_clock::now()<deadline){
                        advance();engine.mainThreadTick();
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(engine.sourceReadyForRestartCapture(0),"Same-track source did not stop for capture");
                    send(0x8b,69,0); // Sustain holds this audition note while timeline DSP is unavailable.
                    for(unsigned block=0;block<4;++block){
                        advance();engine.mainThreadTick();
                        std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    }
                    while((engine.instrument(0)==old || engine.playbackUpdatePending()) &&
                          std::chrono::steady_clock::now()<deadline){
                        frame();
                        require(app.playing_ && engine.playbackGeneration()==generation && !app.pluginFailure_,
                                ("Restart stopped during an active same-track MIDI session: "+app.status_).c_str());
                        advance();
                        std::this_thread::sleep_for(std::chrono::milliseconds(8));
                    }
                    const auto expectedLatency=oldLatency+(resizePorts?0:64);
                    require(engine.instrument(0)!=old && engine.latencyFrames()==expectedLatency,
                            "First VST3 configuration change was not adopted");
                    if(resizePorts){
#ifdef _WIN32
                        const auto &savedTrack=app.document_.channels.front();
                        require(engine.instrument(0)->outputBusCount()==2 &&
                                savedTrack.pluginOutputRoutes==initialRoutes && savedTrack.vst3OutputIdentities.size()==3 &&
                                savedTrack.vst3OutputIdentities.back().name=="Second output",
                                "Removing an output lost its saved destination");
                        const auto file=output/"same-track-removed-aux.cwv";
                        saveProject(app.document_,file);
                        const auto reopened=loadProject(file);
                        require(reopened.channels.front()==savedTrack &&
                                resolveVst3OutputRoutes(reopened.channels.front(),engine.instrument(0)->outputBusInfo())==
                                    std::vector<int>{-1,1},"The absent route was not preserved in a saved project");

                        const auto resize=[&](LONG mode,unsigned count,const std::vector<int> &destinations){
                            for(unsigned block=0;block<3;++block){advance();frame();}
                            auto *previous=engine.instrument(0);
                            outputControl.set(mode);
                            require(previous->setAutomationParameter(1005,.625),"Could not request the next auxiliary layout");
                            const auto timeout=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                            while((engine.instrument(0)==previous || engine.playbackUpdatePending()) &&
                                  std::chrono::steady_clock::now()<timeout){
                                advance();frame();
                                require(app.playing_ && !app.pluginFailure_,
                                        ("Auxiliary layout change stopped live MIDI: "+app.status_).c_str());
                                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                            }
                            const auto *current=engine.instrument(0);
                            require(current!=previous && current->outputBusCount()==count &&
                                    resolveVst3OutputRoutes(app.document_.channels.front(),current->outputBusInfo())==destinations,
                                    "Auxiliary layout did not restore the saved destinations by identity");
                        };
                        resize(2,4,{-1,2,1,-1}); // Restore the removed port and add an unassigned port.
                        resize(0,3,initialRoutes);
#endif
                    }else if(reorder){
                        require(app.document_.channels[0].pluginOutputRoutes==std::vector<int>{-1,2,1},
                                "VST3 output destinations did not follow their names");
                        for(unsigned block=0;block<3;++block){advance();frame();}
                        auto *grown=engine.instrument(0);
                        require(grown->setAutomationParameter(1002,.75),"Could not request the reverse output reorder");
                        const auto reverseDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                        while((engine.instrument(0)==grown || engine.playbackUpdatePending()) &&
                              std::chrono::steady_clock::now()<reverseDeadline){
                            advance();frame();
                            require(app.playing_ && !app.pluginFailure_,
                                    ("Reverse output reorder stopped live MIDI: "+app.status_).c_str());
                            std::this_thread::sleep_for(std::chrono::milliseconds(8));
                        }
                        require(engine.instrument(0)!=grown && engine.instrument(0)->latencyFrames()==oldLatency &&
                                app.document_.channels[0].pluginOutputRoutes==initialRoutes,
                                "Reverse reorder did not restore the original port destinations");
                    }
                    // With no held note the input fixture emits 0.275. Require
                    // the voice contribution through the quiescent and fade frames.
                    const auto heldMinimum=lowest;
                    require(engine.latencyFrames()==expectedLatency &&
                            engine.pluginInputParameterEpoch(0)==inputEpoch && app.midiAudioEpoch_==midiEpoch &&
                            app.midiPerformance_.voices()==1 && heldMinimum>.285f,
                            ("Same-track held note, input identity or PDC was lost; lowest="+std::to_string(lowest)).c_str());
                    const auto held=heard(lastSample);
                    send(0xbb,64,0);
                    for(unsigned block=0;block<6;++block){advance();frame();}
                    require(!app.midiPerformance_.voices() && engine.midiInputTiming().dispatched==5 &&
                            std::abs(held-heard(lastSample))>.005f && app.midiAudioEpoch_==midiEpoch,
                            "Pedal up did not release preserved same-track audition");
                    std::cout<<"PASS same-track MIDI pedal across VST3 delay growth, isolated="
                             <<!nativeRestart<<" reorder="<<reorder<<" resized="<<resizePorts<<" minPCM="<<heldMinimum
                             <<" held="<<held<<" released="<<heard(lastSample)<<'\n';
                    app.stop();
                    app.replaceMidiInput(nullptr);
                    app.midiControlInput_=previousMidiControls;
                    app.midiInputHistory_.clear();
                }
                if(nativeRestart){
                    app.document_=original;
                    app.document_.bpm=120;
                    app.preparedDocument_.reset();
                    app.seekBeat_=0;
                    auto &notes=app.document_.patterns[0].notes;
                    auto chord=notes.front();
                    chord.start=Beat(1,4);chord.duration=Beat(1);
                    notes.clear();
                    for(unsigned i=0;i<129;++i){
                        chord.id=newId();
                        notes.push_back(chord);
                    }
                    Channel unaffected;
                    unaffected.id=newId();
                    unaffected.mixer=1;
                    app.document_.channels.push_back(unaffected);
                    chord.id=newId();chord.channelId=unaffected.id;chord.start=Beat(1,2);
                    notes.push_back(chord);
                    const auto authored=app.document_.patterns;
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    app.document_.channels[0].pluginState=capturePluginState(*seed);
                    app.play();
                    auto *old=app.engine_.instrument(0);
                    require(app.playing_ && old,"Over-capacity restart fixture did not start");
                    require(old->setAutomationParameter(1005,.875),"Could not request fixture rebuild");
                    for(unsigned block=0;block<8 && !app.engine_.sourceReadyForRestartCapture(0);++block){
                        processRestartAudio(512);
                        if(!app.engine_.sourceReadyForRestartCapture(0))frame();
                    }
                    require(app.engine_.sourceReadyForRestartCapture(0) && app.engine_.position()<6000,
                            "Replacement fixture did not quiesce before the chord");
                    while(app.engine_.position()<12000)
                        processRestartAudio(unsigned(std::min<std::uint64_t>(512,12000-app.engine_.position())));
                    frame();
                    require(app.engine_.hasUnappliedPlaybackUpdate(),"Over-capacity fixture did not queue a rebuild");
                    processRestartAudio(512);
                    require(app.engine_.instrument(1)->logicalVoices()==1,
                            "Rejected restart duplicated the unaffected track's boundary note");
                    frame();
                    require(!app.playing_ && !app.preparedDocument_ && !app.engine_.instrument(0) &&
                            app.document_.patterns==authored &&
                            app.status_=="Plugin rebuild could not restore playback. Press Play to retry.",
                            "Rejected restart did not preserve edits or clear the failed graph");
                    app.setPlaybackCursor(0);
                    app.play();
                    require(app.playing_ && app.engine_.instrument(0),"Could not retry after rejected restart");
                    app.stop();
                }
                for(const bool expand:{false,true}){
                    app.midiInputHistory_.clear();
                    app.document_=expected;app.preparedDocument_.reset();app.seekBeat_=0;
                    const auto file=pathToUtf8(std::filesystem::absolute(fixture));
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    app.document_.mixer[0].effects.push_back({newId(),file,capturePluginState(*seed),0,true,{{1,3,false}}});
                    seed->setParameter(1002,expand?.75:.25);
                    const auto donorId=newId();
                    app.document_.mixer[0].effects.push_back({donorId,file,capturePluginState(*seed),0,true,{{expand?1u:2u,3,false}}});
                    app.document_.automation.push_back({newId(),donorId,"plugin:1011",true,false,
                        {{newId(),Beat{},.1},{newId(),Beat(1,4),.7}}});
                    const auto notes=app.document_.patterns;
                    app.play();
                    require(app.playing_,"Master Insert fixture did not start");
                    const auto generation=app.engine_.playbackGeneration();
                    auto latency=app.engine_.latencyFrames();
                    const auto bridge=nativeRestart?0u:512u;
                    const auto restart=[&](std::size_t slot,double value,std::uint32_t frames){
                        auto *old=app.engine_.effect(0,slot);
                        require(old && old->setAutomationParameter(1002,value),"Master Insert rejected latency change");
                        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                        while(app.engine_.effect(0,slot)==old && std::chrono::steady_clock::now()<deadline){
                            const auto position=app.engine_.position();
                            processRestartAudio(512);frame();
                            require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==position+512 &&
                                    app.engine_.playbackGeneration()==generation &&
                                    (app.engine_.latencyFrames()==latency || (expand && app.engine_.latencyFrames()+64==latency)),
                                    ("Master Insert interrupted playback: "+app.status_).c_str());
                            std::this_thread::sleep_for(std::chrono::milliseconds(12));
                        }
                        require(app.engine_.effect(0,slot)!=old &&
                                app.engine_.effect(0,slot)->latencyFrames()==frames+bridge,
                                "Master Insert did not adopt the requested latency");
                    };
                    if(!expand)restart(1,.75,64);
                    else latency+=64;
                    restart(0,.25,128);
                    require(!app.pluginRestartRecoveries_ && app.document_.patterns==notes &&
                            app.document_.mixer[0].effects[0].inputRoutes==std::vector<PluginInputRoute>{{2,3,false}} &&
                            app.document_.mixer[0].effects[1].inputRoutes==std::vector<PluginInputRoute>{{1,3,false}},
                            "Master Insert lost sidechain identity");
                    const auto fileSaved=output/(expand?"after-online-master-insert-budget-growth.cwv":"after-online-master-insert-transfer.cwv");
                    app.saveTo(fileSaved);
                    auto reference=std::make_unique<AudioEngine>();
                    reference->prepare(loadProject(fileSaved),base,48000,true,app.pluginWorkerExecutable(),512);
                    require(app.engine_.latencyFrames()==latency && reference->latencyFrames()==latency &&
                            app.engine_.eqInputLatencyFrames(0)==reference->eqInputLatencyFrames(0) &&
                            reference->effectInputLatencyFrames(0,1)==app.engine_.effectInputLatencyFrames(0,1),
                            "Master Insert changed total delay or lost downstream alignment");
                    std::array<float,1024> expectedAudio{};
                    while(reference->position()<app.engine_.position())reference->process(expectedAudio.data(),512);
                    double peak=0;
                    for(unsigned block=0;block<8;++block){
                        processRestartAudio(512);frame();reference->process(expectedAudio.data(),512);
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==reference->position(),
                                "Master Insert comparison lost alignment");
                        if(block<4)continue;
                        for(std::size_t i=0;i<audio.size();++i){
                            peak=std::max(peak,std::abs(double(expectedAudio[i])));
                            require(std::abs(audio[i]-expectedAudio[i])<1e-6f,"Master Insert audio differs from rebuilt reference");
                        }
                    }
                    require(peak>1e-4 && !reference->takePluginProcessingError(),"Master Insert comparison did not exercise audio");
                    reference->stopProcessing();
                    app.stop();
                }
                for(const unsigned layout:{0u,1u,2u,3u,4u,5u,6u,7u}){
                    const bool rapidRepeat=layout==7;
                    const bool reorder=layout==1, addPort=layout==2, shorter=layout==3 || rapidRepeat,
                               growth=layout>=4 && !rapidRepeat, middle=layout==5, expandBudget=layout==6;
                    app.midiInputHistory_.clear();
                    app.document_=expected;
                    app.preparedDocument_.reset();
                    app.seekBeat_=0;
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,shorter?.25:.75); // Start at the selected stable latency.
                    if(addPort)seed->setParameter(1005,.25);
                    const auto initialState=capturePluginState(*seed);
                    app.document_.mixer[2].effects.push_back({
                        newId(),pathToUtf8(std::filesystem::absolute(fixture)),initialState,0,true,addPort?std::vector<PluginInputRoute>{}:std::vector<PluginInputRoute>{{shorter?2u:1u,3,false}}});
                    if(middle){
                        const auto file=pathToUtf8(std::filesystem::absolute(fixture));
                        const auto downstream=newId();
                        app.document_.mixer[2].effects.push_back({downstream,file,initialState,0,true,{{1,3,false}}});
                        app.document_.automation.push_back({newId(),downstream,"plugin:1011",true,false,
                            {{newId(),Beat{},.1},{newId(),Beat(1,8),.35},{newId(),Beat(1,4),.7}}});
                        app.document_.mixer[3].effects.push_back({newId(),file,initialState,0,true,{}});
                    }
                    if(expandBudget){
                        app.document_.mixer[0].effects.push_back({newId(),pathToUtf8(std::filesystem::absolute(fixture)),
                            initialState,0,true,{{1,3,false}}});
                    }else if(growth){
                        seed->setParameter(1002,.25);
                        app.document_.mixer[3].effects.push_back({newId(),
                            pathToUtf8(std::filesystem::absolute(fixture)),capturePluginState(*seed),0,true,{}});
                    }
                    const auto before=app.document_;
                    app.play();
                    require(app.playing_,"Online Insert restart fixture did not start");
                    const auto generation=app.engine_.playbackGeneration();
                    const auto latency=app.engine_.latencyFrames();
                    auto *oldInsert=app.engine_.effect(2,0);
                    require(oldInsert && (!addPort || oldInsert->inputBusCount()==1) &&
                            oldInsert->setAutomationParameter(shorter || growth?1002:1005,growth?.25:shorter?.75:reorder?.875:.625),
                            "Insert did not accept the rescan command");
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    bool saveBlocked=false;
                    while(app.engine_.effect(2,0)==oldInsert && std::chrono::steady_clock::now()<deadline){
                        const auto position=app.engine_.position();
                        processRestartAudio(512);
                        frame();
                        require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==position+512 &&
                                app.engine_.playbackGeneration()==generation &&
                                (app.engine_.latencyFrames()==latency || (expandBudget && app.engine_.latencyFrames()==latency+64)),
                                ("Compatible Insert rescan interrupted playback: "+app.status_).c_str());
                        if(app.quiescingPluginRestart_ && !saveBlocked){
                            try{app.capturePluginStates();}
                            catch(const std::runtime_error &e){
                                saveBlocked=std::string_view(e.what()).find("Retry saving after the restart")!=std::string_view::npos;
                            }
                            require(saveBlocked,"Capture accepted state while the Insert restart was pending");
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(saveBlocked && app.engine_.effect(2,0)!=oldInsert && !app.pluginRestartRecoveries_,
                            ("Compatible Insert did not complete the online handoff: "+app.status_).c_str());
                    auto updated=before;
                    updated.mixer[2].effects[0].state=app.document_.mixer[2].effects[0].state;
                    if(reorder || shorter || growth)updated.mixer[2].effects[0].inputRoutes[0].input=shorter?1u:2u;
                    require(updated.mixer[2].effects[0].state!=initialState && app.document_==updated &&
                            app.preparedDocument_ && *app.preparedDocument_==updated,
                            "Online Insert rescan failed to commit the new state or changed musical data");
                    const auto save=output/(rapidRepeat?"after-online-insert-rapid-shorter.cwv":expandBudget?"after-online-insert-global-growth.cwv":middle?"after-online-middle-insert-growth.cwv":growth?"after-online-insert-growth.cwv":shorter?"after-online-insert-shorter.cwv":reorder?"after-online-insert-reorder.cwv":addPort?"after-online-insert-new-sidechain.cwv":"after-online-insert-restart.cwv");
                    app.saveTo(save);
                    const auto reopened=loadProject(save);
                    auto savedInsert=makePlugin(fixture,48000,0,reopened.mixer[2].effects[0].state);
                    const auto parameters=savedInsert->parameters();
                    const auto result=std::ranges::find_if(parameters,[&](const auto &p){return p.id==(shorter || growth?1002u:1005u);});
                    require(result!=parameters.end() && std::abs(result->value-(growth?.25:shorter?.75:reorder?.5:.375))<1e-9 &&
                            reopened.mixer[2].effects[0].inputRoutes==updated.mixer[2].effects[0].inputRoutes &&
                            reopened.patterns==before.patterns && app.playing_,
                            "Online Insert result did not survive saving and loading");
                    if(shorter || growth){
                        const auto bridge=nativeRestart?0u:512u;
                        require(app.engine_.effect(2,0)->latencyFrames()==(growth?128:64)+bridge &&
                                app.engine_.latencyFrames()==latency+(expandBudget?64u:0u),"Insert did not adopt its compensation budget");
                        auto reference=std::make_unique<AudioEngine>();
                        reference->prepare(reopened,base,48000,true,app.pluginWorkerExecutable(),512);
                        if(middle)require(app.engine_.effectInputLatencyFrames(2,1)==
                                          reference->effectInputLatencyFrames(2,1),
                                          "Downstream Insert input latency did not follow the first Insert");
                        if(expandBudget)require(app.engine_.effectInputLatencyFrames(0,0)==reference->effectInputLatencyFrames(0,0) &&
                            app.engine_.eqInputLatencyFrames(3)==reference->eqInputLatencyFrames(3),
                            "Global Insert growth did not update master and parallel bus compensation");
                        const auto padding=app.engine_.latencyFrames()-reference->latencyFrames();
                        require(padding==(growth?0u:64u),"Unexpected Insert reference latency");
                        std::array<float,1024> samples{};
                        const auto start=app.engine_.position()-padding;
                        while(reference->position()<start){
                            const auto frames=std::min<std::uint64_t>(512,start-reference->position());
                            reference->process(samples.data(),std::uint32_t(frames));
                        }
                        double peak=0;
                        for(unsigned block=0;!rapidRepeat && block<8;++block){
                            processRestartAudio(512);frame();
                            reference->process(samples.data(),512);
                            require(app.playing_ && !app.pluginFailure_ &&
                                    app.engine_.position()==reference->position()+padding,"Insert comparison lost alignment");
                            if(block<4)continue;
                            for(std::size_t i=0;i<audio.size();++i){
                                peak=std::max(peak,std::abs(double(samples[i])));
                                require(std::abs(audio[i]-samples[i])<1e-6f,"Insert compensation differs from rebuilt audio");
                            }
                        }
                        require((rapidRepeat || peak>1e-4) && !reference->takePluginProcessingError(),"Insert comparison did not exercise audio");
                        reference->stopProcessing();
                        if(growth){app.stop();continue;}
                        auto *shortInsert=app.engine_.effect(2,0);
                        const auto firstCooldown=app.insertRestartReadyAt_[2][0];
                        if(rapidRepeat){
                            const auto warmed=app.insertRestartRecoveredAt_[2][0]+std::max(256u,app.engine_.latencyFrames());
                            while(app.engine_.position()<warmed || app.engine_.effectReplacementPending()){
                                require(app.engine_.position()+384<firstCooldown,
                                        "Rapid Insert rescan fixture missed the warm cooldown window");
                                processRestartAudio(128);frame();
                                std::this_thread::sleep_for(std::chrono::milliseconds(4));
                            }
                        }
                        require(shortInsert->setAutomationParameter(1002,.25),"Insert did not accept the return to its original latency");
                        const auto returnDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                        const auto retryFrames=rapidRepeat?128u:512u;
                        bool requestedDuringCooldown=false;
                        while(app.engine_.effect(2,0)==shortInsert && std::chrono::steady_clock::now()<returnDeadline){
                            const auto position=app.engine_.position();
                            processRestartAudio(retryFrames);frame();
                            if((app.quiescingPluginRestart_.effects[2]&1u) && app.engine_.position()<firstCooldown)
                                requestedDuringCooldown=true;
                            require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==position+retryFrames &&
                                    app.engine_.playbackGeneration()==generation &&
                                (app.engine_.latencyFrames()==latency || (expandBudget && app.engine_.latencyFrames()==latency+64)),
                                    ("Second Insert latency change interrupted playback: "+app.status_).c_str());
                            std::this_thread::sleep_for(std::chrono::milliseconds(rapidRepeat?4:12));
                        }
                        require(!rapidRepeat || requestedDuringCooldown,"Second Insert restart was not requested during cooldown");
                        require(app.engine_.effect(2,0)!=shortInsert && !app.pluginRestartRecoveries_ &&
                                app.engine_.effect(2,0)->latencyFrames()==128+bridge &&
                                app.document_.mixer[2].effects[0].inputRoutes==std::vector<PluginInputRoute>{{2,3,false}},
                                "Second Insert restart did not restore the original latency and sidechain");
                        const auto returned=output/(rapidRepeat?"after-online-insert-rapid-return.cwv":"after-online-insert-restored-latency.cwv");
                        app.saveTo(returned);
                        reference->prepare(loadProject(returned),base,48000,true,app.pluginWorkerExecutable(),512);
                        require(reference->latencyFrames()==latency,"Returned latency retained excess compensation");
                        while(reference->position()<app.engine_.position()){
                            const auto remaining=app.engine_.position()-reference->position();
                            reference->process(samples.data(),std::uint32_t(std::min<std::uint64_t>(512,remaining)));
                        }
                        for(unsigned block=0;block<8;++block){
                            processRestartAudio(512);frame();reference->process(samples.data(),512);
                            require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==reference->position(),
                                    "Returned Insert latency comparison lost alignment");
                            if(block<4)continue;
                            for(std::size_t i=0;i<audio.size();++i)
                                require(std::abs(audio[i]-samples[i])<1e-6f,"Returned Insert retained the former wet delay");
                        }
                        require(!reference->takePluginProcessingError(),"Returned Insert reference failed");
                        reference->stopProcessing();
                    }
                    if(reorder){
                        const auto ports=app.engine_.effect(2,0)->inputBusInfo();
                        const auto outputs=app.engine_.effect(2,0)->outputBusInfo();
                        require(outputs.size()==3 && outputs[1].name=="Second output" &&
                                outputs[2].name=="Auxiliary output","Online Insert did not adopt reordered outputs");
                        require(ports.size()==3 && ports[1].main && ports[2].name=="Sidechain" && !ports[2].main,
                                "Online Insert did not adopt the reordered sidechain");
                    }
                    if(reorder || addPort){
                        require(!addPort || isPluginAuxiliaryInput(app.engine_.effect(2,0)->inputBusInfo(),1),
                                "Online Insert did not expose the new sidechain");
                        app.setEffectInputRoutes(2,0,addPort?std::vector<PluginInputRoute>{{1,3,false}}:std::vector<PluginInputRoute>{});
                        const auto routeDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
                        while((app.playbackCompileTicket_ || app.engine_.playbackUpdatePending()) &&
                              std::chrono::steady_clock::now()<routeDeadline){
                            processRestartAudio(512);frame();
                            std::this_thread::sleep_for(std::chrono::milliseconds(12));
                        }
                        require(app.playing_ && !app.pluginFailure_ && !app.playbackCompileTicket_ &&
                                !app.engine_.playbackUpdatePending() && app.engine_.playbackGeneration()==generation,
                                "Online Insert left the new sidechain uneditable during playback");
                    }
                    app.stop();
                }
                for(const bool addSend:{true,false})for(const bool publishFirst:{false,true}){
                    app.midiInputHistory_.clear();
                    app.document_=expected;app.preparedDocument_.reset();app.seekBeat_=0;
                    auto &effects=app.document_.mixer[2].effects;
                    effects.push_back({newId(),pathToUtf8(std::filesystem::absolute(fixture)),{},0,true,{}});
                    if(!addSend)effects[0].inputRoutes={{1,3,false}};
                    const auto beforeSendEdit=app.document_;
                    const auto notes=app.document_.patterns;
                    app.play();require(app.playing_,"Sidechain restart fixture did not start");
                    const auto sidechainDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    bool observed=false;
                    while(!observed && std::chrono::steady_clock::now()<sidechainDeadline){
                        processRestartAudio(512);
                        app.engine_.mainThreadTick();
                        const auto pending=app.engine_.observePluginRestartRequests();
                        require(!pending.sources,"Sidechain fixture restarted the instrument");
                        observed=(pending.effects[2]&1u)!=0;
                        if(!observed)std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    require(observed,"No restart notification from the effect");
                    const auto cursor=app.engine_.position();
                    app.setEffectInputRoutes(2,0,addSend?std::vector<PluginInputRoute>{{1,3,false}}:
                                                         std::vector<PluginInputRoute>{});
                    require(app.playing_ && app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending(),
                            "Sidechain editor did not stage a route-only update");
                    if(publishFirst){
                        const auto publishDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                        while(app.playbackCompileTicket_ && std::chrono::steady_clock::now()<publishDeadline){
                            app.pollPlaybackCompilation();
                            if(app.playbackCompileTicket_)std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        }
                        require(!app.playbackCompileTicket_ && app.engine_.hasUnappliedPlaybackUpdate() &&
                                app.queuedPluginRoutesOnly_ && app.engine_.position()==cursor,
                                "Sidechain edit did not reach the audio queue before restart");
                    }
                    frame();
                    require(app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==1 &&
                            app.engine_.position()==cursor && app.document_.patterns==notes,
                            ("Sidechain restart did not preserve transport or notes: "+app.status_).c_str());
                    const auto ports=app.engine_.effect(2,0)->inputBusInfo();
                    const auto &saved=app.document_.mixer[2].effects[0];
                    require(ports.size()==3 && ports[1].main && !ports[2].main &&
                            saved.inputRoutes==(addSend?std::vector<PluginInputRoute>{{2,3,false}}:
                                                        std::vector<PluginInputRoute>{}),
                            "Sidechain draft attached to the wrong port or restored a removed send");
                    const auto rebuilt=app.document_;
                    const auto sidechainSave=output/(addSend?"after-sidechain-add.cwv":"after-sidechain-remove.cwv");
                    app.saveTo(sidechainSave);
                    require(loadProject(sidechainSave)==rebuilt,"Rebuilt sidechain did not survive save and reopen");
                    app.restoreHistory(false);
                    require(app.document_==beforeSendEdit,"Undo restored a send against the wrong effect state");
                    app.play();
                    const auto oldPorts=app.engine_.effect(2,0)->inputBusInfo();
                    require(app.playing_ && oldPorts.size()==3 && !oldPorts[1].main &&
                            oldPorts[1].name=="Sidechain","Undo prepared a different input layout");
                    app.restoreHistory(true);
                    require(app.document_==rebuilt,"Redo lost the migrated sidechain or its effect state");
                    app.play();
                    const auto newPorts=app.engine_.effect(2,0)->inputBusInfo();
                    require(app.playing_ && newPorts.size()==3 && newPorts[1].main && !newPorts[2].main &&
                            newPorts[2].name=="Sidechain","Redo did not prepare the migrated input layout");
                    app.stop();
                }
            }
            if (layoutRestart) {
                auto loadLegacyGraph=[&]{
                    app.midiInputHistory_.clear();
                    app.document_=original;app.preparedDocument_.reset();app.seekBeat_=0;
                    auto &legacy=app.document_.channels[0];
                    legacy.pluginOutputIds.clear();legacy.pluginOutputRoutes={-1,2};
                    app.document_.mixer[3].effects.clear();app.document_.mixer[3].muted=false;
                };
                loadLegacyGraph();
                app.play();require(app.playing_,"Legacy destination edit fixture did not start");
                const auto beforeDestination=app.document_;
                app.document_.channels[0].pluginOutputRoutes[1]=3;
                if(nativeRestart){
                    app.changed(beforeDestination);
                    require(app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending(),
                            "Destination fixture did not stage a real compiler ticket");
                }
                app.pluginStateUnsaved_=true;
                const auto stagedDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                std::uint64_t rebuiltAt=0;
                while(app.playing_ && app.pluginRestartRecoveries_==0 && std::chrono::steady_clock::now()<stagedDeadline){
                    processRestartAudio(512);
                    const auto before=app.engine_.position();
                    frame();
                    if(app.pluginRestartRecoveries_){
                        rebuiltAt=before;
                        require(app.engine_.position()==before,"Destination rebuild moved the sample position");
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(12));
                }
                const auto &routes=app.document_.channels[0];
                require(app.playing_ && !app.pluginFailure_ && app.preparedDocument_ && rebuiltAt>0 &&
                        app.pluginRestartRecoveries_==1 && !app.playbackCompileTicket_ &&
                        routes.pluginOutputIds==std::vector<std::uint32_t>{100,101,102} &&
                        routes.pluginOutputRoutes==std::vector<int>{-1,3,-1} &&
                        *app.preparedDocument_==app.document_,
                        ("Restart rejected the staged legacy destination or rebound its port: "+app.status_).c_str());
                const auto migrated=app.document_;
                require(app.engine_.instrument(0)->outputBusInfo().at(2).id==101,
                        "Migrated output did not move to the new ordinal");
                auto peakOverBlocks=[&]{
                    double value=0;
                    for (unsigned block=0;block<12;++block) {
                        processRestartAudio(512);frame();
                        require(app.playing_ && !app.pluginFailure_,"Migrated routing stopped playback");
                        for (float sample:audio) value=std::max(value,std::abs(double(sample)));
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    return value;
                };
                require(peakOverBlocks()>1e-5,"Migrated destination did not receive audio");
                app.document_.mixer[3].muted=true;app.engine_.updateMix(app.document_);
                require(peakOverBlocks()==0,"Audio leaked to an old or newly added destination");
                app.document_.mixer[3].muted=false;app.engine_.updateMix(app.document_);
                app.stop();
                app.saveTo(output/"after-legacy-destination-restart.cwv");
                require(loadProject(output/"after-legacy-destination-restart.cwv")==migrated,
                        "Migrated destination did not round-trip");

                for(const bool enableSeparate:{true,false}){
                    loadLegacyGraph();
                    auto &channel=app.document_.channels[0];
                    if(enableSeparate)channel.pluginOutputRoutes.clear();
                    app.play();require(app.playing_,"Output mode restart fixture did not start");
                    const auto beforeMode=app.document_;
                    channel.pluginOutputIds=enableSeparate?std::vector<std::uint32_t>{100,101}:std::vector<std::uint32_t>{};
                    channel.pluginOutputRoutes=enableSeparate?std::vector<int>{-1,3}:std::vector<int>{};
                    if(nativeRestart){
                        app.changed(beforeMode);
                        require(app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending(),
                                "Output mode fixture did not stage a compiler ticket");
                    }
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    std::uint64_t resumedAt=0;
                    while(app.playing_ && app.pluginRestartRecoveries_==0 && std::chrono::steady_clock::now()<deadline){
                        processRestartAudio(512);
                        const auto cursor=app.engine_.position();
                        frame();
                        if(app.pluginRestartRecoveries_){
                            resumedAt=cursor;
                            require(app.engine_.position()==cursor,"Output mode rebuild moved the sample position");
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    const auto &saved=app.document_.channels[0];
                    require(app.playing_ && !app.pluginFailure_ && app.pluginRestartRecoveries_==1 && resumedAt>0 &&
                            app.preparedDocument_ && *app.preparedDocument_==app.document_,
                            ("Output mode edit did not resume after restart: "+app.status_).c_str());
                    if(enableSeparate){
                        require(saved.pluginOutputIds==std::vector<std::uint32_t>{100,101,102} &&
                                saved.pluginOutputRoutes==std::vector<int>{-1,3,-1},
                                "Output mode rebuild moved the destination to another port");
                        app.document_.mixer[3].muted=true;app.engine_.updateMix(app.document_);
                        require(peakOverBlocks()==0,"Output mode rebuild leaked to a disabled port");
                        app.document_.mixer[3].muted=false;app.engine_.updateMix(app.document_);
                    }else{
                        require(saved.pluginOutputIds.empty() && saved.pluginOutputRoutes.empty(),
                                "Output mode rebuild restored a disabled route map");
                    }
                    require(peakOverBlocks()>1e-5,"Rebuilt output mode was silent");
                    app.stop();
                }

                for(const bool tempoEdited:{false,true}){
                    loadLegacyGraph();
                    const double draftBpm=tempoEdited?123.0:app.document_.bpm;
                    app.play();require(app.playing_,"Mixed draft restart fixture did not start");
                    app.document_.bpm=draftBpm;
                    app.document_.channels[0].pluginOutputRoutes[1]=3;
                    app.document_.patterns[0].notes.front().pitch=Pitch{PitchBinding::AbsoluteHz,431,{}};
                    const auto draftPatterns=app.document_.patterns;
                    const auto mixedDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    std::uint64_t stoppedAt=0;
                    while(app.playing_ && app.pluginRestartRecoveries_==0 && std::chrono::steady_clock::now()<mixedDeadline){
                        const auto start=app.engine_.position();
                        unsigned count=512;
                        while(count>256){
                            const auto target=start+count;
                            if(std::uint64_t(restartTempo.secondsAt(restartTempo.beatAt(double(target)/48000))*48000)<target)break;
                            --count;
                        }
                        require(count>256,"Mixed draft fixture could not reproduce a lossy frame conversion");
                        processRestartAudio(count);
                        stoppedAt=app.engine_.position();
                        frame();
                        std::this_thread::sleep_for(std::chrono::milliseconds(12));
                    }
                    const auto beat=restartTempo.beatAt(double(stoppedAt)/48000);
                    require(!app.playing_ && app.pluginRestartRecoveries_==0 &&
                            app.document_.patterns==draftPatterns && app.document_.bpm==draftBpm &&
                            app.document_.channels[0].pluginOutputRoutes==std::vector<int>{-1,3,-1},
                            "Mixed draft edits resumed implicitly or were lost");
                    require(app.seekBeat_==beat && (tempoEdited?!app.restartResumePoint_:
                            app.restartResumePoint_ && app.restartResumePoint_->frame==stoppedAt),
                            "Manual restart did not preserve the cursor on the rendered timeline");
                    const auto expectedFrame=tempoEdited?
                        std::uint64_t(TempoMap(app.document_).secondsAt(beat)*48000):stoppedAt;
                    app.play();
                    require(app.playing_ && app.engine_.position()==expectedFrame,
                            "Manual Play after plugin restart resumed at the wrong frame");
                    app.stop();
                }

                loadLegacyGraph();
                Channel spare;
                const auto piano=base/pathFromUtf8(spare.asset);
                const auto temporary=output/"restart-retry-piano.sf2";
                std::filesystem::copy_file(piano,temporary,std::filesystem::copy_options::overwrite_existing);
                spare.id=newId();spare.asset=pathToUtf8(std::filesystem::absolute(temporary));
                app.document_.channels.push_back(spare);
                app.play();require(app.playing_,"Missing-resource restart fixture did not start");
                // Stage a route-only draft so recovery must rebuild the graph
                // and reopen the asset, rather than swap just the instrument.
                app.document_.channels[0].pluginOutputRoutes[1]=3;
                std::filesystem::remove(temporary);
                const auto failureDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                std::uint64_t failedFrame=0;
                while(app.playing_ && std::chrono::steady_clock::now()<failureDeadline){
                    const auto start=app.engine_.position();
                    unsigned count=512;
                    while(count>256 && std::uint64_t(restartTempo.secondsAt(restartTempo.beatAt(double(start+count)/48000))*48000)==start+count)
                        --count;
                    require(count>256,"Missing-resource fixture needs a lossy beat round trip");
                    processRestartAudio(count);
                    failedFrame=app.engine_.position();
                    frame();
                    std::this_thread::sleep_for(std::chrono::milliseconds(12));
                }
                require(!app.playing_ && app.pluginRestartRecoveries_==1 && !app.preparedDocument_ &&
                        !app.engine_.instrument(0) && failedFrame>0 &&
                        app.document_.channels[0].pluginOutputIds==std::vector<std::uint32_t>{100,101,102} &&
                        app.document_.channels[0].pluginOutputRoutes==std::vector<int>{-1,3,-1},
                        "Failed rebuild did not retain migrated routing or release the stopped graph");
                std::filesystem::copy_file(piano,temporary,std::filesystem::copy_options::overwrite_existing);
                app.play();
                require(app.playing_ && app.engine_.position()==failedFrame &&
                        !app.restartResumePoint_ && peakOverBlocks()>1e-5,
                        "Retry did not start at the exact failed-rebuild frame");
                app.stop();

                loadLegacyGraph();
                const auto beforeAudition=app.document_;
                const auto auditionSave=output/"after-audition-restart.cwv";
                saveProject(beforeAudition,auditionSave);
                app.keyboardOn(440);
                require(app.auditioning_ && app.keyboardId_ && !app.playing_,"Independent keyboard audition did not start");
                const auto auditionDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                bool auditionSaveBlocked=false;
                while(app.auditioning_ && std::chrono::steady_clock::now()<auditionDeadline){
                    app.auditionEngine_.process(audio.data(),512);
                    app.auditionEngine_.mainThreadTick();
                    if(app.auditionEngine_.observePluginRestartRequests()){
                        try{app.saveTo(auditionSave);}
                        catch(const std::runtime_error &e){
                            auditionSaveBlocked=std::string_view(e.what()).find("Retry saving after the restart")!=std::string_view::npos;
                        }
                        require(auditionSaveBlocked && app.document_==beforeAudition &&
                                loadProject(auditionSave)==beforeAudition,"Save accepted an incomplete audition layout");
                    }
                    frame();
                    std::this_thread::sleep_for(std::chrono::milliseconds(12));
                }
                require(auditionSaveBlocked && !app.playing_ && !app.auditioning_ && !app.keyboardId_ &&
                        !app.auditionEngine_.instrument(0) &&
                        app.document_.channels[0].pluginOutputIds==std::vector<std::uint32_t>{100,101,102} &&
                        app.document_.channels[0].pluginOutputRoutes==std::vector<int>{-1,2,-1} &&
                        app.document_.patterns==beforeAudition.patterns,
                        "Audition restart left a held key, stale engine or incorrect routing");
                app.keyboardOn(442);
                double auditionPeak=0;
                for(unsigned block=0;block<12;++block){
                    app.auditionEngine_.process(audio.data(),512);frame();
                    require(app.auditioning_ && app.keyboardId_ && !app.playing_,"Audition restarted again after migration");
                    for(float sample:audio)auditionPeak=std::max(auditionPeak,std::abs(double(sample)));
                    std::this_thread::sleep_for(std::chrono::milliseconds(12));
                }
                require(auditionPeak>1e-5,"Fresh audition did not produce audio");
                app.keyboardOff();
                app.saveTo(auditionSave);
                require(loadProject(auditionSave)==app.document_,"Migrated audition route did not round-trip");
                app.stop();
            }
            std::cout<<"PASS "<<(nativeRestart?"native":"isolated")<<" restart: automatic state/position/PDC recovery, audible output, notes/routes/save preserved, actual repeated request bounded; rebuild gap remains\n";return 0;
        }
        if(test=="plugin-failure") {
#ifdef _WIN32
            require(app.isolatePlugins_,"Fresh Windows profile did not enable plugin isolation");
            // Preserve explicit opt-out, and reject malformed preferences.
            std::ofstream(user/"audio-settings.txt")<<"48000 256 \"\" 0";
            app.loadAudioSettings();require(!app.isolatePlugins_,"Explicit isolation opt-out ignored");
            std::ofstream(user/"audio-settings.txt")<<"48000 256 \"\" 1";
            app.loadAudioSettings();require(app.isolatePlugins_,"Isolation opt-in ignored");
            std::ofstream(user/"audio-settings.txt")<<"48000 256 \"\" 17";
            app.loadAudioSettings();require(app.isolatePlugins_,"Malformed isolation preference disabled protection");
            std::filesystem::remove(user/"audio-settings.txt");
            require(std::filesystem::is_regular_file(fixture),"Missing crash plugin fixture");
            app.document_.channels[0].kind="clap";app.document_.channels[0].asset=pathToUtf8(std::filesystem::absolute(fixture));
            app.document_.bpm=99;
            const auto original=app.document_;
            const TempoMap renderedTempo(original);
            for(const bool tempoEdited:{false,true}){
                app.document_=original;
                app.setPlaybackCursor(0);
                app.play();require(app.playing_,"Isolated playback did not start");
                if(tempoEdited)app.document_.bpm=123;
                const auto draft=app.document_;
                std::array<float,1024> audio{};
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                std::uint64_t stoppedAt=0;
                while(!app.pluginFailure_ && std::chrono::steady_clock::now()<deadline){
                    const auto start=app.engine_.position();
                    unsigned frames=128;
                    while(frames>64){
                        const auto target=start+frames;
                        if(std::uint64_t(renderedTempo.secondsAt(renderedTempo.beatAt(double(target)/48000))*48000)<target)break;
                        --frames;
                    }
                    require(frames>64,"Crash fixture could not reproduce a lossy frame conversion");
                    app.engine_.process(audio.data(),frames);
                    stoppedAt=app.engine_.position();
                    frame();
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }
                require(app.pluginFailure_ && !app.playing_ && !app.paused_ &&
                        app.status_=="Isolated plugin process exited. Playback stopped.",
                        ("Worker crash did not stop playback safely: "+app.status_).c_str());
                const auto beat=renderedTempo.beatAt(double(stoppedAt)/48000);
                require(stoppedAt>0 && app.seekBeat_==beat,"Crash recovery lost the beat from the rendered timeline");
                require(app.document_==draft,"Worker crash changed notes, plugin state or routing");
                app.saveTo(output/"after-plugin-crash.cwv");
                require(loadProject(output/"after-plugin-crash.cwv")==draft,"Project could not be recovered after plugin crash");
                // GUI must remain usable after destruction of failed plugin instances.
                app.document_.channels[0].kind="sf2";app.document_.channels[0].asset="resources/soundfonts/UprightPianoKW-small.sf2";
                frame();require(!app.nativeMidiFailure_,"Changing source misclassified a previous plugin crash");textPoint(localized("Reload plugins",language));
                const auto expectedFrame=tempoEdited?std::uint64_t(TempoMap(draft).secondsAt(beat)*48000):stoppedAt;
                app.reloadPlugins();
                require(app.playing_ && !app.pluginFailure_ && app.engine_.position()==expectedFrame,
                        "Reload after a crash did not resume at the expected frame");
                app.engine_.process(audio.data(),512);
                require(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-6f;}),
                        "Built-in playback unavailable after plugin crash");
                app.stop();
            }
            shot("plugin-failure-recovered");
            std::cout<<"PASS worker crash: app survives, project preserved/saved, built-in playback recovered\n";
            return 0;
#else
            throw std::runtime_error("Isolated plugin runtime not available on this platform");
#endif
        }
        if(test == "performance" || test == "performance-unique" || test == "performance-1080p" || test == "performance-window") {
            if(test=="performance-1080p" || test=="performance-window"){width=1920;height=1080;frame();}
            auto &notes=app.document_.patterns[0].notes;notes.clear();notes.reserve(100000);
            for(int i=0;i<100000;++i) {
                Note note;note.id="benchmark-"+std::to_string(i);note.channelId=app.document_.channels[0].id;
                note.start=Beat::fromDouble(i<5000?(i%100)*.09:100.+(i-5000)*.02);
                note.duration=Beat::fromDouble(.08);
                const double key=test!="performance"?60.+((i/100)%50)*.3:60.+i%16;
                note.pitch={PitchBinding::AbsoluteHz,440*std::exp2((key-69)/12.),{}};
                notes.push_back(std::move(note));
            }
            const auto original=notes;
            app.playlistWin_.open=false;app.showPianoRoll();frame();frame();
            std::vector<double> idle,zoom,raster;
            auto measure=[&](auto action){auto start=std::chrono::steady_clock::now();action();return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();};
            for(int i=0;i<40;++i)idle.push_back(measure([&]{frame();}));
            for(int i=0;i<40;++i){gui::Input input;input.mouse={app.rollDropRect_.x+150,app.rollDropRect_.y+150};input.mods=gui::ModAlt;input.wheel.y=i%2?-1:1;zoom.push_back(measure([&]{frame(input);}));}
            surface.resize(int(width),int(height));
            for(int i=0;i<10;++i)raster.push_back(measure([&]{rasterizer.render(surface,gui.drawOrder(),1,gui.theme().desktop);}));
            auto stats=[](std::vector<double> values){std::sort(values.begin(),values.end());return nlohmann::json{{"p50Ms",values[values.size()/2]},{"p95Ms",values[std::size_t((values.size()-1)*.95)]},{"maxMs",values.back()}};};
            require(notes==original,"Performance navigation changed notes");
            nlohmann::json report={{"notes",notes.size()},{"visibleScenarioNotes",5000},{"width",width},{"height",height},{"idleUi",stats(idle)},{"zoomUi",stats(zoom)},{"raster",stats(raster)},{"targetP95Ms",16.7},{"noteDataPreserved",true}};
            {
                const auto area=app.rollDropRect_;const float lane=std::clamp(area.h*.2f,48.f,90.f),height=std::max(16.f,area.h-22-lane-4),half=std::clamp(height/(app.highMidi_-app.lowMidi_)*.45f,4.f,10.f);
                std::size_t visible=0,candidates=0;
                for(const auto &note:notes){const float left=area.x+70+float(note.start.value()-app.firstBeat_)*app.beatWidth_,right=area.x+70+float(note.start.value()+note.duration.value()-app.firstBeat_)*app.beatWidth_;if(right<area.x+70 || left>area.right())continue;++candidates;const double key=69+12*std::log2(note.pitch.hz(app.document_.referenceHz)/app.document_.referenceHz);const float y=area.y+22+float((app.highMidi_-key)/(app.highMidi_-app.lowMidi_))*height;if(y>=area.y+22-half && y<=area.y+22+height+half)++visible;}
                report["visibleNotes"]=visible;report["timeCandidates"]=candidates;report["rollViewport"]={area.x+70,area.y+22,area.w-70,height};
            }
            report["uiTargetMet"]=report["idleUi"]["p95Ms"].get<double>()<=16.7 && report["zoomUi"]["p95Ms"].get<double>()<=16.7;
            report["scenario"]=test!="performance"?"5000 distinct time/pitch positions":"dense overlapping repeated positions";
            std::vector<double> frames;
            for(int i=0;i<20;++i)frames.push_back(measure([&]{
                gui::Input input;input.mouse={app.rollDropRect_.x+150,app.rollDropRect_.y+150};input.mods=gui::ModAlt;input.wheel.y=i%2?-1:1;
                frame(input);rasterizer.render(surface,gui.drawOrder(),1,gui.theme().desktop);
            }));
            require(notes==original,"End-to-end navigation changed notes");
            report["zoomFrame"]=stats(frames);
            report["frameTargetMet"]=report["zoomFrame"]["p95Ms"].get<double>()<=16.7;
            // Match the application's changed-frame path through contentHash.
            // SDL upload/presentation is intentionally not claimed by this
            // device-free benchmark; keep the older raster-only series apart.
            std::vector<double> applicationCpuFrames,hashTimes;
            std::uint64_t consumedHash=0;
            for(int i=0;i<20;++i)applicationCpuFrames.push_back(measure([&]{
                gui::Input input;input.mouse={app.rollDropRect_.x+150,app.rollDropRect_.y+150};input.mods=gui::ModAlt;input.wheel.y=i%2?-1:1;
                frame(input);
                hashTimes.push_back(measure([&]{consumedHash^=gui.contentHash();}));
                rasterizer.render(surface,gui.drawOrder(),1,gui.theme().desktop);
            }));
            require(notes==original,"Hash-inclusive navigation changed notes");
            report["contentHash"]=stats(hashTimes);
            report["contentHashChecksum"]=consumedHash;
            report["applicationCpuFrame"]=stats(applicationCpuFrames);
            report["applicationCpuTargetMet"]=report["applicationCpuFrame"]["p95Ms"].get<double>()<=16.7;
            report["timingScope"]={{"zoomFrame","UI build + clear + CPU raster"},{"applicationCpuFrame","UI build + content hash + clear + CPU raster"},{"includesSdlPresentation",false}};
            if(test=="performance-window"){
                // Opt-in: a visible window and OS compositor are required.
                // Ordinary CTest GUI cases remain device/window independent.
                struct Video {Video(){if(!SDL_InitSubSystem(SDL_INIT_VIDEO))throw std::runtime_error(SDL_GetError());}~Video(){SDL_QuitSubSystem(SDL_INIT_VIDEO);}} video;
                std::unique_ptr<SDL_Window,decltype(&SDL_DestroyWindow)> window(SDL_CreateWindow("Centweave - large project frame probe",1920,1080,SDL_WINDOW_HIGH_PIXEL_DENSITY),SDL_DestroyWindow);
                require(bool(window),"SDL performance window unavailable");
                WindowPresenter presenter(window.get(),!texturePresent);
                int ww=0,wh=0,pw=0,ph=0;
                SDL_GetWindowSize(window.get(),&ww,&wh);SDL_GetWindowSizeInPixels(window.get(),&pw,&ph);
                require(ww>0 && wh>0 && pw>0 && ph>0,"Invalid native probe viewport");
                const gui::Viewport viewport(pw,ph,float(ww),float(wh),SDL_GetWindowDisplayScale(window.get()));
                const auto oldWidth=width,oldHeight=height;width=viewport.width();height=viewport.height();surface.resize(pw,ph);
                std::vector<double> complete,uploads;
                unsigned rendered=0;
                bool readbackVerified=false;
                std::uint64_t presentedHash=0;
                auto windowFrame=[&]{
                    SDL_Event event;while(SDL_PollEvent(&event))require(event.type!=SDL_EVENT_QUIT && event.type!=SDL_EVENT_WINDOW_CLOSE_REQUESTED,"Window benchmark cancelled");
                    int currentW=0,currentH=0;SDL_GetWindowSizeInPixels(window.get(),&currentW,&currentH);
                    require(currentW==pw && currentH==ph,"Window benchmark resized during measurement");
                    gui::Input input;input.mouse={app.rollDropRect_.x+150,app.rollDropRect_.y+150};input.mods=gui::ModAlt;input.wheel.y=rendered++%2?-1:1;
                    frame(input);const auto hash=gui.contentHash();consumedHash^=hash;
                    require(!rendered || hash!=presentedHash,"Native zoom did not change the presented frame");presentedHash=hash;
                    rasterizer.render(surface,gui.drawOrder(),viewport.scale,gui.theme().desktop);
                    uploads.push_back(measure([&]{presenter.present(surface,!readbackVerified);}));readbackVerified=true;
                };
                for(unsigned i=0;i<10;++i)windowFrame();uploads.clear();
                for(unsigned i=0;i<120;++i)complete.push_back(measure(windowFrame));
                const auto area=app.rollDropRect_;const float lane=std::clamp(area.h*.2f,48.f,90.f),rh=std::max(16.f,area.h-22-lane-4),half=std::clamp(rh/(app.highMidi_-app.lowMidi_)*.45f,4.f,10.f);
                std::size_t visible=0;
                for(const auto &note:notes){const float left=area.x+70+float(note.start.value()-app.firstBeat_)*app.beatWidth_,right=area.x+70+float(note.start.value()+note.duration.value()-app.firstBeat_)*app.beatWidth_;if(right<area.x+70 || left>area.right())continue;const double key=69+12*std::log2(note.pitch.hz(app.document_.referenceHz)/app.document_.referenceHz);const float y=area.y+22+float((app.highMidi_-key)/(app.highMidi_-app.lowMidi_))*rh;if(y>=area.y+22-half && y<=area.y+22+rh+half)++visible;}
                report["windowFrame"]=stats(complete);report["windowUploadPresent"]=stats(uploads);
                report["windowHashChecksum"]=consumedHash;
                report["windowPresentation"]={{"backend",presenter.backend()},{"fallbacks",presenter.fallbacks()},{"readbackVerified",readbackVerified}};
                report["windowProbe"]={{"samples",complete.size()},{"warmup",10},{"visibleNotes",visible},{"totalNotes",notes.size()},{"pixelWidth",pw},{"pixelHeight",ph},{"logicalWidth",width},{"logicalHeight",height},{"scale",viewport.scale},{"videoDriver",SDL_GetCurrentVideoDriver()},{"input","synthetic Alt+wheel; native OS queue drained"},{"audioDeviceEnabled",false}};
                report["windowFrameTargetMet"]=visible==5000 && report["windowFrame"]["p95Ms"].get<double>()<=16.7;
                report["timingScope"]["windowFrame"]="OS queue drain + synthetic zoom + UI + hash + CPU raster + SDL blit/update (shared application presenter)";
                report["timingScope"]["includesSdlPresentation"]=true;
                require(notes==original,"Native-window navigation changed notes");
                width=oldWidth;height=oldHeight;frame();surface.resize(int(width),int(height));
            }
            nlohmann::json layers=nlohmann::json::array();
            for(const auto *list:gui.drawOrder()) {
                std::vector<double> timings;
                for(int i=0;i<10;++i)timings.push_back(measure([&]{gui::Renderer renderer(surface);renderer.render(*list);}));
                auto layer=stats(timings);layer["commands"]=list->commands().size();
                const auto &label=list->textData();std::size_t bytes=std::min<std::size_t>(80,label.size());
                while(bytes && bytes<label.size() && (static_cast<unsigned char>(label[bytes])&0xc0)==0x80)--bytes;
                layer["textPrefix"]=label.substr(0,bytes);layers.push_back(layer);
            }
            report["layerRaster"]=layers;
            // Profile independent non-text primitives without per-command clock
            // calls in the production renderer. Preserve each command's clip.
            nlohmann::json primitives=nlohmann::json::array();
            for(const auto type:{gui::DrawCmd::Fill,gui::DrawCmd::Gradient,gui::DrawCmd::RoundFill,gui::DrawCmd::RoundGradient,gui::DrawCmd::RoundStroke,gui::DrawCmd::Circle}){
                gui::DrawList grouped;
                for(const auto *list:gui.drawOrder())for(const auto &command:list->commands())if(command.type==type)grouped.insertAt(grouped.mark(),command);
                std::vector<double> timings;
                for(unsigned i=0;i<8;++i)timings.push_back(measure([&]{gui::Renderer renderer(surface);renderer.render(grouped);}));
                auto row=stats(timings);row["type"]=int(type);row["commands"]=grouped.commands().size();primitives.push_back(row);
            }
            report["primitiveRaster"]=primitives;
            std::vector<double> combined,uncombined;std::vector<std::uint32_t> referencePixels;
            for(unsigned i=0;i<16;++i){
                const bool combine=(i%4==1 || i%4==2);
                (combine?combined:uncombined).push_back(measure([&]{gui::Renderer renderer(surface,combine);renderer.clear(gui.theme().desktop);for(const auto *list:gui.drawOrder())renderer.render(*list);}));
                if(i==0)referencePixels=surface.pixels;else require(surface.pixels==referencePixels,"Combined primitives changed full-frame pixels");
            }
            report["previewGeometryCache"]={{"builds",app.rackPreviewGeometry_.builds()},{"hits",app.rackPreviewGeometry_.hits()}};
            report["rasterWorkers"]=rasterizer.render(surface,gui.drawOrder(),1,gui.theme().desktop);
            report["previewOverviewBuilds"]=app.rackPreviewGeometry_.overviewBuilds();
            report["previewOverviewHits"]=app.rackPreviewGeometry_.overviewHits();
            report["primitiveOptimizations"]={{"optimized",stats(combined)},{"reference",stats(uncombined)},{"pixelsIdentical",true}};
            // Compare final pixels with the unoptimized reference, including
            // fractional DPI. No visible preview may be lost by occlusion.
            for(float scale : {1.f,1.5f,2.f}) {
                std::size_t culledCommands=0,referenceCommands=0;
                auto pixels=[&](bool cull,bool optimized=true) {
                    app.previewCulling_=cull;frame();frame();
                    surface.resize(int(width*scale),int(height*scale));
                    gui::Renderer renderer(surface,optimized);renderer.clear(gui.theme().desktop);
                    std::size_t commands=0;
                    for(const auto *list:gui.drawOrder())commands+=list->commands().size();if(cull && optimized)rasterizer.render(surface,gui.drawOrder(),scale,gui.theme().desktop);else for(const auto *list:gui.drawOrder())renderer.render(*list,scale);
                    (cull?culledCommands:referenceCommands)=commands;
                    return surface.pixels;
                };
                const auto culled=pixels(true),reference=pixels(false);
                require(culled==reference,"Preview culling changed visible framebuffer pixels");
                require(culled==pixels(true,false),"Primitive optimizations changed full-frame DPI pixels");
                require(culledCommands<referenceCommands,"Preview culling did not remove any hidden draw commands");
                report["previewCommands"]={{"culled",culledCommands},{"reference",referenceCommands}};
            }
            app.previewCulling_=true;
            report["previewPixelsMatchUnculled"]=true;
            report["rendererPixelsMatchReferenceAllDpi"]=true;
            // Cache reuse must agree with rebuilding from actual note fields,
            // including an in-place pitch edit and restoration before drawing.
            const auto warmPixels=surface.pixels;
            app.rackPreviewIndex_=NotePreviewIndex{};frame();frame();
            {
                gui::Renderer renderer(surface);renderer.clear(gui.theme().desktop);
                for(const auto *list:gui.drawOrder())renderer.render(*list,2.f);
            }
            require(surface.pixels==warmPixels,"Rebuilt preview differs from cached full-frame pixels");
            std::vector<double> rebuild;
            for(unsigned i=0;i<8;++i){
                const double value=notes[0].pitch.value;notes[0].pitch.value=std::nextafter(value,INFINITY);
                rebuild.push_back(measure([&]{frame();}));notes[0].pitch.value=value;frame();
            }
            require(notes==original,"Preview rebuild benchmark changed notes");
            report["previewRebuildUi"]=stats(rebuild);report["cachedPreviewMatchesRebuild"]=true;
            // Exercise dense-note hit testing, deletion and Undo/Redo through
            // actual pointer/key events, independently of the raster culling.
            const std::size_t target=4950;const auto area=app.rollDropRect_;
            const float laneH=std::clamp(area.h*.2f,48.f,90.f),gridHeight=std::max(16.f,area.h-22-laneH-4);
            const auto &chosen=original[target];const double midi=69+12*std::log2(chosen.pitch.hz(app.document_.referenceHz)/app.document_.referenceHz);
            gui::Input erase;erase.mouse={area.x+70+float(chosen.start.value()+chosen.duration.value()*.5-app.firstBeat_)*app.beatWidth_,area.y+22+float((app.highMidi_-midi)/(app.highMidi_-app.lowMidi_))*gridHeight};
            // The repeated-position scenario intentionally has several equal
            // hits: original order makes the last equally-near note win.
            std::size_t expected=target;float distance=9;
            for(std::size_t i=0;i<original.size();++i){const auto &n=original[i];const float x=area.x+70+float(n.start.value()-app.firstBeat_)*app.beatWidth_,right=x+float(n.duration.value())*app.beatWidth_;const double key=69+12*std::log2(n.pitch.hz(app.document_.referenceHz)/app.document_.referenceHz);const float y=area.y+22+float((app.highMidi_-key)/(app.highMidi_-app.lowMidi_))*gridHeight;
                if(erase.mouse.x>=x && erase.mouse.x<=right && std::abs(erase.mouse.y-y)<=distance){expected=i;distance=std::abs(erase.mouse.y-y);}}
            frame(erase);erase.buttons[1]=true;erase.presses[1]=1;frame(erase);erase.buttons[1]=false;erase.presses[1]=0;erase.releases[1]=1;frame(erase);frame();
            auto deleted=original;deleted.erase(deleted.begin()+expected);require(notes==deleted,"Large-roll hit/deletion changed another note or ordering");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_.patterns[0].notes==original,"Large-roll deletion Undo lost note data");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_.patterns[0].notes==deleted,"Large-roll deletion Redo changed hit result");key(gui::Key::Z,gui::ModCtrl);require(app.document_.patterns[0].notes==original,"Large-roll final Undo failed");
            const auto project=output/"large-roll.cwv";saveProject(app.document_,project);require(loadProject(project)==app.document_,"Large-roll project roundtrip changed notes");
            report["largeEditingVerified"]=true;report["largeProjectRoundTripVerified"]=true;
            std::ofstream(output/"performance.json")<<report.dump(2);
            std::cout<<report.dump(2)<<std::endl;return 0;
        }
        if(test == "layout") {
            for(const auto size : {gui::Vec2{1440,900}, gui::Vec2{960,640}, gui::Vec2{1920,1080}}) {
                width = size.x;height = size.y;frame();frame();
                for(const auto *panel : {&app.playlistWin_, &app.rackWin_, &app.mixerWin_}) {
                    require(panel->rect.w > 0 && panel->rect.h > 0, "Panel has no extent after resize");
                    require(panel->rect.y >= 0 && panel->rect.y < height, "Panel title is unreachable after resize");
                }
            }
            shot("layout");return 0;
        }
        if(test == "transport") {
            const auto original = app.document_;
            std::cout << "transport: start (AppShell " << sizeof(AppShell) << " bytes, AudioEngine " << sizeof(AudioEngine) << " bytes)" << std::endl;
            key(gui::Key::Space);
            require(app.playing_, "Space did not start playback");
            std::cout << "transport: render" << std::endl;
            std::array<float,1024> audio{};
            app.engine_.process(audio.data(),512);
            require(std::any_of(audio.begin(), audio.end(), [](float value) {return std::abs(value) > 1e-6f;}), "Playing the demo produced silence");
            const auto position = app.engine_.position();
            require(position > 0, "Playback did not advance");
            std::cout << "transport: pause" << std::endl;
            key(gui::Key::Space);
            require(!app.playing_ && !app.paused_, "Space did not stop playback");
            std::cout << "transport: resume" << std::endl;
            key(gui::Key::Space);
            require(app.playing_ && app.engine_.position() == 0, "Space did not restart at the beginning");
            std::cout << "transport: stop" << std::endl;
            app.stop();
            require(app.document_ == original, "Transport modified the document");
            shot("transport");return 0;
        }
        if(test == "roll") {
            app.showPianoRoll();frame();frame();
            const auto notes = app.document_.patterns[app.patternIndex_].notes;
            const auto area = app.rollDropRect_;
            const float span = app.highMidi_ - app.lowMidi_;
            gui::Input input;input.mouse = {area.x + 140, area.y + 90};input.mods = gui::ModAlt;input.wheel.y = 1;
            frame(input);frame();
            require(app.highMidi_ - app.lowMidi_ < span, "Alt+wheel did not zoom pitch");
            gui::Input pan;pan.mouse={area.x+140,area.y+90};frame(pan);
            pan.buttons[2]=true;pan.presses[2]=1;frame(pan);
            require(gui.cursor()==gui::Cursor::Hand,"Middle-button pan did not show the hand");
            pan.presses[2]=0;pan.mouse.x-=40;
            const auto beforePan=app.firstBeat_;frame(pan);
            require(gui.cursor()==gui::Cursor::Hand && app.firstBeat_>beforePan,"Middle drag did not pan with the hand cursor");
            pan.buttons[2]=false;pan.releases[2]=1;frame(pan);
            require(gui.cursor()!=gui::Cursor::Hand,"Hand cursor remained after releasing middle button");
            require(app.document_.patterns[app.patternIndex_].notes == notes, "Pitch zoom modified notes");
            app.frequency_ = true;frame();app.frequency_ = false;frame();
            require(app.document_.patterns[app.patternIndex_].notes == notes, "Roll view switch modified notes");
            // Drawing and deleting must go through the actual hit testing, with undo.
            app.firstBeat_ = 8;frame();frame();
            const gui::Vec2 notePoint{area.x + 70 + .75f * app.beatWidth_, area.y + 105};
            click(notePoint);
            require(app.document_.patterns[app.patternIndex_].notes.size() == notes.size() + 1, "Roll click did not draw a note");
            const auto drawn = app.document_.patterns[app.patternIndex_].notes.back();
            require(drawn.channelId == app.document_.channels[app.channelIndex_].id, "Draw used the wrong instrument channel");
            // Pitch snap can move the note away from the original pointer;
            // target the note's rendered label rather than that unsnapped point.
            gui::Input erase;erase.mouse = textPoint(describePitch(drawn.pitch.hz(app.document_.referenceHz), app.document_.referenceHz, app.flatNames_).name);frame(erase);
            erase.buttons[1] = true;erase.presses[1] = 1;frame(erase);
            erase.buttons[1] = false;erase.presses[1] = 0;erase.releases[1] = 1;frame(erase);frame();
            require(app.document_.patterns[app.patternIndex_].notes == notes, "Right-click did not delete the drawn note");
            key(gui::Key::Z, gui::ModCtrl);
            require(app.document_.patterns[app.patternIndex_].notes.back() == drawn, "Undo did not restore the exact note");
            // Holding a key produces audio and releasing it ends the preview voice.
            gui::Input keyboard;keyboard.mouse = {area.x + 24, area.y + 90};frame(keyboard);frame(keyboard);
            keyboard.buttons[0] = true;keyboard.presses[0] = 1;frame(keyboard);
            require(app.keyboardId_ != 0 && app.activeKey_ >= 0, "Piano key press did not start audition");
            std::array<float,1024> audio{};(app.keyboardMain_ ? app.engine_ : app.auditionEngine_).process(audio.data(),512);
            require(std::any_of(audio.begin(), audio.end(), [](float value) {return std::abs(value) > 1e-6f;}), "Piano key audition produced silence");
            keyboard.buttons[0] = false;keyboard.presses[0] = 0;keyboard.releases[0] = 1;frame(keyboard);frame();
            require(app.keyboardId_ == 0 && app.activeKey_ == -1, "Piano key release left an audition voice held");
            shot("roll");return 0;
        }
        if(test=="playlist-sf2-linear"){
            app.stop();
            auto project=demoDocument();
            project.channels.resize(1);project.clips.resize(1);project.patterns.resize(1);
            project.bpm=120;project.tempo.clear();project.loopRange=false;
            auto &source=project.channels.front();
            source.kind="sf2";source.asset="resources/soundfonts/UprightPianoKW-small.sf2";
            auto &phrase=project.patterns.front();
            phrase.notes={{newId(),Beat(1,4),Beat(23,32),{PitchBinding::AbsoluteHz,431},.7,source.id}};
            phrase.midiControls={{newId(),Beat{},source.id,0,7,70,false}};
            auto &part=project.clips.front();
            part.patternId=phrase.id;part.channelId=source.id;part.start=Beat{};part.sourceOffset=Beat{};
            part.length=Beat(12);part.repeat=true;part.loopLength=Beat(1);part.muted=false;part.row=0;
            app.document_=project;app.history_=History{};app.loop_=false;
            app.engine_.setLoop(false);app.engine_.prepare(project,base,48000,false);
            app.preparedDocument_=std::make_shared<const Document>(project);
            app.playing_=app.enginePreviewing_=true;
            app.showPlaylist();gui.bringToFront("playlist");
            app.clipSelection_=part.id;app.partPropertiesOpen_=true;frame();frame();
            std::array<float,512> pcm{};
            for(unsigned i=0;i<144;++i)app.engine_.process(pcm.data(),256);
            const auto generation=app.engine_.playbackGeneration();
            const auto *receiver=app.engine_.instrument(0);
            const auto position=app.engine_.position();
            require(position>24000,"SF2 fixture did not pass the first repeat seam");
            auto settle=[&](const char *operation){
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(6);
                do{
                    app.engine_.process(pcm.data(),256);app.engine_.mainThreadTick();frame();
                    if(!app.playing_ || app.engine_.playbackGeneration()!=generation || app.engine_.instrument(0)!=receiver)
                        throw std::runtime_error(std::string(operation)+" stopped playback: "+app.status_+" / "+app.midiError_);
                    if(std::chrono::steady_clock::now()>=deadline)
                        throw std::runtime_error(std::string(operation)+" did not settle: "+app.status_+" / "+app.midiError_);
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }while(!app.preparedDocument_ || *app.preparedDocument_!=app.document_ || app.engine_.playbackUpdatePending());
            };
            click(textPoint(localized("Repeat part",language)));
            require(!app.document_.clips.front().repeat && app.preparedDocument_ && *app.preparedDocument_==project,
                "Repeat checkbox did not stage the linear edit");
            app.partPropertiesOpen_=false;frame();frame();
            settle("Disable repeat");
            require(app.engine_.position()>position,"Disabling repeat reset the cursor");
            key(gui::Key::Z,gui::ModCtrl);settle("Undo repeat");
            require(app.document_==project,"Repeat undo did not restore the original document");
            key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settle("Redo repeat");
            require(!app.document_.clips.front().repeat,"Repeat redo did not disable repeat");
            key(gui::Key::Z,gui::ModCtrl);settle("Restore repeat before length edits");
            require(app.document_==project,"Repeat was not restored before editing its length");
            auto editLength=[&](const char *current,const char *input,Beat beats){
                const auto beforeEdit=app.document_;
                const auto beforePosition=app.engine_.position();
                app.partPropertiesOpen_=true;frame();frame();
                const auto row=textPoint(localized("Loop beats",language));
                std::optional<gui::Vec2> field;
                for(const auto *list:gui.drawOrder())for(const auto &command:list->commands()){
                    if(command.type==gui::DrawCmd::Text && std::abs(command.rect.cy()-row.y)<4 &&
                        std::string_view(list->textData()).substr(command.offset,command.count)==current)
                        field=gui::Vec2{command.rect.cx(),command.rect.cy()};
                }
                require(field.has_value(),"Loop beats value was not drawn beside its label");
                click(*field,2);
                require(gui.keyboardCaptured(),"Loop beats did not accept keyboard focus");
                key(gui::Key::A,gui::ModCtrl);
                gui::Input typed;typed.text=input;frame(typed);key(gui::Key::Enter);
                auto expected=beforeEdit;
                expected.clips.front().loopLength=beats;
                if(app.document_!=expected)throw std::runtime_error("Loop beats entry expected "+
                    std::to_string(beats.value())+", got "+std::to_string(app.document_.clips.front().loopLength.value()));
                app.partPropertiesOpen_=false;frame();frame();
                settle("Edit repeat length");
                require(app.engine_.position()>beforePosition,"Editing repeat length reset the cursor");
                key(gui::Key::Z,gui::ModCtrl);settle("Undo repeat length");
                require(app.document_==beforeEdit,"Length undo did not restore the previous document");
                key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settle("Redo repeat length");
                require(app.document_==expected,"Length redo did not restore the edited document");
            };
            editLength("1.000","0.75",Beat(3,4));
            editLength("0.750","1.25",Beat(5,4));
            std::cout<<"PASS SF2 linear Playlist repeat toggle and length edits, undo and redo; cursor and instrument retained\n";
            app.stop();

            project.clips.front().repeat=false;
            phrase.notes.front().duration=Beat(3,4);
            phrase.notes.push_back({newId(),Beat(7,2),Beat(1),{PitchBinding::AbsoluteHz,550},.7,source.id});
            phrase.midiControls.push_back({newId(),Beat(1,2),source.id,0,64,127,false});
            phrase.midiControls.push_back({newId(),Beat(5,2),source.id,0,10,96,false});
            phrase.midiControls.push_back({newId(),Beat(3),source.id,0,64,0,false});
            app.document_=project;app.history_=History{};
            app.engine_.prepare(project,base,48000,false);
            app.engine_.seek(0);
            app.preparedDocument_=std::make_shared<const Document>(project);
            app.playing_=app.enginePreviewing_=true;
            const auto tempoGeneration=app.engine_.playbackGeneration();
            const auto *tempoReceiver=app.engine_.instrument(0);
            std::vector<float> heard;
            auto capture=[&]{
                app.engine_.process(pcm.data(),256);
                heard.insert(heard.end(),pcm.begin(),pcm.end());
            };
            // The first Note Off has already reached the receiver. Its
            // sustained voice must remain held until the rescheduled pedal-up.
            for(unsigned i=0;i<110;++i)capture();
            app.tempoEditBeat_=2;
            app.tempoEdit_=180;
            app.tempoOpen_=true;frame();frame();
            click(textPoint(localized("Apply tempo point",language)));
            require(app.playing_ && app.document_.tempo.size()==1 && app.document_.tempo.front().at==Beat(2),
                "The tempo point was not inserted during playback");
            auto waitForTempo=[&](auto done){
                const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(6);
                while(!done()){
                    app.engine_.mainThreadTick();frame();
                    require(app.playing_ && app.engine_.playbackGeneration()==tempoGeneration &&
                            app.engine_.instrument(0)==tempoReceiver,"Tempo edit stopped or reloaded the playing instrument");
                    if(std::chrono::steady_clock::now()>=until)
                        throw std::runtime_error("Tempo edit did not settle: "+app.status_+" / "+app.playbackCompileError_);
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
            };
            waitForTempo([&]{return app.pendingSourceReplay_.has_value();});
            capture();
            waitForTempo([&]{return *app.preparedDocument_==app.document_;});
            const auto playingTempo=*app.preparedDocument_;
            auto reference=std::make_unique<AudioEngine>();
            reference->prepare(playingTempo,base,48000,false);
            reference->seek(0);
            while(heard.size()<256u*2*460)capture();
            double worst=0;
            for(std::size_t i=0;i<heard.size();i+=pcm.size()){
                reference->process(pcm.data(),256);
                for(std::size_t j=0;j<pcm.size();++j)
                    worst=std::max(worst,std::abs(double(heard[i+j])-pcm[j]));
            }
            require(worst<=1e-6,"Tempo handoff PCM differs from the full updated score");
            require(std::any_of(heard.begin()+116000,heard.begin()+124000,[](float v){return std::abs(v)>1e-4f;}),
                "The rescheduled pedal-held section was silent");

            app.tempoEditBeat_=1;
            app.tempoEdit_=90;
            frame();
            click(textPoint(localized("Apply tempo point",language)));
            waitForTempo([&]{return app.status_=="Tempo edits will apply on the next playback.";});
            require(*app.preparedDocument_==playingTempo && app.document_.tempo.size()==2 &&
                    std::abs(app.playbackBeat()-TempoMap(playingTempo).beatAt(double(app.engine_.position())/48000))<1e-9,
                "Past tempo edit replaced the playing score or moved the visible playhead");
            std::cout<<"PASS SF2 live future tempo point with pedal and later CC, "<<heard.size()/2
                     <<" stereo frames, maximum PCM error "<<worst<<"; passed cursor edit deferred\n";
            app.stop();

            auto looping=project;
            looping.loopRange=true;
            looping.loopStart=Beat(1);
            looping.loopEnd=Beat(61,15);
            looping.automation={{newId(),source.id,"gainDb",true,false,
                {{newId(),Beat{},-12},{newId(),Beat(4),0}}}};
            const auto priorPlan=compilePlayback(looping,48000);
            const auto renderReference=[&](const Document &score,std::size_t frames,bool loop=true,bool clickTrack=false){
                reference->prepare(score,base,48000,false);
                reference->setMetronome(clickTrack);
                reference->setLoop(loop);reference->seek(0);
                std::vector<float> result;
                while(result.size()<frames*2){
                    reference->process(pcm.data(),256);
                    result.insert(result.end(),pcm.begin(),pcm.end());
                }
                return result;
            };
            const auto originalLoop=renderReference(looping,priorPlan.loopEnd);
            for(const auto &[tempoBeat,tempoBpm]:std::array{std::pair{Beat(2),187.5},std::pair{Beat(3,5),93.75}}){
                app.document_=looping;app.history_=History{};
                app.engine_.prepare(looping,base,48000,false);
                app.engine_.setLoop(true);app.engine_.seek(0);
                app.preparedDocument_=std::make_shared<const Document>(looping);
                app.loop_=app.playing_=app.enginePreviewing_=true;
                const auto loopGeneration=app.engine_.playbackGeneration();
                const auto *loopReceiver=app.engine_.instrument(0);
                heard.clear();
                for(unsigned i=0;i<320;++i)capture();
                require(app.playbackBeat()>tempoBeat.value() && app.engine_.position()<priorPlan.loopEnd,
                    "Loop tempo edit fixture is outside the outgoing pass");
                app.tempoEditBeat_=tempoBeat.value();
                app.tempoEdit_=tempoBpm;
                frame();click(textPoint(localized("Apply tempo point",language)));
                const auto waitForLoopEdit=[&](auto done){
                    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(6);
                    while(!done()){
                        app.engine_.mainThreadTick();frame();
                        require(app.playing_ && app.engine_.playbackGeneration()==loopGeneration &&
                                app.engine_.instrument(0)==loopReceiver,"Tempo update interrupted the loop receiver");
                        if(std::chrono::steady_clock::now()>=until)
                            throw std::runtime_error("Loop tempo did not settle: "+app.status_+" / "+app.playbackCompileError_);
                        std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    }
                };
                waitForLoopEdit([&]{return app.pendingSourceReplay_.has_value();});
                const auto receipt=app.pendingSourceReplay_->loopPublication;
                const auto revisedPlan=compilePlayback(app.document_,48000);
                const auto span=revisedPlan.loopEnd-revisedPlan.loopStart;
                require(revisedPlan.loopEnd!=priorPlan.loopEnd && *app.preparedDocument_==looping &&
                        app.status_=="Tempo update queued for the next loop.","Loop tempo edit applied before its wrap");
                while(heard.size()/2+256<=priorPlan.loopEnd)capture();
                require(receipt->phase()==LoopPlaybackPublication::Phase::Queued,
                    "Loop tempo edit replaced the outgoing pass before the seam");
                const auto total=priorPlan.loopEnd+span*2+384;
                while(heard.size()/2<total)capture();
                waitForLoopEdit([&]{return *app.preparedDocument_==app.document_;});
                require(app.engine_.position()==revisedPlan.loopStart+(heard.size()/2-priorPlan.loopEnd)%span,
                    "Loop tempo accumulated an incorrect frame offset across wraps");
                const auto changedLoop=renderReference(app.document_,revisedPlan.loopEnd+total-priorPlan.loopEnd);
                double loopWorst=0;
                for(std::size_t i=0;i<total*2;++i){
                    const auto expected=i<priorPlan.loopEnd*2?originalLoop[i]:
                        changedLoop[i-priorPlan.loopEnd*2+revisedPlan.loopEnd*2];
                    loopWorst=std::max(loopWorst,std::abs(double(heard[i])-expected));
                }
                require(loopWorst<=1e-6,"Tempo change broke PCM around the outgoing or retimed loop seam");
                require(!app.engine_.finished(),"Retimed loop stopped unexpectedly");
                std::cout<<"PASS SF2 tempo change at loop wrap with pedal, CC and gain automation, "<<total
                         <<" stereo frames, entry "<<priorPlan.loopStart<<" -> "<<revisedPlan.loopStart
                         <<", maximum PCM error "<<loopWorst<<"\n";
                app.stop();
            }

            const auto samplePath=std::filesystem::absolute(output/"loop-tempo-test.wav");
            SF_INFO sampleInfo{};sampleInfo.samplerate=48000;sampleInfo.channels=2;sampleInfo.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *sampleFile=sf_wchar_open(samplePath.c_str(),SFM_WRITE,&sampleInfo);
#else
            auto *sampleFile=sf_open(samplePath.c_str(),SFM_WRITE,&sampleInfo);
#endif
            require(sampleFile,"Could not create loop tempo sample");
            std::vector<float> sampleData(96000);
            for(unsigned i=0;i<48000;++i){
                const double t=double(i)/48000;
                const double envelope=.10+.05*std::sin(t*6.283185307179586*4);
                sampleData[2*i]=sampleData[2*i+1]=float(envelope*std::sin(6.283185307179586*(283*t+51*t*t)));
            }
            const auto written=sf_writef_float(sampleFile,sampleData.data(),48000);
            const auto closed=sf_close(sampleFile);
            require(written==48000 && !closed,"Incomplete loop tempo sample");
            auto stretched=looping;
            auto &samplerTrack=stretched.channels.front();
            samplerTrack.kind="sampler";samplerTrack.asset=pathToUtf8(samplePath);
            samplerTrack.sampler.tempoSync=true;samplerTrack.sampler.sourceBpm=120;
            samplerTrack.sampler.loop=true;samplerTrack.sampler.tempoVoices=4;
            samplerTrack.sampler.attack=samplerTrack.sampler.decay=samplerTrack.sampler.release=0;
            samplerTrack.sampler.sustain=1;
            const auto beginStretch=[&](const Document &value,bool loop=true,bool clickTrack=false){
                app.document_=value;app.history_=History{};
                app.engine_.prepare(value,base,48000,false);
                app.engine_.setMetronome(clickTrack);
                app.engine_.setLoop(loop);app.engine_.seek(0,256);
                app.preparedDocument_=std::make_shared<const Document>(value);
                app.loop_=loop;app.playing_=app.enginePreviewing_=true;
                heard.clear();
            };
            const auto queueStretchTempo=[&](double beat=Beat(3,5).value(),double bpm=187.5){
                app.tempoEditBeat_=beat;app.tempoEdit_=bpm;
                frame();click(textPoint(localized("Apply tempo point",language)));
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(12);
                do{
                    app.engine_.mainThreadTick();frame();
                    if(!app.playing_ || std::chrono::steady_clock::now()>=deadline ||
                       app.status_=="Tempo edits will apply on the next playback.")
                        throw std::runtime_error("Tempo update did not queue: "+app.status_);
                    if(app.pendingSourceReplay_)return app.pendingSourceReplay_->loopPublication;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }while(true);
            };
            beginStretch(stretched);
            auto *warpReceiver=dynamic_cast<SamplerInstrument *>(app.engine_.instrument(0));
            require(warpReceiver && warpReceiver->tempoPreparationCapacity()==4,"Loop fixture is missing the warped sampler");
            const auto warpGeneration=app.engine_.playbackGeneration();
            for(unsigned i=0;i<320;++i)capture();
            const auto warpReceipt=queueStretchTempo();
            const auto retimed=app.document_;
            const auto warpPlan=compilePlayback(retimed,48000);
            require(warpPlan.loopStart!=priorPlan.loopStart && warpPlan.loopEnd!=priorPlan.loopEnd,
                "Warp tempo fixture did not move the loop frames");
            const auto total=priorPlan.loopEnd+2*(warpPlan.loopEnd-warpPlan.loopStart)+384;
            while(heard.size()<total*2)capture();
            app.engine_.mainThreadTick();frame();
            require(warpReceipt->phase()==LoopPlaybackPublication::Phase::Adopted &&
                    app.playing_ && app.engine_.playbackGeneration()==warpGeneration &&
                    app.engine_.instrument(0)==warpReceiver && *app.preparedDocument_==retimed,
                "Warped sampler retime changed the receiver or never applied");
            const auto oldWarp=renderReference(stretched,priorPlan.loopEnd);
            const auto newWarp=renderReference(retimed,warpPlan.loopEnd+total-priorPlan.loopEnd);
            double warpWorst=0;
            for(std::size_t i=0;i<total*2;++i){
                const auto expected=i<priorPlan.loopEnd*2?oldWarp[i]:
                    newWarp[i-priorPlan.loopEnd*2+warpPlan.loopEnd*2];
                warpWorst=std::max(warpWorst,std::abs(double(heard[i])-expected));
            }
            require(warpWorst<=1e-6,"Retimed sampler PCM differs across the speed change or later wraps");
            require(warpReceiver->preparedTempoStarts()>0 && !app.engine_.takePluginProcessingError(),
                "Retimed sampler did not use prepared playback");
            std::cout<<"PASS warped sampler loop retime, "<<total<<" stereo frames, maximum PCM error "<<warpWorst<<"\n";
            app.stop();

            auto linearStretch=stretched;
            linearStretch.loopRange=false;
            linearStretch.channels.front().sampler.rootHz=440;
            linearStretch.patterns.front().notes.front().pitch={PitchBinding::AbsoluteHz,440};
            beginStretch(linearStretch,false);
            for(unsigned i=0;i<110;++i)capture();
            const auto linearClock=app.engine_.playbackCompileContext();
            require(linearClock.sourceLatencyBudget==0,"Linear tempo PCM fixture has unexpected PDC");
            // The manual callback does not advance while the worker prepares
            // the candidate. At this cursor the nominal lead is 200 ms.
            const auto splice=app.engine_.position()+9600;
            const auto linearWarpGeneration=app.engine_.playbackGeneration();
            const auto linearWarpReceipt=queueStretchTempo(2);
            const auto linearRevised=app.document_;
            constexpr std::size_t linearFrames=256*460;
            while(heard.size()<linearFrames*2)capture();
            app.engine_.mainThreadTick();frame();
            require(linearWarpReceipt->phase()==LoopPlaybackPublication::Phase::Adopted &&
                    app.playing_ && app.engine_.playbackGeneration()==linearWarpGeneration &&
                    *app.preparedDocument_==linearRevised,
                "Linear warped sampler tempo splice failed");
            const auto linearOld=renderReference(linearStretch,linearFrames,false);
            const auto linearNew=renderReference(linearRevised,linearFrames,false);
            double linearWorst=0,linearChange=0;
            for(std::size_t i=0;i<linearFrames*2;++i){
                const auto at=i/2;
                const auto blend=at<splice?0.:std::min(1.,double(at-splice+1)/256);
                const auto expected=linearOld[i]*(1-blend)+linearNew[i]*blend;
                linearWorst=std::max(linearWorst,std::abs(double(heard[i])-expected));
                if(at>=48000)linearChange=std::max(linearChange,std::abs(double(linearOld[i])-linearNew[i]));
            }
            require(linearChange>.01 && linearWorst<=1e-6 && !app.engine_.takePluginProcessingError(),
                "Linear tempo handoff differs from the old-prefix, crossfade and retimed PCM reference");
            std::cout<<"PASS warped sampler linear tempo splice, "<<linearFrames<<" stereo frames, splice="<<splice
                     <<", maximum PCM error "<<linearWorst<<"\n";
            app.stop();

            // Keep the preview alive on the outgoing project mapping while
            // the now-empty score and new preview requests change mapping.
            stretched.patterns.front().notes.clear();
            stretched.patterns.front().midiControls.clear();
            stretched.automation.clear();
            beginStretch(stretched);
            warpReceiver=dynamic_cast<SamplerInstrument *>(app.engine_.instrument(0));
            constexpr std::uint64_t oldKey=(1ULL<<63)|210,newKey=(1ULL<<63)|211;
            const auto awaitAudition=[&](std::size_t count){
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                for(;;){
                    const auto status=app.engine_.tempoAuditionStatus(0);
                    require(status && !status->failed && std::chrono::steady_clock::now()<deadline,
                        "Tempo audition did not settle");
                    if(warpReceiver->logicalVoices()==count && !status->waiting)return;
                    capture();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            };
            require(app.engine_.previewNote(oldKey,0,440,.8,true),"The outgoing audition could not start");
            awaitAudition(1);
            while(app.engine_.position()<81920)capture();
            const auto auditionReceipt=queueStretchTempo();
            while(auditionReceipt->phase()==LoopPlaybackPublication::Phase::Queued && heard.size()/2<priorPlan.loopEnd+4096)capture();
            require(auditionReceipt->phase()==LoopPlaybackPublication::Phase::Adopted &&
                    app.engine_.instrument(0)==warpReceiver && warpReceiver->logicalVoices()==1 &&
                    std::any_of(pcm.begin(),pcm.end(),[](float v){return std::abs(v)>.005f;}),
                "Changing tempo at the seam cut the held audition");
            require(app.engine_.previewNote(newKey,0,493,.8,true),"The retimed audition could not start");
            awaitAudition(2);
            require(app.engine_.previewNote(oldKey,0,440,0,false) &&
                    app.engine_.previewNote(newKey,0,493,0,false),"Unable to release audition notes after loop retime");
            awaitAudition(0);
            require(!app.engine_.takePluginProcessingError(),"Loop retime caused an audition playback error");
            std::cout<<"PASS warped sampler held audition survived loop retime; following note and both releases delivered\n";
            app.stop();

            beginStretch(stretched,false);
            warpReceiver=dynamic_cast<SamplerInstrument *>(app.engine_.instrument(0));
            require(app.engine_.previewNote(oldKey,0,440,.8,true),"Linear tempo audition could not start");
            awaitAudition(1);
            while(app.engine_.position()<81920)capture();
            const auto linearAuditionReceipt=queueStretchTempo(4);
            while(linearAuditionReceipt->phase()==LoopPlaybackPublication::Phase::Queued &&
                  app.engine_.position()<96000)capture();
            for(unsigned i=0;i<2;++i)capture();
            app.engine_.mainThreadTick();frame();
            warpReceiver=dynamic_cast<SamplerInstrument *>(app.engine_.instrument(0));
            require(linearAuditionReceipt->phase()==LoopPlaybackPublication::Phase::Adopted &&
                    warpReceiver && warpReceiver->logicalVoices()==1 &&
                    std::any_of(pcm.begin(),pcm.end(),[](float v){return std::abs(v)>.005f;}),
                "Linear tempo splice cut the held audition");
            require(app.engine_.previewNote(newKey,0,493,.8,true),"Linear retimed audition could not start");
            awaitAudition(2);
            require(app.engine_.previewNote(oldKey,0,440,0,false) &&
                    app.engine_.previewNote(newKey,0,493,0,false),"Unable to release audition notes after linear retime");
            awaitAudition(0);
            std::cout<<"PASS warped sampler held audition survived linear retime; both releases delivered\n";
            app.stop();

            auto automated=project;
            automated.mixer[1].limiterEnabled=true;
            automated.mixer[1].limiterLookaheadMs=5;
            automated.mixer.front().eqEnabled=true;
            automated.mixer.front().eq[1].hz=431;
            automated.automation={
                {newId(),source.id,"gainDb",true,false,{{newId(),Beat{},-12},{newId(),Beat(4),-1}}},
                {newId(),source.id,"pan",true,false,{{newId(),Beat{},-.75},{newId(),Beat(5),.8}}},
                {newId(),{},"gainDb",true,false,{{newId(),Beat{},-6},{newId(),Beat(4),0}}},
                {newId(),{},"eq:0:1:db",true,false,{{newId(),Beat{},-5},{newId(),Beat(5),8}}}};
            const bool automatedEffect=fixture.extension()==".vst3";
            if(automatedEffect){
                const auto id=newId();
                automated.mixer.front().effects.push_back({id,pathToUtf8(std::filesystem::absolute(fixture)),{},0,true,{}});
                automated.automation.push_back({newId(),id,"plugin:1011",true,false,
                    {{newId(),Beat{},.1},{newId(),Beat(5),.8}}});
            }
            for(bool ramp:{false,true}){
                if(ramp)automated.tempo={{newId(),Beat(2),120,true},{newId(),Beat(4),145,false}};
                beginStretch(automated,false);
                for(unsigned i=0;i<110;++i)capture();
                const auto binding=app.engine_.playbackCompileContext().bindings;
                require(bool(binding),"Automation fixture did not publish bindings");
                const auto eq=std::ranges::find_if(binding->eq,[](const auto &entry){
                    return entry.target==EqAutomationTarget{0,1,EqParameter::GainDb};
                });
                require(eq!=binding->eq.end() && eq->latency%32!=0,
                    "Automation fixture needs EQ after a non-quantum PDC offset");
                if(automatedEffect)require(std::ranges::any_of(binding->plugins,[](const auto &entry){
                    return entry.bus==0 && entry.parameter==1011 && entry.latency>0;
                }),"The VST3 effect fixture did not bind its delayed parameter");
                const auto generationWithAutomation=app.engine_.playbackGeneration();
                const auto *sourceWithAutomation=app.engine_.instrument(0);
                const auto automationReceipt=queueStretchTempo(ramp?4:2);
                const auto updatedScore=app.document_;
                const auto updatedPlan=compilePlayback(updatedScore,48000);
                for(double beat:{1.375,2.125,3.1875,3.875,4.25}){
                    const double audioFrame=updatedPlan.tempo.secondsAt(beat)*48000;
                    const auto authored=automationValueAtBeat(updatedScore.automation[3],beat,0);
                    require(std::abs(updatedPlan.eqAutomation.front().curve.valueAt(audioFrame,0)-authored)<1e-10,
                        "Retime changed the authored EQ value at a musical beat");
                }
                while(heard.size()<linearFrames*2)capture();
                app.engine_.mainThreadTick();frame();
                require(automationReceipt->phase()==LoopPlaybackPublication::Phase::Adopted && app.playing_ &&
                        app.engine_.playbackGeneration()==generationWithAutomation && app.engine_.instrument(0)==sourceWithAutomation,
                    "Linear tempo with automation restarted the playing receiver");
                const auto retimedAudio=renderReference(updatedScore,linearFrames,false);
                double automationWorst=0;
                for(std::size_t i=0;i<linearFrames*2;++i)
                    automationWorst=std::max(automationWorst,std::abs(double(heard[i])-retimedAudio[i]));
                if(automationWorst>1e-6 || app.engine_.takePluginProcessingError())
                    throw std::runtime_error("Continuous automation disagreed with the retimed reference: "+std::to_string(automationWorst));
                std::cout<<"PASS linear tempo with continuous gain, pan and delayed EQ, "<<linearFrames
                         <<" stereo frames, ramp="<<ramp<<" PDC="<<eq->latency
                         <<" effect="<<automatedEffect<<" maximum PCM error "<<automationWorst<<"\n";
                app.stop();
            }

            auto clickScore=project;
            clickScore.patterns.front().notes.clear();
            clickScore.patterns.front().midiControls.clear();
            clickScore.automation.clear();
            for(bool pdc:{false,true}){
                clickScore.mixer[1].limiterEnabled=pdc;
                clickScore.mixer[1].limiterLookaheadMs=10;
                clickScore.mixer.front().limiterEnabled=pdc;
                clickScore.mixer.front().limiterLookaheadMs=2.5;
                clickScore.loopRange=false;
                beginStretch(clickScore,false,true);
                const auto latency=app.engine_.latencyFrames();
                require(bool(latency)==pdc,"Metronome fixture lost its limiter delay");
                const auto clickGeneration=app.engine_.playbackGeneration();
                const auto *clickReceiver=app.engine_.instrument(0);
                // Publish while the first ordinary click is still sounding.
                while(heard.size()/2<24000+latency+32)capture();
                const auto splice=heard.size()/2;
                require(splice<24000+latency+720,"Metronome fixture missed the click tail");
                const auto linearClick=queueStretchTempo(2);
                constexpr std::size_t clickFrames=96000;
                while(heard.size()/2<clickFrames)capture();
                app.engine_.mainThreadTick();frame();
                require(linearClick->phase()==LoopPlaybackPublication::Phase::Adopted && app.playing_ &&
                        app.engine_.playbackGeneration()==clickGeneration && app.engine_.instrument(0)==clickReceiver,
                    "Linear click retime interrupted the graph");
                const auto clickReference=renderReference(app.document_,clickFrames,false,true);
                require(std::equal(heard.begin(),heard.begin()+clickFrames*2,clickReference.begin()),
                    "Linear tempo edit changed the click tail or misplaced a later click");
                const auto beatThree=std::size_t(std::llround(TempoMap(app.document_).secondsAt(3)*48000))+latency;
                require(beatThree!=72000+latency && std::abs(heard[(beatThree+1)*2])>.005f &&
                        heard[(beatThree-1)*2]==0 && heard[(72000+latency+1)*2]==0,
                    "The next metronome beat still follows the original tempo");
                std::cout<<"PASS metronome linear tempo and active click tail, "<<clickFrames
                         <<" stereo frames, output latency "<<latency<<"\n";
                app.stop();

                clickScore.loopRange=true;
                clickScore.loopStart=Beat(2);
                clickScore.loopEnd=Beat(401,100);
                beginStretch(clickScore,true,true);
                const auto oldPlan=compilePlayback(clickScore,48000);
                while(heard.size()/2<oldPlan.loopEnd-4096)capture();
                const auto loopClick=queueStretchTempo(0,187.47);
                const auto updatedClickScore=app.document_;
                const auto updatedPlan=compilePlayback(updatedClickScore,48000);
                require(updatedPlan.loopStart!=oldPlan.loopStart &&
                        double(updatedPlan.loopStart)>updatedPlan.tempo.secondsAt(2)*48000,
                    "Metronome loop fixture needs a tick that rounds up at the new entry");
                const auto loopFrames=oldPlan.loopEnd+latency+2*(updatedPlan.loopEnd-updatedPlan.loopStart)+1024;
                while(heard.size()/2<loopFrames)capture();
                app.engine_.mainThreadTick();frame();
                require(loopClick->phase()==LoopPlaybackPublication::Phase::Adopted &&
                        app.playing_ && *app.preparedDocument_==updatedClickScore,
                    "Metronome loop retime did not apply");
                const auto oldClickAudio=renderReference(clickScore,oldPlan.loopEnd+latency,false,true);
                const auto newClickAudio=renderReference(updatedClickScore,
                    updatedPlan.loopEnd+loopFrames-oldPlan.loopEnd,true,true);
                for(std::size_t i=0;i<loopFrames*2;++i){
                    const float expect=i<(oldPlan.loopEnd+latency)*2?oldClickAudio[i]:
                        newClickAudio[i-oldPlan.loopEnd*2+updatedPlan.loopEnd*2];
                    if(heard[i]!=expect)
                        throw std::runtime_error("Wrong metronome sample around a retimed loop at frame "+std::to_string(i/2));
                }
                const auto audibleSeam=oldPlan.loopEnd+latency;
                require(std::abs(heard[(audibleSeam+1)*2])>.005f,
                    "Metronome skipped the tick on the rounded loop entrance");
                if(pdc)require(96000+latency>oldPlan.loopEnd && std::abs(heard[(96000+latency+1)*2])>.005f,
                    "The outgoing tick disappeared while the delayed audio was draining");
                std::cout<<"PASS metronome loop tempo and delayed outgoing click, "<<loopFrames
                         <<" stereo frames, output latency "<<latency<<"\n";
                app.stop();
            }
            return 0;
        }
        if(test.starts_with("playlist-plugin-history")){
            require(!fixture.empty(),"Playlist plugin history needs a fixture");
            const bool retime=test.find("-tempo")!=std::string_view::npos;
            const bool linearTempo=retime && test.ends_with("-linear");
            const bool hardTempo=retime && test.find("-hard")!=std::string_view::npos;
            const bool hardLoop=hardTempo && !linearTempo;
            const bool retimeSysEx=retime && test.find("-sysex")!=std::string_view::npos;
            const bool retimeManual=linearTempo && test.find("-manual")!=std::string_view::npos;
            const bool driftManual=retimeManual && test.find("-drift")!=std::string_view::npos;
            const bool lateDrift=driftManual && test.find("-late")!=std::string_view::npos;
            const bool manualWithoutLane=retimeManual && test.find("-nonlane")!=std::string_view::npos;
            const bool delayedAutomation=retime || test.find("-automation")!=std::string_view::npos;
            const bool activating=test.find("-activate")!=std::string_view::npos;
            if(delayedAutomation){
                PlaybackAutomationClock clock;
                clock.observe(0,0,20,80);
                clock.observe(200,20,20,80); // An ordinary wrap is representable by the first segment.
                clock.markRetime();
                clock.observe(260,125,125,145);
                const auto outgoing=clock.delayed(265,8),incoming=clock.delayed(268,8);
                require(outgoing.frame==77 && outgoing.untilDiscontinuity==3 &&
                    incoming.frame==125 && incoming.quantumFloor==125,
                    "A downstream automation clock lost its outgoing or incoming range");
                clock.observe(280,125,125,145);
                clock.observe(300,145,0,0); // Loop disabled at the end of the current pass.
                require(clock.delayed(305,10).frame==140 && clock.delayed(305,5).frame==145 &&
                    clock.delayed(305,50).frame==75,
                    "A delayed lane lost a previous loop after a later transport change");
            }
            const auto module=pathToUtf8(std::filesystem::absolute(fixture));
            const auto kind=fixture.extension()==".vst3"?"vst3":"clap";
            constexpr unsigned block=256,framesPerBeat=24000;
            for(const bool isolated:{false,true})for(unsigned scenario=0;scenario<(activating?5u:2u);++scenario){
                const bool forward=scenario==1,cancelActivation=scenario==2,toolbar=scenario==3;
                const bool insideCallback=(activating && scenario==0) || (retime && forward);
                const bool rearm=scenario==4;
                app.stop();
                auto before=demoDocument();
                before.channels.resize(1);before.patterns.resize(1);before.clips.resize(1);
                before.tempo.clear();before.bpm=120;before.loopRange=true;
                before.loopStart=Beat{};before.loopEnd=Beat(1);
                if(linearTempo){
                    before.tempo={{newId(),Beat(hardTempo?5:3),120,forward}};
                    if(forward)before.tempo.push_back({newId(),Beat(hardTempo?7:5),140,false});
                }else if(retime){
                    before.tempo={{newId(),Beat{},120,false}};
                    if(forward){before.loopStart=Beat(1,2);before.loopEnd=Beat(257,256);}
                    if(hardLoop)before.loopEnd=forward?Beat(513,256):Beat(2);
                }
                auto &channel=before.channels.front();channel.kind=kind;channel.asset=module;
                auto &pattern=before.patterns.front();
                pattern.notes={{newId(),Beat(3,8),Beat(3),{PitchBinding::AbsoluteHz,431},.7,channel.id}};
                pattern.midiControls={
                    {newId(),Beat(1,8),channel.id,0,1,0,false,MidiControlKind::ProgramChange},
                    {newId(),Beat(1,4),channel.id,0,7,92,false}};
                if(linearTempo){
                    pattern.notes.front().duration=hardTempo?Beat(6):Beat(9,2);
                    pattern.notes.push_back({newId(),Beat(21,4),Beat(1),{PitchBinding::AbsoluteHz,537},.7,channel.id});
                    pattern.midiControls.push_back({newId(),Beat(13,4),channel.id,0,7,67,false});
                    pattern.midiControls.push_back({newId(),Beat(5),channel.id,0,2,0,false,MidiControlKind::ProgramChange});
                    pattern.midiControls.push_back({newId(),Beat(11,2),channel.id,0,7,108,false});
                }
                if(retimeSysEx){
                    const auto tiedBeat=linearTempo?Beat(7,2):Beat(11,16);
                    pattern.midiCaptureId=newId();
                    pattern.midiControls.push_back({newId(),tiedBeat,channel.id,0,7,83,false,
                        MidiControlKind::Controller,2,tiedBeat});
                    std::ranges::stable_sort(pattern.midiControls,[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
                    pattern.midiSysEx={{newId(),Beat(3,16),channel.id,{0xf0,0x7d,32,0xf7},1,Beat(3,16)},
                        {newId(),tiedBeat,channel.id,{0xf0,0x7d,81,0xf7},3,tiedBeat}};
                }
                if(hardTempo){
                    require(fixture.extension()==".vst3","Hard tempo test requires a VST3 restart fixture");
                    auto seed=makePlugin(fixture,48000,0,{});
                    seed->setParameter(1002,.75);
                    channel.pluginState=capturePluginState(*seed);
                    for(auto &note:pattern.notes)note.midiChannel=11;
                    std::erase_if(pattern.midiControls,[](const auto &e){return e.kind==MidiControlKind::ProgramChange;});
                    for(auto &cc:pattern.midiControls)cc.midiChannel=11;
                    pattern.midiControls.insert(pattern.midiControls.begin(),{newId(),Beat(1,32),channel.id,11,66,127,false});
                    pattern.midiControls.push_back({newId(),Beat(25,4),channel.id,11,66,0,false});
                }
                auto &clip=before.clips.front();
                clip.patternId=pattern.id;clip.channelId=channel.id;clip.start=Beat{};clip.sourceOffset=Beat{};
                clip.length=Beat(8);clip.repeat=false;clip.muted=false;clip.row=0;
                if(delayedAutomation){
                    const Beat beforeSeam(framesPerBeat-16,framesPerBeat);
                    before.mixer[0].eqEnabled=true;
                    before.mixer[0].eq[1].hz=431;
                    before.automation={
                        {newId(),{},"eq:0:1:db",true,true,
                            {{newId(),Beat{},-7},{newId(),Beat(1,2),9},{newId(),beforeSeam,-9},{newId(),Beat(5,4),6}}},
                        {newId(),{},"gainDb",true,true,
                            {{newId(),Beat{},-10},{newId(),Beat(1,2),-3},{newId(),beforeSeam,-13},{newId(),Beat(5,4),-5}}}};
                    if(fixture.extension()==".vst3"){
                        const auto effectId=newId();
                        before.mixer[0].effects.push_back({effectId,module,hardTempo?channel.pluginState:std::string{},0,true,{}});
                        before.automation.push_back({newId(),effectId,"plugin:1011",true,true,
                            {{newId(),Beat{},.2},{newId(),Beat(1,2),.7},{newId(),beforeSeam,.1},{newId(),Beat(5,4),.9}}});
                    }
                }
                if(retime)before.automation.push_back({newId(),channel.id,"gainDb",true,false,
                    {{newId(),Beat{},-9},{newId(),Beat(3,4),-2},{newId(),Beat(5,4),-18}}});
                const auto manualParameter=fixture.extension()==".vst3"?1011u:0u;
                if(retimeManual && !manualWithoutLane)
                    before.automation.push_back({newId(),channel.id,"plugin:"+std::to_string(manualParameter),true,false,
                        {{newId(),Beat{},.15},{newId(),Beat(5),.67}}});
                auto after=before;
                if(retime)after.tempo.back().bpm=forward?96:160;
                else if(!toolbar){
                    after.loopStart=forward?Beat(5,4):Beat(1,2);
                    after.loopEnd=forward?Beat(9,4):Beat(3,2);
                }
                const TempoMap nextTempo(after);
                const auto start=std::uint64_t(std::llround(nextTempo.secondsAt(after.loopStart.value())*48000));
                const auto nextEnd=std::uint64_t(std::llround(nextTempo.secondsAt(after.loopEnd.value())*48000));
                const auto initial=activating && (forward || cancelActivation)?nextEnd+64:0;
                const auto seam=activating?std::max(nextEnd,initial+block):
                    std::uint64_t(std::llround(TempoMap(before).secondsAt(before.loopEnd.value())*48000));
                const auto worker=isolated?app.pluginWorkerExecutable(true):std::filesystem::path{};
                auto incoming=std::make_unique<AudioEngine>();
                const auto prepareIncoming=[&]{
                    incoming->setLoop(!linearTempo);incoming->prepare(after,base,48000,false,worker);
                    incoming->seek(linearTempo?0:start,block);
                };
                if(hardTempo)prepareIncoming(); // The reference does not subscribe to the restart trigger.
                const auto signalAt=hardLoop?seam-2*block:std::uint64_t(24576);
#ifdef _WIN32
                ScopedRestartSignal tempoSignal;
                if(hardTempo){
                    require(tempoSignal.arm(!isolated),"Could not arm the active playback receiver");
                    if(tempoSignal.owner)InterlockedExchange(tempoSignal.owner,static_cast<LONG>(GetCurrentThreadId()));
                    tempoSignal.clearMidiChannel=SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_CHANNEL",L"11")!=0;
                    require(tempoSignal.clearMidiChannel &&
                        SetEnvironmentVariableW(L"CENTWEAVE_TEST_VST3_RESTART_MIN_FRAME",std::to_wstring(signalAt).c_str()),
                        "Could not scope the restart trigger to the held receiver");
                }
#endif
                const bool startsLooping=!activating && !linearTempo;
                app.document_=before;app.history_=History{};app.loop_=startsLooping;app.playlistFirstBeat_=0;
                app.engine_.setLoop(startsLooping);app.engine_.prepare(before,base,48000,false,worker);app.engine_.seek(initial);
                app.preparedDocument_=std::make_shared<const Document>(before);
                app.playing_=app.enginePreviewing_=true;
                const auto generation=app.engine_.playbackGeneration();
                const auto *origin=app.engine_.instrument(0),*receiver=app.engine_.renderInstrument(0);
                require(origin && receiver && origin!=receiver && app.engine_.hasPreparedProgramSource(0),
                    "Plugin fixture did not get an independent playback receiver");
                if(!hardTempo)prepareIncoming();
                const auto latency=std::uint64_t(app.engine_.latencyFrames());
                std::unique_ptr<AudioEngine> outgoing;
                if(delayedAutomation && latency && !linearTempo && !hardLoop){
                    outgoing=std::make_unique<AudioEngine>();
                    outgoing->prepare(before,base,48000,false,worker);outgoing->seek(initial);
                    const auto bindings=app.engine_.playbackCompileContext().bindings;
                    require(bindings && std::ranges::any_of(bindings->eq,[](const auto &binding){return binding.target.bus==0 && binding.latency;}),
                        "The EQ automation fixture did not get a downstream delay");
                    if(fixture.extension()==".vst3")require(std::ranges::any_of(bindings->plugins,[](const auto &binding){
                        return binding.bus==0 && binding.latency;
                    }),"The plugin effect automation fixture did not get a downstream delay");
                }
                app.showPlaylist();gui.bringToFront("playlist");frame();frame();
                std::array<float,2*block> pcm{},reference{},outgoingPcm{};
                float beforeError=0;
                bool outgoingPass=true;
                const auto checkPlaying=[&]{
                    if(!app.playing_ || app.engine_.playbackGeneration()!=generation ||
                       app.engine_.renderInstrument(0)!=receiver || app.engine_.instrument(0)!=origin)
                        throw std::runtime_error("Playlist history update interrupted playback: "+app.status_+" / "+app.playbackCompileError_);
                };
                const auto render=[&](unsigned count){
                    const auto position=app.engine_.position();
                    app.engine_.process(pcm.data(),count);
                    if(app.engine_.takePluginProcessingError())
                        throw std::runtime_error("Playlist geometry at "+std::to_string(position)+": "+app.engine_.processingErrorReason());
                    if(outgoing && outgoingPass){
                        outgoing->process(outgoingPcm.data(),count);
                        if(outgoing->takePluginProcessingError())
                            throw std::runtime_error("Outgoing reference: "+outgoing->processingErrorReason());
                        for(unsigned i=0;i<2*count;++i)beforeError=std::max(beforeError,std::abs(pcm[i]-outgoingPcm[i]));
                    }
                    app.engine_.mainThreadTick();frame();checkPlaying();
                    // Isolated receivers are driven on a device-like clock.
                    if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
                };
                render(block);
                if(linearTempo)incoming->process(reference.data(),block);
                const auto renderPair=[&]{
                    render(block);
                    incoming->process(reference.data(),block);
                    if(incoming->takePluginProcessingError())
                        throw std::runtime_error("Linear tempo reference: "+incoming->processingErrorReason());
                };
                const auto manualValue=[&](double value){
                    require(app.engine_.previewTimelineParameter(0,manualParameter,value,true) &&
                            incoming->previewTimelineParameter(0,manualParameter,value,true),
                        "Could not enqueue a held plugin parameter on both timelines");
                };
                const auto releaseManual=[&]{
                    require(app.engine_.previewTimelineRead(0,manualParameter,true) &&
                            incoming->previewTimelineRead(0,manualParameter,true),
                        "Could not release the held plugin parameter on both timelines");
                };
                if(retimeManual){
                    while(app.engine_.position()<block*40)renderPair();
                    manualValue(.86);renderPair();
                    while(app.engine_.position()<block*44)renderPair();
                    manualValue(.31);renderPair();
                    if(!forward){
                        releaseManual();renderPair();
                    }
                    require(pcm==reference,"Initial manual session differs before the tempo edit");
                }
                const auto point=[&](Beat at){
                    const auto area=app.playlistDropRect_;
                    return gui::Vec2{area.x+float(at.value()-app.playlistFirstBeat_)*app.playlistBeatWidth_,area.y-12};
                };
                if(retime){
                    app.tempoEditBeat_=after.tempo.back().at.value();
                    app.tempoEdit_=after.tempo.back().bpm;
                    app.tempoOpen_=true;frame();frame();
                    click(textPoint(localized("Apply tempo point",language)));
                    app.tempoOpen_=false;frame();checkPlaying();
                }else if(toolbar)app.toggleLoop();
                else {
                    gui::Input drag;drag.mouse=point(after.loopStart);frame(drag);
                    drag.buttons[1]=true;drag.presses[1]=1;frame(drag);checkPlaying();
                    drag.buttons[1]=false;drag.presses[1]=0;drag.releases[1]=1;
                    drag.mouse=point(Beat::fromDouble(after.loopEnd.value()-.25));frame(drag);checkPlaying();
                }
                require(app.document_==after,"The loop edit published the wrong draft");
                const auto awaitPublication=[&]{
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    while(!app.engine_.playbackUpdatePending()){
                        app.engine_.mainThreadTick();frame();checkPlaying();
                        if(std::chrono::steady_clock::now()>=deadline)
                            throw std::runtime_error("Playlist history did not prepare: "+app.status_+" / "+app.playbackCompileError_);
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                };
                awaitPublication();
                const auto tempoReceipt=retime && app.pendingSourceReplay_?app.pendingSourceReplay_->loopPublication:
                    std::shared_ptr<LoopPlaybackPublication>{};
                if(retime)require(tempoReceipt && tempoReceipt->phase()==LoopPlaybackPublication::Phase::Queued,
                    "Plugin tempo change did not queue for the playback handoff");
                if(linearTempo){
                    const auto target=lateDrift?std::uint64_t(3*framesPerBeat-block):
                        std::uint64_t(std::ceil(nextTempo.secondsAt(7)*48000))+latency;
                    auto adoptedReceipt=tempoReceipt;
                    if(driftManual && !lateDrift)manualValue(.45);
                    bool released=false,signalled=false,sawRestart=false;
                    std::uint64_t hardStart=UINT64_MAX,restartedAt=0,restartGap=0;
                    float worst=0,peak=0,restartWorst=0;
                    auto firstMismatch=UINT64_MAX,adoptedAt=UINT64_MAX;
                    while(app.engine_.position()<target){
                        const auto at=app.engine_.position();
#ifdef _WIN32
                        if(hardTempo && !signalled && at>=24576){
                            require(SetEvent(tempoSignal.event),"Could not signal a playing VST3 receiver");
                            signalled=true;hardStart=at;
                        }
#endif
                        if(lateDrift && at==block*155)manualValue(.45);
                        if(retimeManual && forward && !lateDrift && !released &&
                           at>=std::uint64_t(std::ceil(nextTempo.secondsAt(4)*48000))){
                            releaseManual();released=true;
                        }
                        renderPair();
                        if(hardTempo){
                            const bool rebuilding=app.engine_.linearPlaybackRestartPending();
                            sawRestart|=rebuilding;
                            if(sawRestart && !rebuilding && !restartedAt)restartedAt=app.engine_.position();
                        }
                        if(app.pendingSourceReplay_)adoptedReceipt=app.pendingSourceReplay_->loopPublication;
                        if(adoptedReceipt->phase()==LoopPlaybackPublication::Phase::Adopted && adoptedAt==UINT64_MAX)
                            adoptedAt=app.engine_.position();
                        for(unsigned i=0;i<2*block;++i){
                            const auto sample=at+i/2;
                            const auto error=std::abs(pcm[i]-reference[i]);
                            if(sample>=hardStart && (!restartedAt || sample<restartedAt+latency+256)){
                                restartWorst=std::max(restartWorst,error);
                                if(!(i%2) && std::abs(reference[i])>1e-4f && std::abs(pcm[i])<1e-6f)++restartGap;
                                continue;
                            }
                            if(error>1e-5f && firstMismatch==UINT64_MAX)firstMismatch=sample;
                            worst=std::max(worst,error);
                            peak=std::max(peak,std::abs(reference[i]));
                        }
                    }
                    std::cout<<"PLAYLIST_LINEAR_TEMPO kind="<<kind<<" isolated="<<isolated<<" ramp="<<forward
                             <<" manual="<<retimeManual<<" nonlane="<<manualWithoutLane<<" drift="<<driftManual
                             <<" late="<<lateDrift<<" resubmitted="<<(adoptedReceipt!=tempoReceipt)
                             <<" hard="<<hardTempo<<" restarted="<<restartedAt<<" gapSamples="<<restartGap
                             <<" restartError="<<restartWorst
                             <<" latency="<<latency<<" adoptedBy="<<adoptedAt<<" frames="<<app.engine_.position()
                             <<" peak="<<peak<<" error="<<worst<<" firstMismatch="<<firstMismatch<<std::endl;
                    if(hardTempo){
#ifdef _WIN32
                        require(signalled && WaitForSingleObject(tempoSignal.ack,0)==WAIT_OBJECT_0 && restartedAt,
                            "The active VST3 did not report and complete its hard restart");
#endif
                        require(!restartGap && adoptedReceipt!=tempoReceipt && adoptedAt>=restartedAt,
                            "The tempo replay did not restage after the hard restart with audible continuity");
                    }
                    if(driftManual || hardTempo)
                        require(tempoReceipt->phase()==LoopPlaybackPublication::Phase::ObsoleteHistory,
                            "The first tempo plan did not report its obsolete manual history");
                    if(lateDrift)
                        require(adoptedAt==UINT64_MAX && !app.engine_.playbackUpdatePending() &&
                            !app.playbackCompileTicket_ && app.preparedDocument_ && *app.preparedDocument_==before &&
                            app.document_==after && peak>1e-5f && worst<1e-5f,
                            "A stale manual history changed the playing DSP or discarded the edited score");
                    else require((!driftManual || adoptedReceipt!=tempoReceipt) && adoptedAt<(hardTempo?5:3)*framesPerBeat &&
                        app.preparedDocument_ && *app.preparedDocument_==after &&
                        (!retimeManual || !forward || released) &&
                        !app.engine_.loopEnabled() && peak>1e-5f && worst<1e-5f,
                        "Linear plugin tempo did not preserve the sustained note, MIDI controls and automation");
                    continue;
                }
#ifdef _WIN32
                if(hardLoop){
                    auto receipt=tempoReceipt;
                    unsigned oldWraps=0;
                    while(app.engine_.position()<signalAt)render(block);
                    const auto triggerFrame=app.engine_.position();
                    require(triggerFrame<seam && SetEvent(tempoSignal.event),
                        "Could not signal the active receiver before its first wrap");
                    std::uint64_t adoptedOpening=0;
                    bool adopted=false;
                    const auto maxBlocks=unsigned(4*seam/block);
                    for(unsigned i=0;i<maxBlocks;++i){
                        const auto at=app.engine_.position();
                        const auto cursorBefore=app.engine_.playbackCursorSnapshot();
                        require(cursorBefore && cursorBefore->frame>=at && cursorBefore->loopEnd==seam,
                            "Old playback was changed before the loop handoff");
                        if(!insideCallback && at<seam)render(unsigned(std::min<std::uint64_t>(block,seam-at)));
                        else render(block);
                        if(app.pendingSourceReplay_)receipt=app.pendingSourceReplay_->loopPublication;
                        const auto cursor=app.engine_.playbackCursorSnapshot();
                        require(cursor && cursor->loop,"The loop was disabled during restart");
                        if(receipt->phase()==LoopPlaybackPublication::Phase::Adopted){
                            require(cursor->loopStart==start && cursor->loopEnd==nextEnd && cursor->frame>=start,
                                "The new loop did not start at its retimed entrance");
                            adoptedOpening=cursor->frame-start;
                            require(adoptedOpening<=block,"The speed change did not publish inside the wrap callback");
                            adopted=true;
                            break;
                        }
                        if(cursor->frame<at)++oldWraps;
                        require(cursor->loopEnd==seam && app.preparedDocument_ && *app.preparedDocument_==before,
                            "An unacknowledged speed change modified the old loop");
                    }
                    require(WaitForSingleObject(tempoSignal.ack,0)==WAIT_OBJECT_0,
                        "The playing VST3 did not receive its hard restart");
                    if(!adopted || !oldWraps)
                        throw std::runtime_error("Hard restart loop handoff: isolated="+std::to_string(isolated)+
                            " in-block="+std::to_string(insideCallback)+" old wraps="+std::to_string(oldWraps)+
                            " adopted="+std::to_string(adopted)+" phase="+std::to_string(int(receipt->phase()))+
                            " / "+app.status_+" / "+app.playbackCompileError_);
                    if(adoptedOpening)incoming->process(reference.data(),unsigned(adoptedOpening));
                    float worst=0,peak=0;
                    std::uint64_t compared=0;
                    const auto settling=latency+2048;
                    for(auto at=adoptedOpening;at<settling+4096;at+=block){
                        render(block);
                        incoming->process(reference.data(),block);
                        require(!incoming->takePluginProcessingError(),"The retimed loop reference lost plugin audio");
                        for(unsigned i=0;i<2*block;++i)if(at+i/2>=settling){
                            worst=std::max(worst,std::abs(pcm[i]-reference[i]));
                            peak=std::max(peak,std::abs(reference[i]));
                            ++compared;
                        }
                    }
                    std::cout<<"PLAYLIST_LOOP_HARD_TEMPO isolated="<<isolated<<" inBlock="<<insideCallback
                             <<" signal="<<triggerFrame<<" oldWraps="<<oldWraps<<" newPrefix="<<adoptedOpening
                             <<" latency="<<latency<<" compared="<<compared/2<<" peak="<<peak
                             <<" error="<<worst<<std::endl;
                    require(app.preparedDocument_ && *app.preparedDocument_==after && !app.engine_.playbackUpdatePending(),
                        "The control thread did not settle the adopted loop after the latency drain");
                    require(compared && peak>1e-5f && worst<1e-5f,
                        "The retimed loop rendered different held notes or control state after its latency drain");
                    continue;
                }
#endif
                if(rearm){
                    const auto position=app.engine_.position();
                    app.toggleLoop();app.toggleLoop();
                    require(!app.engine_.loopEnabled(),"Rearming exposed the previously installed loop");
                    render(block);
                    require(app.engine_.position()==position+block && !app.engine_.loopEnabled(),
                        "An expired activation intercepted the linear playback");
                    awaitPublication();
                }
                require(app.engine_.loopEnabled()==!activating,"Prepared range enabled before reaching its first end");
                if(cancelActivation){
                    const auto position=app.engine_.position();
                    app.toggleLoop();render(block);
                    require(!app.engine_.loopEnabled() && !app.loop_ && app.engine_.position()==position+block &&
                        app.preparedDocument_ && *app.preparedDocument_==before,
                        "Cancelling a ready loop still moved the playback cursor");
                    std::cout<<"PLAYLIST_HISTORY cancelled kind="<<kind<<" isolated="<<isolated<<std::endl;
                    continue;
                }
                while(app.engine_.position()<seam){
                    const auto remaining=seam-app.engine_.position();
                    if(insideCallback && remaining<block)break;
                    render(unsigned(std::min<std::uint64_t>(block,remaining)));
                    require(app.preparedDocument_ && *app.preparedDocument_==before &&
                        app.engine_.loopEnabled()==!activating,"Plugin geometry went live before its outgoing seam");
                }
                float prefixError=0,prefixPeak=0;
                std::uint64_t prefixCompared=0,firstMismatch=UINT64_MAX;
                float firstActual=0,firstExpected=0;
                const auto comparePrefix=[&](std::uint64_t at,unsigned frames,unsigned offset=0u){
                    if(!outgoing || at>=latency)return;
                    outgoing->process(outgoingPcm.data(),frames);
                    if(outgoing->takePluginProcessingError())
                        throw std::runtime_error("Outgoing prefix: "+outgoing->processingErrorReason());
                    for(unsigned i=0;i<2*frames && at+i/2<latency;++i){
                        const auto delta=std::abs(pcm[2*offset+i]-outgoingPcm[i]);
                        prefixError=std::max(prefixError,delta);
                        if(delta>1e-5f && firstMismatch==UINT64_MAX){
                            firstMismatch=at+i/2;firstActual=pcm[2*offset+i];firstExpected=outgoingPcm[i];
                        }
                        prefixPeak=std::max(prefixPeak,std::abs(outgoingPcm[i]));
                        ++prefixCompared;
                    }
                };
                const auto oldFrames=unsigned(seam-app.engine_.position());
                const auto newFrames=block-oldFrames;
                if(outgoing && oldFrames)outgoing->process(outgoingPcm.data(),oldFrames);
                outgoingPass=false;
                render(block);incoming->process(reference.data(),newFrames);comparePrefix(0,newFrames,oldFrames);
                const auto cursor=app.engine_.playbackCursorSnapshot();
                require(cursor && cursor->loop && cursor->frame==start+newFrames && cursor->loopStart==start &&
                    cursor->loopEnd==nextEnd && (retime?tempoReceipt->phase()==LoopPlaybackPublication::Phase::Adopted:
                        app.preparedDocument_ && *app.preparedDocument_==after && !app.engine_.playbackUpdatePending()),
                    "New plugin loop did not publish at the outgoing seam");
                float error=0,peak=0;
                std::uint64_t compared=0,firstStableMismatch=UINT64_MAX;
                const auto settling=delayedAutomation?2048u:block;
                const auto compareThrough=latency+settling+4096+(retime?nextEnd-start:0);
                for(std::uint64_t at=newFrames;at<compareThrough;at+=block){
                    render(block);incoming->process(reference.data(),block);comparePrefix(at,block);
                    if(incoming->takePluginProcessingError())
                        throw std::runtime_error("Reference playlist geometry: "+incoming->processingErrorReason());
                    for(unsigned i=0;i<2*block;++i)if(at+i/2>=latency+settling){
                        const float delta=std::abs(pcm[i]-reference[i]);
                        if(delta>1e-5f && firstStableMismatch==UINT64_MAX)firstStableMismatch=at+i/2;
                        error=std::max(error,delta);
                        peak=std::max(peak,std::abs(reference[i]));++compared;
                    }
                }
                std::cout<<"PLAYLIST_HISTORY kind="<<kind<<" isolated="<<isolated<<" forward="<<forward
                         <<" activating="<<activating<<" toolbar="<<toolbar<<" rearm="<<rearm<<" inBlock="<<(oldFrames!=0)
                         <<" automation="<<delayedAutomation<<" retime="<<retime<<" latency="<<latency<<" compared="<<compared
                         <<" peak="<<peak<<" error="<<error<<" prefixCompared="<<prefixCompared
                         <<" prefixPeak="<<prefixPeak<<" beforeError="<<beforeError<<" prefixError="<<prefixError;
                if(firstMismatch!=UINT64_MAX)std::cout<<" firstMismatch="<<firstMismatch
                    <<" actual="<<firstActual<<" expected="<<firstExpected;
                if(firstStableMismatch!=UINT64_MAX)std::cout<<" firstStableMismatch="<<firstStableMismatch;
                std::cout<<std::endl;
                if(outgoing)require(beforeError<1e-5f && prefixCompared==2*latency && prefixPeak>1e-6f && prefixError<1e-5f,
                    "The outgoing delay prefix used the wrong automation");
                require(compared && peak>1e-6f && error<1e-5f && !incoming->takePluginProcessingError(),
                    "New plugin loop did not match its independently prepared MIDI history");
                if(retime)require(app.preparedDocument_ && *app.preparedDocument_==after &&
                    !app.engine_.playbackUpdatePending(),"The new tempo was not acknowledged after the latency drained");
            }
            app.stop();return 0;
        }
        if(test == "playlist") {
            app.showPlaylist();gui.bringToFront("playlist");frame();frame();
            const auto document = app.document_;
            const auto grid = app.playlistDropRect_;
            click({grid.x + 2 * app.playlistBeatWidth_, grid.y - 12});
            require(std::abs(app.seekBeat_ - (app.playlistFirstBeat_ + 2)) < 1e-6, "Playlist ruler did not seek");
            require(app.document_ == document, "Playlist cursor modified the document");
            shot("playlist");

            auto checkLoopDrag=[&](bool initiallyLooping,bool cancelActivation,bool isolated=false,bool ahead=false){
                app.stop();
                auto before=document;
                before.tempo.clear();before.bpm=120;before.loopRange=true;
                before.loopStart=Beat{};before.loopEnd=Beat(4);
                before.channels.resize(1);before.patterns.resize(1);before.clips.resize(1);
                auto &channel=before.channels.front();
                const bool native=!fixture.empty();
                const bool mapped=native && fixture.extension()==".vst3";
                channel.kind=native?(mapped?"vst3":"clap"):"sf2";
                channel.asset=native?pathToUtf8(std::filesystem::absolute(fixture)):"resources/soundfonts/UprightPianoKW-small.sf2";
                auto &pattern=before.patterns.front();
                pattern.notes={{newId(),Beat{},Beat(6),{PitchBinding::AbsoluteHz,431},.7,channel.id}};
                pattern.midiControls.clear();
                if(!native || mapped)pattern.midiControls={{newId(),Beat(1,4),channel.id,0,7,70,false}};
                auto &clip=before.clips.front();
                clip.patternId=pattern.id;clip.channelId=channel.id;clip.start=Beat{};
                clip.sourceOffset=Beat{};clip.length=Beat(8);clip.repeat=false;clip.muted=false;clip.row=0;
                app.document_=before;app.history_=History{};app.loop_=initiallyLooping;app.playlistFirstBeat_=0;
                const auto worker=isolated?app.pluginWorkerExecutable(true):std::filesystem::path{};
                app.engine_.setLoop(initiallyLooping);app.engine_.prepare(before,base,48000,false,worker);app.engine_.seek(36000);
                require(!app.engine_.hasPreparedProgramSource(0),"Fixture unexpectedly used an independent program receiver");
                app.preparedDocument_=std::make_shared<const Document>(before);
                app.playing_=app.enginePreviewing_=true;
                std::array<float,512> pcm{};
                constexpr unsigned block=256,framesPerBeat=24000;
                app.engine_.process(pcm.data(),block);
                frame();
                const auto generation=app.engine_.playbackGeneration();
                const auto *instrument=app.engine_.instrument(0);
                auto after=before;after.loopStart=Beat(1,2);after.loopEnd=ahead?Beat(9,4):Beat(1);
                std::vector<std::uint8_t> referenceMappedState;
                if(mapped){
                    auto reference=std::make_unique<AudioEngine>();
                    reference->prepare(after,base,48000,false);
                    const auto state=reference->playbackCompileContext().midi;
                    require(state && state->loop.size()==1 && !state->loop.front().state.empty(),
                        "Reference did not capture a mapped loop-entry controller");
                    referenceMappedState=state->loop.front().state;
                }
                const auto checkPlaying=[&]{
                    require(app.playing_ && app.engine_.playbackGeneration()==generation &&
                            app.engine_.instrument(0)==instrument,
                            "Playlist range edit stopped playback or replaced the source");
                };
                const auto publish=[&](const Document &expected,std::uint64_t nextFrame,bool cancelQueuedEnable=false){
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    while(!app.engine_.playbackUpdatePending()){
                        frame();checkPlaying();
                        if(std::chrono::steady_clock::now()>=deadline)
                            throw std::runtime_error("Playlist range never queued: "+app.status_+" / "+app.playbackCompileError_);
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    if(cancelQueuedEnable){
                        require(app.loopRangeActivation_.has_value(),"There was no pending loop activation to cancel");
                        app.toggleLoop();
                    }
                    app.engine_.process(pcm.data(),block);
                    require(!app.engine_.takePluginProcessingError(),"Playlist range caused a plugin audio error");
                    app.engine_.mainThreadTick();frame();checkPlaying();
                    if(mapped && expected==after){
                        const auto midi=app.engine_.playbackCompileContext().midi;
                        require(midi && midi->loop.size()==1 && midi->loop.front().state==referenceMappedState,
                            "Live VST3 loop did not retain the prepared CC state");
                    }
                    const auto cursor=app.engine_.playbackCursorSnapshot();
                    require(cursor && cursor->loop==!cancelActivation && app.loop_==!cancelActivation &&
                            !app.loopRangeActivation_ && cursor->loopStart==expected.loopStart.value()*framesPerBeat &&
                            cursor->loopEnd==expected.loopEnd.value()*framesPerBeat && cursor->frame==nextFrame,
                            "Playlist range published at the wrong audio position");
                    require(app.preparedDocument_ && *app.preparedDocument_==expected &&
                            app.document_==expected && !app.engine_.playbackUpdatePending(),
                            "The Playlist and published range diverged");
                };
                auto rulerPoint=[&](double beat){
                    const auto area=app.playlistDropRect_;
                    return gui::Vec2{area.x+float(beat-app.playlistFirstBeat_)*app.playlistBeatWidth_,area.y-12};
                };
                gui::Input right;
                right.mouse=rulerPoint(.5);frame(right);
                right.buttons[1]=true;right.presses[1]=1;frame(right);checkPlaying();
                right.presses[1]=0;right.mouse=rulerPoint(1);frame(right);checkPlaying();
                require(app.rangeDragging_ && *app.preparedDocument_==before && !app.engine_.playbackUpdatePending(),
                        "Drag preview published the range before release");
                // The final pointer movement may arrive with the button-up event.
                right.mouse=rulerPoint(ahead?2:.75);right.buttons[1]=false;right.releases[1]=1;frame(right);checkPlaying();
                require(!app.rangeDragging_ && app.document_==after,"Right drag selected the wrong loop range");
                require(app.engine_.loopEnabled()==initiallyLooping,"Loop armed before its range was ready");
                const auto voices=instrument->logicalVoices();
                const auto nextFrame=cancelActivation || ahead?app.engine_.position()+block:framesPerBeat/2+block;
                publish(after,nextFrame,cancelActivation);
                if(ahead)require(voices>0 && instrument->logicalVoices()==voices,
                    "A future loop boundary interrupted the active plugin note");

                const auto beforeUndo=app.engine_.position();
                key(gui::Key::Z,gui::ModCtrl);
                require(app.document_==before,"Loop range changes fragmented into multiple undo steps");
                publish(before,beforeUndo+block);
                const auto beforeRedo=app.engine_.position();
                key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
                require(app.document_==after,"Redo did not restore the loop range");
                publish(after,beforeRedo+block);

                std::cout<<"PASS Playlist live loop "<<channel.kind<<" isolated="<<isolated<<" ahead="<<ahead
                         <<" initiallyLooping="<<initiallyLooping<<" cancelActivation="<<cancelActivation
                         <<" right drag, one-block adoption, undo/redo\n";
            };
            if(fixture.empty()){
                checkLoopDrag(true,false);
                checkLoopDrag(false,false);
                checkLoopDrag(false,true);
            }else for(const bool isolated:{false,true}){
                checkLoopDrag(true,false,isolated);
                checkLoopDrag(false,false,isolated,true);
            }
            app.stop();return 0;
        }
        if(test == "mixer") {
            const double originalGain = app.document_.masterGain;
            app.mixerWin_.open = true;gui.bringToFront("mixer");frame();frame();
            // Type into the Master dB box through the actual number widget.
            char gainLabel[32];std::snprintf(gainLabel, sizeof(gainLabel), "%.1f", 20 * std::log10(originalGain));
            std::optional<gui::Vec2> gainPoint;
            for(const auto *list : gui.drawOrder())
                for(const auto &command : list->commands())
                    if(command.type == gui::DrawCmd::Text && command.rect.x < app.mixerWin_.rect.x + 75 &&
                       command.rect.y > app.mixerWin_.rect.y &&
                       std::string_view(list->textData()).substr(command.offset, command.count) == gainLabel)
                        gainPoint = gui::Vec2{command.rect.cx(), command.rect.cy()};
            require(gainPoint.has_value(), "Master dB readout was not rendered");
            click(*gainPoint, 2);
            gui::Input input;input.text = "-12";frame(input);key(gui::Key::Enter);
            require(std::abs(app.document_.masterGain - std::pow(10., -12./20)) < 1e-6, "Mixer dB typing did not change gain");
            key(gui::Key::Z, gui::ModCtrl);
            require(std::abs(app.document_.masterGain - originalGain) < 1e-6, "Mixer dB edit did not undo");
            shot("mixer");return 0;
        }
        if(test == "dialogs") {
            bool completed = false;
            const auto fixture = output / "dialog-fixture";
            std::filesystem::create_directories(fixture / "subfolder");
            std::ofstream(fixture / "sample.wav") << "fixture";
            std::ofstream(fixture / "hidden.txt") << "fixture";
            app.fileDirectory_ = fixture;
            app.requestFile(FileDialogKind::AudioFile, [&](const auto &path) {completed = path.filename() == "sample.wav";});
            require(app.fileRequest_.has_value() && app.fileEntries_.size() == 2, "Built-in file filter omitted folder/audio or included unrelated file");
            shot("file-dialog");
            key(gui::Key::Escape);
            require(!app.fileRequest_ && !completed, "Cancel invoked the file callback");
            app.requestFile(FileDialogKind::AudioFile, [&](const auto &path) {completed = path.filename() == "sample.wav";});
            frame();frame();
            click(textPoint("sample.wav"), 2);
            require(completed && !app.fileRequest_, "Double-clicking a file did not complete the browser");
            // Saving over an existing Unicode path requires explicit confirmation.
            const auto existing = fixture / pathFromUtf8("已有工程.cwv");
            std::ofstream(existing) << "original";
            int writes = 0;
            app.requestFile(FileDialogKind::ProjectSave, [&](const auto &path) {++writes;std::ofstream(path) << "replaced";});
            app.fileName_ = pathToUtf8(existing.filename());frame();frame();
            click(textPoint(localized("Save", language)));frame();frame();
            require(app.fileOverwrite_.has_value() && writes == 0, "Save overwrote a file without confirmation");
            shot("overwrite-confirmation");
            click(textPoint(localized("Cancel", language)));frame();frame();
            require(!app.fileOverwrite_ && app.fileRequest_ && writes == 0, "Overwrite cancellation closed browser or wrote file");
            click(textPoint(localized("Save", language)));frame();frame();
            click(textPoint(localized("Replace", language)));frame();
            std::ifstream saved(existing);std::string contents;saved >> contents;
            require(!app.fileRequest_ && writes == 1 && contents == "replaced", "Confirmed overwrite did not save exactly once");
            // Native picker success, cancellation, and error use the same request path.
            app.fileRequest_.reset();
            app.fileChooser_ = [&](FileDialogKind) {return std::optional{fixture / "sample.wav"};};
            app.requestFile(FileDialogKind::AudioFile, [&](const auto &path) {completed = path.filename() == "sample.wav";});
            require(completed && !app.fileRequest_, "Native result did not reach callback");
            completed = false;
            app.fileChooser_ = [](FileDialogKind) {return std::optional{std::filesystem::path{}};};
            app.requestFile(FileDialogKind::AudioFile, [&](const auto &) {completed = true;});
            require(!completed && !app.fileRequest_, "Native cancellation opened fallback or called callback");
            app.fileChooser_ = [](FileDialogKind) -> std::optional<std::filesystem::path> {throw std::runtime_error("picker unavailable");};
            app.requestFile(FileDialogKind::AudioFile, [&](const auto &) {completed = true;});
            require(!completed && app.status_ == "picker unavailable", "Native error was not surfaced");
            return 0;
        }
        shot("workspace");
        app.showPianoRoll();
        shot("piano-roll");
        app.rollWin_.open = false;
        app.mixerWin_.open = true;
        gui.bringToFront("mixer");
        shot("mixer");
        app.channelSettingsOpen_ = true;
        shot("channel-settings");
        app.channelSettingsOpen_ = false;
        app.tuningOpen_ = true;
        shot("tuning");
        app.tuningOpen_ = false;
        app.exportSettingsOpen_ = true;
        shot("export");
        app.exportSettingsOpen_ = false;
        app.requestFile(FileDialogKind::AudioFile, [](const std::filesystem::path &) {});
        shot("file-dialog");
        app.fileRequest_.reset();
        // A menu opened by a click on the menu bar.
        gui::Input input;
        input.mouse = {110, 12};
        frame(input);
        input.buttons[0] = true;input.presses[0] = 1;
        frame(input);
        input.buttons[0] = false;input.presses[0] = 0;input.releases[0] = 1;
        frame(input);
        input.releases[0] = 0;
        for (int i = 0; i < 3; ++i) frame(input);
        surface.resize(int(width), int(height));
        {
            gui::Renderer renderer(surface);
            renderer.clear(gui.theme().desktop);
            for(const auto *list:gui.drawOrder())renderer.render(*list);
        }
        gui::writePng(surface, output / (std::string("menu") + (language == Language::Chinese ? "-zh" : "-en") + (light ? "-light" : "-dark") + ".png"));
        return 0;
    }
};
int runUiScreenshots(const std::filesystem::path &base, const std::filesystem::path &output, Language language, bool light) {
    return UiTests::run(base, output, language, light, "smoke");
}
int runUiTest(const std::filesystem::path &base, const std::filesystem::path &output, Language language, bool light, std::string_view test,const std::filesystem::path &fixture,bool texturePresent) {
#ifdef _WIN32
    if(test.starts_with("audition-restart-device-")){
        const auto mode=test.substr(std::string_view("audition-restart-device-").size());
        const bool isolated=mode.starts_with("isolated");
        const auto trigger=mode.substr(isolated?8u:std::min(mode.size(),std::size_t(6)));
        if((isolated || mode.starts_with("native")) && (trigger.empty() || trigger=="-wake" || trigger=="-live"))
            return UiTests::checkDeviceOriginRestart(base,fixture,isolated,!trigger.empty(),trigger=="-live");
    }
    if(test=="plugin-channel-mode-device" || test=="plugin-channel-mode-device-isolated" ||
       test=="plugin-channel-mode-batch-device" || test=="plugin-channel-mode-batch-device-isolated")
        return UiTests::checkDeviceChannelModes(base,fixture,output,test.ends_with("-isolated"),
                                                test.starts_with("plugin-channel-mode-batch"));
    if(test=="playlist-sf2-linear" || test=="midi-realtime" || test=="midi-sysex" || test=="midi-sysex-recording" || test=="midi-cc" || test=="midi-mpe" || test=="midi-program" || test=="midi-events" ||
       test=="workflow-interactions" || test=="shortcut-focus" || test=="sf2-deadline-retry" || test.starts_with("future-cc-") || test.starts_with("sysex-note-update") || test=="tempo-sampler" || test.starts_with("tempo-sampler-device") || test=="smoke" ||
       test=="roll" || test=="playlist" || test.starts_with("playlist-plugin-history") || test=="spectral-mask" || test=="audio-loop" || test=="audio-punch" || test=="audio-comp" || test.starts_with("transport") ||
       test=="sf2-control-history" || test=="sampler-control-history" || test.starts_with("plugin-program-preset") ||
       test.starts_with("plugin-restart") || test.starts_with("plugin-midi-cc") || test.starts_with("plugin-midi-history") || test.starts_with("plugin-loop-first") || test.starts_with("plugin-loop-history") ||
       test.starts_with("plugin-mpe-output") || test.starts_with("clap-audio-layout") || test.starts_with("steppe-hot-layout") || test.starts_with("steppe-cc-hot-layout") || test.starts_with("ordrumbox-program") || test.starts_with("plugin-clap-native-parameter") ||
       test.starts_with("plugin-native-parameter") || test.starts_with("plugin-loop-native-parameter") ||
       test.starts_with("plugin-input-parameter") || test.starts_with("effect-loop-") || test=="eq-loop-take"){
        // These headless cases drive the native audio callback from inside the
        // UI fixture. Give that combined call stack room on a test-only thread.
        using Task=std::packaged_task<int()>;
        Task task([&]{return UiTests::run(base,output,language,light,test,fixture,texturePresent);});
        auto result=task.get_future();
        struct Runner {
            static unsigned __stdcall run(void *data){(*static_cast<Task *>(data))();return 0;}
        };
        auto thread=reinterpret_cast<HANDLE>(_beginthreadex(nullptr,8*1024*1024,Runner::run,&task,STACK_SIZE_PARAM_IS_A_RESERVATION,nullptr));
        if(!thread)throw std::runtime_error("Cannot start the UI audio test thread");
        WaitForSingleObject(thread,INFINITE);
        CloseHandle(thread);
        return result.get();
    }
#endif
    return UiTests::run(base, output, language, light, test,fixture,texturePresent);
}
} // namespace cw
