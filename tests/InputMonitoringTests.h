// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioInputBridge.h"
#include "PlaybackCursorEngineTestAccess.h"
#include <chrono>
#include <limits>
#include <thread>
inline void inputMonitoringTests(const std::filesystem::path &sine,const std::filesystem::path &out,const std::filesystem::path &plugin){
    auto document=[&]{auto d=demoDocument();for(auto &p:d.patterns)p.notes.clear();d.channels[0].asset=pathToUtf8(sine);d.masterGain=1;return d;};
    test("Input monitor follows Mixer routing, gain, mute and solo; dry recording is unchanged",[&]{
        auto d=document();AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.setAuditionOnly(true);engine.setInputMonitor(true,2,-6);
        const auto wav=out/("duplex-dry-"+newId()+".wav");AudioRecorder recorder(wav,48000,1,8000,8192);
        AudioInputBridge bridge(engine,48000,1);bridge.attachRecorder(&recorder);
        std::array<float,513> input{};for(unsigned i=0;i<input.size();++i)input[i]=float(i-256.)/2048.f;
        std::array<float,1026> output{};bridge.process(input.data(),output.data(),513);
        const double gain=std::pow(10.,-6./20);
        for(unsigned i=0;i<input.size();++i){near(output[2*i],input[i]*gain,1e-7,"Mono monitor gain");near(output[2*i+1],output[2*i],0,"Mono duplicate");}
        check(engine.position()==0 && bridge.frames()==513,"Monitor changed transport");
        d.mixer[2].muted=true;engine.updateMix(d);bridge.process(input.data(),output.data(),513);check(engine.peak()==0,"Insert mute ignored");
        d.mixer[2].muted=false;d.mixer[1].solo=true;engine.updateMix(d);bridge.process(input.data(),output.data(),513);check(engine.peak()==0,"Insert solo ignored");
        engine.setInputMonitor(true,0,0);bridge.process(input.data(),output.data(),513);check(engine.peak()==0,"Direct Master bypassed insert solo");
        d.mixer[1].solo=false;d.mixer[0].muted=true;engine.updateMix(d);bridge.process(input.data(),output.data(),513);check(engine.peak()==0,"Master mute ignored");
        engine.setInputMonitor(false,0,0);bridge.process(input.data(),output.data(),513);check(engine.peak()==0,"Disabled monitor audible");
        bridge.attachRecorder(nullptr);recorder.finish();auto sample=SampleAsset::load(wav);check(recorder.frames()==513*6 && bridge.frames()==recorder.frames(),"Duplex frame counts differ");
        for(unsigned i=0;i<513*6;++i)near(sample.stereo[2*i],input[i%513],0,"Wet monitor altered dry WAV");
        engine.process(output.data(),513);check(engine.peak()==0,"Previous input leaked into regular render");
        rejects([&]{AudioInputBridge bad(engine,48000,3);});AudioInputBridge stereo(engine,48000,2);rejects([&]{stereo.attachRecorder(&recorder);});
    });
    test("Reattaching a recorder preserves dry stereo and silence across a non-power-of-two queue wrap",[&]{
        auto d=document();AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);
        engine.beginPausedInputMonitoring();AudioInputBridge bridge(engine,48000,2);
        for(unsigned take=0;take<2;++take){
            const auto wav=out/("duplex-wrap-"+newId()+".wav");
            AudioRecorder recorder(wav,48000,2,19,7);bridge.attachRecorder(&recorder);
            check(!bridge.recordingPosition() && bridge.recordingPhase()==RecordingPhase::Capturing,"Previous take leaked into restart");
            std::array<float,14> block{},output{};
            for(unsigned i=0;i<block.size();++i)block[i]=float(i+1+take)/32;
            auto drain=[&]{
                const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(recorder.queuedFrames() && std::chrono::steady_clock::now()<until)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                check(!recorder.queuedFrames(),"Recording writer stalled on wrapped block");
            };
            bridge.process(block.data(),output.data(),5);drain();
            std::vector<float> expected(block.begin(),block.begin()+10);
            block[3]=std::numeric_limits<float>::infinity();block[4]=std::numeric_limits<float>::quiet_NaN();
            bridge.process(block.data(),output.data(),7);drain();
            check(recorder.peak()==block.back(),"Peak did not include the wrapped suffix");
            block[3]=block[4]=0;
            expected.insert(expected.end(),block.begin(),block.end());
            bridge.process(nullptr,output.data(),7);expected.resize(38,0.f);
            check(bridge.recordingPhase()==RecordingPhase::Complete && recorder.paddedInputFrames()==7 &&
                  recorder.peak()==0 && !recorder.droppedFrames(),"Wrapped silence or frame accounting changed");
            bridge.attachRecorder(nullptr);recorder.finish();
            check(SampleAsset::load(wav).stereo==expected,"Wrapped stereo data or input padding changed");
        }
    });
    test("Input monitoring passes through the selected Insert EQ",[&]{
        auto d=document();d.mixer[2].eqEnabled=true;d.mixer[2].eq[1].hz=1000;d.mixer[2].eq[1].gainDb=6;
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.beginPausedInputMonitoring();engine.setInputMonitor(true,2,0);AudioInputBridge bridge(engine,48000,1);
        std::vector<float> input(8192),output(input.size()*2);for(unsigned i=0;i<input.size();++i)input[i]=float(.1*std::sin(2*std::numbers::pi*1000*i/48000));
        bridge.process(input.data(),output.data(),unsigned(input.size()));double energy=0,dry=0;
        for(unsigned i=4096;i<input.size();++i){energy+=double(output[2*i])*output[2*i];dry+=double(input[i])*input[i];}
        near(10*std::log10(energy/dry),6,.02,"Input bypassed selected EQ");
    });
    test("Stereo input remains contiguous through event, tempo and loop splits and paused monitoring",[&]{
        auto d=document();d.patterns[0].notes={{"silent",Beat::fromDouble(.002),Beat::fromDouble(.003),Pitch{PitchBinding::AbsoluteHz,431},0}};
        d.loopRange=true;d.loopStart=Beat(0);d.loopEnd=Beat::fromDouble(.017);d.tempo={{newId(),Beat(0),120,false},{newId(),Beat::fromDouble(.006),180,false}};
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.setLoop(true);engine.setInputMonitor(true,1,0);AudioInputBridge bridge(engine,48000,2);
        std::vector<float> input(3026),output(input.size());for(unsigned i=0;i<1513;++i){input[2*i]=float(i%251)/4096;input[2*i+1]=-input[2*i]*.5f;}
        bridge.process(input.data(),output.data(),1513);
        for(unsigned i=0;i<input.size();++i)near(output[i],input[i],1e-7,"Input repeated/skipped at musical split");
        auto position=engine.position();engine.beginPausedInputMonitoring();bridge.process(input.data(),output.data(),1513);check(engine.position()==position,"Paused input advanced transport");
        for(unsigned i=0;i<input.size();++i)near(output[i],input[i],1e-7,"Paused monitor lost input");
        engine.resumePausedPlayback(256);engine.setLoop(false);bridge.process(input.data(),output.data(),1513);check(engine.position()==position+1513,"Resume did not advance");
        bridge.process(nullptr,output.data(),1513);check(bridge.missingFrames()==1513 && bridge.peak()==0,"Missing input diagnostics wrong");
        check(std::all_of(output.begin(),output.end(),[](float x){return x==0;}),"Missing input reused old samples");
        input[0]=std::numeric_limits<float>::quiet_NaN();input[1]=std::numeric_limits<float>::infinity();bridge.process(input.data(),output.data(),1513);
        check(output[0]==0 && output[1]==0 && std::all_of(output.begin(),output.end(),[](float x){return std::isfinite(x);}),"Nonfinite input escaped Mixer");
        position=engine.position();
        bridge.process(input.data(),output.data(),1513,true);
        check(bridge.missingFrames()==3026 && bridge.peak()==0 && engine.position()==position+1513,
              "Disruption did not mute input while keeping the transport running");
        check(std::all_of(output.begin(),output.end(),[](float x){return x==0;}),"Disrupted input reached the Mixer");
        AudioInputBridge restarted(engine,48000,2);
        restarted.process(input.data(),output.data(),1513);
        check(restarted.missingFrames()==0 && restarted.peak()>0 && output[4]==input[4],
              "Restarting a healthy input did not restore monitoring");
    });
    test("Input monitoring continues through count-in boundary without changing dry capture",[&]{
        auto d=document();d.bpm=1000;AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.setInputMonitor(true,1,0);engine.beginCountIn(1,1,64);
        CountIn click;click.prepare(48000,1,1000,1,64);const auto count=click.remaining();check(count>0 && count<1024,"Count-in fixture length");
        const auto wav=out/("preroll-dry-"+newId()+".wav");AudioRecorder recorder(wav,48000,1,2048,4096);AudioInputBridge bridge(engine,48000,1);bridge.attachRecorder(&recorder);
        std::vector<float> input(1024),output(2048);for(unsigned i=0;i<input.size();++i)input[i]=float(i)/8192;
        PlaybackCursorEngineTestAccess::setInputOnlyWithoutReset(engine);bridge.attachRecorder(nullptr);bridge.process(input.data(),output.data(),17);
        check(engine.countInRemaining()==count && engine.position()==0,"Paused monitoring consumed preroll");
        PlaybackCursorEngineTestAccess::setInputOnlyWithoutReset(engine,false);bridge.attachRecorder(&recorder);
        bridge.process(input.data(),output.data(),1024);bridge.attachRecorder(nullptr);recorder.finish();
        check(engine.position()==1024-count && engine.countInRemaining()==0,"Count-in transport split wrong");
        for(unsigned i=0;i<input.size();++i){const float expected=input[i]+(i<count?click.sample():0);near(output[2*i],expected,1e-7,"Preroll input offset or click wrong");}
        const auto sample=SampleAsset::load(wav);for(unsigned i=0;i<input.size();++i)near(sample.stereo[2*i],input[i],0,"Count-in click recorded into dry WAV");
    });
    test("Input monitor shares source and Mixer latency compensation on every route",[&]{
        auto d=document();d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(plugin);
        d.mixer[1].limiterEnabled=true;d.mixer[1].limiterLookaheadMs=2;
        d.mixer[0].limiterEnabled=true;d.mixer[0].limiterLookaheadMs=3;
        for(int route:{0,1,2}){
            AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.beginPausedInputMonitoring();engine.setInputMonitor(true,route,0);AudioInputBridge bridge(engine,48000,1);
            const auto latency=engine.latencyFrames();check(latency==64+96+144,"Input fixture source/Mixer latency changed");
            std::vector<float> input(latency+200),output(input.size()*2);input[0]=.1f;bridge.process(input.data(),output.data(),unsigned(input.size()));
            for(unsigned i=0;i<input.size();++i)near(output[2*i],i==latency?.1:0,1e-6,"Input impulse/PDC mismatch");
        }
    });
}
