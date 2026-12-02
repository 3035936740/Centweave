// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
namespace cw {
struct Document;
struct PlaybackPlanUpdate;
struct PlaybackCompileContext;
struct PlaybackCursorSnapshot;
class IInstrument;
struct RenderPlan;
struct PlaybackCancellation;
struct PlaybackEvent;
class SamplerInstrument;
enum class TempoOnsetRequest;
bool isSamplerTempoPreparationEvent(const PlaybackEvent &) noexcept;
void dispatchSamplerTempoPitch(IInstrument &,const PlaybackEvent &,double rate,std::uint64_t cycle);
void prepareLinearTempoOnsets(PlaybackPlanUpdate &,const Document &,const PlaybackCompileContext &,const PlaybackCancellation &);
bool retargetPreparedTempoOnsets(PlaybackPlanUpdate &,const PlaybackCursorSnapshot &) noexcept;
void prepareSamplerLoopOnsets(SamplerInstrument &,const RenderPlan &,std::size_t channel,double rate,
    const PlaybackCancellation &,unsigned openingFrames);
void prepareSamplerLoopEntrance(SamplerInstrument &,const RenderPlan &,std::size_t channel,double rate,
    unsigned openingFrames,const PlaybackCancellation *);
// Exclusive preparation owner; never called against an audio-owned instrument.
void prepareSamplerTempoPlayback(IInstrument &,const RenderPlan &,std::size_t channel,double rate,std::uint64_t fromFrame=0,const PlaybackCancellation *cancel=nullptr,unsigned openingFrames=0,std::uint64_t endFrame=UINT64_MAX);
// Returns the first frame outside the prepared note-on window, in unfolded
// playback frames relative to the supplied cycle.
std::uint64_t prepareSamplerTempoHandoff(SamplerInstrument &,const RenderPlan &,double rate,std::uint64_t cycle,
    std::uint64_t frame,std::uint64_t lookahead,bool looping,const PlaybackCancellation &,
    std::optional<std::size_t> channel={},std::uint64_t refillLead=0);
TempoOnsetRequest requestSamplerTempoPlayback(SamplerInstrument &,const PlaybackEvent &,std::uint64_t at,double rate,std::uint64_t cycle) noexcept;
SamplerInstrument *advanceSamplerTempoPlayback(IInstrument &,std::uint64_t cycle,std::int64_t frame,std::uint64_t generation,std::optional<std::uint64_t> auditionGeneration={},bool allowFutureCycles=true, std::uint64_t loopEnd=UINT64_MAX) noexcept;
}
