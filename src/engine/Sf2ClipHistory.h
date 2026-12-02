// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
namespace cw {
struct Sf2HistoryAction {
    std::uint64_t frame=0;double beat=0;std::size_t index=0;unsigned rank=0;bool midi=false;
    bool operator==(const Sf2HistoryAction &) const=default;
};
inline bool sf2HistoryActionBefore(const Sf2HistoryAction &a,const Sf2HistoryAction &b){
    if(a.frame!=b.frame)return a.frame<b.frame;
    const bool lateA=a.rank>=5,lateB=b.rank>=5;
    if(lateA!=lateB)return !lateA;
    if(!lateA && a.beat!=b.beat)return a.beat<b.beat;
    return a.rank<b.rank;
}
// One original Clip occurrence, including pre-trim source history. This is a
// worker plan, never an edited or serializable Document. DSP/history clocks are
// biased; PlaybackVoiceIdentity birth positions remain in the project clock.
struct Sf2ClipHistory {
    RenderPlan plan;
    // Complete boundary schedule through the crop sample. Gate/MIDI actions
    // retain original pattern-beat order when rounding collides; pitch/expression retain
    // their established end-of-sample priority. Use the typed replay constructor.
    std::vector<Sf2HistoryAction> boundaryOrder;
    std::int64_t frameBias=0,audibleStart=0,audibleEnd=0;
    std::uint64_t toReplay(std::int64_t) const;
    std::int64_t toProject(std::uint64_t) const;
};
Sf2ClipHistory compileSf2ClipHistory(const Document &,const std::string &clipId,unsigned cycle,std::size_t channel,double rate,const PlaybackCancellation & = {});
}
