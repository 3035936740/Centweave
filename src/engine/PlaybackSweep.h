// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/PlaybackCurves.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <future>
#include <thread>

namespace cw {
// Only used by the score compiler. Each job owns a disjoint range, and all
// jobs join before the new plan can be published to the device.
template<class Run>
void sweepRanges(std::size_t count,std::size_t grain,Run run){
    const auto width=std::min<std::size_t>({(count+grain-1)/grain,6,
        std::max(1u,std::thread::hardware_concurrency()/2)});
    if(width<2){if(count)run(0,count);return;}
    std::atomic<std::size_t> next{0};
    const auto drain=[&]{
        for(;;){
            const auto i=next.fetch_add(grain,std::memory_order_relaxed);
            if(i>=count)return;
            run(i,std::min(count,i+grain));
        }
    };
    std::array<std::future<void>,5> helpers;
    for(std::size_t i=1;i<width;++i){
        try{helpers[i-1]=std::async(std::launch::async,drain);}
        catch(const std::system_error &){break;} // The caller also drains the queue.
    }
    drain();
    for(auto &job:helpers)if(job.valid())job.get();
}

// Keep each 64-frame pitch history in its original storage. A sort key refers
// to a point by voice and offset instead of copying every point to a second
// timeline. This also preserves exact integrals and frame ties when trimming.
struct SweepVoice {
    const Note *note;
    const AutomationLane *reference;
    double originBeat,elapsed;
    std::size_t onset,after;
    CompiledPitchHistory history;
    std::uint32_t first=0;
    double fine=0,rootHz=0;
    std::size_t emitted() const noexcept {return history.points.size()-first;}

