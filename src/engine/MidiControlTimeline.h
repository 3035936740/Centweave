// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <vector>
namespace cw {
struct RenderPlan;
struct PreparedMidiPlayback;
struct PlaybackCancellation;
struct MidiControlSnapshot {
    std::span<const std::uint8_t> state,tail;
    std::int64_t killFrame=INT64_MIN;double prefixKillBeat=-1;
    std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;
};
struct MidiControlTimeline {
    struct Point {std::uint64_t frame=0;std::size_t offset=0,size=0,tailOffset=0,tailSize=0;std::int64_t killFrame=INT64_MIN;double prefixKillBeat=-1;std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;};
    std::size_t channel=0;MidiControlAddress address{};
    std::uint64_t start=UINT64_MAX,end=0,maxEnd=0;
    std::vector<Point> points;
    std::vector<std::uint8_t> bytes;
    MidiControlSnapshot snapshot(std::uint64_t,bool inclusive) const noexcept;
    std::span<const std::uint8_t> at(std::uint64_t,bool inclusive) const noexcept;
};
bool sameMidiChannel(const RenderPlan &,const RenderPlan &,std::size_t,bool ignoreSourceIndex=false);
bool isLivePluginPerformanceController(unsigned controller) noexcept;
bool sameMidiChannelExceptPerformanceControls(const RenderPlan &,const RenderPlan &,std::size_t);
std::uint64_t firstMidiChannelChange(const RenderPlan &,const RenderPlan &,std::size_t,bool ignoreSourceIndex,
    bool ignoreSamplerMix=false,std::uint64_t fromFrame=0);
std::vector<MidiControlTimeline> compileNativeControlTimelines(const RenderPlan &,RenderPlan &,std::uint32_t,const PlaybackCancellation &,std::span<IInstrument *const> receivers={},
    std::span<const std::vector<std::uint8_t>> defaults={});
void prepareRetargetedMidiPlan(RenderPlan &,const PreparedMidiPlayback &,std::uint32_t,const std::vector<MidiControlTimeline> &,const PlaybackCancellation &,
    std::uint32_t independentMask=0);
}
