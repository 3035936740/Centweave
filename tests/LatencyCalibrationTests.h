// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "LatencyFixture.h"
#include "core/AudioLoopRecording.h"
#include "engine/LatencyProfile.h"
#include "engine/CallbackTiming.h"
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
    test("Loopback calibration routes the sweep only to the selected output",[]{
        constexpr unsigned rate=48000, delay=137;
        using Output=LatencyCalibration::Output;
        AudioEngine engine;
        for(const auto output:{Output::Left,Output::Right}){
            AudioInputBridge bridge(engine,rate,2);
            const unsigned input=output==Output::Left?0u:1u;
            LatencyCalibration probe(rate,input,LatencyCalibration::Mode::Latency,output);
            bridge.attachCalibration(&probe);
            driveSyntheticLoopback(bridge,rate,delay,false,0,2,input,LatencyCalibration::Mode::Latency,output);
            const auto result=probe.analyze();
            check(result.stable && result.frames==delay,"Output routing changed the measured delay");
            bridge.attachCalibration(nullptr);
        }
    });
    test("Calibration refuses silence, clipping, missing data and incomplete captures; reports drift",[&]{
        AudioEngine engine;AudioInputBridge bridge(engine,48000,1);LatencyCalibration drifting(48000);bridge.attachCalibration(&drifting);driveSyntheticLoopback(bridge,48000,311,false,20);
        const auto measured=drifting.analyze();check(!measured.stable && measured.delays==std::array<unsigned,3>{311,331,351},"Unstable latency accepted");near(measured.driftPpm,40./96000*1e6,1e-9,"Drift diagnostics");
        for(int kind=0;kind<4;++kind){LatencyCalibration invalid(8000);std::vector<float> input(26000,kind==1?1.f:0.f),output(52000);invalid.process(kind==2?nullptr:input.data(),1,output.data(),kind==3?100:26000);rejects([&]{invalid.analyze();});}
        for (const int fault : {0,1,2}) {
            LatencyCalibration broken(48000);
            bridge.attachCalibration(&broken);
            std::vector<float> samples(12008), playback(samples.size()*2,1.f);
            if (fault==1) samples.back()=std::numeric_limits<float>::quiet_NaN();
            if (fault==2) samples.back()=.99f;
            bridge.process(fault ? samples.data() : nullptr,playback.data(),unsigned(samples.size()));
            const auto *error=broken.captureError();
            const std::string_view expected=fault==2 ? "Latency input clipped; lower the input level" :
                                                       "Latency capture has missing or invalid input";
            check(error && error==expected && !broken.done() &&
                  std::all_of(playback.begin(),playback.end(),[](float x){return x==0.f;}),
                  "Bad input did not stop and silence the measurement immediately");
            samples.back()=0;
            bridge.process(samples.data(),playback.data(),unsigned(samples.size()));
            check(!broken.done() && std::all_of(playback.begin(),playback.end(),[](float x){return x==0.f;}),
                  "A later valid block restarted a broken measurement");
            rejects([&]{broken.analyze();});
            bridge.attachCalibration(nullptr);
        }
        bridge.attachCalibration(&drifting);
        const auto wav=out/("calibration-conflict-"+newId()+".wav");AudioRecorder recorder(wav,48000,1,128,128);rejects([&]{bridge.attachRecorder(&recorder);});bridge.attachCalibration(nullptr);bridge.attachRecorder(&recorder);rejects([&]{bridge.attachCalibration(&drifting);});bridge.attachRecorder(nullptr);recorder.finish();
    });
    test("Extended calibration measures signed drift across 30 seconds",[]{
        constexpr auto mode=LatencyCalibration::Mode::Drift;
        AudioEngine engine;
        for(const int drift:{-1,1}){
            constexpr unsigned rate=96000;
            AudioInputBridge bridge(engine,rate,1);
            LatencyCalibration probe(rate,0,mode);
            bridge.attachCalibration(&probe);
            check(!probe.done() && probe.progress()==0 && probe.totalFrames()==rate*125/4,
                  "Extended calibration capture duration");
            driveSyntheticLoopback(bridge,rate,311,false,drift,1,0,mode);
            const auto result=probe.analyze();
            check(probe.done() && probe.progress()==1 && result.driftSpanFrames==30*rate &&
                  result.delays==std::array<unsigned,3>{311,unsigned(311+15*drift),unsigned(311+30*drift)} &&
                  result.frames==unsigned(311+15*drift) && result.jitterFrames==30 &&
                  result.confidence>.95 && result.stable && engine.position()==0,
                  "Extended calibration lost a pulse, lag or output isolation");
            near(result.driftPpm,drift*1e6/rate,1e-9,"Extended clock drift");
            bridge.attachCalibration(nullptr);
        }
    });
    test("Wired loopback pulse spacing preserves exact drift and channel selection",[]{
        using Mode=LatencyCalibration::Mode;
        using Output=LatencyCalibration::Output;
        constexpr unsigned rate=48000,spacing=2;
        AudioEngine engine;
        AudioInputBridge bridge(engine,rate,2);
        LatencyCalibration probe(rate,1,Mode::Drift,Output::Right,spacing);
        bridge.attachCalibration(&probe);
        driveSyntheticLoopback(bridge,rate,311,false,1,2,1,Mode::Drift,Output::Right,spacing);
        const auto result=probe.analyze();
        check(result.stable && result.delays==std::array<unsigned,3>{311,313,315} &&
              result.driftSpanFrames==4*rate && probe.totalFrames()==21*rate/4,
              "Custom pulse spacing changed the capture window or measured delay");
        near(result.driftPpm,1e6/rate,1e-9,"Custom pulse spacing drift");
        bridge.attachCalibration(nullptr);
        rejects([]{LatencyCalibration bad(rate,0,Mode::Drift,Output::Both,0);});
        rejects([]{LatencyCalibration bad(rate,0,Mode::Drift,Output::Both,UINT32_MAX);});
    });
    test("Calibration rejects changes to a fresh device stream",[]{
        AudioDeviceEvents normal;
        normal.expectStart();
        normal.record(AudioDeviceEvent::Started);
        check(!normal.snapshot().streamDisrupted(),"Normal device start invalidated the capture");
        normal.record(AudioDeviceEvent::Stopped,true);
        check(!normal.snapshot().streamDisrupted(),"Stopping a completed capture invalidated it");
        normal.expectStart();
        normal.record(AudioDeviceEvent::Started);
        check(normal.snapshot().started==2 && !normal.streamDisrupted(),
              "Controlled restart of a prepared device invalidated calibration");
        normal.record(AudioDeviceEvent::Started);
        check(normal.streamDisrupted(),"Restart allowance accepted multiple start notifications");
        normal.expectStart();
        normal.record(AudioDeviceEvent::Started);
        check(normal.streamDisrupted(),"Controlled restart hid an earlier device interruption");

        AudioDeviceEvents failedStart;
        failedStart.record(AudioDeviceEvent::Started);
        failedStart.expectStart();
        failedStart.cancelExpectedStart();
        failedStart.record(AudioDeviceEvent::Started);
        check(failedStart.streamDisrupted(),"Failed start left an allowance for a later unsolicited restart");

        for(const auto event:{AudioDeviceEvent::Started,AudioDeviceEvent::Stopped,
                             AudioDeviceEvent::Rerouted,AudioDeviceEvent::InterruptionBegan,
                             AudioDeviceEvent::InterruptionEnded,AudioDeviceEvent::CaptureDiscontinuity}){
            AudioDeviceEvents interrupted;
            interrupted.record(AudioDeviceEvent::Started);
            interrupted.record(event);
            check(interrupted.snapshot().streamDisrupted(),"Device change was accepted by the capture guard");
        }
    });
    test("Duplex device interruption excludes subsequent blocks from capture",[&]{
        AudioEngine engine;
        AudioInputBridge bridge(engine,48000,1);
        const auto wav=out/("interrupted-input-"+newId()+".wav");
        AudioRecorder recorder(wav,48000,1,1024,1024);
        bridge.attachRecorder(&recorder);
        std::array<float,64> input;
        std::array<float,128> output;
        input.fill(.25f);
        AudioDeviceEvents device;
        device.record(AudioDeviceEvent::Started);
        bridge.process(input.data(),output.data(),64,device.streamDisrupted());
        CapturePacketContinuity packets;
        check(!packets.observe(0,true,0).disrupted && !packets.observe(64,true,512).disrupted &&
              !packets.observe(51,false,std::nullopt).disrupted &&
              !packets.observe(19,false,std::nullopt).disrupted,
              "Unavailable timestamps should not stop a capture on their own");
        const auto missing=packets.observe(64,false,678);
        check(missing.disrupted && missing.gapFrames==32,"An unflagged WASAPI gap after timestamp errors was lost");
        device.recordCaptureDiscontinuity(missing.gapFrames);
        device.recordCaptureDiscontinuity(128);
        check(device.snapshot().captureDiscontinuities==2 && device.snapshot().captureGapFrames==32,
              "Later WASAPI discontinuity overwrote the first gap");
        packets.reset();
        check(!packets.observe(64,true,0).disrupted,"A fresh stream inherited the previous packet boundary");
        check(packets.observe(64,true,64).gapFrames==0,"A contiguous flagged packet lost its known zero gap");
        const auto badTimestamp=packets.observe(64,true,std::nullopt);
        check(badTimestamp.disrupted && !badTimestamp.gapFrames &&
              !packets.observe(64,true,256).gapFrames && !packets.observe(64,true,0).gapFrames,
              "Unavailable or backward positions manufactured a gap");
        packets.observe(64,false,UINT64_MAX-32);
        check(!packets.observe(64,true,32).gapFrames,"Overflowed packet boundary manufactured a gap");
        const auto rewind=packets.observe(64,false,0);
        check(rewind.disrupted && !rewind.gapFrames,"Unflagged position rewind manufactured a gap or passed");
        check(!packets.observe(71,false,std::nullopt).disrupted &&
              !packets.observe(23,false,std::nullopt).disrupted &&
              !packets.observe(64,false,158).disrupted &&
              !packets.observe(64,false,222).disrupted,
              "A contiguous WASAPI timestamp outage interrupted valid audio");
        check(!packets.observe(64,false,std::nullopt).disrupted,"A missing timestamp interrupted capture");
        const auto rewindAfterOutage=packets.observe(64,false,300);
        check(rewindAfterOutage.disrupted && !rewindAfterOutage.gapFrames,
              "A rewind after a timestamp outage passed or manufactured a gap");
        packets.reset();
        check(!packets.observe(64,false,std::nullopt).disrupted &&
              !packets.observe(64,false,1024).disrupted,
              "A stream without an initial timestamp manufactured a baseline");
        input.fill(-.5f);
        for(unsigned i=0;i<2;++i)bridge.process(input.data(),output.data(),64,device.streamDisrupted());
        check(recorder.frames()==64 && !recorder.accepting() && bridge.peak()==0 &&
              bridge.recordingPhase()==RecordingPhase::Failed &&
              std::all_of(output.begin(),output.end(),[](float value){return value==0;}),
              "A disrupted device appended input or played audio in a capture");
        bridge.attachRecorder(nullptr);
        recorder.finish();
        const auto take=SampleAsset::load(wav);
        check(take.frames()==64 && std::all_of(take.stereo.begin(),take.stereo.end(),[](float value){return value==.25f;}),
              "Previously captured PCM changed after interruption");

        LatencyCalibration probe(48000);
        bridge.attachCalibration(&probe);
        bridge.process(input.data(),output.data(),64,device.streamDisrupted());
        check(probe.progress()==0 && std::all_of(output.begin(),output.end(),[](float value){return value==0;}),
              "Disrupted device advanced calibration or played a sweep");
        bridge.attachCalibration(nullptr);
    });
    test("Recording latency profiles roundtrip and bind all device and format fields",[&]{
        const auto path=out/pathFromUtf8("延迟-"+newId()+".json");LatencyProfile p{{"in","out","输入","输出",48000,2,256,480,44100,48000},137,true,true};LatencyProfiles profiles;saveLatencyProfile(path,profiles,p);auto loaded=loadLatencyProfiles(path).at(0);check(loaded.device==p.device && loaded.advanceFrames==137 && loaded.measured && loaded.enabled,"Profile roundtrip");
        auto changed=p;changed.device.actualBuffer++;check(changed.device!=p.device,"Actual buffer ignored");changed=p;changed.device.input="other";check(changed.device!=p.device,"Input endpoint ignored");changed=p;changed.advanceFrames=-999999999;rejects([&]{saveLatencyProfile(path,profiles,changed);});check(loadLatencyProfiles(path).at(0).advanceFrames==137,"Invalid profile overwrote previous preferences");
        auto renamed=p.device;
        renamed.inputName="Renamed input";
        renamed.outputName="Renamed output";
        check(renamed!=p.device && renamed.matchesConfiguration(p.device),
              "Renaming stable endpoints invalidated recording compensation");
        for (auto field : {&LatencyDeviceKey::input, &LatencyDeviceKey::output}) {
            auto different=renamed;
            different.*field="other endpoint";
            check(!different.matchesConfiguration(p.device), "A different endpoint matched the profile");
        }
        for (auto field : {&LatencyDeviceKey::rate, &LatencyDeviceKey::channels,
                           &LatencyDeviceKey::requestedBuffer, &LatencyDeviceKey::actualBuffer,
                           &LatencyDeviceKey::inputRate, &LatencyDeviceKey::outputRate}) {
            auto different=renamed;
            ++(different.*field);
            check(!different.matchesConfiguration(p.device), "A different audio format matched the profile");
        }
        auto j=nlohmann::json::parse(std::ifstream(path));
        auto legacy=j["profiles"].at(0);
        legacy["version"]=1;
        {std::ofstream f(path);f<<legacy;}
        profiles=loadLatencyProfiles(path);
        check(profiles.size()==1 && profiles[0].advanceFrames==137,"Legacy profile did not load");
        auto second=p;
        second.device.output="other output";
        second.advanceFrames=-23;
        second.measured=false;
        auto stale=profiles;
        saveLatencyProfile(path,profiles,second);
        p.device=renamed;
        p.advanceFrames=138;
        saveLatencyProfile(path,stale,p);
        check(stale.size()==2,"A stale window erased another configuration");
        auto staleToggle=profiles;
        setLatencyProfileEnabled(path,staleToggle,renamed,false);
        check(staleToggle.size()==2,"Disabling one profile erased another configuration");
        profiles=loadLatencyProfiles(path);
        const auto *firstMatch=findLatencyProfile(profiles,renamed);
        const auto *secondMatch=findLatencyProfile(profiles,second.device);
        check(profiles.size()==2 && firstMatch && firstMatch->advanceFrames==138 && !firstMatch->enabled &&
              secondMatch && secondMatch->advanceFrames==-23 && secondMatch->enabled,
              "Saving or disabling one configuration changed another profile");
        j=nlohmann::json::parse(std::ifstream(path));
#ifdef _WIN32
        auto lockPath=path;
        lockPath+=".lock";
        auto revised=second;
        revised.advanceFrames=-31;
        {
            const auto handle=CreateFileW(lockPath.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,
                                          OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            check(handle!=INVALID_HANDLE_VALUE,"Cannot acquire real profile file lock");
            struct CloseLock { HANDLE handle; ~CloseLock(){CloseHandle(handle);} } guard{handle};
            try {
                saveLatencyProfile(path,profiles,revised);
                check(false,"Lock conflict allowed a competing save");
            } catch(const std::runtime_error &e) {
                check(std::string_view(e.what())=="Recording latency profiles are being saved in another window. Try again.",
                      "Conflicting save did not report a recoverable sharing violation");
            }
            check(nlohmann::json::parse(std::ifstream(path))==j && secondMatch->advanceFrames==-23,
                  "Lock contention changed the file or the in-memory profile");
        }
        saveLatencyProfile(path,profiles,revised);
        const auto afterRetry=loadLatencyProfiles(path);
        check(afterRetry.size()==2 && findLatencyProfile(afterRetry,second.device)->advanceFrames==-31,
              "Retry did not preserve both profiles or persist the requested change");
        j=nlohmann::json::parse(std::ifstream(path));
#endif
        j["profiles"][0]["advanceFrames"]=std::numeric_limits<std::uint64_t>::max();
        {std::ofstream f(path);f<<j;}rejects([&]{loadLatencyProfiles(path);});
        rejects([&]{saveLatencyProfile(path,profiles,p);});
        check(nlohmann::json::parse(std::ifstream(path))==j && profiles.size()==2,
              "Failed save changed the unreadable file or the in-memory state");
        j["profiles"][0]["advanceFrames"]=138;
        j["profiles"].push_back(j["profiles"].at(0));
        {std::ofstream f(path);f<<j;}rejects([&]{loadLatencyProfiles(path);});
        j["version"]=3;
        {std::ofstream f(path);f<<j;}rejects([&]{loadLatencyProfiles(path);});
    });
    test("Recording compensation uses the tempo integral and trims only before project zero",[]{
        auto d=demoDocument();d.tempo={{newId(),Beat(0),120,true},{newId(),Beat(8),240,false}};const TempoMap tempo(d);
        const auto origin=4.25;const auto zero=recordingPlacement(d,origin,48000,0);check(zero.beat==origin && zero.sourceOffsetSeconds==0,"Zero compensation changed origin");
        for(const auto offset:{-1001,137,8000}){const auto placement=recordingPlacement(d,origin,48000,offset);near(tempo.secondsAt(placement.beat),(std::floor(tempo.secondsAt(origin)*48000)-offset)/48000,1e-10,"Tempo-aware compensation wrong");check(placement.sourceOffsetSeconds==0,"Nonnegative project time trimmed WAV");}
        const auto placement=recordingPlacement(d,0,48000,137);check(placement.beat==0 && placement.sourceOffsetSeconds==137./48000,"Project-zero compensation trim wrong");rejects([&]{recordingPlacement(d,0,48000,48000*61);});
    });
    test("Compensated recording replays its final two samples after source trimming",[&]{
        const auto document=demoDocument();
        const TempoMap tempo(document);
        constexpr std::array cases{std::pair{44100u,13u},std::pair{44100u,15u},
                                   std::pair{48000u,7u},std::pair{48000u,27u},
                                   std::pair{192000u,7u},std::pair{192000u,27u}};
        for(const auto [rate,advance]:cases){
            const auto placement=recordingPlacement(document,0,rate,advance);
            const auto timing=audioClipTiming(tempo,placement.beat,placement.sourceOffsetSeconds,advance+2,rate,true);
            check(timing.start==Beat{} && static_cast<unsigned>(timing.sampleStartSeconds*rate)==advance,
                  "Recording trim did not retain the last two source frames");
            near(tempo.secondsAt(timing.length.value())*rate,2.,.001,"Two-frame take has the wrong duration");
            rejects([&]{audioClipTiming(tempo,placement.beat,placement.sourceOffsetSeconds,advance+1,rate,true);});

            const auto folder=out/("two-frames-"+newId());
            std::filesystem::create_directories(folder);
            const auto path=folder/"dry.wav", reference=folder/"trimmed.wav";
            std::vector<float> dry(advance+2,.75f);
            dry[advance]=.25f;
            dry[advance+1]=-.125f;
            const auto write=[&](const auto &file,std::span<const float> pcm){
                AudioRecorder recorder(file,rate,1,128,128);
                recorder.push(pcm.data(),unsigned(pcm.size()));
                recorder.finish();
            };
            write(path,dry);
            write(reference,std::span(dry).last(2));

            SamplerSettings settings;
            settings.attack=settings.decay=settings.release=0;
            const auto play=[&](const auto &file,double startSeconds){
                settings.startSeconds=startSeconds;
                SamplerInstrument sampler(file,rate,settings,true);
                check(sampler.noteOn(1,settings.rootHz,1),"Two-frame sampler rejected its note");
                std::array<float,16> audio{};
                sampler.render(audio.data(),unsigned(audio.size()/2));
                return audio;
            };
            const auto actual=play(path,timing.sampleStartSeconds), expected=play(reference,0.);
            check(actual==expected && actual[0]>0 && actual[2]<0 && actual[4]==0,
                  "Two-frame playback lost, shifted or changed a retained sample");
            auto tooShort=settings;
            tooShort.startSeconds=std::nextafter(double(advance+1)/rate,std::numeric_limits<double>::infinity());
            rejects([&]{SamplerInstrument sampler(path,rate,tooShort,true);});
        }
    });
    test("Compensated recording checkpoints preserve placement without modifying recovered WAV",[&]{
        const auto folder=std::filesystem::absolute(out/("compensated-"+newId()));std::filesystem::create_directory(folder);const auto wav=folder/"dry.wav";AudioRecorder recorder(wav,48000,1,2048,2048,RecordingOrigin{0,{},137./48000,137});std::array<float,1000> data{};data[137]=.25f;recorder.push(data.data(),1000);recorder.finish();
        const auto journal=recordingJournalPath(wav);const auto take=readRecordingTake(journal);check(take.compensationFrames==137 && take.sourceOffsetSeconds==137./48000,"Checkpoint lost compensation");const auto copy=recoverRecording(journal,folder/"recovered.wav");check(copy.beat==0 && copy.sourceOffsetSeconds==137./48000 && copy.frames==1000,"Recovered placement lost");auto sample=SampleAsset::load(copy.path);check(sample.stereo.size()==2000 && sample.stereo[274]==.25f,"Recovery applied destructive trim");
        auto j=nlohmann::json::parse(std::ifstream(journal));j["version"]=1;{std::ofstream f(journal);f<<j;}rejects([&]{readRecordingTake(journal);});j["version"]=2;j["compensationFrames"]=std::numeric_limits<std::uint64_t>::max();{std::ofstream f(journal);f<<j;}rejects([&]{readRecordingTake(journal);});
    });
}