    void trim(const PlaybackEvent &on,std::uint64_t end,const Channel &track){
        while(!history.points.empty() && history.points.back().frame>=std::int64_t(end))history.points.pop_back();
        const auto &points=history.points;
        first=std::uint32_t(std::upper_bound(points.begin(),points.end(),std::int64_t(on.frame),
            [](auto frame,const auto &point){return frame<point.frame;})-points.begin());
        if(track.kind=="sampler" && track.sampler.tempoSync){
            fine=std::exp2(track.sampler.fineCents/1200);
            rootHz=track.sampler.rootHz;
        }
    }
    PlaybackEvent event(const PlaybackEvent &on,std::uint32_t index) const noexcept {
        const auto &point=history.points[index];
        PlaybackEvent e{std::uint64_t(point.frame),on.id,point.hz,on.velocity,false,on.channel,true};
        e.sampleOffsetSeconds=on.sampleOffsetSeconds;
        e.pluginProgramReceiver=on.pluginProgramReceiver;
        if(e.pluginProgramReceiver)e.midi=on.midi;
        e.hasPitchHistory=true;
        e.pitchOriginFrame=on.pitchOriginFrame;
        e.pitchAnchorFrame=e.frame;
        e.frequencySeconds=point.integral;
        if(rootHz){
            const double previous=index==first?on.hz:history.points[index-1].hz;
            e.tempoPitchFromIdentity=(previous*fine)/rootHz==1. && (point.hz*fine)/rootHz!=1.;
            if(e.tempoPitchFromIdentity)e.playback=on.playback;
        }
        return e;
    }
};

// Built-in instruments without MIDI state have no cross-note dependency.
// The note-on, note-off and expression ranges are disjoint across workers.
inline void compileSweepVoices(std::vector<SweepVoice> &jobs,RenderPlan &plan,const Document &doc,
                               double rate,const PlaybackCancellation &cancel){
    const auto budget=playbackPitchBudget(rate);
    auto &events=plan.events.edit();
    std::atomic<std::uint64_t> total{0};
    sweepRanges(jobs.size(),8,[&](auto first,auto last){
        for(auto i=first;i<last;++i){
            auto &job=jobs[i];
            auto &on=events[job.onset];
            auto &off=events[job.onset+1];
            std::uint64_t work=0;
            job.history=compilePitchHistory(*job.note,plan.tempo,doc.referenceHz,rate,job.originBeat,
                on.frame,off.frame,job.elapsed,work,cancel,{},job.reference);
            if(total.fetch_add(work,std::memory_order_relaxed)+work>budget)
                throw std::runtime_error("Playback pitch history limit exceeded");
            on.playback.originFrame=job.history.origin;
            job.history.assign(on,rate);
            job.history.assign(off,rate);
            job.trim(on,off.frame,doc.channels[on.channel]);
            for(auto j=job.onset+2;j<job.after;++j)events[j].hz=on.hz;
        }
    });
}

struct SweepKey {
    // At a tie use Off, On, pitches in authored voice order, then expression.
    static constexpr std::uint32_t pitch=2,expression=UINT32_MAX;
    std::uint64_t frame;
    std::uint32_t order,index;
    bool operator<(const SweepKey &b) const noexcept {
        return frame<b.frame || (frame==b.frame && order<b.order);
    }
};
inline void mergePitchEvents(PlaybackEvents &events,const std::vector<SweepVoice> &voices,
                             std::size_t count,bool paged,const PlaybackCancellation &cancel){
    const bool parallel=paged && count>=32768;
    // Directly distribute the keys to time bins. Preserve authored order for
    // ties (including multiple same-frame gate and expression events).
    constexpr int bits=9;
    std::array<std::size_t,1u<<bits> offsets{};
    std::uint64_t maxFrame=0;
    for(auto &e:events)maxFrame=std::max(maxFrame,e.frame);
    const auto shift=std::max(0,int(std::bit_width(maxFrame))-bits);
    const auto bin=[&](std::uint64_t frame){return parallel?frame>>shift:0;};
    const auto visit=[&](auto emit){
        for(std::uint32_t i=0;i<events.size();++i){
            const auto &e=events[i];
            emit(SweepKey{e.frame,e.expression?SweepKey::expression:e.on?1u:0u,i});
        }
        for(std::uint32_t i=0;i<voices.size();++i){
            const auto &voice=voices[i];
            const auto &points=voice.history.points;
            for(auto j=voice.first;j<points.size();++j){
                if(!(j%4096))cancel.check();
                emit(SweepKey{std::uint64_t(points[j].frame),SweepKey::pitch+i,j});
            }
        }
    };
    if(parallel){
        visit([&](const SweepKey &key){++offsets[bin(key.frame)];});
        std::size_t end=0;
        for(auto &pos:offsets){const auto n=pos;pos=end;end+=n;}
    }
    auto keys=std::make_unique_for_overwrite<SweepKey[]>(count);
    visit([&](const SweepKey &key){keys[offsets[bin(key.frame)]++]=key;});
    sweepRanges(parallel?offsets.size():1,4,[&](auto first,auto last){
        std::size_t comparisons=0;
        for(auto i=first;i<last;++i){
            cancel.check();
            std::stable_sort(keys.get()+(i?offsets[i-1]:0),keys.get()+offsets[i],
                [&](const SweepKey &a,const SweepKey &b){
                    if(!(++comparisons%4096))cancel.check();
                    return a<b;
                });
        }
    });
    const auto makeEvent=[&](std::size_t i)->PlaybackEvent{
        if(!(i%4096))cancel.check();
        const auto &key=keys[i];
        if(key.order<SweepKey::pitch || key.order==SweepKey::expression)return events[key.index];
        const auto &voice=voices[key.order-SweepKey::pitch];
        return voice.event(events[voice.onset],key.index);
    };
    if(parallel)events.buildPages(count,makeEvent,[](auto n,auto run){sweepRanges(n,4,run);});
    else if(paged)events.buildPages(count,makeEvent);
    else{
        std::vector<PlaybackEvent> sorted;
        sorted.reserve(count);
        for(std::size_t i=0;i<count;++i)sorted.push_back(makeEvent(i));
        events=std::move(sorted);
    }
}
} // namespace cw
