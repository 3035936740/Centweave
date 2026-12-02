// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramDispatch.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackNoteDispatch.h"
#include <map>
#include <set>
#include <tuple>
#include <cmath>
#include <algorithm>
namespace cw {
void compilePluginProgramDispatch(RenderPlan &p,const PlaybackCancellation &cancel){
    p.pluginDispatch.clear();if(p.pluginProgramReceivers.empty())return;
    using Scope=std::tuple<std::size_t,std::uint64_t,unsigned>;
    auto scope=[](std::size_t c,MidiControlAddress a){return Scope{c,a.context,a.channel};};
    std::set<Scope> scopes;
    std::map<Scope,unsigned> sharedModeChannels;
    for(const auto &r:p.pluginProgramReceivers){
        scopes.insert(scope(r.channel,r.address));
        for(unsigned channel=0,mask=r.modeChannels;mask;++channel,mask>>=1)if(mask&1){
            const Scope member{r.channel,r.address.context,channel};
            scopes.insert(member);
            sharedModeChannels.emplace(member,r.address.channel);
        }
    }
    const auto orderScope=[&](std::size_t channel,MidiControlAddress address){
        const auto member=scope(channel,address);
        // One native receiver sees all of its channels in capture order.
        const auto shared=sharedModeChannels.find(member);
        return shared==sharedModeChannels.end()?member:Scope{channel,address.context,shared->second};
    };
    for(std::size_t i=0;i<p.midiEvents.size();++i){cancel.check();const auto &e=p.midiEvents[i];if(scopes.contains(scope(e.channel,e.address)))p.pluginDispatch.push_back({e.frame,i,true});}
    for(std::size_t i=0;i<p.events.size();++i){cancel.check();const auto &e=p.events[i];if(e.pluginProgramReceiver)p.pluginDispatch.push_back({e.frame,i,false});}
    if(p.pluginSysEx)appendPluginSysExDispatch(p,cancel);
    std::stable_sort(p.pluginDispatch.begin(),p.pluginDispatch.end(),[](const auto &a,const auto &b){return a.frame<b.frame;});
    for(std::size_t first=0;first<p.pluginDispatch.size();){
        cancel.check();auto last=first+1;while(last<p.pluginDispatch.size() && p.pluginDispatch[last].frame==p.pluginDispatch[first].frame)++last;
        std::map<Scope,std::vector<std::size_t>> groups;
        for(auto i=first;i<last;++i){const auto &r=p.pluginDispatch[i];
            if(r.sysEx)continue;
            if(r.midi){const auto &e=p.midiEvents[r.index];if(e.kind==0)groups[orderScope(e.channel,e.address)].push_back(i);}
            else{const auto &e=p.events[r.index];groups[orderScope(e.channel,e.midi)].push_back(i);}
        }
        for(const auto &[unused,positions]:groups){
            struct Anchors {bool complete=true;std::set<std::uint64_t> orders;};
            std::map<double,Anchors> anchors;
            auto order=[&](const auto &r){return r.midi?p.midiEvents[r.index].captureOrder:p.events[r.index].captureOrder;};
            auto rank=[&](const auto &r){
                if(r.midi)return 1;
                const auto &e=p.events[r.index];
                if(e.pitch || e.expression)return 2;
                if(e.on && e.elapsedSeconds>0)return -1;
                return (e.on || e.captureOrder)?1:0;
            };
            auto beat=[&](const auto &r){return r.midi?p.midiEvents[r.index].sourceBeat:p.events[r.index].playback.sourceBeat;};
            bool chased=false;
            for(auto i:positions){
                const auto &ref=p.pluginDispatch[i];const auto priority=rank(ref);
                chased|=priority<0;
                if(priority!=1)continue;
                auto &a=anchors[beat(ref)];const auto o=order(ref);
                if(!o || !a.orders.insert(o).second)a.complete=false;
            }
            // Recreate the pre-trim keys before applying boundary commands.
            // Their earlier source beat does not participate in capture ties.
            if(!chased && (anchors.empty() || (anchors.size()==1 && !anchors.begin()->second.complete)))continue;
            std::vector<RenderPlan::PluginDispatch> refs;refs.reserve(positions.size());for(auto i:positions)refs.push_back(p.pluginDispatch[i]);
            // Distinct source beats may round to one frame. Only use capture
            // order within a beat whose entire group still has valid anchors.
            std::stable_sort(refs.begin(),refs.end(),[&](const auto &a,const auto &b){
                const auto x=rank(a),y=rank(b);if(x!=y)return x<y;if(x!=1)return false;
                const auto ab=beat(a),bb=beat(b);if(ab!=bb)return ab<bb;
                return anchors.at(ab).complete && order(a)<order(b);
            });
            for(std::size_t i=0;i<positions.size();++i){
                auto &ref=refs[i];ref.captureOrdered=rank(ref)==1 && anchors.at(beat(ref)).complete;
                p.pluginDispatch[positions[i]]=ref;
            }
        }
        first=last;
    }
    if(p.pluginSysEx)orderPluginSysExDispatch(p,cancel);
    for(std::size_t first=0;first<p.pluginDispatch.size();){
        auto last=first+1;while(last<p.pluginDispatch.size() && p.pluginDispatch[last].frame==p.pluginDispatch[first].frame)++last;
        auto rank=[&](const auto &r){if(r.midi && p.midiEvents[r.index].kind>=3)return 1;return !r.midi && !r.sysEx && (p.events[r.index].pitch || p.events[r.index].expression)?2:0;};
        if(std::any_of(p.pluginDispatch.begin()+first,p.pluginDispatch.begin()+last,[&](const auto &r){return rank(r)==1;}))
            std::stable_sort(p.pluginDispatch.begin()+first,p.pluginDispatch.begin()+last,[&](const auto &a,const auto &b){return rank(a)<rank(b);});
        first=last;cancel.check();
    }
}
bool dispatchPreparedProgramFrame(std::span<IInstrument *const> sources,const RenderPlan &p,std::uint64_t frame,double rate,std::size_t &cursor){
    return dispatchPreparedProgramFrame(sources,p,p.pluginDispatch,frame,rate,cursor);
}
bool dispatchPreparedProgramFrame(std::span<IInstrument *const> sources,const RenderPlan &p,std::span<const RenderPlan::PluginDispatch> dispatch,std::uint64_t frame,double rate,std::size_t &cursor){
    if(!std::isfinite(rate) || rate<=0 || cursor>dispatch.size() || (cursor<dispatch.size() && dispatch[cursor].frame<frame))return false;
    while(cursor<dispatch.size() && dispatch[cursor].frame==frame){
        const auto &r=dispatch[cursor];
        if(r.sysEx){if(r.midi || !dispatchPreparedSysEx(p,r,sources))return false;}
        else if(r.midi){if(r.index>=p.midiEvents.size())return false;const auto &e=p.midiEvents[r.index];if(e.channel>=sources.size() || !sources[e.channel] || !sources[e.channel]->usesPreparedProgramReceivers() || !dispatchMidiPlayback(*sources[e.channel],p,e))return false;}
        else{
            if(r.index>=p.events.size())return false;
            const auto &e=p.events[r.index];if(e.channel>=sources.size() || !sources[e.channel] || !sources[e.channel]->usesPreparedProgramReceivers())return false;
            auto &source=*sources[e.channel];
            if(e.expression)dispatchExpression(source,e);else if(e.pitch)source.setPitch(e.id,e.hz);else if(!e.on)source.noteOff(e.id);
            else{
                if(!restorePlaybackNote(source,e,frame,rate,0))return false;
                if((e.midiReleased || e.midiSostenuto) && !source.restoreMidiNoteState(e.id,e.midiReleased,e.midiSostenuto))return false;
            }
        }
        ++cursor;
    }return true;
}
}
