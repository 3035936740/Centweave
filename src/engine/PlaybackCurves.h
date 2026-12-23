// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
namespace cw {
// Generated pitch points are spaced 64 audio frames apart even at high
// sample rates. Give the same duration of sweeps as at 48 kHz, bounded
// at the highest export rate. The gate/expression and MIDI caps stay fixed.
inline constexpr std::uint64_t playbackEventLimit=1'000'000;
constexpr std::uint64_t playbackPitchBudget(double rate) noexcept {
    if(!(rate>48000.))return playbackEventLimit;
    if(rate>=192000.)return 4*playbackEventLimit;
    return std::uint64_t(rate*playbackEventLimit/48000.);
}
inline bool tooManyNonPitchEvents(const PlaybackEvents &events){
    if(events.size()<playbackEventLimit)return false;
    std::size_t count=0;
    // The page index keeps every gate and expression, so a small edit
    // need not walk a multi-million-point A4 sweep to check the limit.
    events.chasePrefix(events.size(),[&](const auto &e){count+=!e.pitch;});
    return count>=playbackEventLimit;
}
struct CompiledPitchHistory {
    struct Point {std::int64_t frame;double hz,integral=0;};
    std::int64_t origin=0;std::vector<Point> points;
    Point at(std::int64_t,double) const;
    void assign(PlaybackEvent &,double,std::int64_t bias=0) const;
};
CompiledPitchHistory compilePitchHistory(const Note &,const TempoMap &,double,double,double,std::int64_t,std::int64_t,double,std::uint64_t &,const PlaybackCancellation &,std::span<const Pattern::MasterPitchEvent *const> master={}, const AutomationLane *referenceCurve=nullptr);
void appendNoteExpressions(std::vector<PlaybackEvent> &,const std::vector<NoteExpressionPoint> &,unsigned,double,const PlaybackEvent &,std::uint64_t,const TempoMap &,double,double,double,const PlaybackCancellation &,std::int64_t bias=0,bool allowNegative=false,double gain=1.,std::uint64_t eventLimit=playbackEventLimit);
}
