// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/CallbackTiming.h"
#include "plugins/PluginRenderPipeline.h"
static void callbackTimingTests(){
    test("Bridge budget converts native service periods into engine frames without silent clamping",[]{
        check(PluginRenderPipeline::latencyForDevice(256,480,48000,48000)==1280,"Native device period ignored");
        check(PluginRenderPipeline::latencyForDevice(64,240,48000,96000)==1280,"Native and engine frame units mixed");
        check(PluginRenderPipeline::latencyForDevice(1024,480,48000,48000)==2304,"Requested large callback ignored");
        check(PluginRenderPipeline::latencyForDevice(32,32,48000,48000)==512,"Minimum bridge budget changed");
        for(auto invalid:std::array<std::array<double,4>,4>{{{0,480,48000,48000},{256,0,48000,48000},{256,480,0,48000},{8192,8192,8000,384000}}}){
            bool rejected=false;try{(void)PluginRenderPipeline::latencyForDevice(unsigned(invalid[0]),unsigned(invalid[1]),invalid[2],invalid[3]);}catch(const std::invalid_argument &){rejected=true;}check(rejected,"Invalid/unbounded bridge timing accepted");
        }
    });
    test("Callback timing computes load against actual frame/rate and exposes overload without inventing driver xruns",[]{
        CallbackTiming t;t.record(480,48000,1000000,10000000);t.record(240,48000,2500000,5000000);t.record(480,48000,10000000,10000000);t.record(480,48000,20000000,12000000);auto s=t.snapshot();check(s.coherent && s.callbacks==4 && s.frames==1680 && s.overBudget==1 && s.maxNs==20000000 && s.maxIntervalNs==12000000,"Timing frame/budget counters wrong");near(s.percentile(.5),.5,1e-12,"Variable frame budget percentile");near(s.percentile(.999),2,1e-12,"Overload percentile");near(s.maxLoad,2,1e-12,"Max load");
    });
    test("Callback timing rejects invalid samples and bounds high-load histograms conservatively",[]{
        CallbackTiming t;check(t.snapshot().percentile(.5)==-1,"Empty timing looked measured");t.record(0,48000,1);t.record(1,0,1);t.record(1,std::numeric_limits<double>::quiet_NaN(),1);t.record(1,std::numeric_limits<double>::max(),UINT64_MAX);t.record(480,48000,100000000);auto s=t.snapshot();check(s.invalid==4 && s.callbacks==1 && s.percentile(.999)==10,"Invalid/overflow timing samples mishandled");check(s.percentile(-.1)==-1 && s.percentile(1.1)==-1 && s.percentile(std::numeric_limits<double>::infinity())==-1,"Invalid quantile accepted");
    });
    test("Callback timing coherent snapshots retain histogram totals during concurrent recording",[]{
        CallbackTiming t;std::atomic<bool> done{false};std::jthread writer([&]{for(unsigned i=0;i<100000;++i)t.record(256,48000,1000+i%30000);done.store(true,std::memory_order_release);});unsigned snapshots=0;while(!done.load(std::memory_order_acquire)){const auto s=t.snapshot();if(!s.coherent)continue;std::uint64_t count=0;for(auto n:s.histogram)count+=n;check(count==s.callbacks,"Coherent timing histogram torn");++snapshots;}writer.join();const auto s=t.snapshot();check(s.coherent && s.callbacks==100000 && s.frames==25600000 && !s.overBudget,"Concurrent timing samples lost");(void)snapshots;
    });
}
