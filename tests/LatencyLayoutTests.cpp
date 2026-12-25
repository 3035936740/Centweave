// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "mixer/LatencyLayout.h"
#include "mixer/LatencyDelay.h"
#include "mixer/PluginBypass.h"
#include "mixer/BusEffects.h"
#include "engine/AudioEngine.h"
#include "engine/DirectSourceRender.h"
#include <chrono>
#include <string_view>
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
static void directSourceHandoff(){
    static_assert(DirectSourceRender::overlapFrames(3,2,64,4096,4160)==256);
    static_assert(!DirectSourceRender::overlapFrames(2,2,0,8192,8192));
    static_assert(!DirectSourceRender::overlapFrames(3,1,0,8192,8192));
    static_assert(!DirectSourceRender::overlapFrames(3,2,256,8192,8448));
    static_assert(!DirectSourceRender::overlapFrames(3,2,0,4095,4095));
    static_assert(!DirectSourceRender::overlapFrames(3,2,0,8192,479999));
    struct Source final:IInstrument {
        std::atomic<unsigned> calls{0};
        bool fail=false;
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
}
// Exercise the same microtonal CLAP receiver, channel automation and insert
// graph with and without parallel rendering. Sub-64-frame blocks take the
// serial path, with exactly the same compensation and plugin parameters.
static void directSourceGraph(const std::filesystem::path &host,const std::array<std::filesystem::path,2> &plugins){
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
    doc.automation.resize(1);
    check(reference==render(false,true,true),"Isolated export changed the dry instrument");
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
    doc.mixer[2].effects[1].inputRoutes.push_back({1,1,false});
    const auto sidechain=render(false,false,false,false);
    check(sidechain!=combined && sidechain==render(true,false,false,false),
          "Local insert controls shifted an auxiliary input");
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
    check(render(false,true,true)==render(true,true,true),"Isolated mixed graph changed with block size");
    doc.loopRange=true;
    check(render(false)==render(true),"Looped built-in controls lost their delayed clock");
    doc.loopRange=false;
    for(auto &bus:doc.mixer)bus.effects.clear();
    std::erase_if(doc.automation,[](const auto &lane){return lane.parameter.starts_with("plugin:");});
    check(render(false)==render(true),"Instrument-only plugin graph changed built-in automation");
}
static void pluginBypassGraphs(const std::filesystem::path &host,const std::array<std::filesystem::path,2> &plugins,const std::filesystem::path &root){
    std::filesystem::create_directories(root);const auto sample=root/"bypass-input.wav";
    SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *file=sf_open(sample.string().c_str(),SFM_WRITE,&info);check(file,"Cannot write bypass sample fixture");
    std::vector<float> waveform(32768*2);for(unsigned frame=0;frame<32768;++frame)for(unsigned side=0;side<2;++side)waveform[2*frame+side]=inputAt(frame,side)*.03f;
    const auto written=sf_writef_float(file,waveform.data(),32768);const auto closed=sf_close(file);check(written==32768 && !closed,"Bypass sample fixture incomplete");
    compressorDetectorGraph(sample);
    modulatedBridgeGraphs(host,sample);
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
        auto run=[&](unsigned frames){unsigned partition=0;constexpr unsigned blocks[]{1,73,256,17};while(frames){const auto n=std::min(frames,blocks[partition++%4]);std::array<float,512> a{},b{};
            for(unsigned i=0;i<n;++i)for(unsigned side=0;side<2;++side)a[2*i+side]=b[2*i+side]=inputAt(frame+i,side)*.8f;
            probe::Allocations trace;probe::enter(&trace);actual.limit(a.data(),int(n));probe::leave();continuous.limit(b.data(),int(n));
            check(!trace.allocations.load() && !trace.deallocations.load(),"Prepared limiter bypass allocated/deleted C++ objects");
            for(unsigned i=0;i<n;++i){const auto alpha=fading?std::min(1.,double(frame+i-changed+1)/64):1.;current=prior+(target-prior)*alpha;
                for(unsigned side=0;side<2;++side){const double dry=frame+i>=latency?inputAt(frame+i-latency,side)*.8f:0.;const auto expected=dry*(1-current)+b[2*i+side]*current;
                    check(std::isfinite(a[2*i+side]) && std::abs(double(a[2*i+side])-expected)<2e-6,"Limiter bypass lost configured delay, continuous envelope or wet fade");difference=std::max(difference,std::abs(double(a[2*i+side])-b[2*i+side]));}
            }frame+=n;frames-=n;check(actual.hasPreparedLimiter() && actual.latencyFrames()==latency,"Limiter bypass released DSP or changed PDC");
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
int main(int argc,char **argv){try{
    splitSourceHistory();
    directSourceHandoff();
    restartBypassKeepsWetPrefix();
    if(argc==5)pluginBypassGraphs(std::filesystem::absolute(pathFromUtf8(argv[1])),{std::filesystem::absolute(pathFromUtf8(argv[2])),std::filesystem::absolute(pathFromUtf8(argv[3]))},std::filesystem::absolute(pathFromUtf8(argv[4])));
    liveLimiterBypass();
    liveReverbBypass();
    configuredLimiterDelay();
    liveLimiterLookahead();
    limiterPreparationFailures();
    concurrentSpatialUpdates();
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
