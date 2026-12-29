// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "mixer/LatencyLayout.h"
#include "mixer/LatencyDelay.h"
#include "mixer/PluginBypass.h"
#include "mixer/BusEffects.h"
#include "engine/AudioEngine.h"
#include "engine/DirectSourceRender.h"
#include "engine/MasterInsertSchedule.h"
#include "engine/ScopedDspDenormals.h"
#include "plugins/DirectPluginReceiver.h"
#include "plugins/HostPitch.h"
#include "plugins/NativeSourceStaging.h"
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/RemoteInstrument.h"
#include <chrono>
#include <span>
#include <string_view>
#include <optional>
#include <tuple>
#include "instruments/sampler/SampleAsset.h"
#include "plugins/PluginHost.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include "ui/MixEditCommit.h"
#include <sndfile.h>
#include <memory>
#include "../tools/RealtimeAllocationTrace.h"
#include <array>
#include <bit>
#include <cmath>
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <atomic>
#ifdef _WIN64
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
template<class F> static void rejects(F action){bool rejected=false;try{action();}catch(const std::exception&){rejected=true;}check(rejected,"Invalid latency graph was accepted");}
// Plugin and limiter delays are represented by independent rings. Compensation
// rings use the production layout. Verify PCM, including both stereo channels,
// across irregular callback boundaries rather than only adding delay integers.
static void impulse(std::initializer_list<std::uint32_t> stages,std::uint32_t expected){
    std::vector<LatencyDelay> delays(stages.size());std::size_t stage=0;
    for(auto frames:stages)delays[stage++].prepare(frames);
    constexpr std::array<int,5> blocks{1,17,64,7,256};
    std::array<float,512> pcm{};std::uint32_t position=0;unsigned block=0,peaks=0;
    while(position<expected+512){
        const auto count=blocks[block++%blocks.size()];pcm.fill(0);
        if(!position){pcm[0]=1;pcm[1]=-.25f;}
        for(auto &delay:delays)delay.process(pcm.data(),count);
        for(int i=0;i<count;++i){
            const bool atPeak=position+i==expected;
            check(pcm[2*i]==(atPeak?1.f:0.f) && pcm[2*i+1]==(atPeak?-.25f:0.f),"Compensated impulse is misaligned or duplicated");
            peaks+=atPeak;
        }
        position+=count;
    }
    check(peaks==1,"Impulse disappeared");
}

