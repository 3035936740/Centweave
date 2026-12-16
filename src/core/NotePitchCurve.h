// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <span>
namespace cw {
template<class Point,class Value> inline double noteCurveValueAt(const std::vector<Point> &points,double elapsed,double fallback,Value value) noexcept {
    if(points.empty())return fallback;
    auto next=std::upper_bound(points.begin(),points.end(),elapsed,[](double at,const auto &p){return at<p.at.value();});
    if(next==points.begin()){const auto time=next->at.value();return time>0?fallback+(value(*next)-fallback)*std::max(0.,elapsed)/time:value(*next);}
    const auto &previous=*(next-1);if(next==points.end() || previous.stepToNext)return value(previous);
    return value(previous)+(value(*next)-value(previous))*(elapsed-previous.at.value())/(next->at.value()-previous.at.value());
}
inline double notePitchCurveAt(const Note &note,double elapsed,double initial=0.) noexcept {
    return noteCurveValueAt(note.pitchCurve,elapsed,initial,[](const auto &p){return p.cents;});
}
inline const std::vector<NotePitchPoint> *adaptiveCurve(const Note &note) noexcept {
    return note.adaptive && note.adaptive->enabled && !note.adaptive->offsets.empty()?&note.adaptive->offsets:nullptr;
}
inline double adaptiveOffset(const Note &note,double elapsed) noexcept {
    const auto *curve=adaptiveCurve(note);
    return curve?noteCurveValueAt(*curve,elapsed,0.,[](const auto &p){return p.cents;}):0.;
}
inline double soundingPitchOffset(const Note &note, double elapsed, std::span<const Pattern::MasterPitchEvent *const> bends) {
    double cents = notePitchCurveAt(note, elapsed) + adaptiveOffset(note,elapsed);
    if (note.glideBeats > 0) cents += note.glideCents * std::min(1.,elapsed/note.glideBeats);
    const auto next = std::upper_bound(bends.begin(),bends.end(),note.start.value()+elapsed,
        [](double beat, const auto *bend) {return beat < bend->at.value();});
    if (next != bends.begin()) cents += (*std::prev(next))->cents;
    return cents;
}
inline double noteExpressionCurveAt(const std::vector<NoteExpressionPoint> &points,double elapsed,double fallback) noexcept {return noteCurveValueAt(points,elapsed,fallback,[](const auto &p){return p.value;});}
}
