// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioRecorder.h"
#include "project/ProjectIO.h"
#include "core/Paths.h"
#include <array>
#include <chrono>
#include <thread>
namespace cw {
inline int recordingCrashFixture(const std::filesystem::path &wav){
    auto snapshot=wav;snapshot+=".project.cwv";
    if(std::filesystem::exists(wav) || std::filesystem::exists(snapshot) || std::filesystem::exists(recordingJournalPath(wav)))throw std::runtime_error("Recording crash fixture path already exists");
    Document document;document.patterns[0].notes={{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,431.125},.75,document.channels[0].id}};saveProject(document,snapshot);
    AudioRecorder recorder(wav,48000,2,480000,65536,RecordingOrigin{5.25,pathToUtf8(snapshot.filename())});
    std::array<float,512> data{};
    for(unsigned start=0;start<48000;start+=256){const auto count=std::min(256u,48000-start);for(unsigned i=0;i<count;++i){data[i*2]=float(int((start+i)%257)-128)/256;data[i*2+1]=-data[i*2];}recorder.push(data.data(),count);}
    const auto readyDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(recorder.checkpointedFrames()<48000){if(!recorder.recoveryHealthy() || std::chrono::steady_clock::now()>readyDeadline)throw std::runtime_error("Recording crash fixture checkpoint timed out");std::this_thread::sleep_for(std::chrono::milliseconds(2));}
    // The test parent terminates this owned child without running recorder destructors.
    std::this_thread::sleep_for(std::chrono::seconds(30));return 2;
}
}
