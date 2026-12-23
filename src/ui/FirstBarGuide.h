// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <array>
#include <cmath>

namespace cw {
enum class FirstBarSetup { Ready, Draw, TimeSnap, Grid, PitchSnap, Slide, Link };

inline FirstBarSetup firstBarSetup(bool draw,bool timeSnap,bool pitchSnap,bool slide,bool link,double step) {
    if(!draw)return FirstBarSetup::Draw;
    if(!timeSnap)return FirstBarSetup::TimeSnap;
    if(step>1. || std::abs(1./step-std::round(1./step))>1e-8)return FirstBarSetup::Grid;
    if(!pitchSnap)return FirstBarSetup::PitchSnap;
    if(slide)return FirstBarSetup::Slide;
    if(link)return FirstBarSetup::Link;
    return FirstBarSetup::Ready;
}

struct FirstBarGuide {
    int count=0,next=0,midi=60;
    const char *name="C4";
    bool supported=false,extra=false;
    std::size_t mistake=0;
};

// Match actual notes each frame so undo, redo, erasing and out-of-order
// placement work without a separate history of tutorial clicks.
inline FirstBarGuide firstBarGuide(const Document &doc,std::size_t patternIndex,std::size_t channelIndex) {
    FirstBarGuide result;
    if(patternIndex!=0 || channelIndex!=0 || doc.patterns.size()!=1 || doc.channels.size()!=1 ||
       !doc.markers.empty() || !doc.automation.empty() || !doc.tempo.empty())return result;
    const auto &pattern=doc.patterns.front();
    const auto &channel=doc.channels.front();
    if(pattern.audioClip || channel.asset!=Channel::defaultPianoAsset ||
       !usesDefaultPitchSnapTuning(doc,patternTuningGrid(doc,pattern)))return result;
    result.supported=true;
    static constexpr std::array keys{60,64,67,64};
    static constexpr std::array names{"C4","E4","G4","E4"};
    std::array<bool,4> found{};
    for(std::size_t i=0;i<pattern.notes.size();++i) {
        const auto &note=pattern.notes[i];
        const double start=note.start.value();
        if(note.channelId!=channel.id || start<0 || start>=4.)continue;
        const auto beat=std::size_t(start);
        const double expected=standardHz(keys[beat])*doc.referenceHz/440.;
        if(!found[beat] && start==double(beat) && !note.muted &&
           std::abs(hzToCents(note.pitch.hz(doc.referenceHz),expected))<.01) {
            found[beat]=true;
            ++result.count;
        } else {
            result.extra=true;
            result.mistake=i;
        }
    }
    while(result.next<4 && found[result.next])++result.next;
    if(result.next<4) {
        result.midi=keys[result.next];
        result.name=names[result.next];
    }
    return result;
}
} // namespace cw
