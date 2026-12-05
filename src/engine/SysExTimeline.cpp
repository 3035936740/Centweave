// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/SysExTimeline.h"
#include "core/ChannelSolo.h"
#include "core/ClipSourceWindow.h"
#include "core/MidiSysExData.h"
#include "core/MidiSysExProject.h"
#include <algorithm>
#include <map>
#include <limits>
namespace cw {
bool hasScheduledSysEx(const Document &d){
    if(std::ranges::none_of(d.patterns,[](const auto &pattern){return !pattern.midiSysEx.empty();}))return false;
    if(auto projected=projectClipPlayback(d))return hasScheduledSysEx(*projected);
    const bool solo=std::any_of(d.channels.begin(),d.channels.end(),[](const auto &c){return c.solo;});
    for(const auto &clip:d.clips){
        if(clip.muted)continue;
        const auto pattern=std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
        if(pattern==d.patterns.end() || pattern->midiSysEx.empty())continue;
        const auto window=clipSourceWindow(clip);
        for(const auto &event:pattern->midiSysEx){
            if(!clip.includesChannel(event.channelId))continue;
            if(!beatDifferenceLess(beatDifference(event.at,clip.sourceOffset),window))continue;
            const auto &id=clip.channelId.empty()?event.channelId:clip.channelId;
            const auto channel=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==id;});
            if(channel!=d.channels.end() && !channelMutedByMix(channel->muted, channel->solo, solo))return true;
        }
    }
    return false;
}
std::span<const std::size_t> SysExTimeline::history(std::size_t index,double position,bool inclusive) const {
    if(index>=contexts.size() || !std::isfinite(position))throw std::invalid_argument("Invalid SysEx history position");
    const auto &c=contexts[index];
    if(position<c.sourceOffset || position>c.sourceEnd)throw std::invalid_argument("SysEx history position outside Clip");
    const auto end=inclusive
        ?std::upper_bound(c.source.begin(),c.source.end(),position,[&](double at,auto id){return at<sources[id].beat;})
        :std::lower_bound(c.source.begin(),c.source.end(),position,[&](auto id,double at){return sources[id].beat<at;});
    return {c.source.data(),std::size_t(end-c.source.begin())};
}
SysExTimeline compileSysExTimeline(const Document &d,double rate,const std::function<void()> &cancel,SysExTimelineLimits limits){
    if(auto projected=projectClipPlayback(d))return compileSysExTimeline(*projected,rate,cancel,limits);
    auto check=[&]{if(cancel)cancel();};check();validate(d);
    if(!std::isfinite(rate) || rate<8000 || rate>384000)throw std::invalid_argument("Invalid sample rate");
    if(limits.contexts>65536 || limits.historyEntries>1000000)throw std::invalid_argument("Invalid SysEx timeline limits");
    SysExTimeline out;const TempoMap tempo(d);
    const bool solo=std::any_of(d.channels.begin(),d.channels.end(),[](const auto &c){return c.solo;});
    std::map<std::string,std::size_t> sourceIds;
    std::size_t bytes=0,entries=0;
    for(const auto &clip:d.clips){
        check();if(clip.muted)continue;
        const auto &p=*std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &v){return v.id==clip.patternId;});
        if(p.midiSysEx.empty())continue;
        const double length=clip.length.value(),period=clip.repeat?clip.loopLength.value():length,offset=clip.sourceOffset.value();
        const auto longestWindow=clipSourceWindow(clip);
        const auto cycles=clipCycleCount(clip);
        if(cycles>4096)throw std::runtime_error("Too many SysEx Clip repetitions");
        std::map<std::string,std::vector<const Pattern::SysExEvent *>> groups;
        for(const auto &e:p.midiSysEx){
            check();if(!clip.includesChannel(e.channelId))continue;
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &v){return v.id==id;});
            if(channelMutedByMix(c->muted, c->solo, solo))continue;
            // Ignore events outside even the longest source window before allocating.
            if(beatDifferenceLess(beatDifference(e.at,clip.sourceOffset),longestWindow))groups[id].push_back(&e);
        }
        for(auto &[channel,events]:groups){
            std::stable_sort(events.begin(),events.end(),[&](auto *a,auto *b){check();return beatDifference(a->at,b->at).whole<0;});
            for(auto first=events.begin();first!=events.end();){
                const auto last=std::find_if(first,events.end(),[&](auto *e){return e->at!=(*first)->at;});
                // A partial capture anchor cannot define a total order. Retain
                // stable source order for the entire ambiguous same-beat group.
                if(!p.midiCaptureId.empty() && std::all_of(first,last,[](auto *e){return e->order && e->orderAt==e->at;}))
                    std::stable_sort(first,last,[](auto *a,auto *b){return a->order<b->order;});
                first=last;
            }
            for(unsigned cycle=0;cycle<cycles;++cycle){
                check();const double start=clip.start.value()+cycle*period,window=std::min(period,length-cycle*period);
                const auto exactWindow=clipSourceWindow(clip,cycle);
                // A short final repetition may have neither a source prefix
                // nor an in-window message. It owns no SysEx receiver state.
                if(!beatDifferenceLess(beatDifference(events.front()->at,clip.sourceOffset),exactWindow))continue;
                if(out.contexts.size()>=limits.contexts)throw std::runtime_error("SysEx context capacity exceeded");
                SysExTimeline::Context context{clip.id,channel,cycle,start,start+window,offset,offset+window};
                const auto contextId=out.contexts.size();
                for(const auto *e:events){
                    check();const auto relative=beatDifference(e->at,clip.sourceOffset);
                    if(!beatDifferenceLess(relative,exactWindow))break;
                    if(entries>=limits.historyEntries)throw std::runtime_error("SysEx history capacity exceeded");++entries;
                    auto found=sourceIds.find(e->id);std::size_t id;
                    if(found==sourceIds.end()){
                        if(e->bytes.size()>maxProjectSysExBytes-bytes)throw std::runtime_error("SysEx payload capacity exceeded");
                        bytes+=e->bytes.size();id=out.sources.size();sourceIds.emplace(e->id,id);
                        out.sources.push_back({e->id,p.midiCaptureId,e->at.value(),
                            !p.midiCaptureId.empty() && e->order && e->orderAt==e->at?e->order:0,e->bytes});
                    }else id=found->second;
                    context.source.push_back(id);
                    if(relative.whole<0){++context.prefixCount;continue;}
                    const double beat=start+e->at.value()-offset;
                    const auto begin=tempo.secondsAt(start)*rate,end=tempo.secondsAt(start+window)*rate;
                    if(!std::isfinite(end) || end>double(std::numeric_limits<std::int64_t>::max())-1024)throw std::runtime_error("SysEx timeline exceeds frame capacity");
                    const auto first=std::uint64_t(std::llround(begin)),last=std::uint64_t(std::llround(end));
                    if(last>first)out.events.push_back({std::clamp(std::uint64_t(std::llround(tempo.secondsAt(beat)*rate)),first,last-1),beat,contextId,id});
                }
                out.contexts.push_back(std::move(context));
            }
        }
    }
    // Exact musical position precedes capture order; rounding to one sample must
    // not reverse two commands that occupied different source positions.
    std::stable_sort(out.events.begin(),out.events.end(),[&](const auto &a,const auto &b){
        check();if(a.frame!=b.frame)return a.frame<b.frame;if(a.beat!=b.beat)return a.beat<b.beat;
        return a.context<b.context;
    });
    check();return out;
}
} // namespace cw
