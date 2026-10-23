// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/NotePitchCurve.h"
#include "core/NoteCurveEdit.h"
namespace cw {
// GUI/compiler only. Audio callbacks publish monotonically unfolded sample frames.
class MidiLoopRecording {
    TempoMap tempo_;
    double rate_;
public:
    double start,end,length;
    std::uint64_t first,last,frames;
    MidiLoopRecording(const Document &d,double rate):tempo_(d),rate_(rate),start(d.loopStart.value()),end(d.loopEnd.value()),length(end-start){
        if(!d.loopRange || !std::isfinite(rate) || rate<8000 || rate>384000 || start<0 || end<=start || end>1000000)throw std::invalid_argument("Set a valid loop range before MIDI loop recording");
        first=std::uint64_t(std::llround(tempo_.secondsAt(start)*rate));last=std::uint64_t(std::llround(tempo_.secondsAt(end)*rate));
        if(last<=first+1)throw std::invalid_argument("MIDI loop range must contain at least two audio frames");frames=last-first;
    }
    std::uint64_t cycle(std::uint64_t frame) const {return frame<first?0:(frame-first)/frames;}
    double beatAt(std::uint64_t frame) const {
        if(frame<first)return tempo_.beatAt(double(frame)/rate_);
        const auto pass=cycle(frame),offset=(frame-first)%frames;
        return (offset?std::clamp(tempo_.beatAt(double(first+offset)/rate_),start,end):start)+double(pass)*length;
    }
    double completedEnd(std::uint64_t frame) const {return start+double(cycle(frame))*length;}
    double limit(double origin) const {return std::min(1000000.,start+(std::floor((origin-start)/length+1e-9)+512)*length);}
    std::vector<Note> fold(const std::vector<Note> &notes,double origin,double finish) const {
        if(!std::isfinite(origin) || origin<start || !std::isfinite(finish) || finish<origin || finish>limit(origin)+1e-8)throw std::invalid_argument("MIDI loop take exceeds its time or pass limit");
        std::vector<Note> result;
        for(const auto &source:notes){
            const double begin=origin+source.start.value(),stop=std::min(finish,begin+source.duration.value());
            if(begin>=stop)continue;
            const auto pass=std::uint64_t(std::max(0.,std::floor((begin-start)/length+1e-9)));
            for(auto p=pass;p<pass+513;++p){
                const double boundary=start+double(p)*length,next=boundary+length;
                const double a=std::max(begin,boundary),b=std::min(stop,next);
                if(a>=stop)break;
                if(b>a){
                    if(result.size()>=32768)throw std::runtime_error("MIDI loop note segment limit reached");
                    auto note=source;note.id=source.id+"-loop-"+std::to_string(p);
                    note.start=Beat::fromDouble(std::clamp(a-boundary,0.,length));note.duration=Beat::fromDouble(b-a);
                    if(note.duration.value()<=0)continue;
                    // Keep the quantized end inside the loop and never manufacture a next-pass onset.
                    note.duration=Beat::fromDouble(std::min(note.duration.value(),length-note.start.value()));
                    if(note.duration.value()<=0)continue;
                    const double left=a-begin,right=b-begin;
                    auto slice=[&](const auto &curve,double fallback){
                        using Curve=std::remove_cvref_t<decltype(curve)>;using Point=typename Curve::value_type;Curve copy;
                        if(curve.empty())return copy;
                        auto value=[&](double at){return noteCurveValueAt(curve,at,fallback,[](const auto &point){return curvePointValue(point);});};
                        auto append=[&](double at,double v,bool step=false){Point point{};point.at=Beat::fromDouble(at);setCurvePointValue(point,v);point.stepToNext=step;
                            if(!copy.empty() && copy.back().at==point.at)copy.back()=point;else copy.push_back(point);};
                        auto after=std::upper_bound(curve.begin(),curve.end(),left,[](double at,const auto &point){return at<point.at.value();});
                        append(0,value(left),after!=curve.begin() && std::prev(after)->stepToNext);
                        for(const auto &point:curve)if(point.at.value()>left && point.at.value()<right)append(point.at.value()-left,curvePointValue(point),point.stepToNext);
                        if(right<curve.back().at.value())append(b-a,value(right));
                        if(copy.size()>4096)throw std::runtime_error("Recorded expression curve limit exceeded");return copy;
                    };
                    note.pitchCurve=slice(source.pitchCurve,0);note.pressureCurve=slice(source.pressureCurve,0);note.brightnessCurve=slice(source.brightnessCurve,64./127);
                    result.push_back(std::move(note));
                }
                if(next>=stop)break;
            }
        }
        return result;
    }
};
}
