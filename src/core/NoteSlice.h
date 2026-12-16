// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/NotePitchCurve.h"
#include "core/AdaptiveJI.h"
#include <utility>

namespace cw {
template<class Point, class Value>
std::vector<Point> sliceCurve(const std::vector<Point> &curve, Beat split, bool tail, double fallback, Value value) {
    if(curve.empty())return {};
    const double splitAt=split.value();
    const auto next=std::upper_bound(curve.begin(),curve.end(),splitAt,
        [](double at,const auto &point){return at<point.at.value();});
    const bool stepped=next!=curve.begin() && std::prev(next)->stepToNext;
    Point boundary{tail?Beat{}:split,noteCurveValueAt(curve,splitAt,fallback,value),stepped};
    if(!tail) {
        auto end=std::lower_bound(curve.begin(),next,splitAt,
            [](const auto &point,double at){return point.at.value()<at;});
        std::vector<Point> result(curve.begin(),end);
        result.push_back(boundary);
        return result;
    }
    if(std::size_t(curve.end()-next)>=4096)
        throw std::runtime_error("Cannot split this expression curve: point limit reached");
    std::vector<Point> result{boundary};
    for(auto it=next;it!=curve.end();++it){
        auto point=*it;
        point.at=Beat::fromDouble(point.at.value()-splitAt);
        if(point.at.value()>result.back().at.value())result.push_back(point);
    }
    return result;
}
inline std::pair<Note,Note> splitRollNote(const Note &note, double beat, double referenceHz) {
    Note left=note, right=note;
    left.duration=Beat::fromDouble(beat-note.start.value());
    right.start=Beat::fromDouble(note.start.value()+left.duration.value());
    right.duration=Beat::fromDouble(note.duration.value()-left.duration.value());
    right.id=newId();
    left.slide.reset();
    right.pitchLinks.clear();
    right.pitchLinkAnchor=false;
    if(note.adaptive)splitAdaptive(left,right);
    if(note.glideCents!=0) {
        const auto consumed=std::min(1.,left.duration.value()/note.glideBeats);
        const auto offset=note.glideCents*consumed;
        if(left.duration.value()<note.glideBeats){left.glideBeats=left.duration.value();left.glideCents=offset;}
        right.glideCents=note.glideCents-offset;
        right.glideBeats=std::max(.001,note.glideBeats-left.duration.value());
        if(right.pitch.binding==PitchBinding::AbsoluteHz)right.pitch.value*=std::exp2(offset/1200);
        else right.pitch.value+=offset/1200;
        if(offset!=0)right.pitch.exactRatio.reset();
        right.pitch.hz(referenceHz);
    }
    const auto cents=[](const auto &point){return point.cents;};
    const auto value=[](const auto &point){return point.value;};
    left.pitchCurve=sliceCurve(note.pitchCurve,left.duration,false,0.,cents);
    right.pitchCurve=sliceCurve(note.pitchCurve,left.duration,true,0.,cents);
    left.pressureCurve=sliceCurve(note.pressureCurve,left.duration,false,0.,value);
    right.pressureCurve=sliceCurve(note.pressureCurve,left.duration,true,0.,value);
    left.brightnessCurve=sliceCurve(note.brightnessCurve,left.duration,false,64./127,value);
    right.brightnessCurve=sliceCurve(note.brightnessCurve,left.duration,true,64./127,value);
    left.volumeCurve=sliceCurve(note.volumeCurve,left.duration,false,1.,value);
    right.volumeCurve=sliceCurve(note.volumeCurve,left.duration,true,1.,value);
    for(auto *part:{&left,&right}){
        part->midiOffOrder=0;
        part->midiOffOrderAt={};
        part->midiKeyRelease.reset();
    }
    right.midiOrder=0;
    right.midiOrderAt={};
    right.midiCaptureId.clear();
    if(!left.midiOrder)left.midiCaptureId.clear();
    return {std::move(left),std::move(right)};
}

} // namespace cw