// Independent time-domain oracle: the source is a known aperiodic stereo
// sequence. Expected taps refer to absolute source time, never to ring indices
// or previously returned samples. Binary input fractions keep float error small.
static float inputAt(std::uint64_t frame,unsigned side){
    auto bits=std::uint32_t(frame)*2654435761u+std::uint32_t(side)*2246822519u;
    bits^=bits>>13;bits*=3266489917u;bits^=bits>>16;
    return float(int(bits&2047u)-1024)/1024.f;
}
// Explicit, hardware-independent timing mode. No wall-clock test threshold.
static void benchBusEffects(){
    ScopedDspDenormals denormals;
    const auto measure=[](const char *name,MixerStrip strip,float level,auto process){
        constexpr int frames=128, blocks=8192;
        BusEffects fx;
        fx.prepare(48000,strip);
        std::array<float,frames*2> input{};
        for(int i=0;i<frames*2;++i)input[i]=level*inputAt(i/2,i%2);
        std::uint32_t checksum=0;
        const auto render=[&](int n){
            for(int block=0;block<n;++block){
                auto audio=input;
                process(fx,audio.data(),frames);
                checksum=checksum*31+std::bit_cast<std::uint32_t>(audio[block%audio.size()]);
            }
        };
        render(256);
        std::array<double,5> timings{};
        for(auto &ns:timings){
            const auto start=std::chrono::steady_clock::now();
            render(blocks);
            ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count()/(blocks*frames);
        }
        std::sort(timings.begin(),timings.end());
        std::cout<<"BUS_EFFECTS "<<name<<" rate=48000 block="<<frames
                 <<" median_ns_per_stereo_frame="<<timings[2]<<" checksum="<<checksum<<'\n';
    };
    const auto delay=[](BusEffects &fx,float *pcm,int n){fx.delay(pcm,n);};
    const auto compressor=[](BusEffects &fx,float *pcm,int n){fx.processCompression(pcm,n,nullptr);};
    MixerStrip strip;
    measure("delay-bypassed",strip,.8f,delay);
    strip.delayEnabled=true;
    measure("delay-feedback",strip,.8f,delay);
    strip.compressorEnabled=true;
    measure("compressor-below",strip,.02f,compressor);
    measure("compressor-above",strip,.8f,compressor);
    strip.limiterEnabled=true;
    strip.limiterCeilingDb=-9;
    measure("limiter",strip,.8f,[](BusEffects &fx,float *pcm,int n){fx.limit(pcm,n);});
}
static void stereoDelayHistory(){
    using P=BuiltinEffectParameter;
    BusEffects fx;
    fx.prepare(48000);
    std::vector<float> history;
    const auto run=[&](int frames,bool enabled,int ms,double wet,double feedback){
        fx.setBuiltinAutomation(P::DelayEnabled,enabled);
        fx.setBuiltinAutomation(P::DelayTime,ms);
        fx.setBuiltinAutomation(P::DelayMix,wet);
        fx.setBuiltinAutomation(P::DelayFeedback,feedback);
        const double mix=enabled?wet*.01:0, fb=enabled?feedback*.01:0;
        const auto offset=std::size_t(ms)*48*2;
        constexpr int sizes[]{1,73,256,17,32};
        for(unsigned block=0;frames>0;++block){
            const auto n=std::min(frames,sizes[block%std::size(sizes)]);
            std::array<float,512> pcm{},expected{};
            for(int i=0;i<n*2;++i){
                // Absolute time, independent of the DSP's circular buffer.
                const auto pos=history.size();
                const float in=pcm[i]=pos%53==0?-0.f:inputAt(pos/2,pos%2)*.5f;
                const float echo=pos>=offset?history[pos-offset]:0.f;
                history.push_back(float(in+echo*fb));
                expected[i]=float(in*(1-mix)+echo*mix);
            }
            probe::Allocations trace;
            probe::enter(&trace);fx.delay(pcm.data(),n);probe::leave();
            check(!trace.allocations && !trace.deallocations,"Stereo delay allocated on audio");
            check(std::bit_cast<std::array<std::uint32_t,512>>(pcm)==std::bit_cast<std::array<std::uint32_t,512>>(expected),
                  "Stereo delay changed bypass history, signed zero, tap timing or feedback");
            frames-=n;
        }
    };
    run(96173,false,375,20,30); // wrap while bypassed
    run(511,true,2000,100,0);
    run(839,true,1,0,75); // feedback is still live at zero wet
    run(95111,true,1,75,50); // wrap while active
    run(65,true,8,0,0);
    run(97,true,1,100,0);
    fx.reset();
    history.clear();
    run(73,true,1,100,80);
    run(701,true,2000,100,50); // jump back across the invalidated region
    fx.reset();
    fx.reset();
    history.clear();
    run(17,false,1,0,0);
    run(95,true,1,80,60); // the first valid tap lands inside the block
    fx.prepare(48000); // a retained allocation must still start silent
    history.clear();
    run(96300,true,2000,90,25);
    fx.reset();
}
static void compressorGainLaw(){
    using P=BuiltinEffectParameter;
    MixerStrip strip;
    strip.compressorEnabled=true;
    strip.attackMs=.1;
    strip.releaseMs=1;
    BusEffects fx;
    fx.prepare(48000,strip);
    const double attack=std::exp(-1/(48000.*strip.attackMs*.001));
    const double release=std::exp(-1/(48000.*strip.releaseMs*.001));
    double envelope=0;
    const auto run=[&](int n,double threshold,double ratio,float level,bool external){
        fx.setBuiltinAutomation(P::Threshold,threshold);
        fx.setBuiltinAutomation(P::Ratio,ratio);
        std::array<float,512> pcm{},expected{};
        std::array<float,256> key{};
        double reduction=0;
        for(int i=0;i<n;++i){
            key[i]=level;
            pcm[2*i]=inputAt(i,0)*(external?.4f:level);
            pcm[2*i+1]=inputAt(i,1)*(external?.4f:level);
            const double peak=external?key[i]:std::max(std::abs(pcm[2*i]),std::abs(pcm[2*i+1]));
            const auto coefficient=peak>envelope?attack:release;
            envelope=coefficient*envelope+(1-coefficient)*peak;
            // Unconditional dB conversion, even at unity and below threshold.
            const auto db=20*std::log10(std::max(envelope,1e-9));
            reduction=std::max(0.,db-threshold)*(1-1/ratio);
            const auto gain=float(std::pow(10.,-reduction/20));
            expected[2*i]=pcm[2*i]*gain;
            expected[2*i+1]=pcm[2*i+1]*gain;
        }
        probe::Allocations trace;
        probe::enter(&trace);fx.processCompression(pcm.data(),n,external?key.data():nullptr);probe::leave();
        check(!trace.allocations && !trace.deallocations,"Compressor allocated on audio");
        check(pcm==expected && std::abs(fx.reduction()-float(reduction))<1e-6f,
              "Compressor changed the envelope, gain law or last-sample meter");
    };
    const auto knee=20*std::log10(.5*(1-attack));
    run(1,std::nextafter(knee,-std::numeric_limits<double>::infinity()),4,.5f,true);
    run(256,-6,4,.001f,false);
    run(32,-18,1,.9f,true); // track the key while unity is selected
    run(1,-18,20,0,true);
    run(256,-18,4,0,true);
    run(73,-60,10,.8f,false);
    run(256,0,2,std::numeric_limits<float>::denorm_min(),false);
}
static void compressorDetectorGraph(const std::filesystem::path &sample){
    Document doc;
    doc.masterGain=1;
    auto &first=doc.channels[0];
    first.kind="sampler";first.asset=pathToUtf8(sample);first.gain=1;first.mixer=1;
    auto second=first;
    second.id=newId();second.gain=.4;second.mixer=2;
    doc.channels.push_back(second);
    doc.patterns[0].notes.clear();
    for(const auto &channel:doc.channels)
        doc.patterns[0].notes.push_back({newId(),Beat{},Beat(8),Pitch{PitchBinding::AbsoluteHz,440},1,channel.id});
    doc.clips[0].channelId.clear();doc.clips[0].length=Beat(8);
    auto rawFirst=doc,rawSecond=doc;
    rawFirst.patterns[0].notes.pop_back();
    rawSecond.patterns[0].notes.erase(rawSecond.patterns[0].notes.begin());
    for(auto bus:{0,1,2}){
        auto &strip=doc.mixer[bus];
        strip.compressorEnabled=true;strip.thresholdDb=-60;strip.ratio=10;strip.attackMs=1;
        strip.sidechain=1;
    }
    auto actual=std::make_unique<AudioEngine>();
    auto one=std::make_unique<AudioEngine>();
    auto two=std::make_unique<AudioEngine>();
    actual->prepare(doc,sample.parent_path(),48000,true);
    one->prepare(rawFirst,sample.parent_path(),48000,true);
    two->prepare(rawSecond,sample.parent_path(),48000,true);
    std::array<BusEffects,3> compressors;
    for(unsigned i=0;i<compressors.size();++i)compressors[i].prepare(48000,doc.mixer[i]);
    std::array<float,512> heard{},a{},b{};
    std::array<float,256> detectorA{},detectorB{};
    probe::Allocations trace;
    double maxError=0;
    std::uint64_t samples=0;
    for(int route:{1,2,-1,8,1}){
        doc.mixer[0].sidechain=route;doc.mixer[1].sidechain=route;doc.mixer[2].sidechain=route;
        actual->updateMix(doc);
        for(unsigned block=0;block<8;++block){
            const int n=block%3==0?17:block%3==1?73:256;
            one->process(a.data(),n);two->process(b.data(),n);
            for(int i=0;i<n;++i){
                detectorA[i]=std::max(std::abs(a[2*i]),std::abs(a[2*i+1]));
                detectorB[i]=std::max(std::abs(b[2*i]),std::abs(b[2*i+1]));
            }
            const float *key=route==1?detectorA.data():route==2?detectorB.data():nullptr;
            if(route==8){detectorA.fill(0);key=detectorA.data();}
            compressors[1].processCompression(a.data(),n,key);
            compressors[2].processCompression(b.data(),n,key);
            for(int i=0;i<2*n;++i)a[i]+=b[i];
            compressors[0].processCompression(a.data(),n,key);
            probe::enter(&trace);actual->process(heard.data(),n);probe::leave();
            for(int i=0;i<2*n;++i)maxError=std::max(maxError,std::abs(double(heard[i])-a[i]));
            samples+=2*n;
        }
    }
    check(maxError<1e-8 && !trace.allocations && !trace.deallocations,
        "Requested compressor detector differs from the pre-compression reference");
    std::cout<<"PASS compressor detector routes: "<<samples<<" samples, shared/self/dynamic/empty sources, max error="<<maxError<<'\n';
}
// A time-varying insert must not free-run through the host's bridge
// silence. Compare real cascaded processors, not just their delay counters.
static void modulatedBridgeGraphs(const std::filesystem::path &host,const std::filesystem::path &sample){
#if defined(_WIN64)
    const auto path=host.parent_path()/"resources/preset-plugins/windows-x64/Oiko Wow.clap";
    check(std::filesystem::exists(path),"Missing bundled modulation test effect");
    Document doc;
    doc.masterGain=.25;
    auto &channel=doc.channels.front();
    channel.kind="sampler";
    channel.asset=pathToUtf8(sample);
    channel.mixer=1;
    doc.patterns[0].notes={{newId(),Beat{},Beat(8),Pitch{PitchBinding::AbsoluteHz,440},1,channel.id}};
    doc.clips[0].length=Beat(8);
    doc.mixer[1].effects.push_back({newId(),pathToUtf8(path)});
    constexpr unsigned frames=32000;
    const auto bounce=[&](unsigned bridge){
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(doc,host.parent_path(),48000,true,bridge?host:std::filesystem::path{},bridge?bridge:512u);
        const auto delay=engine->latencyFrames();
        std::vector<float> audio((frames+delay)*2);
        // Cut the split chain between bridge packets and drain its tails.
        const auto cut=doc.mixer[0].effects.empty()?frames+delay:12345u;
        for(unsigned at=0;at<frames+delay;){
            if(at==cut)engine->beginPostroll();
            const auto count=std::min(512u,(at<cut?cut:frames+delay)-at);
            engine->process(audio.data()+2*at,int(count));
            check(!engine->takePluginProcessingError(),"Time-dependent insert render failed");
            at+=count;
        }
        audio.erase(audio.begin(),audio.begin()+2*delay);
        return std::pair{delay,std::move(audio)};
    };
    for(unsigned downstream:{1u,0u}){
        doc.mixer[downstream].effects.push_back({newId(),pathToUtf8(path)});
        const auto [latency,reference]=bounce(0);
        check(std::ranges::any_of(reference,[](float x){return std::abs(x)>.0001;}),"Silent modulation reference");
        for(auto bridge:{512u,2304u}){
            const auto [total,actual]=bounce(bridge);
            check(total==latency+2*bridge,"Unexpected insert bridge budget");
            double error=0;
            for(std::size_t i=0;i<reference.size();++i){
                check(std::isfinite(actual[i]) && std::isfinite(reference[i]),"Non-finite modulation signal");
                error=std::max(error,std::abs(double(actual[i])-reference[i]));
            }
            std::cout<<"Modulation bus="<<downstream<<" bridge="<<bridge<<" max error="<<error<<'\n';
            check(error<1.e-6,"Upstream bridge changed a later insert's phase");
        }
        if(downstream==0){
            // A cut through a held note must include both inserts' modulation
            // history, even when neither edge is on a plugin block boundary.
            doc.bpm=120;
            const auto writeRange=[&](unsigned start){
                const auto file=sample.parent_path()/(newId()+".wav");
                exportWav(doc,host.parent_path(),file,48000,nullptr,0,WavEncoding::Float32,
                          false,-100,.5,nullptr,host,start/24000.,31573/24000.);
                auto result=SampleAsset::load(file).stereo;
                std::filesystem::remove(file);
                return result;
            };
            const auto full=writeRange(0),cut=writeRange(12345);
            check(full.size()==31573*2 && cut.size()==(31573-12345)*2,"Wrong range length");
            check(std::equal(cut.begin(),cut.end(),full.begin()+12345*2),
                  "Range export lost insert state before the cut");
        }
        doc.mixer[downstream].effects.pop_back();
    }
#else
    (void)host;(void)sample;
#endif
}
// Compare a split PDC read/write with the regular in-place path, including
// startup zeroes, a full-capacity delay, wraparound, and a retarget mid-block.
static void splitSourceHistory(){
    for(unsigned reserve:{0u,451u}){
        LatencyDelay serial,split;
        serial.prepare(256,reserve);
        split.prepare(256,reserve);
        check(!split.canReadAhead(0) && !split.canReadAhead(257),"Invalid independent read");
        unsigned cursor=0;
        for(unsigned pass=0;pass<4;++pass){
            if(pass==1){
                check(serial.setDelay(128,67) && split.setDelay(128,67),"Cannot retarget history");
                check(!split.canReadAhead(1),"Independent read during crossfade");
            }
            if(pass==3){serial.reset();split.reset();}
            for(unsigned n:{13u,58u,193u,127u,1u,128u,256u,79u}){
                std::array<float,512> raw{},actual{};
                for(unsigned i=0;i<2*n;++i)raw[i]=float(++cursor);
                auto expected=raw;
                serial.process(expected.data(),n);
                if(split.canReadAhead(n)){
                    split.readAhead(actual.data(),n);
                    split.remember(raw.data(),n);
                }else{
                    actual=raw;
                    split.process(actual.data(),n);
                }
                check(actual==expected && split.hasPreparedHistory()==serial.hasPreparedHistory(),
                      "Split source history changed PCM or PDC availability");
            }
            check(split.canReadAhead(split.delayFrames()),"Independent read never resumed");
        }
    }
}
#ifdef _WIN64
// Optional native Win64 fixture. The regular latency command takes an x86 DLL.
static void guiVst2Scope(const std::filesystem::path &path){
    DirectPluginPool pool,other;
    auto owner=pool.legacyOwner(path);
    check(owner && !GuiVst2Scope::legacyOwner(path),"Unexpected GUI VST2 scope");
    std::unique_ptr<IInstrument> pitched;
    {
        GuiVst2Scope active(pool,true),disabled(other,false);
        auto seed=makePlaybackPlugin(path,48000,0,{},512);
        check(directPluginOwner(*seed)==owner.get(),"GUI MIDI seed lost its SDK owner");
        check(owner->invoke([&]{return !GuiVst2Scope::legacyOwner(path);}),"GUI scope leaked onto SDK thread");
        const auto state=pluginStateWithHostPitch({},HostPitchConfig{HostPitchMode::Resample,1});
        std::atomic<bool> stop=true;
        rejects([&]{makePlaybackPlugin(path,48000,0,state,512,&stop);});
        stop=false;
        pitched=makePlaybackPlugin(path,48000,0,state,512,&stop);
        check(directPluginOwner(*pitched)==owner.get(),"Host pitch escaped DLL owner");
    }
    check(!GuiVst2Scope::legacyOwner(path),"GUI VST2 scope survived its owner");
    pitched->setOfflineRender(true);
    prepareHostPitchOffline(*pitched,3);
    check(hostPitchStats(*pitched).capacity==3,"Offline growth retained GUI load state");
}
static void privateMidiOpenOrder(){
    using namespace std::chrono_literals;
    DirectPluginPool pool;
    auto dll=pool.legacyOwner(L"test/DSP.dll");
    auto vst=pool.legacyOwner(L"test/DSP.vst");
    check(dll && vst && dll!=vst && &pool.forLoad(L"TEST/./dsp.DLL")==dll.get() &&
          &pool.forLoad(L"test/folder/../DSP.VST")==vst.get(),"Lost VST2 module affinity");
    check(&pool.forLoad(L"test/DSP.clap")!=dll.get() && !pool.legacyOwner(L"test/DSP.vst3"),
          "Legacy module policy serialized unrelated formats");
    const auto old=dll.get();
    dll.reset();
    check(&pool.forLoad(L"test/Reused.dll")==old,"Idle legacy loop was not reclaimed");
    std::promise<void> entered,open,replay;
    auto mayOpen=open.get_future();
    auto mayReplay=replay.get_future();
    auto first=pool.submitMidiTask(pool.available(),true,[&](std::promise<void> *opened){
        entered.set_value();
        if(mayOpen.wait_for(3s)!=std::future_status::ready)return false;
        opened->set_value();
        return mayReplay.wait_for(3s)==std::future_status::ready;
    });
    const bool started=entered.get_future().wait_for(3s)==std::future_status::ready;
    auto cancelled=pool.submitMidiTask(pool.available(),true,[](std::promise<void> *){return 2;});
    auto failed=pool.submitMidiTask(pool.available(),true,[](std::promise<void> *){
        throw std::runtime_error("expected native constructor failure");
    });
    auto last=pool.submitMidiTask(pool.available(),true,[](std::promise<void> *opened){
        opened->set_value();return DirectPluginThread::current()!=nullptr;
    });
    auto concurrent=pool.submitMidiTask(pool.available(),false,[](std::promise<void> *opened){return !opened;});
    const bool independent=concurrent.wait_for(1s)==std::future_status::ready;
    const bool queued=cancelled.wait_for(10ms)==std::future_status::timeout &&
        failed.wait_for(0ms)==std::future_status::timeout && last.wait_for(0ms)==std::future_status::timeout;
    open.set_value();
    const bool beforeReplay=last.wait_for(1s)==std::future_status::ready;
    replay.set_value();
    bool threw=false;try{failed.get();}catch(const std::runtime_error &){threw=true;}
    check(first.get() && started && queued && independent && concurrent.get() &&
          beforeReplay && cancelled.get()==2 && threw && last.get(),
          "VST2 MIDI constructors raced, stalled on cancellation, or serialized controller replay");
    auto &owner=pool.available();
    std::atomic<bool> retired=false;
    pool.submitMidiTask(owner,true,[&](std::promise<void> *done){
        retired.store(DirectPluginThread::current()==&owner);
        done->set_value();
    });
    pool.drainMidiTasks();
    check(retired.load(),"Stopped SDK loop before private MIDI closure on its owner");
}
static void nativeControlThread(){
    using namespace std::chrono_literals;
    struct Trace {
        std::thread::id created,ticked,opened,saved,rendered,closed,destroyed,mapped;
        int feedback=0,snapshot=0;
    } trace,unclaimed;
    struct Native:IInstrument {
        Trace &trace;
        explicit Native(Trace &log):trace(log){trace.created=std::this_thread::get_id();}
        bool needsEditorIdle() const noexcept {return true;}
        bool feedbackOnly() const noexcept {return true;}
        std::function<void()> onFeedback;
        void pumpFeedback(){if(onFeedback)onFeedback();}
        void setMidiControlPreparation(bool) override {trace.mapped=std::this_thread::get_id();}
        ~Native() override {trace.destroyed=std::this_thread::get_id();}
        void mainThreadTick() override {trace.ticked=std::this_thread::get_id();}
        bool showEditor() override {trace.opened=std::this_thread::get_id();return true;}
        void hideEditor() override {trace.closed=std::this_thread::get_id();}
        std::vector<std::uint8_t> saveState() override {
            trace.snapshot=trace.feedback;
            trace.saved=std::this_thread::get_id();
            return {1,2,3};
        }
        void render(float *,int) override {trace.rendered=std::this_thread::get_id();}
        bool noteOn(std::uint64_t,double,double) override{return false;}
        void noteOff(std::uint64_t) override{}
        void releaseAllNotes(std::uint64_t) override{}
        void silence() override{}
        std::size_t logicalVoices() const override{return 0;}
    };
    DirectPluginPool pool;
    auto &thread=pool.available();
    const auto caller=std::this_thread::get_id();
    std::promise<void> entered,allow;
    auto gate=allow.get_future();
    auto opening=thread.submit([&]{
        entered.set_value();
        check(gate.wait_for(3s)==std::future_status::ready,"Constructor blocked UI");
        return makeNativeReceiver<Native>(trace);
    });
    const bool started=entered.get_future().wait_for(2s)==std::future_status::ready;
    const bool busy=opening.wait_for(0ms)!=std::future_status::ready;
    allow.set_value();
    std::unique_ptr<IInstrument> instance=opening.get();
    check(started && busy && trace.created!=caller,"Constructor ran in the caller");
    check(directPluginOwner(*instance)==&thread,"Native owner missing");
    // A live replacement must not block the current editor.
    auto &replacement=pool.available();
    check(&replacement!=&thread,"Reused a busy plug-in thread");
    auto failed=replacement.submit([]{throw std::runtime_error("test rejection");});
    {
        // A claimed SDK callback cannot be withdrawn like a poll on a
        // caller's stack. Keep a single outstanding notification instead.
        auto &native=dynamic_cast<Native &>(*instance);
        std::promise<void> enteredFeedback,releaseFeedback;
        auto gate=releaseFeedback.get_future();
        std::atomic<unsigned> visits{0};
        std::atomic<bool> finished=false;
        native.onFeedback=[&]{
            if(visits.fetch_add(1))return;
            enteredFeedback.set_value();
            finished=gate.wait_for(3s)==std::future_status::ready && std::this_thread::get_id()==trace.created;
        };
        DirectEditorFrame editor;
        editor.poll([&]{instance->mainThreadTick();});
        const auto entered=enteredFeedback.get_future().wait_for(2s);
        for(int i=0;i<8;++i)editor.poll([&]{instance->mainThreadTick();});
        releaseFeedback.set_value();
        thread.submit([]{}).get();
        check(entered==std::future_status::ready && finished && visits==1,
              "Background feedback blocked the GUI, ran off-owner or piled up");
        // Park the SDK owner so the poll cannot finish before we save.
        // A synchronous snapshot must not overtake earlier parameter feedback.
        std::promise<void> parked,release;
        auto task=thread.submit([&parked,ready=release.get_future()]() mutable {
            parked.set_value();
            return ready.wait_for(3s);
        });
        parked.get_future().wait();
        native.onFeedback=[&]{trace.feedback=73;};
        editor.poll([&]{instance->mainThreadTick();});
        auto resume=std::async(std::launch::async,[&]{
            std::this_thread::sleep_for(20ms);
            release.set_value();
        });
        instance->saveState();
        resume.get();
        thread.submit([]{}).get();
        check(task.get()==std::future_status::ready && trace.snapshot==73,
              "Saved stale controller state before queued parameter feedback");
        instance->setMidiControlPreparation(true);
        instance->setMidiControlPreparation(false);
        check(trace.mapped==trace.created,"MIDI mapping queried the controller off its owner");
        native.onFeedback=[]{throw std::runtime_error("feedback failure");};
        editor.poll([&]{instance->mainThreadTick();});
        thread.submit([]{}).get();
        rejects([&]{editor.poll([&]{instance->mainThreadTick();});});
        native.onFeedback={};
    }
    instance->mainThreadTick();
    check(instance->showEditor(),"Editor rejected on SDK owner");
    check(instance->saveState()==std::vector<std::uint8_t>{1,2,3},"State lost crossing SDK threads");
    {
        trace.saved={};
        std::promise<void> release;
        auto parked=thread.submit([gate=release.get_future().share()]{return gate.wait_for(3s);});
        StoppedGraphCapture capture;
        capture.add(*instance);
        const bool pending=!capture.poll() && !capture.drain();
        release.set_value();
        check(parked.get()==std::future_status::ready && pending,"Snapshot or cancellation waited for the SDK owner");
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while(!capture.drain() && std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(1ms);
        check(capture.drain() && trace.saved==trace.created,"Cancellation released the owner before its save finished");
    }
    instance->render(nullptr,1);
    instance->hideEditor();
    instance.reset();
    check(trace.created==trace.ticked && trace.created==trace.opened && trace.created==trace.saved &&
          trace.created==trace.closed && trace.created==trace.destroyed,"SDK owner changed during lifetime");
    check(trace.rendered==caller,"Real-time render dispatched to SDK loop");
    rejects([&]{failed.get();});
    check(thread.idle() && &pool.available()==&thread,"Retired plug-in thread was not reusable");
    {
        // The device stopped before its next admission callback. A subsequent
        // native load is still occupying the original receiver's SDK loop.
        auto source=thread.submit([&]{return makeNativeReceiver<Native>(unclaimed);}).get();
        PluginProgramVoices bank(*source,{});
        PluginProgramInputEpoch::Config config;
        config.directPool=&pool;
        config.receiverKey=1;
        auto epoch=std::make_unique<PluginProgramInputEpoch>(bank,std::move(config),
            PluginProgramInputEpoch::Request{{1,1},{0,1},{},0});
        check(epoch->startPrepared(std::move(source)),"Could not queue a private MIDI receiver");
        std::promise<void> parked,release;
        auto waiting=parked.get_future();
        auto hold=thread.submit([signal=std::move(parked),gate=release.get_future()]() mutable {
            signal.set_value();
            return gate.wait_for(3s)==std::future_status::ready;
        });
        waiting.get();
        epoch->cancel();
        epoch.reset();
        auto next=pool.submitMidiTask(replacement,true,[](std::promise<void> *opened){opened->set_value();});
        const bool ordered=next.wait_for(10ms)==std::future_status::timeout;
        release.set_value();
        next.get();
        pool.drainMidiTasks();
        check(hold.get() && ordered && unclaimed.destroyed==unclaimed.created && unclaimed.created!=caller,
              "Unadopted MIDI receiver blocked Stop, raced another activation or closed off its SDK loop");
    }
    std::cout<<"PASS in-process plug-in control: asynchronous load, editor, state, DSP and retirement owners\n";
}
#endif
static void directSourceHandoff(){
    static_assert(PlaybackDeadline::threadLimit(12,256,48000)==4);
    static_assert(PlaybackDeadline::threadLimit(8,256,44100)==2);
    static_assert(PlaybackDeadline::threadLimit(24,512,96000)==4);
    static_assert(PlaybackDeadline::threadLimit(6,128,48000)==0);
    static_assert(PlaybackDeadline::threadLimit(12,512,48000)==0);
    static_assert(PlaybackDeadline::threadLimit(12,0,48000)==0);
    static_assert(PlaybackDeadline::threadLimit(12,256,0)==0);
#ifdef CW_WIN64_PLUGIN_CONTEXT
    // Exercise an actual worker, including switching a parked worker back
    // to ordinary work. Do not boost the test runner or an offline worker.
    const int caller=GetThreadPriority(GetCurrentThread());
    auto observe=[](DirectSourceRender &lane,bool request){
        lane.shortPeriod(request);
        int priority=THREAD_PRIORITY_ERROR_RETURN;
        auto probe=[&](std::size_t,auto &){priority=GetThreadPriority(GetCurrentThread());};
        DirectSourceRender::Block task;
        task.beginTask(lane,probe,0);
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!task.ready() && std::chrono::steady_clock::now()<end)std::this_thread::yield();
        check(task.ready(),"Scheduling probe did not run on the worker");
        task.collect();
        return priority;
    };
    {
        DirectSourceRender playback(true,true),offline(false,true);
        const int base=observe(playback,false);
        const int boosted=observe(playback,true);
        check(base==observe(playback,false),"Reused playback worker kept the short-period priority");
        check(boosted==base || (base==THREAD_PRIORITY_HIGHEST && boosted==THREAD_PRIORITY_TIME_CRITICAL &&
              GetPriorityClass(GetCurrentProcess())==NORMAL_PRIORITY_CLASS),"Unexpected worker priority");
        const auto original=observe(offline,false);
        check(original==observe(offline,true),"Offline worker adopted device scheduling");
        check(GetThreadPriority(GetCurrentThread())==caller,"Playback changed the calling thread priority");
    }
#endif
    static_assert(DirectSourceRender::overlapFrames(3,2,64,4096,4160)==256);
    static_assert(!DirectSourceRender::overlapFrames(2,2,0,8192,8192));
    static_assert(!DirectSourceRender::overlapFrames(3,1,0,8192,8192));
    static_assert(!DirectSourceRender::overlapFrames(3,2,256,8192,8448));
    static_assert(!DirectSourceRender::overlapFrames(3,2,0,4095,4095));
    static_assert(!DirectSourceRender::overlapFrames(3,2,0,8192,479999));
    struct Source final:IInstrument {
        std::atomic<unsigned> calls{0};
        bool fail=false;
        unsigned restartOn=UINT32_MAX,prefix=0;
        bool completed=false;
        bool processingSuspendedForRestart() const noexcept override{return calls.load()>=restartOn;}
        bool completedAudioBeforeRestart() const noexcept override{return completed;}
        unsigned restartRenderPrefix() const noexcept override{return prefix;}
        bool noteOn(std::uint64_t,double,double) override{return false;}
        void noteOff(std::uint64_t) override{}
        void releaseAllNotes(std::uint64_t) override{}
        void silence() override{}
        std::size_t logicalVoices() const override{return 0;}
        void render(float *out,int count) override{
            const auto sequence=++calls;
            if(fail)throw std::runtime_error("receiver failure");
            for(int i=0;i<2*count;++i)out[i]=float(sequence*1024+i);
        }
    } source;
    DirectSourceRender lane;
    std::array<float,512> output{};
    auto run=[&](int count,bool waitForWorker){
        DirectSourceRender::Block block;
        const auto before=source.calls.load();
        block.begin(lane,source,count);
        if(waitForWorker){
            const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(source.calls.load()==before && std::chrono::steady_clock::now()<end)std::this_thread::yield();
            check(source.calls.load()!=before,"Worker missed a posted direct source");
        }
        block.collect(output.data());
        check(!block && source.calls==before+1,"Repeated or skipped direct receiver");
        for(int i=0;i<2*count;++i)check(output[i]==float((before+1)*1024+i),"Stale source result");
    };
    run(256,true);
    for(int n=0;n<512;++n)run(1+n%256,false);
    source.fail=true;
    bool caught=false;
    try{run(111,true);}catch(const std::runtime_error &e){caught=std::string_view(e.what())=="receiver failure";}
    check(caught,"Direct receiver failure not propagated");
    {DirectSourceRender::Block canceled;canceled.begin(lane,source,256);}
    source.fail=false;
    run(145,true);

    // A monitored single-output source starts off-grid at frame 13. The
    // adapter only knows its last call, so preserve all earlier audio even
    // when the restart call itself produced nothing. Poison every invalid
    // sample with the same nonzero pattern as a successful render.
    constexpr std::array starts{0,19,51,83,98};
    struct Restart {unsigned call,prefix;bool complete;unsigned valid;};
    constexpr Restart restarts[]{
        {1,0,false,0}, {3,0,false,51}, {3,7,false,58}, {3,0,true,83},
        {4,6,false,89}, {4,32,false,98}, {UINT32_MAX,0,false,98}
    };
    for(bool dispatched:{false,true})for(const auto &test:restarts){
        Source grid;
        grid.restartOn=test.call;
        grid.prefix=test.prefix;
        grid.completed=test.complete;
        unsigned valid=0,stamps=0;
        auto render=[&](std::size_t,std::array<float,512> &audio){
            valid=DirectSourceRender::renderControlGrid(grid,audio,13,starts.back(),[&](int at,int length){
                ++stamps;
                check(stamps<4 && stamps==grid.calls.load() && at==starts[stamps] &&
                      at+length==starts[stamps+1],"Restart changed the control grid");
            });
        };
        if(dispatched){
            DirectSourceRender::Block job;
            job.beginTask(lane,render,0,starts.back());
            const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(!job.ready() && std::chrono::steady_clock::now()<end)std::this_thread::yield();
            check(job.ready(),"Control grid worker missed its task");
            job.collect(output.data());
        }else render(0,output);
        check(valid==test.valid && grid.calls.load()==std::min(4u,test.call) && stamps+1==grid.calls.load(),
              "Restart discarded a complete slice or rendered past suspension");
        for(int part=0;part<4;++part)for(int i=2*starts[part];i<2*starts[part+1];++i){
            const auto expected=unsigned(i)<2*valid?float((part+1)*1024+i-2*starts[part]):0.f;
            check(output[i]==expected,"Grid restart changed stereo prefix or leaked invalid audio");
        }
    }
}
static bool samePcmBits(std::span<const float> a,std::span<const float> b){
    return std::ranges::equal(std::as_bytes(a),std::as_bytes(b));
}
// Exercise the same microtonal CLAP receiver, channel automation and insert
// graph with and without parallel rendering. Sub-64-frame blocks take the
// serial path, with exactly the same compensation and plugin parameters.
// Keep both instruments at zero latency. The regular CLAP fixture declares
// 64 frames, which exercises source padding instead of the insert history.
static void compensatedGraph(const std::filesystem::path &module,const std::filesystem::path &vst3){
    using LevelWrites=std::vector<std::pair<unsigned,double>>;
    using ReceiverClock=std::vector<std::tuple<std::int64_t,std::int64_t,int>>;
    struct Probe final:IInstrument {
        ReceiverClock *clock=nullptr;
        std::int64_t stamp=-1,position=-1;
        void setEventProjectFrame(std::int64_t at) override {stamp=at;}
        void setTransportSamplePosition(std::optional<std::int64_t> at) override {position=at.value_or(-1);}
        unsigned rendered=0,calls=0;
        int lastCount=0;
        bool multiple=false;
        std::array<float,512> latest{};
        std::size_t outputBusCount() const override {return multiple?3:1;}
        bool copyOutputBus(std::size_t bus,float *out,int count) const override {
            if(!multiple || bus>=3 || count>lastCount)return false;
            for(int i=0;i<count*2;++i)
                out[i]=latest[i]*float(bus+1)*.25f+float(bus)*.0125f;
            return true;
        }
        std::uint32_t midiNoteChannelMask() const override{return 1;}
        MidiCCCapabilities midiCCCapabilities() const override {
            MidiCCCapabilities caps;caps.enable(0,7);return caps;
        }
        bool supportsMidiController(unsigned cc) const override{return cc==7;}
        const std::thread::id audioOwner=std::this_thread::get_id();
        std::atomic<bool> onWorker{false};
        unsigned throwOnCall=0;
        const std::atomic<bool> *waitForPeer=nullptr;
        unsigned waitAfterFrames=0;
        std::chrono::milliseconds peerTimeout{5};
        bool sawPeer=false;
        unsigned latency=0;
        std::uint32_t latencyFrames() const override{return latency;}
        const float *input=nullptr;
        double step=0,phase=0,attackLevel=0;
        bool noteOn(std::uint64_t,double hz,double) override {
            attackLevel=level;
            step=hz/48000;
            return true;
        }
        void noteOff(std::uint64_t) override{step=0;}
        void releaseAllNotes(std::uint64_t) override{step=0;}
        void silence() override{step=0;}
        std::size_t logicalVoices() const override{return step>0;}
        void setAudioInput(const float *x) override {input=x;}
        void render(float *out,int count) override {
            ++calls;
            if(clock)clock->emplace_back(stamp,position,count);
            const bool caller=audioOwner==std::this_thread::get_id();
            if(!caller)onWorker.store(true);
            if(calls==throwOnCall)throw std::runtime_error("Native render failure");
            // A one-multiply sibling can finish before the worker is even
            // scheduled. In that case the owner legitimately reclaims every
            // job. Give it a bounded opportunity to run alongside this probe.
            if(waitForPeer && rendered>=waitAfterFrames && calls<=16 && !waitForPeer->load()){
                const auto limit=std::chrono::steady_clock::now()+peerTimeout;
                while(!waitForPeer->load() && std::chrono::steady_clock::now()<limit)
                    std::this_thread::yield();
            }
            if(caller && waitForPeer && rendered>=waitAfterFrames && waitForPeer->load())sawPeer=true;
            if(levelWrites)ordered&=levelWrites->size()==calls && levelWrites->back().first==rendered;
            lastCount=count;
            rendered+=count;
            for(int i=0;i<count;++i){
                float x=step?float(.3*phase-.15):0.f;
                phase+=step;
                phase-=std::floor(phase);
                out[2*i]=input?input[2*i]*.67f*float(2*level):x;
                out[2*i+1]=input?-input[2*i+1]*.31f*float(2*level):-x;
            }
            if(multiple)std::copy_n(out,2*count,latest.begin());
            input=nullptr;
        }
        double level=.5,quality=.5;
        LevelWrites *levelWrites=nullptr;
        bool ordered=true;
        unsigned liveWrites=0,curveWrites=0;
        std::vector<PluginParameter> parameters() override {return {{0,"Level",level},{1,"Oversampling",quality}};}
        bool supportsParameterAutomation(std::uint32_t id) const override {return id<=1;}
        bool setLiveParameter(std::uint32_t id,double value) override {
            if(id==1){quality=value;++liveWrites;}
            return supportsParameterAutomation(id);
        }
        bool setAutomationParameter(std::uint32_t id,double value) override {
            if(id==0){
                if(levelWrites)levelWrites->emplace_back(rendered,value);
                level=value;
            }
            if(id==1){quality=value;++curveWrites;}
            return supportsParameterAutomation(id);
        }
    };
    {
        auto seed=std::make_unique<Probe>();
        auto *receiver=seed.get();
        LivePluginProgramInput session(PluginProgramInputEpoch::Config{module},std::move(seed));
        PluginInputContinuation state;state.deviceSession=7;
        session.prime(state,0);
        // An older press and release can still be queued when its ID is
        // reused by a supported key. Reject only the earlier pair.
        check(session.controller(1,7,88,0,23) && !session.controller(1,7,88,0) &&
              session.noteOn(7,1,440,.75,0) && session.noteOff(7,0) &&
              session.noteOn(7,0,523.25,.75,0),"Failed to queue reused private key");
        session.process(0);
        check(session.takeRejectedNotes()==1 && receiver->logicalVoices()==1 && session.noteOff(7,4),
              "Refusing an old press rejected the new one");
        session.process(4);
        session.pump();
        const auto snapshot=session.captureContinuation();
        check(!session.failed() && !receiver->logicalVoices() && snapshot.controls.empty() &&
              snapshot.rejectedDeviceControls.size()==1 &&
              mergePluginInputDeviceHistory(snapshot,7,snapshot.rejectedDeviceControls).controls.empty(),
              "Private key stuck or unmapped device CC replayed on handoff");
    }
    {
        // Compare each sample across worker waves (including a partial last
        // group), several private delays, tiny event fragments and release.
        auto monitor=[](PluginProgramVoices::MonitorWorkers workers){
            std::vector<PluginProgramVoices::Receiver> receivers;
            constexpr unsigned receiversCount=7;
            for(unsigned i=0;i<receiversCount;++i){
                auto source=std::make_unique<Probe>();
                source->latency=5*i;
                receivers.push_back({i+1,std::move(source),0,false,false,true});
            }
            PluginProgramVoices group(std::move(receivers));
            for(unsigned i=0;i<receiversCount;++i)
                check(group.activate(i+1) && group.noteOn(i+1,100+i,437.55+11.732*i,.79),
                      "Private source failed to start");
            constexpr std::array<int,7> lengths{32,5,64,199,256,27,117};
            std::array<float,1400> pcm{};
            probe::Allocations trace;
            unsigned at=0;
            for(auto n:lengths){
                if(at==101)check(group.noteOff(101) && group.retire(2),"Private release failed");
                probe::enter(&trace);
                const bool ok=group.render(pcm.data()+2*at,n,0,false,false,nullptr,workers);
                probe::leave();
                check(ok,"Private source render failed");
                at+=n;
            }
            check(!trace.allocations && !trace.deallocations && group.heldVoices()==receiversCount-1 &&
                  at*2==pcm.size() && std::ranges::any_of(pcm,[](float f){return f!=0;}),
                  "Private source allocation, silence or wrong duration");
            group.stopProcessing();
            return pcm;
        };
        const auto serial=monitor({});
        std::array<std::unique_ptr<DirectSourceRender>,PluginProgramVoices::maxMonitorWorkers> pool;
        for(auto &worker:pool)worker=std::make_unique<DirectSourceRender>(false);
        check(monitor(pool)==serial && monitor(std::span(pool).first(1))==serial,
              "Parallel private monitor changed an event, held voice, delay or sum");
    }
    struct Order final:MixerBusObserver {
        Probe *insert=nullptr;
        unsigned seen=0;
        std::atomic<bool> published{false};
        bool deferred=false,prefixPublished=false;
        void capture(std::uint64_t,unsigned frames,std::span<const std::array<float,512>>) noexcept override {
            seen+=frames;
            deferred|=insert->rendered<seen;
            prefixPublished|=published.load();
        }
    };
    Document doc;
    doc.channels.resize(2);
    for(int i=0;i<2;++i){
        auto &ch=doc.channels[i];
        ch.id=newId();ch.kind="clap";ch.asset=pathToUtf8(module);ch.mixer=i+1;
    }
    doc.patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,445.5},.85,doc.channels[0].id}};
    doc.clips[0].length=Beat(2);
    doc.automation.push_back({newId(),doc.channels[0].id,"gainDb",true,false,{{newId(),Beat{},-6},{newId(),Beat(1),-2}}});
    doc.mixer[1].effects.push_back({newId(),pathToUtf8(module)});
    doc.mixer[2].effects.push_back({newId(),pathToUtf8(module)});
    // A protected source adds pre-roll in which downstream effects don't
    // render at all. Don't enqueue one copy of the initial parameter per
    // tick during that interval. The seven native frames still belong to
    // the effect, so it must receive its first value before frame 4096.
    for(bool shared:{false,true}){
        auto score=doc;
        score.channels[1].kind="vst3";
        score.channels[1].asset=pathToUtf8(vst3);
        score.mixer[0].effects.push_back({newId(),pathToUtf8(module)});
        std::vector<InitialGraphPlugin> sources;
        for(const auto &ch:score.channels)sources.push_back({ch.id,std::make_unique<Probe>()});
        constexpr unsigned native=7;
        static_cast<Probe *>(sources[1].source.get())->latency=native;
        std::array<LevelWrites,2> writes;
        std::array<Probe *,2> observed{};
        for(unsigned bus:{0u,1u,2u}){
            const auto &fx=score.mixer[bus].effects[0];
            auto instance=std::make_unique<Probe>();
            if(bus<2){
                writes[bus].reserve(256);
                instance->levelWrites=&writes[bus];
                observed[bus]=instance.get();
                score.automation.push_back({newId(),fx.id,"plugin:0",true,true,{{newId(),Beat{},.25}}});
            }else if(shared){
                score.automation.push_back({newId(),fx.id,"plugin:1",true,true,{{newId(),Beat{},.5}}});
            }
            sources.push_back({fx.id,std::move(instance)});
        }
        auto engine=std::make_unique<AudioEngine>();
        constexpr auto span=directVst3PlaybackProtectionFrames;
        engine->prepare(score,module.parent_path(),48000,false,{},512,true,span,false,{},{},sources);
        check(engine->latencyFrames()==span,"Missing protected source pre-roll");
        std::vector<float> audio(span*2);
        engine->process(audio.data(),span-native);
        for(unsigned bus:{0u,1u})
            check(!observed[bus]->calls && writes[bus].empty(),"Queued automation before first effect block");
        engine->process(audio.data(),1);
        for(unsigned bus:{0u,1u})
            check(observed[bus]->calls==1 && observed[bus]->ordered && writes[bus]==LevelWrites{{0,.25}},
                  "Lost initial effect automation at start of native latency");
    }
    // Each master processor must see the same input samples and the same
    // parameter offsets, even if a previous slot has an odd native delay.
    // Leave one compensated insert and the middle of the master chain
    // unautomated in the mixed case. These still receive both original
    // calls at a mixer knot, without any extra 32-frame control ticks.
    enum class Curves { All, Mixed, Fixed, Faders, Auxiliary };
    for(const auto &[slots,curves]:std::array<std::pair<unsigned,Curves>,7>{{
            {2,Curves::All},{4,Curves::All},{5,Curves::All},{5,Curves::Mixed},
            {4,Curves::Fixed},{4,Curves::Faders},{4,Curves::Auxiliary}}}){
        const bool mixed=curves==Curves::Mixed;
        const bool fixed=curves==Curves::Fixed || curves==Curves::Faders;
        const bool auxiliary=curves==Curves::Auxiliary;
        auto serialOrParallel=[&](bool offline,bool capture=false,bool masterSend=true){
            auto score=doc;
            if(curves==Curves::Fixed)score.automation.clear();
            if(curves==Curves::Faders){
                score.automation.push_back({newId(),"","fader:1:db",true,false,
                    {{newId(),Beat{},-7},{newId(),Beat(1,11),-2},{newId(),Beat(1,4),-5}}});
                score.automation.push_back({newId(),"","fader:0:pan",true,false,
                    {{newId(),Beat{},-.4},{newId(),Beat(1,4),.6}}});
            }
            // Dated attacks leave 63, 32 and 31 frames. The first two can
            // use existing compensation, but a prefix is never deliverable.
            const bool splitTail=slots==2;
            if(splitTail)for(int at:{1024+193,1280+224,1536+225})
                score.patterns[0].notes.push_back({newId(),Beat(at,24000),Beat(1,4),
                    Pitch{PitchBinding::AbsoluteHz,521.57},.375,score.channels[1].id});
            // A single mixer-only knot leaves 31 frames. With sufficient
            // wet history we can deliver the PCM without waiting at that knot.
            // A real note at the same offset (above) must still end the job.
            const bool pair=slots==5;
            if(pair || auxiliary)
                score.patterns[0].notes.push_back({newId(),Beat{},Beat(2),
                    Pitch{PitchBinding::AbsoluteHz,397.37},.35,score.channels[1].id});
            if(pair){
                score.automation.push_back({newId(),score.mixer[2].effects[0].id,"plugin:0",true,false,
                    {{newId(),Beat{},.65},{newId(),Beat(3072+225,24000),.25},{newId(),Beat(1,4),.42}}});
                auto &strip=score.mixer[1];
                strip.compressorEnabled=strip.eqEnabled=strip.delayEnabled=true;
                strip.sidechain=2;
                strip.delayMs=8;
                score.automation.push_back({newId(),"","eq:1:1:db",true,false,
                    {{newId(),Beat{},-1},{newId(),Beat(1,11),3},{newId(),Beat(1,4),-2}}});
                score.automation.push_back({newId(),"","builtin-fx:1:delay-wet",true,false,
                    {{newId(),Beat{},5},{newId(),Beat(1,16),34},{newId(),Beat(1,4),2}}});
            }
            std::vector<InitialGraphPlugin> sources;
            for(const auto &ch:score.channels)sources.push_back({ch.id,std::make_unique<Probe>()});
            auto *arrangement=static_cast<Probe *>(sources.front().source.get());
            Order order;
            Probe *sibling=nullptr;
            for(int bus:{1,2}){
                auto instance=std::make_unique<Probe>();
                if(bus==1)order.insert=instance.get();
                else {sibling=instance.get();instance->latency=769;}
                sources.push_back({score.mixer[bus].effects[0].id,std::move(instance)});
            }
            if(curves==Curves::All)score.automation.push_back({newId(),score.mixer[1].effects[0].id,"plugin:0",true,false,
                {{newId(),Beat{},.75},{newId(),Beat(1,16),.5},{newId(),Beat(1,4),.82}}});
            const auto automated=[&](unsigned slot){return !fixed && (!mixed || slot!=2);};
            std::array<LevelWrites,5> writes;
            std::array<Probe *,5> probes{};
            for(unsigned slot=0;slot<slots;++slot){
                auto &fx=score.mixer[0].effects.emplace_back(PluginSlot{newId(),pathToUtf8(module)});
                if(automated(slot))score.automation.push_back({newId(),fx.id,"plugin:0",true,false,
                    {{newId(),Beat{},.51},{newId(),Beat(1,192),.66},{newId(),Beat(1,16),.82},
                     {newId(),Beat(1,4),.23+.1*slot}}});
                auto instance=std::make_unique<Probe>();
                probes[slot]=instance.get();
                instance->latency=7+slot*13;
                sources.push_back({fx.id,std::move(instance)});
            }
            // Use the real two-input CLAP at the end of both chains. The
            // same pre-insert tap reaches the two slots at different offsets.
            if(auxiliary)for(unsigned bus:{2u,0u}){
                auto &fx=score.mixer[bus].effects.emplace_back(PluginSlot{newId(),pathToUtf8(module)});
                if(bus || masterSend)fx.inputRoutes.push_back({1,1,false});
                score.automation.push_back({newId(),fx.id,"plugin:0",true,bus==0,
                    {{newId(),Beat{},.75},{newId(),Beat(1,16),.25},{newId(),Beat(1,7),.6}}});
            }
            std::array<ReceiverClock,9> clocks;
            if(pair || fixed)for(std::size_t i=0;i<sources.size();++i){
                clocks[i].reserve(2048);
                auto *probe=static_cast<Probe *>(sources[i].source.get());
                probe->clock=&clocks[i];
                probe->multiple=pair && i==0;
            }
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(score,module.parent_path(),48000,offline,{},512,false,0,false,{},{},sources);
            if(capture)engine->attachMixerBusObserver(&order);
            for(unsigned i=0;i<slots;++i){
                writes[i].reserve(2048);
                if(automated(i))probes[i]->levelWrites=&writes[i];
            }
            constexpr std::array blocks{256u,224u,1u,171u,255u,463u,5u,32u,192u};
            const bool canDeliver=engine->hasCompensatedDeviceWork();
            const bool checkOverlap=fixed && !offline && !capture && std::thread::hardware_concurrency()>=2;
            if(checkOverlap)check(canDeliver,"Missing compensated strip for fixed master");
            const bool checkAuxiliary=auxiliary && !capture && std::thread::hardware_concurrency()>=2;
            constexpr unsigned frames=12288;
            std::vector<float> pcm(frames*2);
            probe::Allocations trace;
            for(unsigned at=0,i=0;at<frames;++i){
                const auto count=std::min(frames-at,splitTail || pair?256u:blocks[i%blocks.size()]);
                if(checkAuxiliary){
                    // Only count a worker seen by the caller in this block.
                    // Skip multi-segment callbacks and short serial tails.
                    sibling->onWorker.store(false);
                    probes[2]->onWorker.store(false);
                    order.insert->waitForPeer=count>=64 && count<=256?&sibling->onWorker:nullptr;
                    // The master suffix can start after the first prefix
                    // is published. Its offset is relative to this callback.
                    probes[0]->waitAfterFrames=at+64;
                    probes[0]->waitForPeer=!offline && count>=160 && count<=256?&probes[2]->onWorker:nullptr;
                }
                if(checkOverlap){
                    // Only observe single segments after the wet history is
                    // primed. A worker from an earlier callback cannot count.
                    const bool observe=at && count>=64 && count<=256;
                    arrangement->onWorker.store(false);
                    order.insert->onWorker.store(false);
                    probes[0]->waitForPeer=observe?&arrangement->onWorker:nullptr;
                    probes[slots-1]->waitForPeer=observe?&order.insert->onWorker:nullptr;
                }
                order.published.store(false);
                probe::enter(&trace);
                if(splitTail || pair)
                    engine->processInputAt(nullptr,0,pcm.data()+2*at,count,std::uint64_t(at)*1000000000/48000,{},&order.published);
                else engine->process(pcm.data()+2*at,count);
                probe::leave();
                if(splitTail && (at==1024 || at==1280 || at==1536)){
                    check(order.insert->rendered==at+count && !order.prefixPublished,"Partial compensated buffer published");
                    check(order.published.load()==(canDeliver && at!=1536),
                          "Unexpected device delivery for a split 256-frame block");
                }
                if(pair && at==3072 && canDeliver && !capture && std::thread::hardware_concurrency()>=4){
                    check(std::get<2>(clocks[0].back())==31 && order.published.load(),
                          "Mixer cut lost source boundary or forced an intermediate join");
                }
                at+=count;
            }
            check(order.insert->rendered==frames && (!capture || order.seen==frames),
                  "Master processing lost a delayed input or observer tap");
            if(checkOverlap)check(probes[slots-1]->sawPeer,"Fixed master never overlapped the buffered insert");
            if(checkAuxiliary){
                check(order.insert->sawPeer,"Stable auxiliary send serialized independent inserts");
                if(!offline)check(probes[0]->sawPeer,"Stable auxiliary send serialized the automated master");
            }
            if(fixed)for(std::size_t i=1;i<sources.size();++i)
                check(clocks[i]==clocks[0],"Fixed insert changed the original block boundaries or transport");
            check(!trace.allocations && !trace.deallocations,"Master automation allocated during rendering");
            check(!engine->takePluginProcessingError() && std::ranges::any_of(pcm,[](float v){return v!=0.f;}),
                  "Master insert chain failed or was silent");
            for(unsigned i=0;i<slots;++i){
                auto *p=probes[i];
                p->levelWrites=nullptr;
                check(p->rendered==frames && p->ordered && writes[i].size()==(automated(i)?p->calls:0),
                      "Missing or misplaced master insert block");
            }
            return std::tuple{std::move(pcm),std::move(writes),std::move(clocks)};
        };
        const auto reference=serialOrParallel(true);
        const auto direct=serialOrParallel(false);
        check(direct==reference && serialOrParallel(false,true)==reference,
              "Master inserts changed PCM or parameter timing");
        if(auxiliary){
            const auto &pcm=std::get<0>(reference);
            check(samePcmBits(std::get<0>(direct),pcm),"Auxiliary master PCM differed bitwise from export");
            check(std::get<0>(serialOrParallel(true,false,false))!=pcm,"Master auxiliary send did not reach the output");
        }
    }
    enum class SiblingControl { NoCurve, Level, Oversampling };
    enum class Monitor { Off, Silent, Played };
    auto run=[&](bool serial,bool offline,SiblingControl control=SiblingControl::NoCurve,
                 LevelWrites *writes=nullptr,Monitor monitor=Monitor::Off,bool stagger=false){
        const bool live=monitor!=Monitor::Off;
        const bool played=monitor==Monitor::Played;
        constexpr std::uint64_t inputClock=9000000000ULL;
        auto score=doc;
        const bool sharedClock=control==SiblingControl::Oversampling;
        // A knot at frame 125 also catches splitting at a frozen score point
        // after the periodic automation ticks have been disabled.
        if(control!=SiblingControl::NoCurve)
            score.automation.push_back({newId(),score.mixer[2].effects[0].id,sharedClock?"plugin:1":"plugin:0",
                                        true,false,{{newId(),Beat{},.5},{newId(),Beat(1,192),.5}}});
        if(writes){
            // The audible insert follows the input clock. Its downstream EQ
            // follows the delayed wet output and has a separate off-grid knot.
            score.automation.push_back({newId(),score.mixer[1].effects[0].id,"plugin:0",true,false,
                {{newId(),Beat{},.25},{newId(),Beat(1,192),.75},{newId(),Beat(1,16),.125},{newId(),Beat(1,4),.625}}});
            score.mixer[1].eqEnabled=true;
            score.mixer[1].eq[1]={445.5,0,.707};
            score.automation.push_back({newId(),"","eq:1:1:db",true,false,
                {{newId(),Beat{},0},{newId(),Beat(1,11),4},{newId(),Beat(1,4),-2}}});
        }
        std::vector<InitialGraphPlugin> sources;
        for(const auto &ch:doc.channels)sources.push_back({ch.id,std::make_unique<Probe>()});
        auto *arrangement=static_cast<Probe *>(sources.front().source.get());
        Probe *monitorProbe=nullptr;
        if(live)sources.front().inputOrigin=std::string{};
        Order order;
        auto insert=std::make_unique<Probe>();
        order.insert=insert.get();
        sources.push_back({doc.mixer[1].effects[0].id,std::move(insert)});
        // The silent sibling reports 16 ms, forcing the first strip to
        // buffer both its wet and dry paths. Limiter PDC is separate.
        auto sibling=std::make_unique<Probe>();
        sibling->latency=stagger?769:768;
        if(live && !serial && std::thread::hardware_concurrency()>=2)
            sibling->waitForPeer=&order.insert->onWorker;
        sources.push_back({doc.mixer[2].effects[0].id,std::move(sibling)});
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(score,module.parent_path(),48000,offline,{},512,false,0,false,{},{},sources);
        if(offline)check(!engine->hasCompensatedDeviceWork(),"Device worker enabled for export");
        else if(sharedClock)check(!engine->hasCompensatedDeviceWork(),"Global 32-frame ticks enabled a device worker");
        else if(std::thread::hardware_concurrency()>=2){
            check(engine->hasCompensatedDeviceWork(),"Missed separable compensated source");
            auto changed=score;
            changed.channels[1].mixer=1;
            engine->updateMix(changed);
            check(!engine->hasCompensatedDeviceWork(),"Shared route cannot provide an early mix");
            changed=score;
            changed.mixer[1].effects[0].enabled=false;
            engine->updateMix(changed);
            check(!engine->hasCompensatedDeviceWork(),"Inactive insert cannot provide an early mix");
            engine->updateMix(score);
        }
        if(live){
            // Keep the monitor receiver attached. This disables
            // early device delivery but permits intra-block insert overlap.
            auto monitorSource=std::make_unique<Probe>();
            monitorProbe=monitorSource.get();
            engine->primePluginInputDeviceHistory(0,{},1,std::move(monitorSource));
            check(engine->pluginInputPrimed(0) && !engine->hasCompensatedDeviceWork(),
                  "Live graph allowed early delivery");
            if(played){
                // A non-member on the missing second channel must not
                // abort the receiver, play on the first, or stick at release.
                check(engine->previewNote(124,0,440,.5,true,1,inputClock+1000000) &&
                      engine->previewNote(123,0,523.2511306,.75,true,0,inputClock+1000000) &&
                      engine->previewNote(124,0,440,.5,false,1,inputClock+100000000) &&
                      engine->previewNote(123,0,523.2511306,.75,false,0,inputClock+225000000),
                      "Could not schedule private MIDI input");
            }
        }
        engine->attachMixerBusObserver(&order);
        constexpr unsigned frames=16000;
        if(writes){
            writes->reserve(frames);
            order.insert->levelWrites=writes;
        }
        constexpr std::array lengths{256u,65u,7u,254u,32u,193u,512u,480u,257u};
        bool returnedMix=false;
        std::vector<float> pcm(frames*2);
        probe::Allocations trace;
        for(unsigned at=0,i=0;at<frames;++i){
            auto n=std::min(frames-at,serial?32u:lengths[i%lengths.size()]);
            if(played){
                if(at==4096 || at==8192){
                    score.mixer[1].effects[0].enabled=at==8192;
                    engine->updateMix(score);
                }
                n=std::min(n,4096-at%4096);
            }
            order.published.store(false);
            probe::enter(&trace);
            engine->processInputAt(nullptr,0,pcm.data()+at*2,n,(played?inputClock:0)+std::uint64_t(at)*1000000000/48000,{},&order.published);
            probe::leave();
            returnedMix|=order.published.load();
            at+=n;
            check(order.insert->rendered==at && order.seen==at,"Late insert advanced twice or missed input");
        }
        check(!trace.allocations && !trace.deallocations,"Deferred insert allocated on the audio thread");
        if(stagger)check(monitorProbe && arrangement->calls<750 && monitorProbe->calls<750 &&
                         arrangement->rendered==frames && monitorProbe->rendered==frames,
                         "Shifted mixer ticks fragmented live source processing");
        if(writes){
            order.insert->levelWrites=nullptr;
            check(order.insert->ordered && writes->size()==order.insert->calls,
                  "Missing, repeated or out-of-order insert control write");
            check(std::ranges::find(*writes,std::pair{125u,.75})!=writes->end() &&
                  std::ranges::find(*writes,std::pair{1500u,.125})!=writes->end(),
                  "Insert control missed an off-grid knot");
        }
        check(!order.prefixPublished,"Published a partial device buffer");
        if(played){
            const auto actual=engine->liveProgramInputStatus();
            check(actual && !actual->failed && engine->midiInputTiming().rejectedNotes==1,
                  "An unsupported source channel invalidated the private receiver");
        }
        if(live && !serial && std::thread::hardware_concurrency()>=2)
            check(order.insert->onWorker.load(),"Monitored insert never ran on a worker");
        if(serial || offline || sharedClock || live)check(!order.deferred && !returnedMix,"Unexpected late insert scheduling");
        else if(std::thread::hardware_concurrency()>=2)check(order.deferred && returnedMix,"Insert history was not exercised");
        if(!serial && !offline && !live){
            engine->reset();
            engine->setAuditionOnly(true);
            if(std::thread::hardware_concurrency()>=2)
                check(engine->hasCompensatedDeviceWork(),"Frozen automation excluded the audition worker");
            std::array<float,512> output{};
            constexpr std::uint64_t epoch=10000000000ULL;
            const auto calls=order.insert->calls;
            check(engine->previewNote(AudioEngine::keyboardPreviewBit|1,0,445.5,.85,true,0,epoch+1000000),
                  "Could not schedule the audition note");
            engine->processInputAt(nullptr,0,output.data(),256,epoch);
            check(!engine->position() && order.insert->calls==calls+2 && order.insert->lastCount==208,
                  "Audition should split only at the live note on frame 48");
            engine->beginPausedInputMonitoring();
            engine->setInputMonitor(true,1,0);
            std::array<float,256> input{};
            input.front()=.125f;
            engine->processInputAt(input.data(),1,output.data(),256,epoch);
            check(!engine->position() && order.insert->calls==calls+3 && order.insert->lastCount==256,
                  "Frozen automation split paused monitoring");
            engine->reset();
            engine->beginCountIn(1,4,4);
            engine->processInputAt(input.data(),1,output.data(),256,epoch);
            check(!engine->position() && order.insert->calls==calls+4 && order.insert->lastCount==256,
                  "Frozen automation split the count-in");
        }
        engine->stopProcessing();
        return pcm;
    };
    // One local receiver supplies samples from its compensation ring while
    // the other needs *this* render. For a 512-frame request neither the
    // first 256 frames nor any part of the immediate input is deliverable.
    // Exercise both worker execution and inline reclamation of a failed job.
    for(bool keyboard:{false,true}){
        enum class Task { Wait, Deliver, ShortTail, PrefixFails, FinalFails, ImmediateFails };
        const bool parallel=std::thread::hardware_concurrency()>=2;
        auto simulate=[&](Task task){
            auto engine=std::make_unique<AudioEngine>();
            std::vector<InitialGraphPlugin> graph;
            for(const auto &ch:doc.channels)graph.push_back({ch.id,std::make_unique<Probe>()});
            for(int bus:{1,2})graph.push_back({doc.mixer[bus].effects[0].id,std::make_unique<Probe>()});
            auto *local=static_cast<Probe *>(graph[0].source.get());
            auto *immediate=static_cast<Probe *>(graph[1].source.get());
            immediate->latency=768;
            engine->prepare(doc,module.parent_path(),48000,false,{},512,false,0,false,{},{},graph);
            engine->setAuditionOnly(keyboard);
            if(keyboard)check(engine->previewNote(125,0,445.5,.85,true),"Failed to queue a compensated preview");
            constexpr unsigned warm=4096;
            std::array<float,1024> block;
            for(unsigned at=0;at<warm;at+=256)engine->process(block.data(),256);
            if(task==Task::PrefixFails)local->throwOnCall=local->calls+1;
            if(task==Task::FinalFails)local->throwOnCall=local->calls+2;
            if(task==Task::ImmediateFails)immediate->throwOnCall=immediate->calls+2;
            std::atomic<bool> complete{false};
            const auto frames=task==Task::ShortTail?257u:512u;
            block.fill(0);
            engine->processInputAt(nullptr,0,block.data(),frames,0,{},task==Task::Wait?nullptr:&complete);
            const bool delivered=parallel && (task==Task::Deliver || task==Task::FinalFails);
            const bool failed=task==Task::PrefixFails || task==Task::FinalFails || task==Task::ImmediateFails;
            check(complete.load()==delivered,"Released a partial or immediate source block, or missed a completed one");
            check(engine->takePluginProcessingError()==failed,"Missed or spurious compensated source error");
            if(failed && !delivered)check(std::ranges::all_of(block,[](float f){return f==0.f;}),
                                         "Returned a prefix of an incomplete device block");
            if(!keyboard)check(engine->position()==warm+((!failed || delivered)?frames:0u),
                               "Source history failure advanced the wrong number of frames");
            engine->stopProcessing();
            return block;
        };
        const auto waited=simulate(Task::Wait);
        check(std::ranges::any_of(waited,[](float f){return std::abs(f)>.001f;}),"Silent delayed local source");
        check(samePcmBits(waited,simulate(Task::Deliver)),"Source history handoff changed the current mix");
        simulate(Task::ShortTail);
        simulate(Task::PrefixFails);
        simulate(Task::ImmediateFails);
        const auto final=simulate(Task::FinalFails);
        if(parallel)check(samePcmBits(waited,final),"Later source failure invalidated a delivered mix");
    }
    const auto ref=run(true,false);
    check(std::ranges::any_of(ref,[](float x){return std::abs(x)>.001f;}),"Silent compensated graph");
    {
        // Reuse the engine to check that a new graph can render after each
        // fault. A count-in failure must not disable the next graph's sources.
        enum class Failure { CountIn, Source, Offline, LateInsert, LatePrefix, LateWrap };
        auto engine=std::make_unique<AudioEngine>();
        std::array<float,1024> pcm;
        constexpr unsigned prefix=4096;
        const bool parallel=std::thread::hardware_concurrency()>=2;
        for(auto failure:{Failure::CountIn,Failure::Source,Failure::Offline,Failure::LateInsert,
                          Failure::LatePrefix,Failure::LateWrap}){
            const bool offline=failure==Failure::Offline;
            const bool wrap=failure==Failure::LatePrefix || failure==Failure::LateWrap;
            const bool late=failure==Failure::LateInsert || wrap;
            auto score=doc;
            if(wrap){
                // From 4096, the first 104 frames reach the seam. The
                // remaining segment at 1500 has two slices of 256 and 152.
                score.loopRange=true;
                score.loopStart=Beat(1,16);
                score.loopEnd=Beat(7,40);
            }
            std::vector<InitialGraphPlugin> graph;
            for(const auto &ch:doc.channels)graph.push_back({ch.id,std::make_unique<Probe>()});
            for(int bus:{1,2})graph.push_back({doc.mixer[bus].effects[0].id,std::make_unique<Probe>()});
            auto *first=static_cast<Probe *>(graph[0].source.get());
            auto *second=static_cast<Probe *>(graph[1].source.get());
            auto *insert=static_cast<Probe *>(graph[2].source.get());
            static_cast<Probe *>(graph[3].source.get())->latency=768;
            engine->prepare(score,module.parent_path(),48000,offline,{},512,false,0,false,{},{},graph);
            engine->setLoop(wrap);
            if(failure==Failure::CountIn)engine->beginCountIn(1,4,4);
            if(offline && parallel){
                // The receiver throws on its only call. Let the worker claim
                // it before the audio owner can reclaim it for inline DSP.
                first->waitForPeer=&second->onWorker;
                first->peerTimeout=std::chrono::seconds(3);
            }
            if(late)for(unsigned at=0;at<prefix;at+=256)engine->process(pcm.data(),256);
            check(!engine->takePluginProcessingError(),"New graph inherited a render failure");
            auto *fault=offline?second:failure==Failure::Source?first:insert;
            const auto before=fault->calls;
            fault->throwOnCall=before+(failure==Failure::LateWrap?3u:1u);
            std::atomic<bool> published{false};
            const unsigned frames=wrap?512:offline || late?256:32;
            pcm.fill(1.f);
            if(offline)engine->process(pcm.data(),frames);
            else engine->processInputAt(nullptr,0,pcm.data(),frames,0,{},&published);
            check(fault->calls==fault->throwOnCall,"Failed receiver was skipped or repeated");
            if(offline && parallel)check(second->onWorker.load(),"Offline worker exception was not exercised");
            check(published.load()==(late && parallel && failure!=Failure::LatePrefix),"Unexpected publication on render failure");
            const auto silent=[](float sample){return sample==0.f;};
            if(published.load()){
                check(!std::all_of(pcm.begin(),pcm.begin()+2*frames,silent) &&
                      std::equal(pcm.begin(),pcm.begin()+2*frames,ref.begin()+2*prefix),
                      "Fault overwrote PCM already released to the device");
            }else check(std::all_of(pcm.begin(),pcm.begin()+2*frames,silent),"Failed block retained audio");
            const auto cursor=engine->playbackCursorSnapshot();
            check(cursor && !cursor->accepting && cursor->mode==PlaybackCursorMode::Stopped,
                  "Failed graph still accepted playback updates");
            const auto end=(late?prefix:0u)+(published.load()?frames:0u);
            const auto position=published.load() && wrap?1500u+408u:end;
            check(engine->position()==position && engine->capturePosition()==end,
                  "Failure recovery did not follow the delivered device block");
            if(published.load())check(cursor->frame==position && cursor->frame+cursor->transportIteration==end,
                                       "Stopped cursor lost a published slice or loop offset");
            const auto checkMuted=[&]{
                pcm.fill(1.f);
                engine->process(pcm.data(),512);
                check(fault->calls==fault->throwOnCall && std::ranges::all_of(pcm,silent),"Re-entered a failed graph");
                check(engine->position()==position && engine->capturePosition()==end,"Muted callback advanced the failed graph");
            };
            if(!offline)checkMuted(); // The UI may not have polled yet.
            check(engine->takePluginProcessingError() && !engine->processingErrorReason().empty(),
                  "Render exception did not reach the playback or export owner");
            checkMuted();
            check(!engine->takePluginProcessingError(),"Repeated render failure notification");
            engine->stopProcessing();
        }
    }
    check(ref==run(false,false) && ref==run(false,true),"Late insert changed pitch, audio or alignment");
    check(ref==run(false,false,SiblingControl::NoCurve,nullptr,Monitor::Silent),
          "Monitored insert overlap changed pitch, audio or alignment");
    const auto monitored=run(true,false,SiblingControl::NoCurve,nullptr,Monitor::Played);
    check(!std::equal(ref.begin(),ref.begin()+2*4096,monitored.begin()) &&
          monitored==run(false,false,SiblingControl::NoCurve,nullptr,Monitor::Played),
          "Private MIDI or insert bypass changed under monitor overlap");
    LevelWrites liveSerial,liveDevice;
    const auto modulated=run(true,false,SiblingControl::Level,&liveSerial,Monitor::Played);
    check(modulated!=monitored && modulated==run(false,false,SiblingControl::Level,&liveDevice,Monitor::Played),
          "Live MIDI with insert and EQ automation changed across block boundaries");
    // A single frame of PDC skew must not re-slice every monitor/instrument
    // block. Test off-grid FX automation, EQ, MIDI and a pair of bypass fades.
    LevelWrites shiftedSerial,shiftedDevice;
    const auto shifted=run(true,false,SiblingControl::Level,&shiftedSerial,Monitor::Played,true);
    check(shifted!=modulated && shifted==run(false,false,SiblingControl::Level,&shiftedDevice,Monitor::Played,true),
          "Odd insert latency changed monitored automation or note timing");
    // On the silent sibling only Level can use local ticks. Oversampling
    // shortens all source blocks, even though the audible insert has no curve.
    check(ref==run(false,false,SiblingControl::Level),"Local sibling automation changed the compensated mix");
    check(ref==run(false,false,SiblingControl::Oversampling),"Shared sibling automation changed the compensated mix");
    LevelWrites serialWrites,deviceWrites,offlineWrites;
    const auto automatedPcm=run(true,false,SiblingControl::Level,&serialWrites);
    check(automatedPcm!=ref && automatedPcm==run(false,false,SiblingControl::Level,&deviceWrites) &&
          automatedPcm==run(false,true,SiblingControl::Level,&offlineWrites),
          "Deferred insert automation changed stereo PCM or compensation");
    check(deviceWrites==offlineWrites,"Device and offline insert controls differed for the same block sequence");

    // The silent second instrument sets the source budget. Only the first
    // instrument is audible, so its PCM is delayed by exactly that budget.
    const auto prepareLoop=[&](const Document &score,unsigned delay){
        std::vector<InitialGraphPlugin> sources;
        for(const auto &ch:score.channels){
            auto source=std::make_unique<Probe>();
            if(ch.mixer==2)source->latency=delay;
            sources.push_back({ch.id,std::move(source)});
        }
        for(int bus:{1,2})for(const auto &slot:score.mixer[bus].effects)
            sources.push_back({slot.id,std::make_unique<Probe>()});
        auto engine=std::make_unique<AudioEngine>();
        engine->enableLiveArrangementMix();
        engine->prepare(score,module.parent_path(),48000,false,{},512,false,0,false,{},{},sources);
        engine->setLoop(true);
        check(engine->latencyFrames()==delay,"Unexpected loop probe latency");
        return engine;
    };
    // Only the automated path has filter history before bypass. Cross the
    // step at frame 125 while dry, then compare against a fresh manual EQ.
    for(const auto delay:{0u,17u}){
        auto score=doc,manual=doc;
        const EqAutomationTarget gain{1,1,EqParameter::GainDb};
        score.mixer[1].eqEnabled=true;
        score.automation.push_back({newId(),"",eqAutomationKey(gain),true,true,
            {{newId(),Beat{},-9},{newId(),Beat(1,192),8}}});
        auto engine=prepareLoop(score,delay),reference=prepareLoop(manual,delay);
        const auto matches=[&](unsigned frames){
            std::array<float,512> a{},b{};
            engine->updateMix(score);
            reference->updateMix(manual);
            engine->process(a.data(),frames);
            reference->process(b.data(),frames);
            return samePcmBits(a,b);
        };
        check(!matches(73),"EQ bypass fixture had no audible filter history");
        score.mixer[1].eqEnabled=false;
        check(matches(191),"Bypassed EQ changed dry PCM");
        score.mixer[1].eqEnabled=manual.mixer[1].eqEnabled=true;
        manual.mixer[1].eq[1].gainDb=8;
        check(matches(53),"EQ re-enable retained history or missed the step during bypass");
        check(engine->setEqAutomationRead(gain,false) && engine->setEqLiveParameter(gain,-4),"EQ hold failed");
        manual.mixer[1].eq[1].gainDb=-4;
        check(matches(87),"EQ automation overrode a held editor value");
        manual.mixer[1].eq[1].gainDb=8;
        check(engine->setEqAutomationRead(gain,true) && matches(131),"EQ did not resume its current lane");
        engine->stopProcessing();
        reference->stopProcessing();
    }
    {
        auto loop=doc;
        loop.loopRange=true;
        loop.loopEnd=Beat(1,4);
        auto &chain=loop.mixer[1].effects;
        chain.insert(chain.begin(),PluginSlot{newId(),pathToUtf8(module),{},0,false});
        loop.automation={{newId(),chain[0].id,"plugin:0",true,true,{{newId(),Beat{},.25},{newId(),Beat(1,192),.375}}},
                         {newId(),chain[1].id,"plugin:0",true,true,{{newId(),Beat{},.75}}}};
        auto removed=loop;
        removed.automation.erase(removed.automation.begin());
        const auto render=[&](Document score,bool sourceLane){
            if(sourceLane)score.automation.push_back({newId(),score.channels[0].id,"plugin:0",true,true,
                {{newId(),Beat{},.875}}});
            else for(int bus:{1,2}){
                // Six lanes exercise the slot index before removing the first curve.
                score.mixer[bus].eqEnabled=true;
                for(int band:{0,1})score.automation.push_back({newId(),"",eqAutomationKey({std::size_t(bus),
                    std::size_t(band),EqParameter::GainDb}),true,true,{{newId(),Beat{},0}}});
            }
            auto engine=prepareLoop(score,0);
            std::array<float,4096> pcm{};
            for(unsigned at=0;at<2048;at+=256)engine->process(pcm.data()+2*at,256);
            const auto &source=static_cast<Probe &>(*engine->instrument(0));
            const auto *second=static_cast<Probe *>(engine->effect(1,1));
            check(!engine->effect(1,0) && second && second->level==.75 &&
                  (!sourceLane || (source.level==.875 && source.calls>=64)) && !engine->takePluginProcessingError(),
                  "Cold bypass changed the active insert or source automation");
            const auto calls=source.calls;
            engine->stopProcessing();
            return std::pair{calls,pcm};
        };
        for(bool sourceLane:{false,true})
            check(render(loop,sourceLane)==render(removed,sourceLane),
                  "Cold effect automation split upstream renders or changed PCM");

        auto engine=prepareLoop(loop,0);
        engine->setMidiLoopRecording(true);
        std::vector<float> pcm(2*6000);
        const auto pass=[&]{
            engine->process(pcm.data(),6000);
            engine->mainThreadTick();
            const auto *second=static_cast<Probe *>(engine->effect(1,1));
            check(!engine->takePlanRejection() && !engine->takePluginProcessingError() &&
                  !engine->playbackUpdatePending() && second && second->level==.75,
                  "Loop edit tried to restore an absent effect or changed its sibling");
        };
        pass();
        check(engine->queuePlaybackUpdate(loop,removed,true),"Cold lane removal rejected");
        pass();
        check(engine->queuePlaybackUpdate(removed,loop,true),"Cold lane recovery rejected");
        pass();
        engine->stopProcessing();

        auto active=loop;
        active.mixer[1].effects[0].enabled=true;
        engine=prepareLoop(active,0);
        auto *first=static_cast<Probe *>(engine->effect(1,0));
        check(first && engine->queuePlaybackUpdate(active,loop),"Live bypass rejected");
        pass();
        check(first->level==.375 && engine->queuePlaybackUpdate(loop,active),"Live bypass lost its curve");
        pass();
        check(engine->effect(1,0)==first && first->level==.375,"Live re-enable replaced the first instance");
        engine->stopProcessing();
    }
    const auto captureLoop=[&](const Document &score,unsigned delay,unsigned frames,unsigned exitAt=0,
                               unsigned callbackFrames=193,unsigned enableAt=0){
        auto engine=prepareLoop(score,delay);
        if(enableAt)engine->setLoop(false);
        std::vector<float> pcm(2*(frames+delay));
        for(unsigned at=0;at<frames+delay;){
            if(enableAt && at==enableAt)engine->setLoop(true);
            if(exitAt && at==exitAt)engine->setLoop(false);
            auto count=std::min(callbackFrames,frames+delay-at);
            if(at<enableAt)count=std::min(count,enableAt-at);
            if(at<exitAt)count=std::min(count,exitAt-at);
            engine->process(pcm.data()+2*at,count);
            at+=count;
        }
        check(!engine->takePluginProcessingError(),"Mixer loop probe failed");
        engine->stopProcessing();
        pcm.erase(pcm.begin(),pcm.begin()+2*delay);
        return pcm;
    };
    constexpr unsigned pdc=257;
    // A first take can append an insert curve or wake a dormant one ahead
    // of a held source binding. Its step at frame 125 must follow the audio.
    for(bool dormant:{false,true}){
        auto take=doc;
        take.automation={{newId(),take.channels[0].id,"plugin:1",true,true,{{newId(),Beat{},.75}}},
                         {newId(),take.mixer[1].effects[0].id,"plugin:0",true,true,
                          {{newId(),Beat{},.25},{newId(),Beat(1,192),.875}}}};
        if(dormant)std::reverse(take.automation.begin(),take.automation.end());
        const unsigned lane=dormant?0:1;
        auto removed=take,redirected=take;
        removed.automation.erase(removed.automation.begin()+lane);
        redirected.automation[lane].channelId=take.mixer[2].effects[0].id;
        auto before=dormant?take:removed;
        if(dormant)before.automation[lane].enabled=false;
        const auto renderTake=[&](bool refresh){
            auto engine=prepareLoop(refresh?before:take,pdc);
            auto *source=static_cast<Probe *>(engine->instrument(0));
            auto *insert=static_cast<Probe *>(engine->effect(1,0));
            check(engine->setParameterAutomationRead(0,1,false) && source->setLiveParameter(1,.625),
                  "Cannot hold the source parameter before the take");
            if(refresh){
                check(AudioEngine::canExtendStoppedAutomation(before,take) && engine->refreshStoppedPlayback(before,take) &&
                      engine->instrument(0)==source && engine->effect(1,0)==insert,"Stopped take replaced a receiver");
                for(const auto *invalid:{&removed,&redirected})
                    check(!AudioEngine::canExtendStoppedAutomation(take,*invalid) &&
                          !engine->refreshStoppedPlayback(take,*invalid),"Stopped take reused a removed or redirected binding");
            }
            std::array<float,2*(pdc+256)> pcm{};
            engine->process(pcm.data(),pdc+125);
            check(source->quality==.625 && insert->level==.25 && engine->setParameterAutomationRead(0,1,true),
                  "Stopped take lost manual control or applied the insert step early");
            engine->process(pcm.data()+2*(pdc+125),1);
            check(insert->level==.875,"Stopped take missed the compensated insert step");
            engine->process(pcm.data()+2*(pdc+126),130);
            check(source->quality==.75 && !engine->takePluginProcessingError() &&
                  std::ranges::any_of(pcm,[](float x){return x!=0;}),"Stopped take failed to resume Read or render audio");
            engine->stopProcessing();
            return pcm;
        };
        check(renderTake(true)==renderTake(false),"Stopped insert take differs from a fresh prepare");
    }
    for(unsigned delay:{0u,pdc}){
        // A note held across the start has no ordinary onset at 1500.
        // A plug-in sampling its envelope on Note On must see the knot.
        auto loop=doc;
        loop.loopRange=true;
        loop.loopStart=Beat(1,16);
        loop.loopEnd=Beat(1,4);
        loop.automation={{newId(),loop.channels[0].id,"plugin:0",true,false,
                          {{newId(),Beat{},.45},{newId(),loop.loopStart,.125},{newId(),loop.loopEnd,.875}}}};
        auto engine=prepareLoop(loop,delay);
        const auto &source=static_cast<Probe &>(*engine->instrument(0));
        std::array<float,512> pcm{};
        for(int at=0;at<6001;at+=256)engine->process(pcm.data(),std::min(256,6001-at));
        check(source.step>0 && source.attackLevel==.125 && source.level==.125 && !engine->takePluginProcessingError(),
              "Held note attacked before the loop's automation value");
        engine->stopProcessing();
    }
    // A wrapped ramp has no knot at 1500. A held note and an ordinary
    // onset there must see the same value as the compensated insert.
    for(unsigned delay:{0u,pdc})for(bool held:{false,true}){
        auto loop=doc;
        loop.loopRange=true;
        loop.loopStart=Beat(1,16);
        loop.loopEnd=Beat(1,4);
        if(!held)loop.patterns[0].notes[0].start=loop.loopStart;
        for(const auto &id:{loop.channels[0].id,loop.mixer[1].effects[0].id})
            loop.automation.push_back({newId(),id,"plugin:0",true,false,
                {{newId(),Beat{},.2},{newId(),loop.loopEnd,.8}}});
        auto engine=prepareLoop(loop,delay);
        const auto &source=static_cast<Probe &>(*engine->instrument(0));
        const auto &effect=static_cast<Probe &>(*engine->effect(1,0));
        std::array<float,512> pcm{};
        unsigned at=0;
        const auto through=[&](unsigned end){
            while(at<end){
                const auto n=std::min(256u,end-at);
                engine->process(pcm.data(),n);
                at+=n;
            }
        };
        const auto matches=[](double value,unsigned tick){
            return std::abs(value-std::lerp(.2,.8,double(tick)/6000))<1e-12;
        };
        through(1501);
        check(matches(source.level,1472),"First pass advanced a source ramp at the loop start");
        for(unsigned seam:{6000u,10500u}){
            through(seam+1);
            check(source.step>0 && matches(source.attackLevel,1500) && matches(source.level,1500),
                  "Off-grid loop attack or source render used a pre-loop value");
            if(seam==10500)engine->setLoop(false);
            through(seam+4);
            check(matches(source.level,1500),"Source lost its loop tick before the next regular tick");
            if(!delay)check(matches(effect.level,1500),"Direct insert and source disagreed at the loop");
            through(seam+5);
            check(matches(source.level,1504),"Loop changed the regular source grid");
            if(delay){
                through(seam+delay+1);
                check(matches(effect.level,1500),"Delayed insert and source disagreed at the loop");
            }
        }
        check(!engine->takePluginProcessingError(),"Loop source probe failed");
        engine->stopProcessing();
    }
    for(bool inserts:{false,true}){
        // The source has its own ramp and a knot at 125. Mixer control
        // ticks arrive one sample later on the delayed input.
        auto mixed=doc;
        auto &strip=mixed.mixer[1];
        strip.eqEnabled=strip.compressorEnabled=true;
        strip.eq[1]={445.5,0,.707};
        mixed.automation.push_back({newId(),mixed.channels[0].id,"plugin:0",true,false,
            {{newId(),Beat{},.25},{newId(),Beat(1,192),.75},{newId(),Beat(1,4),.25}}});
        mixed.automation.push_back({newId(),"","eq:1:1:db",true,false,
            {{newId(),Beat{},0},{newId(),Beat(1,16),4}}});
        mixed.automation.push_back({newId(),"","builtin-fx:1:compressor-threshold",true,false,
            {{newId(),Beat{},-30},{newId(),Beat(1,16),-45}}});
        if(inserts)mixed.automation.push_back({newId(),strip.effects[0].id,"plugin:0",true,false,
            {{newId(),Beat{},.25},{newId(),Beat(1,16),.75}}});
        else for(int bus:{1,2})mixed.mixer[bus].effects.clear();
        auto engine=prepareLoop(mixed,pdc);
        const auto &source=static_cast<Probe &>(*engine->instrument(0));
        const auto &sibling=static_cast<Probe &>(*engine->instrument(1));
        std::array<float,4096> pcm{};
        for(unsigned at=0;at<2048;at+=256)engine->process(pcm.data()+2*at,256);
        // 64 source ticks plus the knots at 125, 257 and 1757.
        check(source.calls==67 && sibling.calls==67 && !engine->takePluginProcessingError(),
              "Shifted mixer ticks fragmented the instrument automation grid");
        const auto finalLevel=source.level;
        check(std::abs(finalLevel-std::lerp(.75,.25,(2016.-125)/(6000.-125)))<1e-12,
              "A delayed mixer tick changed the final instrument control value");
        engine->stopProcessing();
        const auto reference=captureLoop(mixed,0,2048-pdc);
        check(std::equal(reference.begin(),reference.end(),pcm.begin()+2*pdc),
              "Mixed source and insert automation changed after latency compensation");
        if(inserts){
            // Interleave two more controls on the silent path. The six-lane
            // plan must follow the same knots and read the same active IDs.
            mixed.automation.push_back({newId(),mixed.channels[1].id,"plugin:0",true,true,{{newId(),Beat{},.625}}});
            mixed.automation.push_back({newId(),mixed.mixer[2].effects[0].id,"plugin:0",true,true,{{newId(),Beat{},.875}}});
            check(compilePlayback(mixed,48000).mixerLanes!=nullptr,"Dense mixed automation lost its slot index");
            auto indexed=prepareLoop(mixed,pdc);
            std::array<float,4096> actual{};
            for(unsigned at=0;at<2048;at+=256)indexed->process(actual.data()+2*at,256);
            const auto &first=static_cast<Probe &>(*indexed->instrument(0));
            const auto &second=static_cast<Probe &>(*indexed->instrument(1));
            check(first.attackLevel==.25 && first.level==finalLevel && second.level==.625 &&
                  static_cast<Probe &>(*indexed->effect(2,0)).level==.875 &&
                  first.calls==67 && second.calls==67 && !indexed->takePluginProcessingError(),
                  "Indexed source or insert automation lost its control value or tick");
            indexed->stopProcessing();
            check(samePcmBits(actual,pcm),"Indexed mixed automation changed compensated PCM");
        }
    }
    {
        // A one-frame block cannot reuse a value from another sample.
        // Exercise shaped lanes, exact knots and a delayed loop seam.
        auto score=doc;
        score.loopRange=true;
        score.loopStart=Beat(1,32);
        score.loopEnd=Beat(1,8);
        score.tempo={{newId(),Beat{},120,true},{newId(),Beat(1,8),166,true},{newId(),Beat(1),104}};
        score.patterns[0].notes[0].start=score.loopStart;
        score.automation.clear();
        const auto add=[&](std::string key,double scale,std::string channel={}){
            auto &lane=score.automation.emplace_back(AutomationLane{newId(),channel,key});
            for(int j=0;j<=36;++j)
                lane.points.push_back({newId(),Beat(j,256),(j%3-1)*scale,AutomationShape(1+j%14)});
        };
        add("gainDb",2);
        add("fader:0:pan",.4);
        add("fader:1:db",-4);
        add("fader:1:pan",-.2);
        add("gainDb",-1,score.channels[0].id);
        add("pan",.6,score.channels[0].id);
        const auto compiled=compilePlayback(score,48000);
        const auto &fader=compiled.mixerAutomation[1][0];
        check(fader.musicalTempo && fader.musicalTempo==compiled.masterAutomation.musicalTempo &&
              fader.musicalTempo==compiled.mixerAutomation[1][1].musicalTempo &&
              fader==compilePlayback(score,48000).mixerAutomation[1][0],
              "Shaped automation must share its tempo map and compare by value");
        const auto perFrame=captureLoop(score,pdc,6144,0,1);
        check(std::ranges::any_of(perFrame,[](float v){return std::abs(v)>.01f;}) &&
              samePcmBits(perFrame,captureLoop(score,pdc,6144,0,256)),
              "Fader or pan lookups changed across delayed loop boundaries");
        add("fader:2:pan",.3);
        add("fader:2:db",1);
        score.patterns[0].notes.push_back({newId(),score.loopStart,Beat(1),
                                            Pitch{PitchBinding::AbsoluteHz,537.6},.5,score.channels[1].id});
        check(samePcmBits(captureLoop(score,0,4096,0,1),captureLoop(score,0,4096,0,173)),
              "Sharing the parallel strip clock changed shaped automation");
    }
    {
        // Frame 1500 is between control ticks 1472 and 1504. The ramp has
        // no knot there. Use enough mixer lanes to exercise the local index.
        auto loop=doc;
        loop.loopRange=true;
        loop.loopStart=Beat(1,16);
        loop.loopEnd=Beat(1,4);
        loop.patterns[0].notes[0].start=loop.loopStart;
        loop.automation={{newId(),loop.mixer[1].effects[0].id,"plugin:0",true,false,
                          {{newId(),Beat{},.2},{newId(),Beat(1,4),.8}}}};
        for(int bus=2;bus<=6;++bus)
            loop.automation.push_back({newId(),"","builtin-fx:"+std::to_string(bus)+":delay-wet",
                                       true,false,{{newId(),Beat{},10}}});
        const auto direct=captureLoop(loop,0,11000);
        check(std::abs(direct[2*6000])>1.e-5f,"Silent signal at the first loop wrap");
        check(direct==captureLoop(loop,pdc,11000),"Source PDC changed the mixer ramp at an off-grid loop start");
        // Disable looping 64 frames into the second pass. The delayed insert
        // still has 193 frames of the previous pass to process.
        const auto exited=captureLoop(loop,0,11000,6064);
        check(exited!=direct,"Loop exit did not reach the material beyond the loop");
        check(exited==captureLoop(loop,pdc,11000,6064),
              "Leaving the loop changed automation on audio still in the source delay");
        for(const unsigned delay:{0u,pdc}){
            // At 6001 the wrapped ramp must keep frame 1500, not jump back
            // to 1472 for three samples before the regular tick at 1504.
            check(captureLoop(loop,delay,11000,6001)==exited,
                  "Disabling looping rewound the first control tick after a wrap");
            // Merely arming the loop at 1500 on the first pass is no wrap.
            check(captureLoop(loop,delay,11000,0,193,1500)==direct,
                  "Enabling looping at the loop start advanced the first-pass ramp");
        }
    }
    {
        // The first note splits the opening callback once. While the delay
        // fills, a score cursor clamped to zero must not repeat that split.
        auto opening=doc;
        opening.automation.clear();
        opening.patterns[0].notes[0].start=Beat(1,24000);
        storeArrangementTrack(opening,1,ArrangementTrack{.muted=true});
        auto engine=prepareLoop(opening,2048);
        const auto &sibling=static_cast<Probe &>(*engine->instrument(1));
        std::array<float,512> pcm{};
        for(unsigned block=0;block<8;++block)engine->process(pcm.data(),256);
        check(sibling.rendered==2048 && sibling.calls==9 && !engine->takePluginProcessingError(),
              "A first-frame onset split unrelated plugin blocks throughout source PDC fill");
        engine->stopProcessing();
    }
    {
        // Two adjacent rows share one receiver. Check both directions of
        // the gate at each delayed note onset and across the loop seam.
        auto rows=doc;
        rows.automation.clear();
        rows.loopRange=true;
        rows.loopEnd=Beat(1,8);
        rows.clips[0].length=rows.patterns[0].notes[0].duration=Beat(1,16);
        auto second=rows.clips[0];
        second.id=newId();
        second.start=second.length;
        second.row=1;
        rows.clips.push_back(second);
        constexpr unsigned span=1500,frames=4*span;
        const auto both=captureLoop(rows,0,frames);
        check(std::abs(both[2*(span-1)])>1.e-5f && std::abs(both[2*span])>1.e-5f,
              "Shared instrument silent at the row boundary");
        for(int muted:{0,1}){
            auto mix=rows;
            storeArrangementTrack(mix,muted,ArrangementTrack{.muted=true});
            const auto actual=captureLoop(mix,pdc,frames);
            for(unsigned i=0;i<actual.size();++i)
                check(actual[i]==(int(i/(2*span)%2)==muted?0.f:both[i]),
                      "Shared instrument row mute did not follow the compensated audio");
        }
        // No source event falls in [1664,1920). The row gate at 1757 acts
        // only on the delayed first channel, inside this one callback.
        storeArrangementTrack(rows,1,ArrangementTrack{.muted=true});
        auto engine=prepareLoop(rows,pdc);
        const auto &sibling=static_cast<Probe &>(*engine->instrument(1));
        std::array<float,512> pcm{};
        for(unsigned at=0;at<1664;at+=128)engine->process(pcm.data(),128);
        const auto before=sibling.calls;
        engine->process(pcm.data(),256);
        check(sibling.calls==before+1 && sibling.lastCount==256 && !engine->takePluginProcessingError(),
              "A compensated row change fragmented an unrelated plugin block");
        engine->stopProcessing();
    }
    {
        auto loop=doc;
        loop.loopRange=true;
        loop.loopEnd=Beat(1,4);
        loop.automation={{newId(),loop.mixer[1].effects[0].id,"plugin:1",true,true,{{newId(),Beat{},.75}}}};
        auto removed=loop;
        removed.automation.clear();
        auto engine=prepareLoop(loop,0);
        engine->setMidiLoopRecording(true);
        auto *insert=static_cast<Probe *>(engine->effect(1,0));
        const auto pass=[&]{
            std::vector<float> pcm(2*6000);
            engine->process(pcm.data(),6000);
            engine->mainThreadTick();
            check(!engine->takePlanRejection() && !engine->takePluginProcessingError() &&
                  !engine->playbackUpdatePending() && engine->effect(1,0)==insert,
                  "Oversampling loop edit failed to settle on the original insert");
            return insert->quality;
        };
        check(pass()==.75,"Initial oversampling automation was not applied");
        check(engine->queuePlaybackUpdate(loop,removed,true) && pass()==.5,
              "Removing oversampling automation lost the manual setting");
        check(engine->queuePlaybackUpdate(removed,loop,true) && pass()==.75,
              "Re-adding the same oversampling curve left the insert on its manual setting");
        engine->stopProcessing();
    }

    // A short change can sit entirely inside the dry fade lookahead.
    // Test a lane-wide step, an individual Hold in a recorded lane and
    // the one-frame punch guards written around a single wheel value.
    for(unsigned delay:{0u,pdc})for(int type:{0,1,2}){
        auto pulse=doc;
        pulse.loopRange=true;
        pulse.loopEnd=Beat(1,4);
        const auto shape=type==1?AutomationShape::Hold:AutomationShape::Inherit;
        const unsigned width=type==2?1u:32u;
        pulse.automation={{newId(),pulse.mixer[1].effects[0].id,"plugin:1",true,type==0,
            {{newId(),Beat{},.5,shape},{newId(),Beat(type==2?2999:2400,24000),.5,shape},
             {newId(),Beat(1,8),.75,shape},{newId(),Beat(3000+width,24000),.5}}}};
        auto engine=prepareLoop(pulse,delay);
        const auto *fx=static_cast<Probe *>(engine->effect(1,0));
        std::array<float,512> pcm{};
        unsigned at=0;
        const auto through=[&](unsigned end){
            while(at<end){
                const auto n=std::min(256u,end-at);
                engine->process(pcm.data(),n);
                at+=n;
            }
        };
        for(unsigned start:{3000u+delay,9000u+delay}){
            through(start);
            check(fx->quality==.5,"Anticipation changed the insert before its control boundary");
            through(start+width);
            check(fx->quality==.75,"A short latency-control punch was lost inside the dry fade");
            through(start+width+1);
            check(fx->quality==.5 && !engine->takePluginProcessingError(),"A short latency control did not return to Read");
        }
        engine->stopProcessing();
    }

    // One manual insert and one returning to its original automation value.
    auto score=doc;
    score.automation.push_back({newId(),score.mixer[2].effects[0].id,"plugin:1",true,true,{{newId(),Beat{},.5}}});
    std::vector<InitialGraphPlugin> sources;
    for(const auto &ch:doc.channels)sources.push_back({ch.id,std::make_unique<Probe>()});
    for(int bus:{1,2})sources.push_back({doc.mixer[bus].effects[0].id,std::make_unique<Probe>()});
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(score,module.parent_path(),48000,false,{},512,false,0,false,{},{},sources);
    auto &manual=static_cast<Probe &>(*engine->effect(1,0));
    auto &automated=static_cast<Probe &>(*engine->effect(2,0));
    const PluginParameter quality{1,"Oversampling",.5};
    auto advance=[&]{
        std::array<float,512> pcm{};
        engine->process(pcm.data(),256);
        check(engine->settleEffectControlEdit() && !engine->takePluginProcessingError(),"Latency take processing failed");
    };
    advance();
    const auto originalWrites=automated.liveWrites;
    const auto manualWrites=manual.liveWrites;
    check(engine->editLiveEffectParameter(1,0,quality,.25,true) &&
          engine->releaseEffectTakeParameter(1,0,0,false) && engine->effectControlEditPending() &&
          engine->releaseEffectTakeParameter(1,0,1,false) && !engine->effectControlEditPending() &&
          engine->settleEffectControlEdit(true) && manual.liveWrites==manualWrites,
          "Touch release cancelled a different control or sent a dry edit that never reached the insert");
    check(engine->editLiveEffectParameter(1,0,quality,.625) &&
          engine->queueEffectEditorParameter(1,0,1,.875,false,true) &&
          engine->releaseEffectTakeParameter(1,0,1,false) && engine->settleEffectControlEdit(true) &&
          manual.liveWrites==manualWrites+1 && manual.quality==.625,
          "Touch release did not preserve a pending manual quality edit");
    check(engine->editLiveEffectParameter(1,0,quality,.625) &&
          engine->queueEffectEditorParameter(1,0,1,.875,false,true) &&
          engine->queueEffectEditorParameter(2,0,1,.125,false,true) &&
          engine->editLiveEffectParameter(2,0,quality,.25,true),"Cannot stage pending latency take");
    engine->cancelEffectTakeEdits(1,0);
    engine->cancelEffectTakeEdits(2,0);
    check(engine->restoreEffectManualLive(1,0,1,true) && manual.quality==.625 &&
          automated.liveWrites==originalWrites && !engine->effectControlEditPending(),
          "Discarding queued take values dropped a pending manual edit or sent a cancelled value");
    check(engine->queueEffectEditorParameter(1,0,1,.25,false,true) &&
          engine->editLiveEffectParameter(1,0,quality,.375,true) &&
          engine->settleEffectControlEdit() && manual.quality==.625,"Temporary edit bypassed the dry fade");
    advance();
    check(manual.quality==.375,"Coalesced take did not reach the dry insert");
    check(engine->queueEffectEditorParameter(1,0,1,.875,false,true),"Cannot retouch during the settling interval");
    engine->cancelEffectTakeEdits(1,0);
    check(engine->restoreEffectManualLive(1,0,1) && manual.quality==.375,"Manual restore bypassed the control queue");
    advance();
    check(manual.quality==.625 && engine->settleEffectControlEdit(true),"Take overwrote the manual latency baseline");

    const auto before=automated.curveWrites;
    check(engine->setEffectParameterAutomationRead(2,0,1,false) &&
          engine->queueEffectEditorParameter(2,0,1,.75,false,true),"Cannot hold the automated latency control");
    advance();
    check(automated.quality==.75 && engine->setEffectParameterAutomationRead(2,0,1,true),
          "A deferred editor value did not reach the receiver");
    advance();
    check(automated.quality==.5 && automated.curveWrites==before+1,
          "Returning to the unchanged automation value failed to restore the receiver");
    check(engine->settleEffectControlEdit(true) &&
          engine->editLiveEffectParameter(1,0,quality,.125,true) &&
          engine->queueEffectEditorParameter(1,0,1,.875,true) &&
          engine->queueEffectEditorParameter(1,0,1,.25,true,true) &&
          engine->restoreEffectManualLive(1,0,1,true) && manual.quality==.875,
          "A stopped take lost the most recent manual edit");
    check(engine->editLiveEffectParameter(1,0,quality,.375,true) && engine->settleEffectControlEdit(true) &&
          engine->queueEffectEditorParameter(1,0,1,.125,false,true) &&
          engine->releaseEffectTakeParameter(1,0,1,false) && manual.quality==.375 &&
          engine->settleEffectControlEdit(true) && manual.quality==.875,
          "A queued revision escaped Touch release or overwrote the manual setting");
    const auto liveBeforeRead=automated.liveWrites;
    check(engine->setEffectParameterAutomationRead(2,0,1,false) &&
          engine->queueEffectEditorParameter(2,0,1,.625,true,true) &&
          engine->releaseEffectTakeParameter(2,0,1,true) && !engine->effectControlEditPending() &&
          engine->setEffectParameterAutomationRead(2,0,1,true),
          "Touch release injected a manual oversampling edit ahead of the existing curve");
    advance();
    check(automated.liveWrites==liveBeforeRead+1 && automated.quality==.5,
          "The existing oversampling curve did not reclaim a released Touch");
    engine->stopProcessing();
}
#ifdef _WIN64
static void checkReplacementMetadata(const PreparedPluginSource &staged,IInstrument &plugin){
    // The worker control API requires the GUI owner. Query once as an
    // independent check against the startup cache used by staging.
    std::vector<std::uint32_t> ids;
    for(const auto &parameter:plugin.parameters())
        if(plugin.supportsParameterAutomation(parameter.id))ids.push_back(parameter.id);
    std::sort(ids.begin(),ids.end());
    check(staged.automation==ids && staged.latency==plugin.latencyFrames() &&
          staged.outputs.size()==plugin.outputBusCount(),"Replacement metadata differs from the installed plugin");
}
static void liveDirectReplacement(const std::array<std::filesystem::path,2> &plugins){
    using namespace std::chrono_literals;
    using Phase=PreparedPluginSource::Phase;
    DirectPluginPool pool;
    NativeSourceStaging bank(&pool);
    auto request=[&](int index){
        Channel ch;
        ch.id=newId();
        ch.kind=index?"vst3":"clap";
        ch.asset=pathToUtf8(plugins[index]);
        return bank.request(ch,{},48000,false,{});
    };
    auto cancelled=request(0);
    bank.pump();
    bank.pump();
    check(cancelled->phase==Phase::Pending,"Direct constructor ran synchronously");
    bank.cancelUnclaimed();
    for(int index:{1,0}){
        auto staged=request(index);
        const auto until=std::chrono::steady_clock::now()+5s;
        while(staged->phase==Phase::Pending && std::chrono::steady_clock::now()<until){
            bank.pump();
            std::this_thread::sleep_for(1ms);
        }
        check(cancelled->phase==Phase::Canceled && !cancelled->active,"Cancelled receiver was published");
        check(staged->phase==Phase::Ready,"Could not stage replacement after a cancelled load");
        auto plugin=staged->claim();
        check(directPluginOwner(*plugin) && !staged->outputs.empty(),"Missing replacement owner or layout");
        bank.pump();
        checkReplacementMetadata(*staged,*plugin);
        staged->detach(plugin.get());
        plugin.reset();
    }
    bank.close();
}
static void liveWorkerReplacement(const std::filesystem::path &host,const std::filesystem::path &path,const char *kind){
    using namespace std::chrono_literals;
    using Phase=PreparedPluginSource::Phase;
    DirectPluginPool pool;
    NativeSourceStaging bank(&pool);
    Channel track;
    track.id=newId();
    track.kind=kind;
    track.asset=pathToUtf8(path);
    // No explicit worker means a direct project with a 32-bit VST2.
    const auto start=[&]{
        auto source=bank.request(track,{},48000,false,host,1280);
        bank.pump();
        bank.pump();
        check(source->phase==Phase::Pending && !source->active,"Worker startup ran synchronously");
        return source;
    };
    const auto cancelled=start();
    bank.cancelUnclaimed();
    const auto claim=[&]{
        auto source=start();
        const auto until=std::chrono::steady_clock::now()+10s;
        while(source->phase==Phase::Pending && std::chrono::steady_clock::now()<until){
            bank.pump();
            std::this_thread::sleep_for(1ms);
        }
        if(source->phase!=Phase::Ready)throw std::runtime_error("Worker replacement failed: "+source->error);
        check(cancelled->phase==Phase::Canceled && !cancelled->active && !cancelled->owned,
              "A cancelled worker replaced a later request");
        auto plugin=source->claim();
        check(!directPluginOwner(*plugin) && remoteBridgeLatency(*plugin)==1280,"Worker lost its bridge budget");
        checkReplacementMetadata(*source,*plugin);
        source->detach(plugin.get());
        return plugin;
    };
    auto plugin=claim();
    if(host.empty()){
        plugin->setParameter(0,.375);
        track.pluginState=capturePluginState(*plugin);
        plugin.reset();
        auto restored=claim();
        const auto params=restored->parameterSnapshot();
        check(params.size()==1 && std::abs(params.front().value-.375)<1e-6,"x86 replacement lost the saved preset");
    }
    bank.close();
}
#endif
static void directSourceGraph(const std::filesystem::path &host,const std::array<std::filesystem::path,2> &plugins){
#ifdef _WIN64
    liveDirectReplacement(plugins);
    liveWorkerReplacement(host,plugins[0],"clap");
    liveWorkerReplacement(host,plugins[1],"vst3");
#endif
    compensatedGraph(plugins[0],plugins[1]);
    Document doc;
    doc.bpm=120;
    auto &channel=doc.channels.front();
    channel.kind="clap";
    channel.asset=pathToUtf8(plugins[0]);
    channel.mixer=1;
    doc.patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,445.5},.85,channel.id}};
    doc.clips[0].length=Beat(2);
    doc.automation.push_back({newId(),channel.id,"gainDb",true,false,{{newId(),Beat{},-6},{newId(),Beat(1),-2}}});
    doc.mixer[1].effects.push_back({newId(),pathToUtf8(plugins[0])});
    doc.mixer[0].effects.push_back({newId(),pathToUtf8(plugins[0])});
    // Keep ordinary VST3 protection active. The MIDI-CC test module is silent
    // until a controller is sent, so only the tuned receiver reaches the mix.
    auto &protectedChannel=doc.channels.emplace_back();
    protectedChannel.id=newId();
    protectedChannel.kind="vst3";
    protectedChannel.asset=pathToUtf8(plugins[1]);
    const auto render=[&](bool serialBlocks,bool offline=false,bool isolated=false,bool protect=true){
        struct BlockProbe final : MixerBusObserver {
            unsigned widest=0;
            void capture(std::uint64_t,unsigned frames,std::span<const std::array<float,512>>) noexcept override {
                widest=std::max(widest,frames);
            }
        } blocks;
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(doc,host.parent_path(),48000,offline,isolated?host:std::filesystem::path{},512,protect);
        engine->attachMixerBusObserver(&blocks);
        if(doc.loopRange)engine->setLoop(true);
        const auto latency=engine->latencyFrames();
        if(protect && !offline && !isolated)check(latency>=directVst3PlaybackProtectionFrames,"Missing protected graph delay");
        const unsigned frames=latency+12000;
        std::vector<float> pcm(2*frames);
        constexpr std::array sizes{256u,129u,61u,208u,1u,64u};
        probe::Allocations trace;
        for(unsigned at=0,index=0;at<frames;++index){
            const auto count=std::min(frames-at,serialBlocks?32u:sizes[index%sizes.size()]);
            probe::enter(&trace);
            engine->process(pcm.data()+2*at,count);
            probe::leave();
            check(!engine->takePluginProcessingError(),"Direct insert graph processing failed");
            at+=count;
        }
        if(!isolated)check(!trace.allocations && !trace.deallocations,"Direct graph allocated in the callback");
        if(!serialBlocks)check(blocks.widest>32,"Mixer control rate fragmented the entire insert graph");
        engine->stopProcessing();
        pcm.erase(pcm.begin(),pcm.begin()+2*latency);
        return pcm;
    };
    const auto reference=render(true), parallel=render(false);
    check(std::ranges::any_of(reference,[](float x){return std::abs(x)>.0001f;}),"Silent direct graph");
    check(parallel==reference,"Source overlap changed signal, automation or latency");
    double first=0,last=0;
    unsigned crossings=0;
    for(std::size_t i=2;i<parallel.size();i+=2){
        const double a=parallel[i-2],b=parallel[i];
        if(a<0 && b>=0){
            last=double(i/2)-1-a/(b-a);
            if(!crossings++)first=last;
        }
    }
    check(crossings>100 && last>first,"Not enough cycles in the microtonal test");
    const double hz=48000.*(crossings-1)/(last-first);
    std::cout<<"Direct insert graph measured "<<std::to_string(hz)<<" Hz\n";
    check(std::abs(hz-445.5)<.001,"Direct insert graph changed the tuning");
    // Exercise two EQ stages, a linear ramp and a step at 1,500 frames
    // (not a multiple of the control quantum). Also compare to the regular
    // offline path with its independent delay compensation.
    doc.mixer[1].eqEnabled=doc.mixer[0].eqEnabled=true;
    doc.mixer[1].eq[1]={445.5,0,.707};
    doc.mixer[0].eq[1]={780,0,.707};
    doc.automation.push_back({newId(),"","eq:1:1:db",true,false,
        {{newId(),Beat{},0},{newId(),Beat(1,7),6},{newId(),Beat(1,3),-1}}});
    doc.automation.push_back({newId(),"","eq:0:1:db",true,true,
        {{newId(),Beat{},0},{newId(),Beat(1,16),-3},{newId(),Beat(1,5),4}}});
    const auto eq=render(false);
    check(eq!=reference && eq==render(true),"Local EQ scheduling changed the automation curve");
    check(eq==render(false,true),"Direct and offline EQ differed after latency alignment");
    const auto isolated=render(false,true,true);
    check(isolated==render(true,true,true),"Isolated export changed with the callback size");
    check(eq==isolated,"Isolated export changed EQ, tuning or alignment");
    // An additional control on a bypassed delay cannot move an unrelated
    // ramp to a master EQ knot, regardless of bridge latency.
    doc.automation.push_back({newId(),"","builtin-fx:1:delay-wet",true,false,
        {{newId(),Beat{},20},{newId(),Beat(1,11),20}}});
    check(eq==render(false),"Unused delay control changed the EQ ramp");
    check(eq==render(false,true,true),"Unused delay control changed EQ in the isolated export");
    doc.automation.resize(1);
    check(reference==render(false,true,true),"Isolated export changed the dry instrument");
    // Keep the source's control phase even when another lane introduces
    // a global split at frame 1500, between ticks 1472 and 1504.
    doc.automation.push_back({newId(),doc.channels[0].id,"plugin:0",true,false,
        {{newId(),Beat{},.1},{newId(),Beat(1,4),.9}}});
    const auto sourceGain=render(true,false,false,false);
    doc.automation.push_back({newId(),"","builtin-fx:1:delay-wet",true,false,
        {{newId(),Beat{},20},{newId(),Beat(1,16),20}}});
    check(sourceGain!=reference && sourceGain==render(true,false,false,false),"Mixer knot advanced instrument gain");
    check(sourceGain==render(true,true,true),"Isolated source automation changed at a mixer knot");
    doc.automation.resize(1);
    // One silent parallel strip adds 48 frames of latency. After trimming
    // the common delay the master must hear the same control grid.
    doc.automation.push_back({newId(),"","eq:0:1:db",true,false,
        {{newId(),Beat{},0},{newId(),Beat(1,7),-12},{newId(),Beat(1,3),3}}});
    const auto masterRamp=render(false,false,false,false);
    doc.mixer[2].limiterEnabled=true;
    doc.mixer[2].limiterLookaheadMs=1;
    check(masterRamp!=reference && masterRamp==render(false,false,false,false),
          "Non-quantum compensation shifted the master control phase");
    doc.automation.resize(1);
    // The limiter's own lookahead is a separate compensation stage.
    // Its frames may never be used for insert read-ahead.
    doc.mixer[2].limiterEnabled=true;
    doc.mixer[2].limiterLookaheadMs=10;
    const auto compensated=render(false,false,false,false);
    check(compensated==render(true,false,false,false) && compensated==render(false,true),
          "Reading a parallel strip before its input changed audio or latency");
    doc.mixer[2].limiterEnabled=false;
    // More simultaneous delayed receivers than available lanes. Mix the
    // worker and serial paths, including a reassignment at short blocks.
    for(unsigned i=0;i<5;++i){
        auto voice=doc.channels.front();
        voice.id=newId();
        voice.gain=.1+.02*i;
        voice.pan=i%2?.4:-.3;
        doc.channels.push_back(voice);
        doc.patterns[0].notes.push_back({newId(),Beat(i+1,37),Beat(1),Pitch{PitchBinding::AbsoluteHz,231.75+19.2*i},.5,voice.id});
    }
    const auto multi=render(false);
    check(multi!=reference && multi==render(true),"Parallel sources changed the serial mix");
    check(multi==render(false,true),"Parallel sources differed from offline export");
    check(multi==render(false,false,false,false),"Immediate sources changed the processed mix");
    doc.mixer[0].effects.clear();
    doc.mixer[1].effects.clear();
    const auto dry=render(false,false,false,false);
    check(dry==render(true,false,false,false) && dry==render(false,true),
          "Direct sources without inserts changed summation order or latency");
    // Several independent strips, a serial insert and the master. Workers
    // used for immediate sources must be joined before another use.
    for(std::size_t ch=2;ch<doc.channels.size();++ch)doc.channels[ch].mixer=int(ch);
    for(unsigned bus=0;bus<=6;++bus)doc.mixer[bus].effects.push_back({newId(),pathToUtf8(plugins[0])});
    doc.mixer[2].effects.push_back({newId(),pathToUtf8(plugins[0])});
    const auto strips=render(false,false,false,false);
    check(strips==render(true,false,false,false) && strips==render(false,true),
          "Parallel mixer inserts changed gain, routing or latency");

    for(unsigned bus=1;bus<=6;++bus){
        auto &chain=doc.mixer[bus].effects;
        chain.insert(chain.begin(),PluginSlot{newId(),pathToUtf8(plugins[0]),{},0,false});
    }
    check(strips==render(false,false,false,false) && strips==render(false,true),
          "Cold bypass before parallel insert chains changed the mix");
    for(unsigned bus=1;bus<=6;++bus)doc.mixer[bus].effects.erase(doc.mixer[bus].effects.begin());

    // The two controls on strip 2 share a worker, but use different
    // delayed inputs. Also automate a parallel strip and the master.
    // The knots and the loop length deliberately miss the 32-frame grid.
    const auto automate=[&](unsigned bus,unsigned slot,bool step){
        doc.automation.push_back({newId(),doc.mixer[bus].effects[slot].id,"plugin:0",true,step,
            {{newId(),Beat{},.83},{newId(),Beat(1,16),.28},{newId(),Beat(1,7),.92},{newId(),Beat(2,5),.56}}});
    };
    automate(2,0,false);
    automate(2,1,true);
    automate(3,0,true);
    automate(0,0,false);
    const auto modulated=render(false,false,false,false);
    check(modulated!=strips && modulated==render(true,false,false,false),
          "Local insert controls changed values or missed a knot");
    check(modulated==render(false,true),"Offline insert automation changed the direct mix");
    check(render(false)==render(true),"Protected insert automation changed across callback sizes");
    check(render(false,true,true)==render(true,true,true),"Isolated insert automation changed across callback sizes");
    doc.mixer[2].eqEnabled=true;
    doc.automation.push_back({newId(),"","eq:2:1:db",true,false,
        {{newId(),Beat{},-1},{newId(),Beat(1,11),3},{newId(),Beat(1,4),-2}}});
    const auto combined=render(false,false,false,false);
    check(combined!=modulated && combined==render(true,false,false,false),
          "Combining EQ and insert automation shifted the control grid");
    check(combined==render(false,true),"Combined EQ and inserts changed during export");
    // Compiling the local dispatch tables must preserve stable IDs even
    // when the lanes of a strip are separated in the project.
    doc.automation.insert(doc.automation.begin()+2,{newId(),"","builtin-fx:7:delay-wet",true,false,
        {{newId(),Beat{},4},{newId(),Beat(1,11),10},{newId(),Beat(1,4),20}}});
    check(combined==render(false,false,false,false) && combined==render(false,true),
          "An unrelated bus changed indexed EQ or insert controls");
    doc.automation.erase(doc.automation.begin()+2);
    doc.mixer[2].effects[1].inputRoutes.push_back({1,1,false});
    const auto sidechain=render(false,false,false,false);
    check(sidechain!=combined && sidechain==render(true,false,false,false),
          "Local insert controls shifted an auxiliary input");
    check(samePcmBits(sidechain,render(false,true)),"Offline insert controls shifted an auxiliary input");
    doc.loopRange=true;
    doc.loopStart=Beat(1,16);
    doc.loopEnd=Beat(2,7);
    check(render(false)==render(true),"Looped insert control grid lost its delayed clock");
    doc.loopRange=false;
    // A built-in lane must not force the entire plugin graph into short
    // calls either. The compressor detector is on a different bus. Cover
    // both sides of a fader, variable lookahead and a non-grid step.
    const auto builtin=[&](std::string key,double a,double b,bool step=false){
        doc.automation.push_back({newId(),"",std::move(key),true,step,
            {{newId(),Beat{},a},{newId(),Beat(1,13),b},{newId(),Beat(1,4),a}}});
    };
    auto &strip=doc.mixer[2];
    strip.compressorEnabled=strip.delayEnabled=strip.reverbEnabled=true;
    strip.sidechain=1;
    strip.delayMs=8;
    strip.reverbDetune=0;
    doc.mixer[0].limiterEnabled=true;
    builtin("builtin-fx:2:compressor-threshold",-40,-28);
    builtin("builtin-fx:2:delay-wet",3,28);
    builtin("builtin-fx:2:wet",5,15,true);
    builtin("builtin-fx:0:drive",0,-2);
    builtin("builtin-fx:0:lookahead",5,9,true);
    const auto hybrid=render(false,false,false,false);
    check(hybrid!=sidechain && hybrid==render(true,false,false,false),
          "Built-in and external insert controls lost their shared timing");
    check(hybrid==render(false,true),"Offline built-in processing changed the mixed graph");
    std::reverse(doc.automation.begin(),doc.automation.end());
    check(hybrid==render(false,false,false,false),"Interleaving mixer automation routed a curve to the wrong slot");
    std::reverse(doc.automation.begin(),doc.automation.end());
    check(render(false,true,true)==render(true,true,true),"Isolated mixed graph changed with block size");
    doc.loopRange=true;
    check(render(false)==render(true),"Looped built-in controls lost their delayed clock");
    doc.loopRange=false;
    for(auto &bus:doc.mixer)bus.effects.clear();
    std::erase_if(doc.automation,[](const auto &lane){return lane.parameter.starts_with("plugin:");});
    check(render(false)==render(true),"Instrument-only plugin graph changed built-in automation");
}
// The MIDI CC VST3 delays half its main input by 64 samples and returns
// kNotImplemented from setProcessing. Stopping alone leaves its delay intact.
static void stoppedVst3Insert(const std::filesystem::path &host,const std::filesystem::path &plugin,
                              const std::filesystem::path &sample){
    Document doc;
    doc.channels[0].kind="sampler";
    doc.channels[0].asset=pathToUtf8(sample);
    doc.mixer[1].effects.push_back({newId(),pathToUtf8(plugin)});
    constexpr unsigned start=97;
    for(bool isolated:{false,true}){
        const unsigned latency=64+(isolated?512u:0u),frames=latency+137;
        const auto create=[&]{
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(doc,host.parent_path(),48000,false,isolated?host:std::filesystem::path{});
            auto *fx=engine->effect(1,0);
            check(fx && fx->inputBusCount()==2 && engine->latencyFrames()==latency,
                  "Expected a 64-frame VST3 insert plus the configured bridge");
            engine->setInputMonitor(true,1,0);
            return engine;
        };
        // Both latency boundaries fall inside a short callback. The monitored
        // input keeps the insert hot even when the arrangement clock is frozen.
        const auto render=[&](AudioEngine &engine,bool warmup){
            constexpr std::array<unsigned,4> sizes{7,13,31,19};
            std::array<float,64> input{};
            std::vector<float> pcm(2*frames);
            auto *fx=engine.effect(1,0);
            if(isolated)fx->setPlaybackPreparation(true); // Wait for worker replies in realtime mode.
            for(unsigned at=0,block=0;at<frames;){
                const auto count=std::min(sizes[block++%sizes.size()],frames-at);
                for(unsigned i=0;i<2*count;++i)
                    input[i]=warmup?.5f:.25f*inputAt(at+i/2,i%2);
                engine.processInputAt(input.data(),2,pcm.data()+2*at,count,std::uint64_t(at)*1000000000/48000);
                at+=count;
            }
            engine.stopProcessing();
            if(isolated)fx->setPlaybackPreparation(false);
            check(!engine.takePluginProcessingError(),"VST3 insert stopped or rendered with an error");
            return pcm;
        };
        auto cold=create();
        cold->seek(start);
        const auto expected=render(*cold,false);
        cold.reset();
        check(std::all_of(expected.begin(),expected.begin()+2*latency,[](float x){return x==0;}) &&
              expected[2*latency]==-.125f && expected[2*latency+1]==.125f*inputAt(0,1),
              "Cold VST3 insert lost the first delayed stereo frame");
        auto warm=create();
        auto *instance=warm->effect(1,0);
        for(bool paused:{false,true}){
            if(paused){
                warm->seek(start);
                warm->beginPausedInputMonitoring();
            }
            check(render(*warm,true).back()==.25f,"VST3 insert did not receive pre-stop input");
            if(paused){
                check(warm->position()==start,"Paused monitoring moved the transport");
                warm->resumePausedPlayback(256);
            }else warm->seek(start);
            const auto replay=render(*warm,false);
            check(warm->effect(1,0)==instance && warm->position()==start+frames && warm->latencyFrames()==latency,
                  "VST3 restart replaced the insert or changed playback timing");
            check(replay==expected,paused?"Paused VST3 resume differs from cold playback":
                                          "Stopped VST3 seek differs from cold playback");
        }
    }
}
#ifdef _WIN64
static void stoppedRemoteCapture(const std::filesystem::path &host,const std::filesystem::path &plugin){
    using namespace std::chrono_literals;
    using Clock=std::chrono::steady_clock;
    const auto name=L"Local\\Centweave-clap-capture-"+std::to_wstring(GetCurrentProcessId());
    struct Gate {
        HANDLE release,render,save;
        ~Gate(){
            SetEnvironmentVariableW(L"CENTWEAVE_TEST_CLAP_CAPTURE_GATE",nullptr);
            for(auto event:{release,render,save})if(event)CloseHandle(event);
        }
    } gate{CreateEventW(nullptr,TRUE,TRUE,name.c_str()),
           CreateEventW(nullptr,TRUE,FALSE,(name+L"-render").c_str()),
           CreateEventW(nullptr,TRUE,FALSE,(name+L"-save").c_str())};
    check(gate.release && gate.render && gate.save && SetEnvironmentVariableW(L"CENTWEAVE_TEST_CLAP_CAPTURE_GATE",name.c_str()),
          "Cannot arm remote CLAP capture fixture");
    auto source=makeRemotePlugin(host,plugin,48000,0);
    SetEnvironmentVariableW(L"CENTWEAVE_TEST_CLAP_CAPTURE_GATE",nullptr);
    const auto finish=[&](StoppedGraphCapture &capture,bool cancel,double gain){
        const auto deadline=Clock::now()+4s;
        while(!(cancel?capture.drain():capture.poll())){
            check(Clock::now()<deadline,"Remote capture did not retire after release");
            std::this_thread::sleep_for(1ms);
        }
        check(capture.completed()==(cancel?0u:1u),"Remote capture published the wrong number of states");
        if(cancel)return;
        auto restored=makePlugin(plugin,48000,0,capture.take(*source));
        const auto values=restored->parameters();
        check(values.size()==1 && values[0].value==gain,"Snapshot missed gain automation in the final short packet");
    };
    enum class Scenario {Complete,CancelDuringRender,CancelDuringSave};
    for(auto scenario:{Scenario::Complete,Scenario::CancelDuringRender,Scenario::CancelDuringSave}){
        const bool save=scenario==Scenario::CancelDuringSave,cancel=scenario!=Scenario::Complete;
        const auto gain=cancel?.75:.25;
        const auto before=isolatedDiagnostics(*source).value().submitted;
        check(ResetEvent(gate.release) && ResetEvent(gate.render) && ResetEvent(gate.save),"Cannot reset remote capture gate");
        if(!save){
            // The 17-frame packet must remain local until add() flushes it.
            std::array<float,34> pcm{};
            check(source->setAutomationParameter(0,gain),"Cannot queue remote gain automation");
            source->render(pcm.data(),17);
            source->stopProcessing();
            check(!source->takeProcessingError() && isolatedDiagnostics(*source)->submitted==before,
                  "Remote capture test did not leave a partial packet");
        }
        {
            StoppedGraphCapture capture;
            capture.add(*source);
            capture.add(*source);
            check(WaitForSingleObject(save?gate.save:gate.render,2500)==WAIT_OBJECT_0,
                  "Remote capture did not enter the expected CLAP callback");
            const bool pending=capture.size()==1 && !capture.poll() && (!cancel || !capture.drain());
            check(SetEvent(gate.release),"Cannot release remote capture gate");
            check(pending && !capture.completed(),"Remote capture or cancellation waited for the blocked worker");
            finish(capture,cancel,gain);
        }
        const auto after=isolatedDiagnostics(*source).value();
        check(!after.failureLatched && !after.pending && after.submitted==before+(save?0u:1u),
              "Remote drain lost or duplicated a render");
        check(WaitForSingleObject(gate.save,0)==(scenario==Scenario::CancelDuringRender?WAIT_TIMEOUT:WAIT_OBJECT_0),
              "Abandoned render started a save or the expected save was skipped");
        // A completed or abandoned capture must leave the same pipe reusable.
        StoppedGraphCapture next;
        next.add(*source);
        finish(next,false,gain);
    }
    std::cout<<"PASS remote stopped snapshot, cancellation during render and save, and worker reuse\n";
}
#endif
static void pluginBypassGraphs(const std::filesystem::path &host,const std::array<std::filesystem::path,2> &plugins,const std::filesystem::path &root){
    std::filesystem::create_directories(root);const auto sample=root/"bypass-input.wav";
    SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *file=sf_open(sample.string().c_str(),SFM_WRITE,&info);check(file,"Cannot write bypass sample fixture");
    std::vector<float> waveform(32768*2);for(unsigned frame=0;frame<32768;++frame)for(unsigned side=0;side<2;++side)waveform[2*frame+side]=inputAt(frame,side)*.03f;
    const auto written=sf_writef_float(file,waveform.data(),32768);const auto closed=sf_close(file);check(written==32768 && !closed,"Bypass sample fixture incomplete");
    compressorDetectorGraph(sample);
    modulatedBridgeGraphs(host,sample);
    stoppedVst3Insert(host,plugins[1],sample);
#ifdef _WIN64
    stoppedRemoteCapture(host,plugins[0]);
#endif
    directSourceGraph(host,plugins);
    for(const auto &plugin:plugins)for(bool isolated:{false,true})for(unsigned bus:{0u,1u}){
        Document enabled;enabled.bpm=120;enabled.masterGain=1;auto &channel=enabled.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(sample);channel.gain=1;channel.mixer=1;
        enabled.patterns[0].notes.clear();enabled.patterns[0].notes.push_back({newId(),Beat{},Beat(8),Pitch{PitchBinding::AbsoluteHz,440},1,channel.id});enabled.clips[0].length=Beat(8);
        enabled.mixer[bus].effects.push_back({newId(),pathToUtf8(plugin),{},0,true});
        auto parameterProbe=makePlugin(plugin,48000,0,{});const auto parameters=parameterProbe->parameters();const auto parameter=std::find_if(parameters.begin(),parameters.end(),[&](const auto &p){return parameterProbe->supportsParameterAutomation(p.id) && (plugin.extension()!=".vst3" || p.id==1002);});check(parameter!=parameters.end(),"Bypass fixture needs an automation parameter");
        enabled.automation.push_back({newId(),enabled.mixer[bus].effects[0].id,"plugin:"+std::to_string(parameter->id),true,false,{{newId(),Beat{},.2},{newId(),Beat(1,16),.8},{newId(),Beat(1,4),.4}}});parameterProbe.reset();
        auto disabled=enabled;disabled.mixer[bus].effects[0].enabled=false;
        auto create=[&](const Document &document){auto engine=std::make_unique<AudioEngine>();engine->prepare(document,host.parent_path(),48000,true,isolated?host:std::filesystem::path{});return engine;};
        auto actual=create(enabled),wet=create(enabled),dry=create(disabled);auto *instance=actual->effect(bus,0),*source=actual->instrument(0);const auto generation=actual->playbackGeneration();const auto latency=actual->latencyFrames();
        check(instance && latency>=dry->latencyFrames(),"Bypass graph not prepared");LatencyDelay alignment;alignment.prepare(latency-dry->latencyFrames());
        std::array<float,512> heard{},continuous{},raw{};float weight=1;bool target=true;unsigned cursor=0,block=0,event=0;std::uint64_t samples=0;double difference=0;
        constexpr std::array<unsigned,5> boundaries{1024,4096,4103,7000,9000};constexpr std::array<bool,5> targets{false,true,false,true,false};constexpr std::array<unsigned,4> sizes{1,73,256,17};
        Document current=enabled;probe::Allocations trace;
        while(cursor<12288){
            if(event<boundaries.size() && cursor==boundaries[event]){auto next=current;target=targets[event++];next.mixer[bus].effects[0].enabled=target;check(compatiblePlaybackDocuments(current,next),"Prepared effect bypass rejected compatible graph");actual->updateMix(next);check(actual->queuePlaybackUpdate(current,next),"Prepared bypass plan publication rejected");current=std::move(next);}
            const auto until=event<boundaries.size()?boundaries[event]:12288;const auto count=std::min({sizes[block++%sizes.size()],until-cursor,12288-cursor});
            probe::enter(&trace);actual->process(heard.data(),count);probe::leave();wet->process(continuous.data(),count);dry->process(raw.data(),count);alignment.process(raw.data(),count);actual->mainThreadTick();
            check(!actual->takePluginProcessingError() && !actual->takePlanRejection() && !wet->takePluginProcessingError() && !dry->takePluginProcessingError(),"Bypass graph processing failed");
            for(unsigned frame=0;frame<count;++frame){weight+=std::clamp((target?1.f:0.f)-weight,-1.f/64,1.f/64);for(unsigned side=0;side<2;++side){const auto i=2*frame+side;const auto expected=raw[i]+(continuous[i]-raw[i])*weight;check(std::abs(heard[i]-expected)<1e-6,"Plugin bypass differs from delayed-dry/continuous-wet graph oracle");difference=std::max(difference,std::abs(double(raw[i])-continuous[i]));++samples;}}
            check(actual->effect(bus,0)==instance && actual->instrument(0)==source && actual->playbackGeneration()==generation && actual->latencyFrames()==latency,"Prepared bypass replaced an instance or PDC");cursor+=count;
        }
        check(difference>1e-5 && !trace.allocations && !trace.deallocations,"Bypass did not exercise different audio or allocated in callback");
        actual->seek(0);dry->seek(0);alignment.reset();for(unsigned i=0;i<4;++i){actual->process(heard.data(),256);dry->process(raw.data(),256);alignment.process(raw.data(),256);for(unsigned s=0;s<512;++s)check(std::abs(heard[s]-raw[s])<1e-6,"Reset changed prepared bypass dry alignment");}
        check(actual->effect(bus,0)==instance && actual->latencyFrames()==latency,"Reset released prepared effect/PDC");actual->stopProcessing();actual->captureStates(current);
        const auto project=root/(pathToUtf8(plugin.extension())+"-"+std::to_string(isolated)+"-"+std::to_string(bus)+".cwv");saveProject(current,project);const auto restored=loadProject(project);check(restored==current,"Bypass project roundtrip changed data");auto cold=create(restored);check(!cold->effect(bus,0),"Cold bypass loaded a disabled plugin");
        auto coldEnabled=restored;coldEnabled.mixer[bus].effects[0].enabled=true;auto context=cold->playbackCompileContext();auto update=compilePlaybackChange(restored,coldEnabled,context);check(update && cold->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Unsafe && !cold->hasUnappliedPlaybackUpdate(),"Cold effect enable bypassed preparation guard");
        std::cout<<"PASS plugin bypass format="<<pathToUtf8(plugin.extension())<<" isolated="<<isolated<<" bus="<<bus<<" samples="<<samples<<" fixedPdc="<<latency<<" callbackNewDelete=0; automation, reversals, seek, save/reopen, cold guard\n";
    }
}
static std::uint64_t dynamicSamples=0;
static void sharedHistoryRetarget(){
    LatencyDelay primary;primary.prepare(0,20);
    LatencyHistoryWindow history;history.prepare(20);
    LatencyHistoryTap tap;tap.prepare(3);
    std::array<float,74> ring{};std::size_t write=0;std::uint64_t frame=0,fadeAt=0;
    unsigned prior=3,target=3,fade=0;std::uint64_t samples=0;
    auto change=[&](unsigned next,unsigned length,bool expected){
        const auto oldPrimary=primary.delayFrames(),oldTap=tap.delayFrames();
        const std::array<LatencyRetarget,1> paths{{{&primary,next}}};
        const std::array<LatencyHistoryRetarget,1> taps{{{&tap,&history,next}}};
        probe::Allocations trace;probe::enter(&trace);const auto accepted=applyLatencyRetarget(paths,taps,length);probe::leave();
        check(!trace.allocations.load() && !trace.deallocations.load(),"Joint latency transaction allocated or deleted C++ objects");
        check(accepted==expected,"Joint primary/auxiliary readiness differs");
        if(!accepted)check(primary.delayFrames()==oldPrimary && tap.delayFrames()==oldTap,"Rejected joint transaction changed a tap");
        else if(next!=target){prior=target;target=next;fade=length;fadeAt=frame;}
    };
    auto run=[&](unsigned frames){
        unsigned partition=0;constexpr unsigned blocks[]{1,7,17,3};
        while(frames){const auto count=std::min(frames,blocks[partition++%4]);std::array<float,34> pcm{};
            for(unsigned i=0;i<count;++i){for(unsigned side=0;side<2;++side)ring[2*write+side]=pcm[2*i+side]=inputAt(frame+i,side);write=(write+1)%37;}
            history.advance(count);primary.process(pcm.data(),int(count));
            // Resolve shared history by absolute source time, including startup
            // zeros. Deliberately use no engine read-index/blending expression.
            for(unsigned i=0;i<count;++i){const auto at=frame+i;
                const auto alpha=fade?std::min(1.,double(at-fadeAt+1)/fade):1.;
                for(unsigned side=0;side<2;++side){
                    auto source=[&](unsigned distance){return at>=distance?double(inputAt(at-distance,side)):0.;};
                    const auto expected=(1-alpha)*source(prior)+alpha*source(target);
                    auto read=[&](unsigned distance){return ring[2*((write+37-count+i+37-distance)%37)+side];};
                    const auto actual=read(tap.previousFrames())+(read(tap.delayFrames())-read(tap.previousFrames()))*tap.mix();
                    check(std::abs(actual-expected)<2e-7,"Shared-history fade differs from absolute-time stereo oracle");
                    ++samples;
                }tap.advance();
            }
            frame+=count;frames-=count;
            check(tap.transitioning()==(fade && frame<fadeAt+fade),"Shared-history fade duration depends on callback partition");
        }
    };
    change(12,64,false);run(8);change(12,64,false);run(40);
    const std::array<LatencyRetarget,1> paths{{{&primary,5}}};
    const std::array<LatencyHistoryRetarget,2> alias{{{&tap,&history,5},{&tap,&history,6}}};
    check(!applyLatencyRetarget(paths,alias) && primary.delayFrames()==0 && tap.delayFrames()==3,"Auxiliary alias partially committed primary paths");
    const std::array<LatencyHistoryRetarget,1> missing{{{&tap,nullptr,5}}};
    check(!applyLatencyRetarget(paths,missing) && primary.delayFrames()==0,"Missing auxiliary history partially committed primary paths");
    change(20,64,true);run(17);change(20,64,true);change(0,64,false);run(80);
    change(0,64,true);run(100);change(19,1,true);run(31);change(4,0,true);run(65);
    change(21,64,false);change(1,480001,false);change(UINT32_MAX,64,false);
    history.reset();change(0,64,false);tap.reset();check(!tap.transitioning() && tap.delayFrames()==4,"Shared-history reset changed target");

    // Online replacement can read the pre-zeroed history even before the
    // full new delay has elapsed. Main and auxiliary must fade in lockstep.
    LatencyDelay dry;
    dry.prepare(0,80);
    LatencyHistoryTap sidechain;
    sidechain.prepare(0);
    std::array<float,160> fresh{};
    for(unsigned at=0;at<96;++at){
        if(at==23){
            check(!dry.setDelay(48),"Startup retarget unexpectedly has full history");
            dry.retargetPrepared(48,64);
            sidechain.retargetPrepared(48,64);
        }
        std::array<float,2> stereo{inputAt(at,0),inputAt(at,1)};
        const auto index=2*(at%80);
        std::copy(stereo.begin(),stereo.end(),fresh.begin()+index);
        dry.process(stereo.data(),1);
        for(unsigned side=0;side<2;++side){
            const auto old=fresh[index+side];
            const auto delayed=fresh[2*((at+80-sidechain.delayFrames())%80)+side];
            const auto aux=old+(delayed-old)*sidechain.mix();
            check(std::abs(stereo[side]-aux)<2e-7,"Dry and sidechain use different startup fade weights");
        }
        sidechain.advance();
    }
    std::cout<<"PASS joint primary/auxiliary retarget: "<<samples<<" absolute-time stereo values, atomic refusal and allocation probe\n";
}
static void zeroDelayHistory(){
    auto sample=[](unsigned frame,unsigned side){
        if((frame+side)%11==0)return -0.f;
        return inputAt(frame,side);
    };
    probe::Allocations trace;
    std::uint64_t checked=0;
    for(unsigned capacity:{1u,2u,7u,17u,64u,256u}){
        for(unsigned prior:{0u,1u,5u,17u,61u})for(unsigned block:{1u,7u,17u,64u,256u,511u}){
            LatencyDelay delay;delay.prepare(0,capacity);
            std::array<float,1022> pcm{};
            for(unsigned frame=0;frame<prior;++frame)for(unsigned side=0;side<2;++side)
                pcm[frame*2+side]=sample(frame,side);
            probe::enter(&trace);delay.process(pcm.data(),int(prior));probe::leave();
            for(unsigned frame=0;frame<block;++frame)for(unsigned side=0;side<2;++side)
                pcm[frame*2+side]=sample(prior+frame,side);
            probe::enter(&trace);delay.process(pcm.data(),int(block));probe::leave();
            for(unsigned frame=0;frame<block;++frame)for(unsigned side=0;side<2;++side){
                check(std::bit_cast<std::uint32_t>(pcm[frame*2+side])==
                      std::bit_cast<std::uint32_t>(sample(prior+frame,side)),"Zero-delay history changed passthrough PCM");
                ++checked;
            }
            const auto written=prior+block,retained=std::min(capacity,written);
            check(delay.setDelay(retained,0),"Retarget could not read stored zero-delay PCM");
            std::fill_n(pcm.data(),retained*2,0.f);
            probe::enter(&trace);delay.process(pcm.data(),int(retained));probe::leave();
            for(unsigned frame=0;frame<retained;++frame)for(unsigned side=0;side<2;++side){
                check(std::bit_cast<std::uint32_t>(pcm[frame*2+side])==
                      std::bit_cast<std::uint32_t>(sample(written-retained+frame,side)),
                      "Zero-delay wrap retained incorrect input history");
                ++checked;
            }
        }
    }
    check(!trace.allocations && !trace.deallocations,"Zero-delay history allocated or deleted on audio");
    std::cout<<"PASS zero-delay history: "<<checked<<" bit-exact stereo values and zero C++ allocations\n";
}
static void dynamicDelay(){
    LatencyDelay delay;
    std::uint64_t frame=0,epoch=0,fadeAt=0;
    unsigned target=3,prior=3,length=0;
    delay.prepare(target,17);
    check(delay.capacityFrames()==17 && delay.delayFrames()==3,"Reserved delay metadata differs");
    auto run=[&](unsigned count){
        constexpr unsigned chunks[]{1,17,64,7,256};unsigned block=0;
        std::array<float,512> audio{};
        while(count){
            const auto n=std::min(count,chunks[block++%5]);
            for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side)audio[2*i+side]=inputAt(frame+i,side);
            delay.process(audio.data(),int(n));
            for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side){
                const auto at=frame+i;
                auto tap=[&](unsigned distance){return at>=epoch+distance?double(inputAt(at-distance,side)):0.;};
                const auto blend=length?std::min(1.,double(at-fadeAt+1)/length):1.;
                const double expected=(1-blend)*tap(prior)+blend*tap(target);
                check(std::abs(double(audio[2*i+side])-expected)<=2e-7,"Dynamic delay differs from absolute-time stereo oracle");
                ++dynamicSamples;
            }
            frame+=n;count-=n;
            check(delay.transitioning()==(length && frame<fadeAt+length),"Fade completion depends on block partition");
        }
    };
    auto change=[&](unsigned next,unsigned fade){
        check(delay.setDelay(next,fade),"Prepared/history-ready retarget rejected");
        prior=target;target=next;length=fade;fadeAt=frame;
        check(delay.delayFrames()==target && delay.transitioning()==(fade!=0),"Retarget metadata differs");
    };
    check(!delay.setDelay(8) && delay.delayFrames()==3,"Unrecorded history accepted or failure changed target");
    delay.process(nullptr,0);delay.process(nullptr,-1);
    run(40);
    change(17,1);run(33); // Full-capacity tap, including generic-to-fast-loop handoff.
    change(0,64);run(9);
    check(delay.setDelay(0) && !delay.setDelay(5) && !delay.setDelay(18),"Repeated target restarted fade or conflicting retarget accepted");
    run(67); // Cross-block fade and zero-delay recording beyond many wraps.
    change(16,0);run(25);
    check(!delay.setDelay(4,480001) && delay.delayFrames()==16,"Invalid fade mutated the live delay");
    change(5,7);run(12);
    change(1,480000);run(3);
    delay.reset();epoch=frame;prior=target;length=0;
    check(!delay.transitioning() && !delay.setDelay(16),"Reset retained transition or stale recorded history");
    run(32);change(17,0);run(51);
    rejects([&]{delay.prepare(480001);});
    rejects([&]{delay.prepare(0,480001);});
    run(19); // Invalid preparation leaves the previous ring usable.
    delay.prepare(0,0);epoch=frame;prior=target=0;length=0;
    check(!delay.capacityFrames() && delay.setDelay(0) && !delay.setDelay(1),"Empty passthrough accepted unprepared storage");
    run(39);
    delay.prepare(3,17);epoch=frame;prior=target=3;length=0;
    change(0,3);run(37); // Startup old tap is genuine zero prehistory, new tap is current input.
    // Maximum legal history and fade, with stereo channels independently known.
    delay.prepare(0,480000);epoch=frame;prior=target=0;length=0;
    run(480000);change(480000,480000);run(480017);
}

