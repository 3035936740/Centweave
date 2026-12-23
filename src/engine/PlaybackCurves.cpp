// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackCurves.h"
#include "core/NotePitchCurve.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace cw {
namespace {
template<class Point,class Value> bool needsInterpolation(const std::vector<Point> &points,double fallback,Value value){
    if(points.empty())return false;
    if(points.front().at.value()>0 && value(points.front())!=fallback)return true;
    for(std::size_t i=1;i<points.size();++i)if(!points[i-1].stepToNext && value(points[i-1])!=value(points[i]))return true;
    return false;
}
}
CompiledPitchHistory::Point CompiledPitchHistory::at(std::int64_t frame,double rate) const {
    const auto next=std::upper_bound(points.begin(),points.end(),frame,[](auto at,const auto &point){return at<point.frame;});
    auto point=next==points.begin()?points.front():*(next-1);
    if(frame!=point.frame)point.integral+=point.hz*double(frame-point.frame)/rate;point.frame=frame;return point;
}
void CompiledPitchHistory::assign(PlaybackEvent &event,double rate,std::int64_t bias) const {
    const auto point=at(static_cast<std::int64_t>(event.frame)-bias,rate);event.hz=point.hz;event.frequencySeconds=point.integral;
    event.hasPitchHistory=true;event.pitchOriginFrame=origin+bias;event.pitchAnchorFrame=event.frame;
}
CompiledPitchHistory compilePitchHistory(const Note &note,const TempoMap &tempo,double reference,double rate,double originBeat,std::int64_t start,std::int64_t end,double elapsed,std::uint64_t &work,const PlaybackCancellation &cancel,std::span<const Pattern::MasterPitchEvent *const> master,const AutomationLane *referenceCurve){
    auto frame=[&](double beat){const double value=tempo.secondsAt(beat)*rate;
        if(!std::isfinite(value) || std::abs(value)>double(INT64_MAX/2))throw std::runtime_error("Playback pitch history timeline exceeds supported limits");
        return std::int64_t(std::llround(value));};
    const bool tune = referenceCurve &&
        referenceCurve->enabled && !referenceCurve->outsideArrangement && !referenceCurve->points.empty();
    const double baseHz = note.pitch.hz(reference);
    const auto *curve=adaptiveCurve(note);
    const bool fixedMember=note.glideCents==0 && note.pitchCurve.empty() && !curve;
    auto masterFrame=[&](const auto *e){return frame(originBeat+e->at.value()-note.start.value());};
    auto pitch=[&](std::int64_t at,double elapsed){
        const auto next=std::upper_bound(master.begin(),master.end(),at,[&](auto value,const auto *e){return value<masterFrame(e);});
        const auto cents=next==master.begin()?0:(*(next-1))->cents;
        const double tuning = tune ? automationValueAtBeat(*referenceCurve, tempo.beatAt((double(at) + .499999) / rate), reference) / reference : 1.;
        // The reference sweep alone already supplies this note's exact Hz.
        if(fixedMember && master.empty())return baseHz*tuning;
        return baseHz * tuning * std::exp2((cents+note.glideCents*std::min(1.,elapsed/note.glideBeats)+notePitchCurveAt(note,elapsed)+adaptiveOffset(note,elapsed))/1200);
    };
    CompiledPitchHistory history;history.origin=frame(originBeat);
    const auto budget=playbackPitchBudget(rate);
    auto add=[&](std::int64_t at,double elapsed){cancel.check();if(++work>budget)throw std::runtime_error("Playback pitch history limit exceeded");history.points.push_back({at,pitch(at,std::max(0.,elapsed)),0});};
    add(history.origin,0);
    // Master steps contribute their sample-aligned value through pitch().
    // Add their timing points before the exact member knots so a sampled age
    // cannot replace a member change that rounds to the same frame.
    const auto firstMaster=std::lower_bound(master.begin(),master.end(),history.origin,[&](const auto *e,auto at){return masterFrame(e)<at;});
    for(auto it=firstMaster;it!=master.end();++it){const auto at=masterFrame(*it);if(at>=end)break;add(at,tempo.beatAt(double(at)/rate)-originBeat);}
    const auto changing=std::max(note.glideCents!=0?note.glideBeats:0.,note.pitchCurve.empty()?0.:note.pitchCurve.back().at.value());
    const bool interpolate=note.glideCents!=0 || needsInterpolation(note.pitchCurve,0,[](const auto &p){return p.cents;});
    if(changing>0){
        const auto changeEnd=frame(originBeat+changing),last=std::min(end-1,changeEnd);
        if(interpolate)for(auto at=history.origin+64;at<last;at+=64)add(at,tempo.beatAt(double(at)/rate)-originBeat);
        if(last>history.origin)add(last,last==changeEnd?changing:tempo.beatAt(double(last)/rate)-originBeat);
    }
    if(curve) {
        // Sample just the moving portions. Instant transitions must not
        // turn a long sustain into a dense stream of pitch events.
        for(std::size_t i=0;i<curve->size();++i) {
            const auto &point=(*curve)[i];
            const auto at=frame(originBeat+point.at.value());
            if(i && !(*curve)[i-1].stepToNext && (*curve)[i-1].cents!=point.cents) {
                const auto from=frame(originBeat+(*curve)[i-1].at.value());
                for(auto f=from+64;f<std::min(at,end);f+=64)add(f,tempo.beatAt(double(f)/rate)-originBeat);
            }
            if(at>=end)break;
        }
    }
    // A fixed voice that starts at its origin already has its exact anchor.
    // Keep the same work accounting without appending a final duplicate that
    // would force the whole otherwise ordered A4 sweep through a merge sort.
    const bool anchored=tune && fixedMember && master.empty() && start==history.origin;
    if (tune) {
        const auto sampleAt = [&](std::int64_t at) {
            // The unrounded note age is only used by glides and per-note
            // curves. Always evaluate A4 at the original rounded sample.
            if (at > history.origin && at < end)
                add(at, fixedMember ? 0. : tempo.beatAt(double(at) / rate) - originBeat);
        };
        const auto &points = referenceCurve->points;
        const auto upper = std::upper_bound(points.begin(), points.end(), originBeat,
            [](double beat, const AutomationPoint &point) { return beat < point.at.value(); });
        auto it = upper == points.begin() ? upper : std::prev(upper);
        for (; it != points.end(); ++it) {
            cancel.check();
            const auto first = frame(it->at.value());
            if (first >= end) break;
            sampleAt(first);
            const auto next = std::next(it);
            if (next == points.end() || next->value == it->value) continue;
            const auto shape = it->shape == AutomationShape::Inherit
                ? (referenceCurve->step ? AutomationShape::Hold : AutomationShape::Linear) : it->shape;
            if (shape == AutomationShape::Hold) continue;
            if (shape == AutomationShape::Pulse || shape == AutomationShape::Stairs) {
                for (int step = 1; step < 4; ++step)
                    sampleAt(frame(std::lerp(it->at.value(), next->at.value(), step / 4.)));
                continue;
            }
            const auto last = std::min(end - 1, frame(next->at.value()));
            for (auto at = std::max(first, history.origin) + 64; at < last; at += 64) sampleAt(at);
            if (last == end - 1) sampleAt(last);
        }
    }
    if(!anchored)add(start,elapsed);
    else if(++work>budget)throw std::runtime_error("Playback pitch history limit exceeded");
    // A seek or automation sample can be a fraction of a frame earlier
    // than a step rounded to that same frame. Give exact knots precedence.
    // Merge in beat order so both curves use the final change in the frame.
    std::span<const NotePitchPoint> authored(note.pitchCurve);
    std::span<const NotePitchPoint> adjusted;
    if(curve)adjusted=*curve;
    while(!authored.empty() || !adjusted.empty()){
        const auto beat=adjusted.empty() || (!authored.empty() && authored.front().at.value()<adjusted.front().at.value())
            ?authored.front().at:adjusted.front().at;
        const auto at=frame(originBeat+beat.value());
        if(at>=end)break;
        if(beat.value()>0.)add(at,beat.value());
        if(!authored.empty() && authored.front().at==beat)authored=authored.subspan(1);
        if(!adjusted.empty() && adjusted.front().at==beat)adjusted=adjusted.subspan(1);
    }
    if(!anchored || !std::ranges::is_sorted(history.points,{},&CompiledPitchHistory::Point::frame)){
        std::uint64_t comparisons=0;
        std::stable_sort(history.points.begin(),history.points.end(),[&](const auto &a,const auto &b){
            if(!(++comparisons%4096))cancel.check();
            return a.frame<b.frame;
        });
    }
    std::size_t kept=0;for(const auto &point:history.points){if(kept && history.points[kept-1].frame==point.frame)history.points[kept-1]=point;else history.points[kept++]=point;}history.points.resize(kept);
    for(std::size_t i=1;i<history.points.size();++i){auto &point=history.points[i];const auto &previous=history.points[i-1];point.integral=previous.integral+previous.hz*double(point.frame-previous.frame)/rate;}
    return history;
}
void appendNoteExpressions(std::vector<PlaybackEvent> &out,const std::vector<NoteExpressionPoint> &curve,unsigned type,double fallback,const PlaybackEvent &onset,std::uint64_t end,const TempoMap &tempo,double rate,double startBeat,double elapsed,const PlaybackCancellation &cancel,std::int64_t bias,bool allowNegative,double gain,std::uint64_t eventLimit){
    if(curve.empty() && gain==1.)return;
    const auto start=onset.frame;
    auto signedFrame=[&](double beat){const auto value=tempo.secondsAt(beat)*rate;if(!std::isfinite(value) || std::abs(value)>double(INT64_MAX/2))throw std::runtime_error("Playback expression timeline exceeds supported limits");return std::int64_t(std::llround(value));};
    auto frame=[&](double beat){const auto raw=signedFrame(beat);if(raw< -bias || raw>INT64_MAX-bias)throw std::runtime_error("Playback expression frame outside replay origin");return std::uint64_t(raw+bias);};
    auto emit=[&](std::uint64_t at,double age){cancel.check();if(out.size()>=eventLimit)throw std::runtime_error("Playback event limit exceeded");PlaybackEvent event{at,onset.id,onset.hz,onset.velocity,false,onset.channel};event.pluginProgramReceiver=onset.pluginProgramReceiver;if(event.pluginProgramReceiver)event.midi=onset.midi;event.expression=type;event.expressionValue=gain*noteExpressionCurveAt(curve,age,fallback);event.expressionFrame=!curve.empty() && age>=curve.back().at.value()?signedFrame(startBeat+curve.back().at.value()-elapsed)+bias:std::int64_t(at);out.push_back(event);};
    emit(start,elapsed);
    if(curve.empty())return;
    const auto remaining=curve.back().at.value()-elapsed;
    if(remaining>0 && needsInterpolation(curve,fallback,[](const auto &p){return p.value;})){const auto target=std::min(end-1,frame(startBeat+remaining));
        for(auto at=start+64;at<target;at+=64)emit(at,elapsed+tempo.beatAt(double(std::int64_t(at)-bias)/rate)-startBeat);
        if(target>start)emit(target,elapsed+tempo.beatAt(double(std::int64_t(target)-bias)/rate)-startBeat);
    }
    for(const auto &point:curve){const auto beat=startBeat+point.at.value()-elapsed;if(beat<0 && !allowNegative)continue;const auto at=frame(beat);if(at>start && at<end)emit(at,point.at.value());}
}
}
