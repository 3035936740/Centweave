// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include "analysis/PluginPitchTest.h"
#include "platform/MiniaudioBackend.h"
#include "core/PluginFormat.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

namespace cw::probe {
using ProbeClock=std::chrono::steady_clock;
// The actual device supplies the callback and frame boundaries. Measure
// after processing and silence only the endpoint, never the user's mixer.
struct PitchObserver final : AudioCallbackObserver {
    std::atomic<std::uint64_t> frames{0};
    ProbeClock::time_point begin{};
    Allocations memory;
    std::vector<double> times;
    // Optional in-memory measurement, written only by the device callback.
    std::vector<float> calibration;
    std::uint64_t firstSignal=UINT64_MAX,warmup=0,end=0;
    unsigned minFrames=UINT32_MAX,maxFrames=0,late=0,quiet=0,nonFinite=0;
    double rate=0,firstUs=0,startupWorstUs=0;
    unsigned startupLate=0;
    float peak=0;
    bool measure=false;
    void enter() noexcept override {
        const auto pos=frames.load(std::memory_order_relaxed);
        measure=pos>=warmup && pos<end;
        if(measure)probe::enter(&memory);
        begin=ProbeClock::now();
    }
    void leave(float *stereo,std::uint32_t n) noexcept override {
        const auto elapsed=std::chrono::duration<double,std::micro>(ProbeClock::now()-begin).count();
        if(measure)probe::leave();
        const auto pos=frames.load(std::memory_order_relaxed);
        float level=0;
        if(2*pos<calibration.size())
            std::copy_n(stereo,std::min<std::size_t>(2*n,calibration.size()-2*pos),calibration.data()+2*pos);
        for(unsigned i=0;i<n*2;++i){
            const float x=std::abs(stereo[i]);
            if(!std::isfinite(x))++nonFinite;
            if(x>1.e-6f && firstSignal==UINT64_MAX)firstSignal=pos+i/2;
            level=std::max(level,x);
            stereo[i]=0;
        }
        if(pos<warmup){
            if(!pos)firstUs=elapsed;
            startupWorstUs=std::max(startupWorstUs,elapsed);
            if(elapsed*rate>1.e6*n)++startupLate;
        }
        if(measure){
            if(times.size()<times.capacity())times.push_back(elapsed);
            minFrames=std::min(n,minFrames);maxFrames=std::max(n,maxFrames);
            peak=std::max(peak,level);
            if(level<1.e-7f)++quiet;
            if(elapsed*rate>1.e6*n)++late;
        }
        frames.store(pos+n,std::memory_order_release);
    }
};
inline std::uint64_t workingSet(){
    PROCESS_MEMORY_COUNTERS m{};
    if(!K32GetProcessMemoryInfo(GetCurrentProcess(),&m,sizeof(m)))return 0;
    return m.WorkingSetSize;
}
inline int benchPitch(const char *workerPath,const char *modulePath,std::string_view route,
                      unsigned capacity,unsigned voices,unsigned seconds,bool isolated,bool triad=false){
    if(!capacity || capacity>HostPitchConfig::maxRealtimeVoices || !voices || voices>128 || !seconds || seconds>300)
        throw std::runtime_error("Invalid load");
    const auto path=std::filesystem::absolute(modulePath);
    const auto worker=isolated ? std::filesystem::absolute(workerPath):std::filesystem::path{};
    auto d=demoDocument();
    auto &channel=d.channels.at(0);
    channel.kind=pluginFileKind(path);channel.asset=path.string();channel.pluginState={};
    if(route!="native"){
        if(route!="time" && route!="resample")throw std::runtime_error("Unknown pitch mode");
        channel.pluginState=pluginStateWithHostPitch({},
            HostPitchConfig{route=="time"?HostPitchMode::KeepTime:HostPitchMode::Resample,capacity});
    }
    d.patterns[0].notes.clear();
    auto engine=std::make_unique<AudioEngine>();
    PitchObserver meter;
    MiniaudioBackend device(*engine,{"",48000,256});
    const auto rate=device.sampleRate();
    if(triad){
        if(voices!=3 || capacity<3 || seconds<6 || rate!=pitchTest::sampleRate)
            throw std::runtime_error("The triad check requires 3 voices, 48 kHz and at least 6 seconds");
        meter.calibration.resize(12*pitchTest::sampleRate);
    }
    meter.rate=rate;
    meter.warmup=std::uint64_t(rate);
    meter.end=meter.warmup+std::uint64_t(rate*seconds);
    meter.times.reserve(std::size_t(rate*seconds/16)+64);
    device.attachObserver(&meter);
    const auto rss=workingSet();
    engine->setAuditionOnly(true);
    engine->prepare(d,path.parent_path(),rate,false,worker,device.pluginBridgeFrames());
    auto *source=engine->instrument(0);
    if(!source || activeHostPitch(*source)!=pluginHostPitch(channel.pluginState))
        throw std::runtime_error("Unexpected live receiver");
    const auto ready=workingSet();
    // The triad check moves just the middle of three held keys. The load
    // check keeps its original closely-spaced unison for comparable timing.
    const double root=standardHz(60);
    const std::array<double,3> hz{root,root*1.25,root*1.5};
    for(unsigned i=1;i<=voices;++i)
        if(!engine->previewNote(i,0,triad?hz[i-1]:440+.05*i,.6,true))throw std::runtime_error("Preview queue rejected note");
    device.start();
    const auto timeout=ProbeClock::now()+std::chrono::seconds(seconds+15);
    std::uint64_t next=triad?2*meter.warmup:meter.warmup;
    unsigned updates=0;
    while(meter.frames.load()<meter.end && ProbeClock::now()<timeout){
        engine->mainThreadTick();
        if(meter.frames.load()>=next){
            ++updates;
            const double target=triad && updates<=2 ? hz[1]*std::exp2((updates==1?35.:-35.)/1200.)
                : (triad?hz[1]:440.)+2*std::sin(updates*.17);
            if(!engine->previewPitch(triad?2:voices,0,target))
                throw std::runtime_error("Preview queue rejected pitch");
            next+=triad && updates<=2?2*meter.warmup:std::uint64_t(rate/20);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    for(unsigned i=1;i<=voices;++i)
        if(!engine->previewNote(i,0,440.,0,false))throw std::runtime_error("Preview queue rejected note-off");
    const auto release=meter.frames.load()+std::uint64_t(.4*rate);
    while(meter.frames.load()<release && ProbeClock::now()<timeout){
        engine->mainThreadTick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if(!device.stop() || meter.times.empty() || meter.frames.load()<meter.end)
        throw std::runtime_error("Device stream did not complete");
    const auto stats=hostPitchStats(*source);
    const auto error=engine->takePluginProcessingError();
    const auto disrupted=device.deviceEvents().streamDisrupted();
    std::sort(meter.times.begin(),meter.times.end());
    auto percentile=[&](double p){return meter.times[std::size_t(p*(meter.times.size()-1))];};
    bool fail=error || disrupted || engine->droppedPreviewEvents() || !meter.peak || meter.quiet || meter.late ||
        meter.nonFinite || stats.rejected || stats.faults || (route!="native" &&
        (stats.starts!=voices || stats.peak!=std::min(voices,capacity) || stats.stolen!=voices-std::min(voices,capacity)));
    nlohmann::json result={{"mode",route},{"device",device.name()},{"isolated",isolated},{"plugin",path.filename().string()},
        {"sampleRate",rate},{"deviceRate",device.nativeSampleRate()},{"period",device.period()},
        {"minFrames",meter.minFrames},{"maxFrames",meter.maxFrames},{"seconds",seconds},{"callbacks",meter.times.size()},
        {"polyphony",voices},{"capacity",stats.capacity},{"starts",stats.starts},{"peakVoices",stats.peak},
        {"stolen",stats.stolen},{"rejected",stats.rejected},{"faults",stats.faults},{"disrupted",disrupted},
        {"late",meter.late},{"quiet",meter.quiet},{"nonFinite",meter.nonFinite},{"signal",meter.peak},
        {"p50us",percentile(.50)},{"p99us",percentile(.99)},{"worstUs",meter.times.back()},
        {"firstSignal",meter.firstSignal},{"latency",source->latencyFrames()},{"bridge",device.pluginBridgeFrames()},
        {"firstUs",meter.firstUs},{"startupWorstUs",meter.startupWorstUs},{"startupLate",meter.startupLate},
        {"updates",updates},{"processingError",error},{"previewDrops",engine->droppedPreviewEvents()},
        {"allocations",meter.memory.allocations.load()},{"deallocations",meter.memory.deallocations.load()},
        {"rssDeltaMiB",(double(ready)-double(rss))/(1024*1024)},{"valid",!fail}};
    if(error)result["error"]=engine->processingErrorReason();
    if(triad){
        constexpr auto layout=pitchTest::probeLayout(pitchTest::ProbeWindow::Sustain);
        std::array<double,3> initial{};
        for(unsigned stage=0;stage<3;++stage){
            SampleAsset snapshot;
            snapshot.sampleRate=rate;
            auto begin=meter.calibration.begin()+2*(stage*2*pitchTest::sampleRate+pitchTest::sampleRate/3);
            snapshot.stereo.assign(begin,begin+2*(layout.fft+2*layout.hop));
            std::array<pitchTest::Reading,3> readings{};
            for(unsigned k=0;k<3;++k)readings[k].targetHz=hz[k];
            if(stage)readings[1].targetHz*=std::exp2((stage==1?35.:-35.)/1200.);
            pitchTest::measure(snapshot,readings,{true,true,true});
            for(unsigned k=0;k<3;++k){
                const auto &reading=readings[k];
                const bool valid=reading.status==pitchTest::Reading::Status::Measured;
                nlohmann::json row={{"stage",stage},{"key",k},{"targetHz",reading.targetHz},{"measured",valid}};
                if(valid){
                    row["measuredHz"]=reading.measuredHz;
                    row["cents"]=reading.cents();
                    if(!stage)initial[k]=reading.cents();
                    if(!(std::abs(reading.cents())<=1.75) || (k!=1 && std::abs(reading.cents()-initial[k])>.5))fail=true;
                }else fail=true;
                result["triad"].push_back(std::move(row));
            }
        }
        result["valid"]=!fail;
    }
    if(const auto info=isolatedDiagnostics(*source)){
        result["worker"]={{"submitted",info->submitted},{"completed",info->completed},
            {"maxRoundTripNs",info->maxRoundTripNs},{"maxQueueNs",info->maxQueueNs},
            {"failureClock",info->failureClock},{"failureDue",info->failureDue},
            {"failureQueued",info->failureQueued},{"failureRoundTripNs",info->failureRoundTripNs},
            {"bridgeFrames",info->bridgeFrames},{"failure",info->failure}};
    }
    std::cout<<result.dump()<<std::endl;
    engine->stopProcessing();
    return fail?1:0;
}
} // namespace cw::probe
