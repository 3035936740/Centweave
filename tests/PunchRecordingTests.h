// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/RecordingAlignment.h"
inline void punchRecordingTests(const std::filesystem::path &out){
    test("Punch planning maps tempo-integrated boundaries and signed latency to callback frames",[]{
        auto d=demoDocument();
        for(const auto advance:{-137,0,185}){const auto plan=compilePunchRecording(d,48000,48000,4,6,advance,100000);
            check(plan.window.first==std::uint64_t(48000+advance) && plan.window.last==std::uint64_t(96000+advance) && plan.frames==48000,"Punch latency/window mapping wrong");near(plan.beat,4,1e-12,"Punch placement shifted twice");}
        const auto inside=compilePunchRecording(d,48000,120000,4,6,137,100000);check(inside.window.first==0 && inside.window.last==24137,"Start inside Punch range failed");near(TempoMap(d).secondsAt(inside.beat),119863./48000,1e-12,"Available input origin wrong");
        d.tempo={{newId(),Beat(0),120,true},{newId(),Beat(8),240,false}};const TempoMap tempo(d);const auto plan=compilePunchRecording(d,44100,1000,1.5,3.25,185,200000);
        const auto first=std::llround(tempo.secondsAt(1.5)*44100),last=std::llround(tempo.secondsAt(3.25)*44100);
        check(plan.window.first==std::uint64_t(first-1000+185) && plan.frames==std::uint64_t(last-first),"Gradual BPM Punch mapping wrong");near(tempo.secondsAt(plan.beat),double(first)/44100,1e-10,"Gradual BPM Punch placement wrong");
    });
    test("Punch plans reject empty, expired, excessive and nonfinite ranges",[]{
        auto d=demoDocument();
        rejects([&]{compilePunchRecording(d,48000,0,4,4,0,100000);});rejects([&]{compilePunchRecording(d,48000,200000,4,6,0,100000);});
        rejects([&]{compilePunchRecording(d,48000,0,-1,4,0,100000);});rejects([&]{compilePunchRecording(d,48000,0,0,4,0,100);});
        rejects([&]{compilePunchRecording(d,48000,0,2000,2001,0,100000);});rejects([&]{compilePunchRecording(d,48000,0,0,std::numeric_limits<double>::quiet_NaN(),0,100000);});
        rejects([&]{compilePunchRecording(d,48000,0,0,4,48000*61,100000);});rejects([&]{compilePunchRecording(d,48000,0,0,4,0,0);});
    });
    test("Punch gate slices stereo input across arbitrary callback blocks and stops exactly",[&]{
        AudioEngine engine;AudioInputBridge bridge(engine,48000,2);const auto wav=out/("punch-stereo-"+newId()+".wav");AudioRecorder recorder(wav,48000,2,4096,4096);
        bridge.attachRecorder(&recorder,{37,2003});std::uint32_t frame=0;unsigned block=0;constexpr unsigned sizes[]{17,111,256,64,192};
        while(frame<2400){const auto count=std::min(sizes[block++%5],2400-frame);std::vector<float> input(count*2),output(count*2);
            for(unsigned i=0;i<count;++i){input[i*2]=float(frame+i)/4096;input[i*2+1]=-input[i*2];}bridge.process(input.data(),output.data(),count);frame+=count;
            if(frame<37)check(bridge.recordingPhase()==RecordingPhase::Waiting && !recorder.frames(),"Punch wrote pre-roll input");
        }
        check(!recorder.accepting() && recorder.frames()==1966 && bridge.recordingPhase()==RecordingPhase::Complete && bridge.recordingPosition()==2400,"Punch completion/frame count wrong");
        recorder.finish();const auto sample=SampleAsset::load(wav);for(unsigned i=0;i<1966;++i){near(sample.stereo[i*2],float(i+37)/4096,0,"Punch left boundary sample");near(sample.stereo[i*2+1],-float(i+37)/4096,0,"Punch right boundary sample");}
        bridge.attachRecorder(nullptr);check(bridge.recordingPhase()==RecordingPhase::Idle,"Punch did not detach");
    });
    test("Punch capture preserves accompaniment and input monitoring before and after the gate",[&]{
        auto d=demoDocument();for(auto &p:d.patterns)p.notes.clear();d.channels[0].kind="sampler";d.channels[0].asset.clear();d.masterGain=1;
        AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.setInputMonitor(true,0,0);AudioInputBridge bridge(engine,48000,1);
        const auto wav=out/("punch-monitor-"+newId()+".wav");AudioRecorder recorder(wav,48000,1,1000,4096);bridge.attachRecorder(&recorder,{100,400});std::array<float,300> input{};input.fill(.125f);std::array<float,600> output{};
        bridge.process(input.data(),output.data(),100);check(!recorder.frames() && recorder.accepting(),"Half-open Punch In wrong");
        bridge.process(input.data(),output.data(),300);check(recorder.frames()==300 && !recorder.accepting(),"Half-open Punch Out wrong");
        bridge.process(input.data(),output.data(),300);check(engine.position()==700 && recorder.frames()==300,"Punch stopped accompaniment or recorded post-roll");
        for(float x:output)near(x,.125,1e-7,"Punch gate muted monitoring");recorder.finish();
    });
    test("Punch handles a whole window in one callback, missing input and cancellation before entry",[&]{
        AudioEngine engine;AudioInputBridge bridge(engine,44100,1);std::array<float,100> input{},output{};
        const auto wav=out/("punch-single-"+newId()+".wav");AudioRecorder recorder(wav,44100,1,100,1024);bridge.attachRecorder(&recorder,{10,20});std::array<float,200> stereo{};bridge.process(nullptr,stereo.data(),100);check(recorder.frames()==10 && !recorder.accepting(),"Single-block Punch wrong");recorder.finish();auto sample=SampleAsset::load(wav);check(sample.frames()==10 && std::all_of(sample.stereo.begin(),sample.stereo.end(),[](float x){return x==0;}),"Missing Punch input not silence");
        const auto cancelled=out/("punch-cancel-"+newId()+".wav");AudioRecorder armed(cancelled,44100,1,100,1024,RecordingOrigin{8,{},0,0,true});bridge.attachRecorder(&armed,{1000,1100});bridge.process(input.data(),stereo.data(),100);check(!armed.frames() && bridge.recordingPhase()==RecordingPhase::Waiting,"Armed Punch captured early");bridge.attachRecorder(nullptr);armed.finish();const auto take=readRecordingTake(recordingJournalPath(cancelled));check(take.placementSpecified && take.beat==8 && !take.confirmed,"Zero-latency Punch placement lost");acknowledgeRecording(take.journal);rejects([&]{bridge.attachRecorder(&armed,{10,10});});
    });
    test("Zero-latency Punch checkpoint recovery keeps the explicit target beat",[&]{
        const auto folder=std::filesystem::absolute(out/("punch-recovery-"+newId()));std::filesystem::create_directory(folder);const auto wav=folder/"take.wav";
        AudioRecorder recorder(wav,48000,1,100,1024,RecordingOrigin{8,{},0,0,true});std::array<float,100> input{};input.fill(.25f);recorder.push(input.data(),100);recorder.finish();
        const auto take=readRecordingTake(recordingJournalPath(wav));check(take.placementSpecified && take.compensationFrames==0 && take.beat==8,"Explicit Punch origin not tagged");const auto copy=recoverRecording(take.journal,folder/"copy.wav");check(copy.frames==100 && copy.beat==8 && copy.sourceOffsetSeconds==0,"Punch recovery target moved");
    });
}
