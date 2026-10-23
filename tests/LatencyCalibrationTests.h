// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "LatencyFixture.h"
#include "engine/LatencyProfile.h"
#include "engine/RecordingAlignment.h"
inline void latencyCalibrationTests(const std::filesystem::path &out){
    test("Loopback calibration measures delays through the production bridge at multiple rates",[]{
        for(const auto rate:{8000u,44100u,48000u,96000u,384000u})for(unsigned delay:{0u,1u,rate/37,rate/2}){
            AudioEngine engine;AudioInputBridge bridge(engine,rate,2);LatencyCalibration probe(rate,1);bridge.attachCalibration(&probe);
            driveSyntheticLoopback(bridge,rate,delay,true,0,2,1);const auto result=probe.analyze();
            check(result.stable && result.inverted && result.frames==delay && result.confidence>.95,"Wrong loopback lag/polarity/confidence");
            check(result.delays==std::array<unsigned,3>{delay,delay,delay} && engine.position()==0 && bridge.frames()==rate*13/4,"Calibration changed music or pulse alignment");
            bridge.attachCalibration(nullptr);
        }
    });
    test("Calibration refuses silence, clipping, missing data and incomplete captures; reports drift",[&]{
        AudioEngine engine;AudioInputBridge bridge(engine,48000,1);LatencyCalibration drifting(48000);bridge.attachCalibration(&drifting);driveSyntheticLoopback(bridge,48000,311,false,20);
        const auto measured=drifting.analyze();check(!measured.stable && measured.delays==std::array<unsigned,3>{311,331,351},"Unstable latency accepted");near(measured.driftPpm,40./96000*1e6,1e-9,"Drift diagnostics");
        for(int kind=0;kind<4;++kind){LatencyCalibration invalid(8000);std::vector<float> input(26000,kind==1?1.f:0.f),output(52000);invalid.process(kind==2?nullptr:input.data(),1,output.data(),kind==3?100:26000);rejects([&]{invalid.analyze();});}
        const auto wav=out/("calibration-conflict-"+newId()+".wav");AudioRecorder recorder(wav,48000,1,128,128);rejects([&]{bridge.attachRecorder(&recorder);});bridge.attachCalibration(nullptr);bridge.attachRecorder(&recorder);rejects([&]{bridge.attachCalibration(&drifting);});bridge.attachRecorder(nullptr);recorder.finish();
    });
    test("Recording latency profiles roundtrip and bind all device and format fields",[&]{
        const auto path=out/pathFromUtf8("延迟-"+newId()+".json");LatencyProfile p{{"in","out","输入","输出",48000,2,256,480,44100,48000},137,true,true};saveLatencyProfile(path,p);auto loaded=loadLatencyProfile(path);check(loaded.device==p.device && loaded.advanceFrames==137 && loaded.measured && loaded.enabled,"Profile roundtrip");
        auto changed=p;changed.device.actualBuffer++;check(changed.device!=p.device,"Actual buffer ignored");changed=p;changed.device.input="other";check(changed.device!=p.device,"Input endpoint ignored");changed=p;changed.advanceFrames=-999999999;rejects([&]{saveLatencyProfile(path,changed);});check(loadLatencyProfile(path).advanceFrames==137,"Invalid profile overwrote previous preferences");
        auto j=nlohmann::json::parse(std::ifstream(path));j["advanceFrames"]=std::numeric_limits<std::uint64_t>::max();{std::ofstream f(path);f<<j;}rejects([&]{loadLatencyProfile(path);});
        saveLatencyProfile(path,p);j=nlohmann::json::parse(std::ifstream(path));j["version"]=2;{std::ofstream f(path);f<<j;}rejects([&]{loadLatencyProfile(path);});
    });
    test("Recording compensation uses the tempo integral and trims only before project zero",[]{
        auto d=demoDocument();d.tempo={{newId(),Beat(0),120,true},{newId(),Beat(8),240,false}};const TempoMap tempo(d);
        const auto origin=4.25;const auto zero=recordingPlacement(d,origin,48000,0);check(zero.beat==origin && zero.sourceOffsetSeconds==0,"Zero compensation changed origin");
        for(const auto offset:{-1001,137,8000}){const auto placement=recordingPlacement(d,origin,48000,offset);near(tempo.secondsAt(placement.beat),(std::floor(tempo.secondsAt(origin)*48000)-offset)/48000,1e-10,"Tempo-aware compensation wrong");check(placement.sourceOffsetSeconds==0,"Nonnegative project time trimmed WAV");}
        const auto placement=recordingPlacement(d,0,48000,137);check(placement.beat==0 && placement.sourceOffsetSeconds==137./48000,"Project-zero compensation trim wrong");rejects([&]{recordingPlacement(d,0,48000,48000*61);});
    });
    test("Compensated recording checkpoints preserve placement without modifying recovered WAV",[&]{
        const auto folder=std::filesystem::absolute(out/("compensated-"+newId()));std::filesystem::create_directory(folder);const auto wav=folder/"dry.wav";AudioRecorder recorder(wav,48000,1,2048,2048,RecordingOrigin{0,{},137./48000,137});std::array<float,1000> data{};data[137]=.25f;recorder.push(data.data(),1000);recorder.finish();
        const auto journal=recordingJournalPath(wav);const auto take=readRecordingTake(journal);check(take.compensationFrames==137 && take.sourceOffsetSeconds==137./48000,"Checkpoint lost compensation");const auto copy=recoverRecording(journal,folder/"recovered.wav");check(copy.beat==0 && copy.sourceOffsetSeconds==137./48000 && copy.frames==1000,"Recovered placement lost");auto sample=SampleAsset::load(copy.path);check(sample.stereo.size()==2000 && sample.stereo[274]==.25f,"Recovery applied destructive trim");
        auto j=nlohmann::json::parse(std::ifstream(journal));j["version"]=1;{std::ofstream f(journal);f<<j;}rejects([&]{readRecordingTake(journal);});j["version"]=2;j["compensationFrames"]=std::numeric_limits<std::uint64_t>::max();{std::ofstream f(journal);f<<j;}rejects([&]{readRecordingTake(journal);});
    });
}
