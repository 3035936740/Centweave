// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "engine/RecordingWindow.h"
#include <algorithm>
#include <cstdint>
namespace cw {
struct RecordingPlacement {double beat=0,sourceOffsetSeconds=0;};
inline RecordingPlacement recordingPlacementAtFrame(const TempoMap &tempo,std::uint64_t armedFrame,
                                                     unsigned rate,std::int64_t advanceFrames){
    if(rate<8000 || rate>384000 || advanceFrames< -std::int64_t(rate)*60 || advanceFrames>std::int64_t(rate)*60 ||
       armedFrame>std::uint64_t(INT64_MAX)-std::uint64_t(rate)*60)
        throw std::invalid_argument("Invalid recording compensation");
    const auto frame=std::int64_t(armedFrame)-advanceFrames;
    return {tempo.beatAt(double(std::max(std::int64_t(0),frame))/rate),
            double(std::max(std::int64_t(0),-frame))/rate};
}
inline RecordingPlacement recordingPlacement(const Document &d,double origin,unsigned rate,std::int64_t advanceFrames){
    if(!std::isfinite(origin) || origin<0 || origin>1000000 || rate<8000 || rate>384000 || advanceFrames< -std::int64_t(rate)*60 || advanceFrames>std::int64_t(rate)*60)throw std::invalid_argument("Invalid recording compensation");
    if(!advanceFrames)return {origin,0};
    const TempoMap tempo(d);
    return recordingPlacementAtFrame(tempo,std::uint64_t(tempo.secondsAt(origin)*rate),rate,advanceFrames);
}
struct PunchRecordingPlan {RecordingWindow window;double beat=0;std::uint64_t frames=0;};
inline PunchRecordingPlan compilePunchRecording(const Document &d,unsigned rate,std::uint64_t playbackStart,double inBeat,double outBeat,std::int64_t advanceFrames,std::uint64_t maximumFrames){
    if(rate<8000 || rate>384000 || !std::isfinite(inBeat) || !std::isfinite(outBeat) || inBeat<0 || outBeat<=inBeat || outBeat>1000000 || !maximumFrames || maximumFrames>33554432 || advanceFrames< -std::int64_t(rate)*60 || advanceFrames>std::int64_t(rate)*60 || playbackStart>std::uint64_t(rate)*6000000)throw std::invalid_argument("Invalid punch recording range");
    const TempoMap tempo(d);
    const auto desiredFirst=std::int64_t(std::llround(tempo.secondsAt(inBeat)*rate));
    const auto desiredLast=std::int64_t(std::llround(tempo.secondsAt(outBeat)*rate));
    const auto first=std::max(std::int64_t(0),desiredFirst-std::int64_t(playbackStart)+advanceFrames);
    const auto last=desiredLast-std::int64_t(playbackStart)+advanceFrames;
    if(last-first<2)throw std::invalid_argument("Punch Out is before available input or the range is too short");
    if(std::uint64_t(last-first)>maximumFrames)throw std::invalid_argument("Punch range exceeds the recording duration limit");
    if(first>std::int64_t(rate)*600)throw std::invalid_argument("Punch pre-roll exceeds ten minutes");
    const auto sourceFirst=std::int64_t(playbackStart)+first-advanceFrames;
    return {{std::uint64_t(first),std::uint64_t(last)},tempo.beatAt(double(sourceFirst)/rate),std::uint64_t(last-first)};
}
}