static bool tracedLatencyRetarget(std::span<const LatencyRetarget> changes,std::uint32_t fade=64){
    probe::Allocations trace;probe::enter(&trace);const bool result=applyLatencyRetarget(changes,fade);probe::leave();check(!trace.allocations.load() && !trace.deallocations.load(),"Latency group preflight/commit allocated or deleted C++ objects");return result;
}
static void batchRetarget(){
    std::array<LatencyDelay,3> paths;for(unsigned i=0;i<3;++i)paths[i].prepare(i*3,32);
    std::array<float,128> warm{};for(unsigned i=0;i<2;++i)paths[i].process(warm.data(),64);
    std::array<LatencyRetarget,3> changes{{{&paths[0],7},{&paths[1],0},{&paths[2],13}}};
    check(!tracedLatencyRetarget(changes,8) && paths[0].delayFrames()==0 && paths[1].delayFrames()==3 && paths[2].delayFrames()==6,"Batch partially committed despite missing last-path history");
    paths[0].reset();paths[1].reset();
    std::uint64_t frame=0;auto run=[&](unsigned count,bool fading){std::array<std::array<float,128>,3> pcm{};for(unsigned i=0;i<count;++i)for(unsigned side=0;side<2;++side)for(auto &buffer:pcm)buffer[2*i+side]=inputAt(frame+i,side);
        for(unsigned path=0;path<3;++path){paths[path].process(pcm[path].data(),int(count));for(unsigned i=0;i<count;++i)for(unsigned side=0;side<2;++side){const auto at=frame+i;auto tap=[&](unsigned delay){return at>=delay?double(inputAt(at-delay,side)):0.;};const auto mix=fading?std::min(1.,double(at-64+1)/8):0.;const double expected=tap(path*3)*(1-mix)+tap(changes[path].frames)*mix;check(std::abs(pcm[path][2*i+side]-expected)<2e-7,"Batch fade differs from independent absolute source-time oracle");++dynamicSamples;}}frame+=count;};
    run(64,false);
    const std::array<LatencyRetarget,2> alias{{{&paths[0],7},{&paths[0],8}}};check(!tracedLatencyRetarget(alias) && paths[0].delayFrames()==0,"Aliased batch changed state");
    const std::array<LatencyRetarget,1> missing{{{nullptr,0}}};check(!tracedLatencyRetarget(missing),"Null owner accepted");
    check(tracedLatencyRetarget(changes,8),"Prepared batch rejected");
    auto conflict=changes;conflict[0].frames=8;check(!tracedLatencyRetarget(conflict,8) && paths[0].delayFrames()==7 && paths[1].delayFrames()==0 && paths[2].delayFrames()==13,"Busy batch altered committed targets");
    run(1,true);run(3,true);run(17,true);run(43,true);check(!paths[0].transitioning() && !paths[1].transitioning() && !paths[2].transitioning(),"Batch fade did not finish together");
}
static void storageBudget(){
    LatencyHistoryWindow window;check(window.canRead(0) && !window.canRead(1),"Unprepared history advertised samples");window.prepare(2048);check(window.capacityFrames()==2048 && !window.canRead(1),"Prepared capacity counted as recorded history");
    window.advance(17);window.advance(239);check(window.availableFrames()==256 && window.canRead(256) && !window.canRead(257),"History callback progress differs");window.advance(UINT32_MAX);check(window.availableFrames()==2048 && window.canRead(2048) && !window.canRead(2049),"History progress overflowed capacity");window.reset();check(window.capacityFrames()==2048 && window.availableFrames()==0 && !window.canRead(1),"Reset retained stale history");window.prepare(3);window.advance(4);check(window.availableFrames()==3 && !window.canRead(4),"Reprepare retained old capacity/history");

    const auto auxiliary=planAuxiliaryHistoryStorage(100,2048,256,3,UINT64_MAX);check(auxiliary.delayCapacity==2148 && auxiliary.historyFrames==2404 && auxiliary.bytes==2404ull*2*sizeof(float)*3,"Auxiliary history reserve or callback padding differs");
    check(planAuxiliaryHistoryStorage(100,2048,256,3,auxiliary.bytes).bytes==auxiliary.bytes,"Exact auxiliary budget rejected");rejects([&]{planAuxiliaryHistoryStorage(100,2048,256,3,auxiliary.bytes-1);});
    check(planAuxiliaryHistoryStorage(480000,2048,256,1,UINT64_MAX).historyFrames==480256,"Maximum auxiliary delay lost callback padding");
    check(planAuxiliaryHistoryStorage(0,0,1,0,0).bytes==0,"Empty auxiliary source set allocated audio bytes");
    rejects([&]{planAuxiliaryHistoryStorage(0,0,0,1,UINT64_MAX);});rejects([&]{planAuxiliaryHistoryStorage(0,0,257,1,UINT64_MAX);});rejects([&]{planAuxiliaryHistoryStorage(480001,0,256,1,UINT64_MAX);});rejects([&]{planAuxiliaryHistoryStorage(0,0,256,33,UINT64_MAX);});

    const std::array<std::uint32_t,2> sources{0,17},outputs{2,1};const std::array<LatencyBus,2> buses{{{{3},0},{{7},0}}};const auto layout=planLatency(sources,buses);
    const auto plan=planLatencyStorage(layout,outputs,2048,128ull*1024*1024);check(plan.pathCount==8 && plan.sourceCapacity[0]==2065 && plan.sourceCapacity[1]==2048 && plan.inputCapacity==2065,"Reserved latency path plan differs");
    const auto expected=std::uint64_t(2065)*2*8+2048*8+std::uint64_t(layout.busDelays[0]+2048)*8+std::uint64_t(layout.busDelays[1]+2048)*8+2*2048ull*8+2065ull*8;check(plan.bytes==expected,"Latency byte budget differs from all stereo rings");
    check(planLatencyStorage(layout,outputs,2048,plan.bytes).bytes==plan.bytes,"Exact latency budget rejected");rejects([&]{planLatencyStorage(layout,outputs,2048,plan.bytes-1);});
    const std::array<std::uint32_t,2> invalid{0,33};rejects([&]{planLatencyStorage(layout,invalid,2048,UINT64_MAX);});rejects([&]{planLatencyStorage(layout,outputs,480001,UINT64_MAX);});
    auto maximum=layout;maximum.sourceDelays[0]=480000;check(planLatencyStorage(maximum,outputs,2048,UINT64_MAX).sourceCapacity[0]==480000,"Latency reserve exceeded legal cap");
}
static void initialReverbAutomation(){
    using P=BuiltinEffectParameter;
    const auto compare=[](MixerStrip manual,P parameter,double value){
        constexpr int rate=48000;
        auto initial=manual;
        builtinEffectControl(parameter).set(initial,value);
        BusEffects actual,reference;
        actual.prepare(rate,manual,parameter==P::ReverbEnabled?builtinEffectBit(parameter):0);
        reference.prepare(rate,initial);
        for(bool replay:{false,true}){
            if(replay){actual.reset();reference.reset();}
            actual.reverb(nullptr,0); // A zero-length callback must not commit manual values.
            actual.setBuiltinAutomation(parameter,value);
            std::vector<float> audio(2*rate);
            audio[0]=1.f;audio[1]=-.25f;
            auto expected=audio;
            actual.reverb(audio.data(),rate);
            reference.reverb(expected.data(),rate);
            check(audio==expected,"First reverb automation block differs from equivalent static impulse response");
            if(initial.reverbEnabled && initial.reverbMix==1){
                const int delay=int(std::ceil(initial.reverbPreDelayMs*.001*rate));
                check(std::all_of(audio.begin(),audio.begin()+2*delay,[](float v){return v==0;}) &&
                      std::any_of(audio.begin()+2*delay,audio.end(),[](float v){return std::abs(v)>1e-6f;}),
                      "Initial reverb pre-delay leaked or lost the wet impulse");
            }
        }
    };
    MixerStrip manual;
    manual.reverbEnabled=true;manual.reverbMix=1;manual.reverbDetune=0;manual.reverbPreDelayMs=500;
    compare(manual,P::ReverbEnabled,0);
    compare(manual,P::WetMix,25);
    compare(manual,P::PreDelay,0);
    manual.reverbPreDelayMs=0;
    compare(manual,P::PreDelay,500);
    manual.reverbEnabled=false;
    compare(manual,P::ReverbEnabled,1);
}
static void liveReverbPreDelay(){
    for(unsigned rate:{44100u,48000u}){
        MixerStrip setting;setting.reverbEnabled=true;setting.reverbMix=1;setting.reverbDetune=0;setting.reverbPreDelayMs=0;
        BusEffects actual,reference;actual.prepare(rate,setting);reference.prepare(rate,setting);std::uint64_t frame=0,changedAt=0;unsigned oldDelay=0,newDelay=0;bool fading=false;
        auto run=[&](unsigned frames){while(frames){const auto n=std::min(frames,113u);std::array<float,226> a{},b{};
            for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side){a[2*i+side]=inputAt(frame+i,side)*.1f;auto tap=[&](unsigned delay){return frame+i>=delay?inputAt(frame+i-delay,side)*.1f:0.f;};const float mix=fading?float(std::min(1.,double(frame+i-changedAt+1)/64)):1.f;b[2*i+side]=fading && frame+i<changedAt+64?tap(oldDelay)+(tap(newDelay)-tap(oldDelay))*mix:tap(newDelay);}
            actual.reverb(a.data(),int(n));reference.reverb(b.data(),int(n));for(unsigned i=0;i<n*2;++i){if(!(std::isfinite(a[i]) && std::abs(a[i]-b[i])<2e-6))std::cerr<<"reverb rate="<<rate<<" frame="<<frame+i/2<<" old="<<oldDelay<<" new="<<newDelay<<" actual="<<a[i]<<" expected="<<b[i]<<"\n";check(std::isfinite(a[i]) && std::abs(a[i]-b[i])<2e-6,"Live reverb pre-delay differs from independent delayed-input DSP reference");}frame+=n;frames-=n;}};
        run(rate);for(double ms:{20.,5.,50.,0.}){oldDelay=newDelay;newDelay=unsigned(std::ceil(ms*.001*rate));changedAt=frame;fading=true;setting.reverbPreDelayMs=ms;actual.update(setting);check(actual.latencyFrames()==0,"Wet-only pre-delay changed graph compensation");run(4096);}
    }
}
static void concurrentSpatialUpdates(){
    MixerStrip settings;settings.reverbEnabled=settings.limiterEnabled=true;settings.reverbMix=.4;settings.reverbDetune=0;
    BusEffects effects,baseline;effects.prepare(48000,settings);baseline.prepare(48000,settings);const auto latency=effects.latencyFrames();std::atomic<bool> start{false},done{false};
    std::thread producer([&]{while(!start.load())std::this_thread::yield();for(unsigned i=0;i<5000;++i){auto value=settings;value.reverbRoomMs=i&1?50:120;value.reverbRt60=i&1?.5:4;value.reverbDamping=i&1?1:5;value.limiterCeilingDb=i&1?-1:-6;value.limiterDriveDb=i&1?0:6;value.limiterReleaseMs=i&1?50:200;effects.update(value);}done.store(true);});
    probe::Allocations callbackTrace;start.store(true);bool valid=true;double energy=0,difference=0;unsigned blocks=0;
    do{std::array<float,226> audio{};for(unsigned i=0;i<113;++i)for(unsigned side=0;side<2;++side)audio[2*i+side]=inputAt(std::uint64_t(blocks)*113+i,side)*.1f;auto unchanged=audio;probe::enter(&callbackTrace);effects.reverb(audio.data(),113);effects.limit(audio.data(),113);probe::leave();baseline.reverb(unchanged.data(),113);baseline.limit(unchanged.data(),113);for(unsigned i=0;i<audio.size();++i)difference=std::max(difference,std::abs(double(audio[i])-unchanged[i]));for(auto value:audio){valid&=std::isfinite(value) && std::abs(value)<=1.001f;energy+=double(value)*value;}valid&=effects.latencyFrames()==latency;++blocks;}while(!done.load() || blocks<512);
    producer.join();check(!callbackTrace.allocations.load() && !callbackTrace.deallocations.load(),"Spatial callback allocated or deleted C++ objects during concurrent updates");check(valid && energy>1e-12 && difference>1e-6,"Concurrent spatial parameter handoff produced invalid audio or changed configured PDC");
}
static void variableLimiterDriveAutomation(){
    using P=BuiltinEffectParameter;
    MixerStrip settings;
    settings.limiterEnabled=true;
    settings.limiterLookaheadMs=5;
    settings.limiterCeilingDb=0;
    settings.limiterDriveDb=0;
    constexpr int latency=960; // Lookahead automation reserves 20 ms at 48 kHz.
    constexpr int frames=latency+17;
    for(bool pulse:{false,true}){
        BusEffects fx;
        fx.prepare(48000,settings,builtinEffectBit(P::Lookahead)|builtinEffectBit(P::Drive));
        check(fx.latencyFrames()==latency,"Variable limiter did not reserve its full delay");
        std::array<float,2*frames> pcm;
        pcm.fill(.1f);
        if(pulse)pcm.back()=1.5f;
        fx.limit(pcm.data(),frames);
        fx.setBuiltinAutomation(P::Drive,-6);
        pcm.fill(.1f);
        fx.limit(pcm.data(),frames);
        if(pulse){
            // The last pre-step peak reaches the detector after the drive
            // changes. It must still attenuate the other channel ahead of it.
            const float beforePeak=pcm[2*(latency-2)];
            check(beforePeak>.06f && beforePeak<.09f && fx.limiterReduction()>1,
                  "Variable limiter detector lost the drive of a queued peak");
        }else{
            const float driven=.1f*float(std::pow(10.,-6./20));
            for(int i=0;i<2*frames;++i)
                check(std::abs(pcm[i]-(i<2*latency ? .1f : driven))<1e-6f,
                      "Variable limiter drive step did not follow the delayed input");
            check(fx.limiterReduction()<1e-5f,"Variable limiter reported drive attenuation as gain reduction");
        }
    }
}
static void variableLimiterLookaheadGrowth(){
    using P=BuiltinEffectParameter;
    MixerStrip settings;
    settings.limiterEnabled=true;
    settings.limiterLookaheadMs=5;
    settings.limiterCeilingDb=settings.limiterDriveDb=0;
    BusEffects fx;
    fx.prepare(48000,settings,builtinEffectBit(P::Lookahead));
    constexpr int latency=960,frames=latency+17;
    std::array<float,2*frames> pcm;
    pcm.fill(.1f);
    pcm.back()=1.5f;
    fx.limit(pcm.data(),frames);
    // The jump crosses the queued right-channel peak. The left channel
    // should begin its attack now and be attenuated before the peak exits.
    fx.setBuiltinAutomation(P::Lookahead,20);
    pcm.fill(.1f);
    fx.limit(pcm.data(),frames);
    check(pcm[0]>.099f && pcm[0]<.1f,"Lookahead growth skipped or fast-forwarded the limiter attack");
    const float beforePeak=pcm[2*(latency-2)];
    check(beforePeak>.06f && beforePeak<.09f,"Lookahead growth missed a queued peak");
}
static void liveLimiterLookahead(){
    for(unsigned rate:{44100u,48000u})for(bool loud:{false,true}){
        MixerStrip settings;settings.limiterEnabled=true;settings.limiterLookaheadMs=10;settings.limiterReleaseMs=5;settings.limiterCeilingDb=-6;
        BusEffects actual;actual.prepare(rate,settings);const auto budget=actual.latencyFrames();
        struct Reference {
            BusEffects dsp;std::vector<float> padding;std::size_t cursor=0;
            Reference(unsigned rate,const MixerStrip &m,unsigned budget){dsp.prepare(rate,m);padding.assign((budget-dsp.latencyFrames())*2,0);}
            void process(float *data,unsigned n){dsp.limit(data,int(n));if(!padding.empty())for(unsigned i=0;i<n*2;++i){std::swap(data[i],padding[cursor]);cursor=(cursor+1)%padding.size();}}
            void reset(){dsp.reset();std::fill(padding.begin(),padding.end(),0);cursor=0;}
        };
        auto reference=std::make_unique<Reference>(rate,settings,budget);unsigned frame=0;std::uint64_t comparisons=0;
        auto run=[&](unsigned frames,Reference *candidate,unsigned warm,unsigned since){
            unsigned block=0;constexpr unsigned sizes[]{1,17,256,113,7};
            while(frames){const auto n=std::min(frames,sizes[block++%5]);std::array<float,512> a{},old{},next{};
                for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side)a[2*i+side]=old[2*i+side]=next[2*i+side]=inputAt(frame+i,side)*(loud?1.5f:.02f);
                probe::Allocations trace;probe::enter(&trace);actual.limit(a.data(),int(n));probe::leave();
                check(!trace.allocations && !trace.deallocations,"Live limiter replacement allocated or destroyed C++ objects on audio");
                reference->process(old.data(),n);if(candidate)candidate->process(next.data(),n);
                for(unsigned i=0;i<n;++i){const auto age=since+i;const double blend=!candidate || age<warm?0:std::min(1.,double(age-warm+1)/64);
                    for(unsigned side=0;side<2;++side){const auto expected=candidate?old[2*i+side]+(next[2*i+side]-old[2*i+side])*blend:old[2*i+side];
                        check(std::isfinite(a[2*i+side]) && std::abs(a[2*i+side])<=std::pow(10.,settings.limiterCeilingDb/20)+1e-6,"Live lookahead emitted invalid or over-ceiling audio");
                        if(!loud || !candidate || blend>=1)check(std::abs(double(a[2*i+side])-expected)<2e-6,"Live lookahead changed fixed PDC or failed to adopt independent new DSP");++comparisons;}}
                frame+=n;since+=n;frames-=n;
            }
        };
        run(4096,nullptr,0,0);
        for(double target:{5.,1.,10.}){
            check(actual.canUpdateLimiterLookahead(target) && !actual.canUpdateLimiterLookahead(20),"Limiter budget capability incorrect");
            settings.limiterLookaheadMs=target;auto candidate=std::make_unique<Reference>(rate,settings,budget);actual.update(settings);
            const auto warm=std::max(budget+256,unsigned(std::ceil(rate*.02)));run(warm+512,candidate.get(),warm,0);
            check(actual.activeLimiterLookaheadMs()==target && actual.latencyFrames()==budget,"Warmed limiter did not adopt target within fixed budget");
            reference=std::move(candidate);actual.reclaimLimiterUpdates();run(1024,nullptr,0,0);
        }
        // Rapid requests retain only the newest pending target; no GUI deletion
        // of a candidate which has already moved to the audio owner.
        for(double target:{2.,3.,4.,1.}){settings.limiterLookaheadMs=target;actual.update(settings);}
        auto candidate=std::make_unique<Reference>(rate,settings,budget);const auto warm=std::max(budget+256,unsigned(std::ceil(rate*.02)));run(warm+512,candidate.get(),warm,0);reference=std::move(candidate);
        check(actual.activeLimiterLookaheadMs()==1 && actual.latencyFrames()==budget,"Coalesced lookahead lost final target");actual.reclaimLimiterUpdates();
        actual.reset();reference->reset();frame=0;run(4096,nullptr,0,0);check(actual.activeLimiterLookaheadMs()==1 && actual.latencyFrames()==budget,"Reset lost live lookahead or changed graph latency");
        if(rate==48000 && !loud){
            std::atomic<bool> done{false};std::thread producer([&]{for(unsigned i=0;i<32;++i){auto request=settings;request.limiterLookaheadMs=i%3==0?2:i%3==1?7:1;actual.update(request);}auto final=settings;final.limiterLookaheadMs=1;actual.update(final);done.store(true,std::memory_order_release);});
            unsigned processed=0;while(!done.load(std::memory_order_acquire) || processed<32768){run(256,nullptr,0,0);processed+=256;}
            producer.join();run(8192,nullptr,0,0);actual.reclaimLimiterUpdates();
            check(actual.activeLimiterLookaheadMs()==1 && actual.latencyFrames()==budget,"Concurrent lookahead requests lost their latest target");
        }
        std::cout<<"LIVE_LIMITER_LOOKAHEAD rate="<<rate<<" loud="<<loud<<" budget="<<budget<<" targets=5,1,10,1 values="<<comparisons<<" fixedPDC=1 reset=1 hotNewDelete=0\n";
    }
}
static void limiterPreparationFailures(){
    unsigned failures=0;
    for(unsigned rate:{44100u,48000u}){
        MixerStrip base;base.limiterEnabled=true;base.limiterLookaheadMs=10;base.limiterReleaseMs=5;base.limiterCeilingDb=-6;
        auto pending=base;pending.limiterLookaheadMs=5;
        auto rejected=pending;rejected.limiterLookaheadMs=1;rejected.limiterDriveDb=6;rejected.limiterCeilingDb=-18;rejected.limiterEnabled=false;
        BusEffects measured;measured.prepare(rate,base);probe::Allocations measure;probe::enter(&measure);measured.update(pending);probe::leave();
        const auto boundaries=measure.allocations.load();check(boundaries>1 && boundaries<128,"Unexpected limiter preparation allocation range");
        for(bool warming:{false,true})for(std::uint64_t fail=0;fail<boundaries;++fail){
            BusEffects actual,reference;actual.prepare(rate,base);reference.prepare(rate,base);unsigned frame=0;const auto budget=actual.latencyFrames();
            auto compare=[&](unsigned frames){while(frames){const auto count=std::min(113u,frames);std::array<float,226> a{},b{};
                for(unsigned i=0;i<count;++i)for(unsigned side=0;side<2;++side)a[2*i+side]=b[2*i+side]=inputAt(frame+i,side)*.8f;
                probe::Allocations hot;probe::enter(&hot);actual.limit(a.data(),int(count));probe::leave();reference.limit(b.data(),int(count));
                check(!hot.allocations && !hot.deallocations,"Limiter preparation failure moved allocation/deletion to audio");
                for(unsigned i=0;i<count*2;++i)check(std::abs(double(a[i])-b[i])<1e-7,"Failed limiter preparation changed active audio or pending candidate");
                frame+=count;frames-=count;
            }};
            compare(2048);actual.update(pending);reference.update(pending);if(warming)compare(256);
            probe::Allocations fault;fault.failAt.store(fail);bool threw=false;probe::enter(&fault);
            try{actual.update(rejected);}catch(const std::exception &){threw=true;}probe::leave();
            check(threw && fault.allocations>fail,"Requested limiter allocation failure did not occur");
            compare(4096);check(actual.activeLimiterLookaheadMs()==5 && actual.latencyFrames()==budget,"Failed request replaced the admitted limiter or PDC");
            actual.reclaimLimiterUpdates();reference.reclaimLimiterUpdates();
            actual.reset();reference.reset();frame=0;compare(2048);
            check(actual.activeLimiterLookaheadMs()==5 && actual.latencyFrames()==budget,"Reset adopted a failed limiter request");
            auto retry=rejected;retry.limiterEnabled=true;actual.update(retry);reference.update(retry);compare(4096);
            check(actual.activeLimiterLookaheadMs()==1 && actual.latencyFrames()==budget,"Retry of failed lookahead did not prepare/adopt the target");
            ++failures;
        }
        // Exercise the same allocation-free document rollback helper used by
        // the actual AppShell mixer commit, against a real limiter failure.
        {
            BusEffects actual,reference;actual.prepare(rate,base);reference.prepare(rate,base);actual.update(pending);reference.update(pending);
            unsigned frame=0;auto compare=[&]{for(unsigned block=0;block<32;++block){std::array<float,256> a{},b{};for(unsigned i=0;i<128;++i)for(unsigned side=0;side<2;++side)a[2*i+side]=b[2*i+side]=inputAt(frame+i,side)*.8f;actual.limit(a.data(),128);reference.limit(b.data(),128);for(unsigned i=0;i<256;++i)check(std::abs(double(a[i])-b[i])<1e-7,"Mixer rollback changed retained limiter audio");frame+=128;}};
            compare();auto document=demoDocument();copyBuiltinEffects(pending,document.mixer[0]);const auto original=document;std::optional<Document> before=document;copyBuiltinEffects(rejected,document.mixer[0]);
            probe::Allocations fault;fault.failAt.store(boundaries-1);probe::enter(&fault);
            const auto result=tryApplyMixEdit(document,before,[&](const Document &value){actual.update(value.mixer[0]);});probe::leave();
            check(!result.applied && !result.needsStop && result.reason[0] && !before && document==original && fault.allocations>=boundaries,"Mixer failure did not restore the owned document without stopping");
            History history;check(!history.undo(document),"Failed mixer gesture entered Undo history");compare();
            auto retry=rejected;retry.limiterEnabled=true;before=document;copyBuiltinEffects(retry,document.mixer[0]);
            const auto applied=tryApplyMixEdit(document,before,[&](const Document &value){actual.update(value.mixer[0]);});
            check(applied.applied && !applied.needsStop && before && *before==original,"Successful retry lost its Undo baseline");
            history.commit(*before,document);before.reset();const auto changed=document;reference.update(retry);compare();
            check(actual.activeLimiterLookaheadMs()==1 && history.undo(document) && document==original && history.redo(document) && document==changed,"Mixer retry or document Undo/Redo failed");
        }
        std::cout<<"LIMITER_PREPARATION_FAILURE rate="<<rate<<" allocationBoundaries="<<boundaries<<" pendingAndWarming=1 originalPCM=1 resetAndRetry=1\n";
    }
    {
        auto document=demoDocument();const auto original=document;std::optional<Document> before=document;document.masterGain=.2;unsigned calls=0;
        const auto failed=tryApplyMixEdit(document,before,[&](const Document &){throw std::runtime_error(++calls==1?"initial mix failure":"rollback failure");});
        check(!failed.applied && failed.needsStop && calls==2 && !before && document==original && std::strcmp(failed.reason.data(),"initial mix failure")==0,"Rollback failure lost original cause or did not require stopping");
        std::optional<Document> missing;const auto absent=tryApplyMixEdit(document,missing,[&](const Document &){throw std::runtime_error("missing baseline");});
        check(!absent.applied && absent.needsStop && document==original,"Missing mixer baseline continued an unknown graph");
    }
    std::cout<<"PASS limiter preparation failure boundaries="<<failures<<" retained old/pending DSP and parameters, reset/retry, hotNewDelete=0\n";
}
static void configuredLimiterDelay(){
    for(unsigned rate:{44100u,48000u}){
        MixerStrip settings;settings.limiterEnabled=true;settings.limiterLookaheadMs=5;BusEffects actual,reference;actual.prepare(rate,settings);reference.prepare(rate,settings);const auto latency=actual.latencyFrames();
        unsigned frame=0;auto compare=[&](unsigned frames){while(frames){const auto n=std::min(113u,frames);std::array<float,226> a{},b{};for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side)a[2*i+side]=b[2*i+side]=inputAt(frame+i,side)*.02f;actual.limit(a.data(),int(n));reference.limit(b.data(),int(n));for(unsigned i=0;i<n*2;++i)check(std::abs(a[i]-b[i])<1e-7,"Live lookahead request changed DSP delay under old PDC");frame+=n;frames-=n;}};
        compare(4096);settings.limiterLookaheadMs=20;actual.update(settings);compare(4096);check(actual.latencyFrames()==latency,"Live lookahead request changed configured latency metadata");
        actual.reset();reference.reset();frame=0;check(actual.latencyFrames()==latency,"Reset adopted requested delay without graph preparation");compare(4096);
        actual.prepare(rate,settings);const auto rebuilt=actual.latencyFrames();check(rebuilt==unsigned(std::ceil(.02*rate)) && rebuilt>latency,"Full limiter preparation did not adopt requested lookahead");
        unsigned peaks=0;for(unsigned at=0;at<rebuilt+256;){const auto n=std::min(113u,rebuilt+256-at);std::array<float,226> pcm{};if(!at){pcm[0]=.1f;pcm[1]=-.025f;}actual.limit(pcm.data(),int(n));for(unsigned i=0;i<n;++i){const auto expected=at+i==rebuilt;check(std::abs(pcm[2*i]-(expected?.1f:0.f))<1e-7 && std::abs(pcm[2*i+1]-(expected?-.025f:0.f))<1e-7,"Rebuilt limiter impulse differs from configured PDC");peaks+=expected;}at+=n;}check(peaks==1,"Rebuilt limiter impulse missing");
    }
}
static void liveReverbBypass(){
    MixerStrip setting;setting.reverbEnabled=true;setting.reverbMix=.4;setting.reverbDetune=0;BusEffects actual,reference;actual.prepare(48000,setting);auto wetSetting=setting;wetSetting.reverbMix=1;reference.prepare(48000,wetSetting);check(actual.hasPreparedReverb(),"Prepared reverb capability missing");
    unsigned frame=0,change=0;double prior=.4,target=.4;bool fading=false;
    auto run=[&](unsigned frames){while(frames){const auto n=std::min(113u,frames);std::array<float,226> dry{},a{},b{};for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side)dry[2*i+side]=a[2*i+side]=b[2*i+side]=inputAt(frame+i,side)*.1f;probe::Allocations trace;probe::enter(&trace);actual.reverb(a.data(),int(n));probe::leave();check(!trace.allocations.load() && !trace.deallocations.load(),"Reverb bypass processing allocated/deleted C++ objects");reference.reverb(b.data(),int(n));for(unsigned i=0;i<n;++i){const auto alpha=fading?std::min(1.,double(frame+i-change+1)/64):1.;const auto mix=prior+(target-prior)*alpha;for(unsigned side=0;side<2;++side){const double expected=dry[2*i+side]*(1-mix)+b[2*i+side]*mix;check(std::abs(double(a[2*i+side])-expected)<2e-6,"Reverb bypass lost continuous DSP tail or wet fade");}}frame+=n;frames-=n;}};
    run(48000);for(bool enable:{false,true,false,true}){prior=target;target=enable?.4:0;change=frame;fading=true;setting.reverbEnabled=enable;actual.update(setting);check(actual.hasPreparedReverb() && actual.latencyFrames()==0,"Bypass discarded prepared reverb or changed PDC");run(4096);}
}
static void liveLimiterBypass(){
    for(unsigned rate:{44100u,48000u}){
        MixerStrip setting;setting.limiterEnabled=true;setting.limiterLookaheadMs=5;setting.limiterDriveDb=6;setting.limiterCeilingDb=-12;
        BusEffects actual,continuous;actual.prepare(rate,setting);continuous.prepare(rate,setting);const auto latency=actual.latencyFrames();
        unsigned frame=0,changed=0;double prior=1,target=1,current=1;bool fading=false;double difference=0;
        const double drive=std::pow(10.,setting.limiterDriveDb/20);
        auto run=[&](unsigned frames){unsigned partition=0;constexpr unsigned blocks[]{1,73,256,17,513};while(frames){const auto n=std::min(frames,blocks[partition++%std::size(blocks)]);std::array<float,1026> a{},b{};
            for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side)a[2*i+side]=b[2*i+side]=inputAt(frame+i,side)*.8f;
            probe::Allocations trace;probe::enter(&trace);actual.limit(a.data(),int(n));probe::leave();continuous.limit(b.data(),int(n));
            check(!trace.allocations.load() && !trace.deallocations.load(),"Prepared limiter bypass allocated/deleted C++ objects");
            double reduction=0;
            for(unsigned i=0;i<n;++i){const auto alpha=fading?std::min(1.,double(frame+i-changed+1)/64):1.;current=prior+(target-prior)*alpha;
                for(unsigned side=0;side<2;++side){const double dry=frame+i>=latency?inputAt(frame+i-latency,side)*.8f:0.;const auto expected=dry*(1-current)+b[2*i+side]*current;
                    check(std::isfinite(a[2*i+side]) && std::abs(double(a[2*i+side])-expected)<2e-6,"Limiter bypass lost configured delay, continuous envelope or wet fade");difference=std::max(difference,std::abs(double(a[2*i+side])-b[2*i+side]));
                    const auto reference=std::abs(float(dry*drive));
                    if(current>0 && reference>1e-6)
                        reduction=std::max(reduction,-20*std::log10(double(std::max(1e-9f,std::abs(a[2*i+side])))/reference));
                }
            }
            check(actual.limiterReduction()==float(reduction),"Limiter meter differs from per-sample peak reduction");
            frame+=n;frames-=n;check(actual.hasPreparedLimiter() && actual.latencyFrames()==latency,"Limiter bypass released DSP or changed PDC");
        }};
        run(4096);
        for(auto [enable,length]:std::array<std::pair<bool,unsigned>,5>{{{false,17},{true,7},{false,4096},{true,4096},{false,4096}}}){
            prior=current;target=enable?1.:0.;changed=frame;fading=true;setting.limiterEnabled=enable;actual.update(setting);run(length);
        }
        check(actual.limiterReduction()==0 && difference>1e-3,"Bypassed limiter meter not zero or bypass had no audible effect");
        actual.reset();continuous.reset();check(actual.hasPreparedLimiter() && actual.latencyFrames()==latency,"Seek/reset discarded bypassed limiter PDC");frame=0;prior=target=current=0;fading=false;run(4096);
        actual.prepare(rate,MixerStrip{});check(!actual.hasPreparedLimiter() && actual.latencyFrames()==0,"New preparation retained disabled limiter DSP");
        setting.limiterEnabled=true;actual.update(setting);actual.reset();check(!actual.hasPreparedLimiter() && actual.latencyFrames()==0,"Cold reset activated limiter outside prepared PDC");
    }
    std::cout<<"PASS prepared limiter bypass: two rates, independent delayed dry/continuous wet oracle, rapid reversal, stable PDC and C++ new/delete=0\n";
}
static void compensatedInsertHistory(){
    PluginBypass bypass;
    bypass.prepare(73,511,511);
    std::array<float,512> dry{},wet{},peek{},scratch{};
    check(!bypass.canReadAhead(1),"Unprimed insert read");
    check(bypass.startsWithPadding(438) && !bypass.startsWithPadding(439),
          "Opening overlap exceeded the shorter delay");
    bypass.readAhead(peek.data(),scratch.data(),256);
    check(std::ranges::all_of(peek,[](float f){return f==0;}),"Dirty initial padding");
    constexpr int lengths[]={256,17,128,1,63,255,201};
    unsigned sequence=0;
    for(int block=0;block<40;++block){
        const int length=lengths[block%std::size(lengths)];
        for(int n=0;n<2*length;++n){
            dry[n]=float(int(++sequence%67)-33)/17.f;
            wet[n]=float(int(sequence%17)-9)/137.f;
        }
        if(block){
            check(!bypass.startsWithPadding(1),"Used reset padding after writing real audio");
            check(bypass.canReadAhead(length) && !bypass.canReadAhead(439),"Incorrect compensation window");
            bypass.readAhead(peek.data(),scratch.data(),length);
        }
        if(block==39)bypass.renderRestart(dry.data(),wet.data(),length,0,true);
        else bypass.process(dry.data(),wet.data(),length,true);
        if(block)check(std::equal(peek.begin(),peek.begin()+2*length,wet.begin()),
                       "Early insert mix differed from normal mix");
    }
    check(!bypass.canReadAhead(1) && !bypass.startsWithPadding(1),"Read through a pending restart");
    bypass.reset(false);
    check(!bypass.startsWithPadding(1),"Allowed overlap on bypassed reset");
    bypass.reset(true);
    check(bypass.startsWithPadding(256),"Restart lost reset padding");
    dry.fill(1.f);wet.fill(-.5f);
    bypass.renderRestart(dry.data(),wet.data(),256,0,true);
    check(std::ranges::all_of(wet,[](float f){return f==0;}),"Opening restart leaked signal");
    bypass.reset(true);
    bypass.process(dry.data(),wet.data(),128,false);
    check(!bypass.canReadAhead(1),"Read through bypass");
    bypass.process(dry.data(),wet.data(),16,true);
    check(!bypass.canReadAhead(1),"Read through a wet fade");
    bypass.process(dry.data(),wet.data(),64,true);
    bypass.reduceLatencyPadding(100);
    check(!bypass.canReadAhead(1),"Read through moving delay taps");
}
static void restartBypassKeepsWetPrefix(){
    PluginBypass bypass;
    bypass.prepare(0,3,8);
    std::array<float,8> dry{},wet{};
    auto fill=[&](float firstDry,float firstWet){
        for(std::size_t frame=0;frame<4;++frame){
            dry[2*frame]=firstDry+float(frame);dry[2*frame+1]=-dry[2*frame];
            wet[2*frame]=firstWet+float(frame);wet[2*frame+1]=-wet[2*frame];
        }
    };
    auto expect=[&](std::array<float,4> values){
        for(std::size_t frame=0;frame<values.size();++frame)
            check(wet[2*frame]==values[frame] && wet[2*frame+1]==-values[frame],
                  "Restart bypass lost a valid wet sample or shifted compensated dry");
    };
    fill(1,11);
    bypass.process(dry.data(),wet.data(),4,true);
    fill(5,15);
    bypass.renderRestart(dry.data(),wet.data(),4,2,true);
    expect({12,13,14,15});
    check(bypass.restartBridgeExhausted() && !bypass.restartAudioDrained(),
          "Insert released capture ownership with one compensated wet sample pending");
    fill(9,99);
    bypass.renderRestart(dry.data(),wet.data(),4,4,true); // Late reply after the first gap.
    expect({16,7+10*63/64.f,8+10*62/64.f,9+10*61/64.f});
    check(bypass.restartAudioDrained(),"Insert did not release capture ownership after its wet queue drained");
    fill(13,99);
    bypass.renderRestart(dry.data(),wet.data(),4,4,true);
    expect({10+10*60/64.f,11+10*59/64.f,12+10*58/64.f,13+10*57/64.f});
    check(bypass.restartAudioDrained(),"Late reply reopened an exhausted Insert");
    LatencyDelay padding;
    padding.prepare(0);
    bypass.resumeWithFreshEffect(padding,3);
    fill(17,101);
    bypass.process(dry.data(),wet.data(),4,true);
    expect({14+10*56/64.f,15+10*55/64.f,16+10*54/64.f,
            17+(104.f-17)/64.f+10*53/64.f});
    check(!bypass.restartBridgeExhausted(),"Fresh Insert retained the old bridge state");

    // Once fresh wet audio is audible, restart from the combined last sample.
    fill(21,99);
    bypass.renderRestart(dry.data(),wet.data(),4,0,true);
    const float combined=(104.f-17)/64.f+10*53/64.f;
    expect({18+combined*63/64.f,19+combined*62/64.f,
            20+combined*61/64.f,21+combined*60/64.f});

    // A further restart during dry-only warm-up keeps the same envelope.
    LatencyDelay nextPadding;
    nextPadding.prepare(0);
    bypass.resumeWithFreshEffect(nextPadding,3);
    fill(25,101);
    bypass.process(dry.data(),wet.data(),2,true);
    check(wet[0]==22+combined*59/64.f && wet[2]==23+combined*58/64.f,
          "Insert replacement warm-up discarded the outstanding fade");
    fill(27,99);
    bypass.renderRestart(dry.data(),wet.data(),4,0,true);
    expect({24+combined*57/64.f,25+combined*56/64.f,
            26+combined*55/64.f,27+combined*54/64.f});
}
// Simulate heavy and light inserts independently of the machine's speed.
// Check the data hand-off, both failure paths and reuse of the same lane.
static void masterSchedule(){
    // A fixed-size FFT can do most of its work on just one block in eight.
    // A sampler locked to one phase can miss that work indefinitely.
    MasterInsertSchedule periodic;
    unsigned phases=0;
    for(unsigned i=0;i<8*17;++i)
        if(periodic.sample())phases|=1u<<(i%8);
    check(phases==0xff,"Master cost sampling missed a periodic insert phase");

    MasterInsertSchedule timing;
    const auto measure=[&](unsigned a,unsigned b,unsigned c,unsigned d){
        using namespace std::chrono;
        MasterInsertSchedule::Timings elapsed{};
        std::array work{a,b,c,d};
        for(unsigned i=0;i<4;++i)elapsed[i]=duration_cast<MasterInsertSchedule::Clock::duration>(microseconds(work[i]));
        timing.update(elapsed,4,256);
        return timing.split;
    };
    check(!measure(3,4,5,6),"Dispatched a trivial master chain");
    for(int i=0;i<10;++i)measure(500,420,45,35);
    check(timing.split==1,"Worker split ignored a heavy first insert");
    for(int i=0;i<20;++i)measure(40,40,420,600);
    check(timing.split==3,"Worker split did not follow a change in insert work");
    DirectSourceRender worker(false);
    std::array<float,512> scratch{};
    for(int frames:{96,127,128,129,159,160,191,192,251})for(int cost:{399,400}){
        timing={};
        measure(200,cost-200,200,200);
        check(timing.split==2,"Unbalanced master probe");
        check(!timing.canStage(4,95) && !timing.canStage(3,129) &&
              timing.canStage(4,frames)==(frames>=160 || cost==400),"Unexpected short master dispatch");
        timing.sampleCounter=1;
        const int group=cost==400?32:64;
        int published=0,expected=0;
        std::array<int,4> cursors{};
        auto render=[&](std::size_t,std::size_t slot,std::array<float,512>&,int first,int end){
            check(cursors[slot]==first && first<end && (end==frames || (end+13)%32==0),"Shifted the master control clock");
            cursors[slot]=end;
            if(slot==1)published=end;
        };
        auto advance=[&]{
            expected=std::min(frames,expected+group-(expected+13)%32);
            check(published==expected,"Incorrect master handoff boundary");
        };
        renderMasterStages(worker,timing,4,13,frames,scratch,render,advance);
        check(expected==frames && std::ranges::all_of(cursors,[frames](int n){return n==frames;}),"Incomplete master handoff");
    }
    for(int failure:{0,3,-1}){
        std::array<unsigned,251> passed{};
        std::array<int,4> next{};
        auto render=[&](std::size_t bus,std::size_t slot,std::array<float,512>&,int first,int end){
            check(!bus && next[slot]==first && first<end && end<=251,"Noncontiguous master input");
            if(int(slot)==failure && end>128)throw std::range_error("probe");
            next[slot]=end;
            for(int i=first;i<end;++i)check(passed[i]++==slot,"Master used an unfinished prefix");
        };
        timing.sampleCounter=1;
        timing.split=2;
        bool threw=false;
        auto advance=[]{};
        try{renderMasterStages(worker,timing,4,13,251,scratch,render,advance);}
        catch(const std::range_error &){threw=true;}
        check(threw==(failure>=0),"Lost or repeated a master error");
        if(!threw)check(std::ranges::all_of(passed,[](auto n){return n==4;}),"Lost master tail");
    }
    {
        // A light automated prefix is still a chance to start the insert.
        timing.sampleCounter=1;
        timing.split=0;
        unsigned done=0,advances=0;
        auto render=[&](std::size_t,std::size_t slot,std::array<float,512>&,int first,int end){
            check(first==0 && end==251 && slot==done++,"Serial prefix changed plugin calls");
        };
        auto advance=[&]{check(done==++advances,"Missed a serial prefix scheduling opportunity");};
        renderMasterStages(worker,timing,2,13,251,scratch,render,advance);
        check(advances==2,"Light master prefix delayed the independent insert");
    }
    // The number of automated slots may shrink without rebuilding the
    // mixer. Discard a now-invalid split, finish every automated prefix,
    // and leave the following fixed slot its original contiguous input.
    for(std::size_t width:{2u,3u}){
        std::array<unsigned,251> passed{};
        timing.sampleCounter=1;
        timing.split=3;
        auto render=[&](std::size_t bus,std::size_t slot,std::array<float,512>&,int first,int end){
            check(!bus && slot<width && first<end && end<=251,"Split a fixed master insert");
            check((!first || (first+13)%32==0) && (end==251 || (end+13)%32==0),
                  "Changed mixed-chain control grid");
            for(int i=first;i<end;++i)check(passed[i]++==slot,"Reordered a mixed master prefix");
        };
        auto advance=[]{};
        renderMasterStages(worker,timing,width,13,251,scratch,render,advance);
        check(std::ranges::all_of(passed,[&](auto n){return n==width;}),"Incomplete mixed master prefix");
    }
    // Hold the source until the second prefix has reached the last slot.
    // A failed collect must wake the waiting consumer and leave both lanes reusable.
    using namespace std::chrono_literals;
    DirectSourceRender lateWorker(false);
    for(int group:{32,64})for(bool fail:{true,false}){
        timing={};
        const unsigned cost=group==32?225:125;
        measure(cost,cost,cost,cost);
        timing.sampleCounter=1;
        std::promise<void> release,second;
        auto gate=release.get_future(),consumed=second.get_future();
        auto source=[&](std::size_t,std::array<float,512> &audio){
            check(gate.wait_for(3s)==std::future_status::ready,"Late source was never released");
            if(fail)throw std::range_error("late source");
            audio[0]=.25f;audio[1]=-.5f;
        };
        int produced=0,finished=0,advances=0,collects=0,inserts=0;
        auto render=[&](std::size_t,std::size_t slot,std::array<float,512>&,int,int end){
            if(slot==1)produced=end;
            if(slot==3){
                finished=end;
                if(end==128)second.set_value();
            }
        };
        auto insert=[&](std::size_t,std::array<float,512>&){++inserts;};
        DirectSourceRender::Block lateSource,lateInsert;
        lateSource.beginTask(lateWorker,source,0,1);
        auto advance=[&]{
            check(produced==group*advances,"Skipped or repeated a master prefix");
            ++advances;
            if(produced==128){
                check(consumed.wait_for(3s)==std::future_status::ready,"Master consumer missed second prefix");
                release.set_value();
                const auto deadline=std::chrono::steady_clock::now()+3s;
                while(!lateSource.ready() && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
                check(lateSource.ready(),"Late source missed second prefix");
            }
            if(!lateSource.ready())return;
            ++collects;
            check(produced==128 && collects==1,"Repeated or mistimed late source collect");
            lateSource.collect(scratch.data());
            check(scratch[0]==.25f && scratch[1]==-.5f,"Lost late source audio");
            lateInsert.beginTask(lateWorker,insert,0);
        };
        advance();
        bool threw=false;
        try{renderMasterStages(worker,timing,4,0,256,scratch,render,advance);}
        catch(const std::range_error &){threw=true;}
        if(lateInsert)lateInsert.collect();
        check(threw==fail && collects==1 && !lateSource,"Lost late source failure or collect");
        check(advances==1+(fail?128:256)/group && finished==(fail?128:256) && inserts==(fail?0:1),"Incorrect master tail or late insert count");
    }
}
int main(int argc,char **argv){try{
    masterSchedule();
    if(argc==2 && std::string_view(argv[1])=="--bench-bus-effects"){benchBusEffects();return 0;}
    stereoDelayHistory();
    compressorGainLaw();
    splitSourceHistory();
    compensatedInsertHistory();
#ifdef _WIN64
    if(argc==3 && std::string_view(argv[1])=="--gui-vst2-scope"){
        guiVst2Scope(std::filesystem::absolute(pathFromUtf8(argv[2])));
        return 0;
    }
    privateMidiOpenOrder();
    nativeControlThread();
#endif
    directSourceHandoff();
    restartBypassKeepsWetPrefix();
    if(argc==5 || argc==6)pluginBypassGraphs(std::filesystem::absolute(pathFromUtf8(argv[1])),{std::filesystem::absolute(pathFromUtf8(argv[2])),std::filesystem::absolute(pathFromUtf8(argv[3]))},std::filesystem::absolute(pathFromUtf8(argv[4])));
#ifdef _WIN64
    if(argc==6)liveWorkerReplacement({},std::filesystem::absolute(pathFromUtf8(argv[5])),"vst2");
#endif
    liveLimiterBypass();
    liveReverbBypass();
    configuredLimiterDelay();
    variableLimiterDriveAutomation();
    variableLimiterLookaheadGrowth();
    liveLimiterLookahead();
    limiterPreparationFailures();
    concurrentSpatialUpdates();
    initialReverbAutomation();
    liveReverbPreDelay();
    storageBudget();
    batchRetarget();
    sharedHistoryRetarget();
    const std::array<std::uint32_t,3> sources{0,64,128};
    const std::array<LatencyBus,4> buses{{{{11,13},7},{{17,19},5},{{23},9},{{},0}}};
    zeroDelayHistory();
    dynamicDelay();
    const auto layout=planLatency(sources,buses);
    check(layout.sourceBudget==128 && layout.insertBudget==36 && layout.insertLookahead==9 && layout.masterLookahead==7 && layout.total==204,"Unexpected graph budgets");
    check(layout.sourceDelays==std::vector<std::uint32_t>{128,64,0},"Source compensation differs");
    check(layout.busDelays==std::vector<std::uint32_t>{45,0,13,36},"Bus compensation differs");
    check(layout.limiterDelays==std::vector<std::uint32_t>{0,4,0,9},"Lookahead compensation differs");
    check(layout.eqInputs==std::vector<std::uint32_t>{197,164,164,164},"EQ automation inputs differ");
    check(layout.effectInputs==std::vector<std::vector<std::uint32_t>>{{173,184},{128,145},{128},{}},"Effect automation prefixes differ");
    check(layout.auxiliaryDelays==std::vector<std::vector<std::uint32_t>>{{45,56},{0,17},{0},{}},"Auxiliary input prefixes differ from source-aligned tap timing");
    for(unsigned source=0;source<sources.size();++source){
        impulse({sources[source],layout.sourceDelays[source],layout.busDelays[0],11,13,7},204);
        impulse({sources[source],layout.sourceDelays[source],17,19,layout.busDelays[1],5,layout.limiterDelays[1],11,13,7},204);
        impulse({sources[source],layout.sourceDelays[source],23,layout.busDelays[2],9,layout.limiterDelays[2],11,13,7},204);
        impulse({sources[source],layout.sourceDelays[source],layout.busDelays[3],layout.limiterDelays[3],11,13,7},204);
    }
    // Live-monitor inputs enter at the source budget, with no instrument delay.
    impulse({128,layout.busDelays[0],11,13,7},204);
    impulse({128,17,19,layout.busDelays[1],5,layout.limiterDelays[1],11,13,7},204);
    impulse({128,23,layout.busDelays[2],9,layout.limiterDelays[2],11,13,7},204);
    impulse({128,layout.busDelays[3],layout.limiterDelays[3],11,13,7},204);
    const std::array<LatencyBus,1> empty{{{}}};
    const auto zero=planLatency({},empty);check(!zero.total && zero.busDelays[0]==0,"Empty graph acquired latency");
    const std::array<LatencyBus,1> disabled{{{{0,17,0},0}}};
    check(planLatency(sources,disabled).effectInputs[0]==std::vector<std::uint32_t>{128,128,145},"Disabled slots lost their automation indices");
    auto changedSources=sources;changedSources[1]=96;
    auto changed=planLatency(changedSources,buses);
    check(changed.total==204 && changed.sourceDelays[1]==32 && layout.sourceDelays[1]==64,"Source replanning mutated the old layout");
    auto changedBuses=buses;changedBuses[1].effects[0]=64;
    changed=planLatency(sources,changedBuses);
    check(changed.insertBudget==83 && changed.total==251 && changed.effectInputs[0][0]==220 && changed.effectInputs[1][1]==192 && changed.eqInputs[1]==211,"Effect replanning missed an upstream dependency");
    const std::array<std::uint32_t,1> limit{480000};check(planLatency(limit,empty).total==480000,"Valid maximum rejected");
    rejects([&]{planLatency(std::array<std::uint32_t,1>{std::numeric_limits<std::uint32_t>::max()},empty);});
    rejects([&]{planLatency({},std::array<LatencyBus,1>{{{{480001},0}}});});
    rejects([&]{planLatency({},std::array<LatencyBus,1>{{{{},480001}}});});
    rejects([&]{planLatency({},std::array<LatencyBus,1>{{{{480000,1},0}}});});
    rejects([&]{planLatency(limit,std::array<LatencyBus,1>{{{{1},0}}});});
    rejects([&]{planLatency({},std::span<const LatencyBus>{});});
    rejects([&]{planLatency(std::array<std::uint32_t,33>{},empty);});
    rejects([&]{planLatency({},std::array<LatencyBus,34>{});});
    rejects([&]{planLatency({},std::array<LatencyBus,1>{{{std::vector<std::uint32_t>(9),0}}});});
    std::cout<<"PASS realtime allocation probe: latency batch accept/reject and concurrent spatial processing C++ new/delete=0\n";
    std::cout<<"PASS dynamic delay: "<<dynamicSamples<<" stereo sample values checked against absolute-time oracle\n";
    std::cout<<"PASS latency layout: 16 stereo impulse paths, automation prefixes, immutable replanning and graph limits\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
