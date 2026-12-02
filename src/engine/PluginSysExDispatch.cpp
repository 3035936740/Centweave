// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramDispatch.h"
#include "engine/CompiledPluginSysEx.h"
#include <algorithm>
#include <map>
#include <set>
namespace cw {
void appendPluginSysExDispatch(RenderPlan &p,const PlaybackCancellation &cancel){
    if(!p.pluginSysEx)return;const auto &data=*p.pluginSysEx;
    if(data.bindings.size()!=data.timeline.contexts.size())throw std::runtime_error("SysEx dispatch bindings missing");
    for(std::size_t i=0;i<data.timeline.events.size();++i){cancel.check();const auto &e=data.timeline.events[i];
        if(e.context>=data.bindings.size() || e.source>=data.timeline.sources.size())throw std::runtime_error("Invalid compiled SysEx reference");
        if(p.pluginDispatch.size()>=3000000)throw std::runtime_error("Plugin dispatch schedule capacity exceeded");
        p.pluginDispatch.push_back({e.frame,i,false,false,true});
    }
}
void orderPluginSysExDispatch(RenderPlan &p,const PlaybackCancellation &cancel){
    const auto &data=*p.pluginSysEx;using Key=std::pair<std::size_t,std::uint64_t>;
    std::set<Key> contexts;for(const auto &b:data.bindings)contexts.emplace(b.channel,b.context);
    if(data.wireExport){for(const auto &e:p.midiEvents)contexts.emplace(e.channel,e.address.context);for(const auto &e:p.events)contexts.emplace(e.channel,e.midi.context);}
    auto key=[&](const auto &r)->Key{
        if(r.sysEx){const auto &e=data.timeline.events[r.index];const auto &b=data.bindings[e.context];return {b.channel,b.context};}
        if(r.midi){const auto &e=p.midiEvents[r.index];return {e.channel,e.address.context};}
        const auto &e=p.events[r.index];return {e.channel,e.midi.context};
    };
    auto rank=[&](const auto &r){if(r.sysEx || r.midi)return 1;const auto &e=p.events[r.index];
        // Source-preserving SMF reconstructs the pre-trim keys before applying
        // any boundary command. This is a synthetic chase, not a captured On.
        // Rebuild the keys caught by CC66 before uncaught pre-trim keys.
        // Otherwise synthetic chase order can accidentally latch later keys
        // (or reject the export) when the source note array changes order.
        if(data.wireExport && e.on && !e.pitch && !e.expression && e.elapsedSeconds>0)return e.midiSostenuto?-2:-1;
        return e.pitch || e.expression?2:1;
    };
    auto release=[&](const auto &r){return !r.midi && !r.sysEx && !p.events[r.index].on;};
    auto at=[&](const auto &r){if(r.sysEx)return data.timeline.sources[data.timeline.events[r.index].source].beat;return r.midi?p.midiEvents[r.index].sourceBeat:p.events[r.index].playback.sourceBeat;};
    auto order=[&](const auto &r){if(r.sysEx)return data.timeline.sources[data.timeline.events[r.index].source].captureOrder;return r.midi?p.midiEvents[r.index].captureOrder:p.events[r.index].captureOrder;};
    for(std::size_t first=0;first<p.pluginDispatch.size();){
        cancel.check();auto last=first+1;while(last<p.pluginDispatch.size() && p.pluginDispatch[last].frame==p.pluginDispatch[first].frame)++last;
        std::map<Key,std::vector<std::size_t>> groups;
        for(auto i=first;i<last;++i){const auto &r=p.pluginDispatch[i];if(r.midi && p.midiEvents[r.index].kind!=0)continue;const auto k=key(r);if(contexts.contains(k))groups[k].push_back(i);}
        for(const auto &[unused,positions]:groups){
            struct Anchors {bool all=true,commands=true,cc=false,sysex=false;std::set<std::uint64_t> orders;};
            std::map<double,Anchors> anchors;
            for(auto i:positions){const auto &r=p.pluginDispatch[i];if(rank(r)!=1)continue;
                const auto beat=at(r);if(!std::isfinite(beat) || beat<0)throw std::runtime_error("Mixed plugin dispatch source position missing");
                const auto o=order(r);
                if(release(r) && !o)continue;
                auto &a=anchors[beat];const bool valid=o && a.orders.insert(o).second;
                a.all&=valid;if(r.midi || r.sysEx)a.commands&=valid;a.cc|=r.midi;a.sysex|=r.sysEx;
            }
            for(const auto &[beat,a]:anchors)if(a.cc && a.sysex && !a.commands)throw std::runtime_error("Ambiguous mixed plugin dispatch order; restore capture anchors or separate events");
            std::vector<RenderPlan::PluginDispatch> refs;refs.reserve(positions.size());for(auto i:positions)refs.push_back(p.pluginDispatch[i]);
            std::stable_sort(refs.begin(),refs.end(),[&](const auto &a,const auto &b){
                cancel.check();const auto x=rank(a),y=rank(b);if(x!=y)return x<y;if(x!=1)return false;
                const auto ab=at(a),bb=at(b);if(ab!=bb)return ab<bb;
                const auto anchor=anchors.find(ab);
                if(anchor==anchors.end())return false; // Only unanchored releases at this beat.
                const auto &v=anchor->second;
                // Release first at a true tie without complete capture
                // order, after comparing the musical positions.
                const bool ar=release(a) && (!v.all || !order(a));
                const bool br=release(b) && (!v.all || !order(b));
                if(ar || br)return ar && !br;
                if(v.all)return order(a)<order(b);
                const bool ac=a.midi || a.sysEx,bc=b.midi || b.sysEx;if(ac!=bc)return ac;
                if(ac && v.commands)return order(a)<order(b);
                if(a.midi && b.midi)return p.midiEvents[a.index].sourceIndex<p.midiEvents[b.index].sourceIndex;
                return false;
            });
            for(std::size_t i=0;i<positions.size();++i){
                auto &r=refs[i];
                if(rank(r)==1)r.captureOrdered=order(r) && anchors.at(at(r)).all;
                p.pluginDispatch[positions[i]]=r;
            }
        }
        first=last;
    }
}
std::optional<PreparedSysExDispatch> resolvePreparedSysEx(const RenderPlan &p,const RenderPlan::PluginDispatch &r) noexcept {
    if(!p.pluginSysEx || !r.sysEx || r.midi || r.index>=p.pluginSysEx->timeline.events.size())return std::nullopt;
    const auto &data=*p.pluginSysEx;const auto &e=data.timeline.events[r.index];
    if(r.frame!=e.frame || e.context>=data.bindings.size() || e.source>=data.timeline.sources.size())return std::nullopt;
    const auto &b=data.bindings[e.context];
    return PreparedSysExDispatch{b.channel,b.context,{data.timeline.sources[e.source].bytes}};
}
bool dispatchPreparedSysEx(const RenderPlan &p,const RenderPlan::PluginDispatch &r,std::span<IInstrument *const> sources){
    const auto event=resolvePreparedSysEx(p,r);
    if(!event || event->channel>=sources.size())return false;
    auto *source=sources[event->channel];
    return source && source->usesPreparedProgramReceivers() && event->message.valid() &&
        source->sendContextSysExBatch(event->context,{&event->message,1});
}
void validateMappedSysExOrder(const Document &d,const RenderPlan &p,const PlaybackCancellation &cancel){
    if(!p.pluginSysEx)return;
    using Scope=std::pair<std::size_t,std::uint64_t>;std::set<Scope> mapped;
    for(const auto &b:p.pluginSysEx->bindings)if(d.channels[b.channel].kind=="vst3")mapped.emplace(b.channel,b.context);
    if(mapped.empty())return;
    std::map<std::uint64_t,const RenderPlan::PluginProgramReceiver *> receivers;
    for(const auto &r:p.pluginProgramReceivers)receivers.emplace(r.key,&r);
    std::map<std::uint64_t,bool> active;std::uint64_t frame=UINT64_MAX;
    auto activate=[&](std::uint64_t key){if(!receivers.contains(key))throw std::runtime_error("Mapped SysEx receiver missing");active.try_emplace(key,false);};
    auto forbidden=[](){throw std::runtime_error(mappedMidiControlOrderError);};
    for(const auto &ref:p.pluginDispatch){cancel.check();
        if(frame!=ref.frame){frame=ref.frame;for(auto &[unused,queued]:active)queued=false;}
        if(ref.sysEx){const auto &e=p.pluginSysEx->timeline.events[ref.index];const auto &b=p.pluginSysEx->bindings[e.context];
            if(!mapped.contains({b.channel,b.context}))continue;
            for(auto &[key,queued]:active){const auto &r=*receivers.at(key);if(r.channel==b.channel && r.address.context==b.context)queued=true;}
        }else if(ref.midi){const auto &e=p.midiEvents[ref.index];if(e.kind>=3)continue;if(!mapped.contains({e.channel,e.address.context}))continue;
            if(e.kind==1){activate(e.pluginProgramReceiver);continue;}
            if(e.kind==2){std::erase_if(active,[&](const auto &a){const auto &r=*receivers.at(a.first);return r.channel==e.channel && r.address==e.address;});continue;}
            for(const auto &[key,queued]:active){const auto &r=*receivers.at(key);if(r.channel!=e.channel || r.address.context!=e.address.context || !queued)continue;
                if(e.messageKind==MidiControlKind::ProgramChange){if(r.address.channel!=e.address.channel)forbidden();}
                else if(e.controller!=123)forbidden();
            }
            if(e.messageKind==MidiControlKind::ProgramChange)activate(e.pluginProgramReceiver);
        }else{const auto &e=p.events[ref.index];if(e.on && !e.pitch && !e.expression && mapped.contains({e.channel,e.midi.context})){activate(e.pluginProgramReceiver);active[e.pluginProgramReceiver]=true;}}
    }
}
} // namespace cw
