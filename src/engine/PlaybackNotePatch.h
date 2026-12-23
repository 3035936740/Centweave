// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include "engine/PlaybackCurves.h"
#include "core/EqAutomationTarget.h"
#include "core/MixLevelEdit.h"
#include "engine/MidiPlayback.h"
#include "instruments/BuiltinFactory.h"
#include <algorithm>
#include <unordered_map>

namespace cw {
// The worker receives an immutable score, never a reference to the current
// audio plan. Retain the source so a stale request can fall back to compiling.
struct PlaybackNoteSnapshot {
    Document source;
    RenderPlan plan;
    double rate;
    static const RenderPlan *find(const Document &before,const PlaybackCompileContext &context) {
        const auto &snapshot=context.noteSnapshot;
        return snapshot && !context.programMask && !context.restartingSource &&
            snapshot->rate==context.rate && (snapshot->source==before ||
                onlyMixLevelsChanged(snapshot->source,before)) ? &snapshot->plan : nullptr;
    }
};
// A long A4 sweep can produce hundreds of thousands of 64-sample pitch
// events. Keep the exact samples for unchanged voices between revisions.
// The normal compiler still computes row ownership, duration and automation.
class PlaybackNotePatch {
    struct Entry {
        ClipNote old{};
        std::size_t order=0;
        bool keep=false;
    };
    std::unordered_map<std::uint64_t,Entry> entries_;
    struct Range {
        std::uint64_t first,last;
        auto slice(const PlaybackEvents &events) const {
            const auto from=std::ranges::lower_bound(events,first,{},&PlaybackEvent::frame);
            const auto to=std::upper_bound(from,events.end(),last,[](auto at,const auto &e){return at<e.frame;});
            return std::ranges::subrange(from,to);
        }
    };
    std::vector<Range> ranges_;
public:
    static void remember(RenderPlan &plan,const Document &source,double rate) {
        if(plan.events.paged() && !plan.noteSnapshot)
            plan.noteSnapshot=std::make_shared<const PlaybackNoteSnapshot>(source,plan,rate);
    }
    static bool simple(const Document &d) {
        return d.audioComps.empty() &&
            std::ranges::all_of(d.automation,[](const auto &lane){
                return lane.parameter==Document::referenceAutomationKey || lane.parameter=="gainDb" ||
                       lane.parameter=="pan" || mixerFaderTarget(lane.parameter);
            }) &&
            std::ranges::all_of(d.channels,isBuiltinInstrument) &&
            std::ranges::all_of(d.patterns,[](const Pattern &p) {
                return p.midiControls.empty() && p.midiSysEx.empty() &&
                    p.masterPitch.empty() && p.masterExpression.empty() && p.midiCaptureId.empty();
            }) && !projectClipPlayback(d);
    }
    bool prepare(const Document &before,const Document &after,const RenderPlan &plan,double rate,const PlaybackCancellation &cancel={}) {
        if(!plan.events.paged() || !plan.midiEvents.empty() ||
           before.referenceHz!=after.referenceHz || before.bpm!=after.bpm || before.tempo!=after.tempo ||
           before.tempoAutomationEnabled!=after.tempoAutomationEnabled || before.tempoOutsideArrangement!=after.tempoOutsideArrangement ||
           before.clips.size()!=after.clips.size() || !simple(before) || !simple(after))return false;
        const auto *a4=referenceAutomation(before),*nextA4=referenceAutomation(after);
        if(!a4 || !nextA4 || *a4!=*nextA4)return false;
        const auto frame=[&](double beat){return std::uint64_t(std::llround(plan.tempo.secondsAt(beat)*rate));};
        const auto changed=[&](const Clip &clip,const ClipNote &n){
            ranges_.push_back({frame(clip.start.value()+n.start),frame(clip.start.value()+n.end)});
        };
        std::size_t order=0;
        for(std::size_t i=0;i<before.clips.size();++i) {
            cancel.check();
            const auto &a=before.clips[i],&b=after.clips[i];
            auto shape=a;shape.length=b.length;
            if(shape!=b)return false;
            if(a.muted)continue;
            const auto p=std::ranges::find(before.patterns,a.patternId,&Pattern::id);
            const auto q=std::ranges::find(after.patterns,b.patternId,&Pattern::id);
            if(p==before.patterns.end() || q==after.patterns.end() || p->audioClip!=q->audioClip)return false;
            const auto prior=clipNotes(a,*p);
            for(const auto &n:prior)
                if(!entries_.emplace(midiRuntimeId(a,n),Entry{n,++order}).second)return false;
            std::size_t previous=0;
            for(const auto &n:clipNotes(b,*q)) {
                auto &entry=entries_[midiRuntimeId(b,n)];
                const auto &old=entry.old;
                if(old.note && old.start==n.start && old.end==n.end && old.elapsed==n.elapsed && *old.note==*n.note) {
                    // Retained ties must still be in authored order.
                    if(entry.order<=previous)return false;
                    previous=entry.order;
                    entry.keep=true;
                }else changed(b,n);
            }
            for(const auto &n:prior)if(!entries_.at(midiRuntimeId(a,n)).keep)changed(a,n);
        }
        std::ranges::sort(ranges_,{},&Range::first);
        std::size_t count=0;
        for(const auto range:ranges_){
            if(count && range.first<=ranges_[count-1].last)
                ranges_[count-1].last=std::max(ranges_[count-1].last,range.last);
            else ranges_[count++]=range;
        }
        ranges_.resize(count);
        // Bound page-table work on large quantize/paste operations.
        if(ranges_.size()>64)ranges_={{ranges_.front().first,ranges_.back().last}};
        return true;
    }
    bool retain(std::uint64_t id,std::size_t order) {
        auto &entry=entries_.at(id);
        entry.order=order;
        return entry.keep;
    }
    bool unchanged(std::uint64_t id) const {return entries_.at(id).keep;}
    // Only these ranges can contain differences. In particular, moving a
    // short note across a song must not copy every intervening bar.
    template<class Visit>
    static void visitEvents(const RenderPlan &plan,const PlaybackNotePatch *patch,Visit visit){
        const auto scan=[&](auto first,auto last){
            for(auto it=first;it!=last;++it)visit(*it,std::size_t(it-plan.events.begin()));
        };
        if(!patch)scan(plan.events.begin(),plan.events.end());
        else for(const auto &range:patch->ranges_){
            const auto events=range.slice(plan.events);
            scan(events.begin(),events.end());
        }
    }
    void splice(const RenderPlan &prior,RenderPlan &next,double rate,const PlaybackCancellation &cancel={}) const {
        // Clearing the last notes should not scan the old pitch sweep.
        if(next.events.empty() && std::ranges::none_of(entries_,[](const auto &item){return item.second.keep;}))return;
        const auto priority=[](const PlaybackEvent &e){return e.expression?3:e.pitch?2:e.on?1:0;};
        const auto less=[&](const PlaybackEvent &a,const PlaybackEvent &b) {
            if(a.frame!=b.frame)return a.frame<b.frame;
            if(priority(a)!=priority(b))return priority(a)<priority(b);
            return entries_.at(a.id).order<entries_.at(b.id).order;
        };
        auto events=prior.events;
        std::vector<PlaybackEvent> merged;
        for(const auto &range:ranges_){
            cancel.check();
            const auto slice=range.slice(events);
            const auto delta=range.slice(next.events);
            merged.clear();
            merged.reserve(slice.size()+delta.size());
            auto added=delta.begin();
            for(auto it=slice.begin();it!=slice.end();++it) {
                if(!((it-slice.begin())%4096))cancel.check();
                if(!unchanged(it->id))continue;
                while(added!=delta.end() && less(*added,*it))merged.push_back(*added++);
                merged.push_back(*it);
            }
            merged.insert(merged.end(),added,delta.end());
            events=events.replace(slice.begin()-events.begin(),slice.end()-events.begin(),merged);
        }
        if(events.size()>=playbackPitchBudget(rate) || tooManyNonPitchEvents(events))
            throw std::runtime_error("Playback event limit exceeded");
        next.events=std::move(events);
    }
};
} // namespace cw
