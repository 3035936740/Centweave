// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
namespace cw {
struct CompiledPitchHistory {
    struct Point {std::int64_t frame;double hz,integral=0;};
    std::int64_t origin=0;std::vector<Point> points;
    Point at(std::int64_t,double) const;
    void assign(PlaybackEvent &,double,std::int64_t bias=0) const;
};
CompiledPitchHistory compilePitchHistory(const Note &,const TempoMap &,double,double,double,std::int64_t,std::int64_t,double,std::uint64_t &,const PlaybackCancellation &,std::span<const Pattern::MasterPitchEvent *const> master={}, const AutomationLane *referenceCurve=nullptr);
void appendNoteExpressions(std::vector<PlaybackEvent> &,const std::vector<NoteExpressionPoint> &,unsigned,double,const PlaybackEvent &,std::uint64_t,const TempoMap &,double,double,double,const PlaybackCancellation &,std::int64_t bias=0,bool allowNegative=false,double gain=1.);
}
