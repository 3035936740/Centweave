// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/MidiGateTimeline.h"
#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <unordered_set>
namespace cw {
MidiGateState midiGateAt(std::span<const MidiGatePoint> points,std::uint64_t at,bool inclusive) noexcept {
    const auto next=inclusive?std::upper_bound(points.begin(),points.end(),at,[](auto frame,const auto &p){return frame<p.frame;}):std::lower_bound(points.begin(),points.end(),at,[](const auto &p,auto frame){return p.frame<frame;});
    return next==points.begin()?MidiGateState{}:(next-1)->state;
}
MidiGateTimelines compileMidiGateTimelines(const RenderPlan &plan,std::span<const std::uint64_t> ids,const PlaybackCancellation &cancel){
    using Key=std::tuple<std::size_t,std::uint64_t,unsigned>;
    auto key=[](std::size_t channel,MidiControlAddress address){return Key{channel,address.context,address.channel};};
    std::unordered_set<std::uint64_t> wanted(ids.begin(),ids.end());std::set<Key> relevant;std::unordered_map<std::uint64_t,Key> addresses;
    struct Group {bool sustain=false,sostenuto=false;std::set<std::uint64_t> down,released,unprotected,captured,known;};
    std::map<Key,Group> groups;std::unordered_map<std::uint64_t,MidiGateState> states;MidiGateTimelines result;std::size_t points=0,actions=0;
    auto emit=[&](std::uint64_t id,MidiGateState state,std::uint64_t frame){
        cancel.check();if(++actions>4000000)throw std::runtime_error("Playback MIDI gate operation limit exceeded");if(!state.active){state.released=state.sostenuto=false;}auto &previous=states[id];if(previous==state)return;previous=state;
        auto &line=result[id];if(!line.empty() && line.back().frame==frame)line.back().state=state;
        else {if(++points>2000000)throw std::runtime_error("Playback MIDI gate point limit exceeded");line.push_back({frame,state});}
    };
    // A controller-free score cannot sustain or capture a key. Its gate
    // changes are fully described by the on/off entries retained in each page.
    if(plan.events.paged() && plan.midiEvents.empty()){
        plan.events.chasePrefix(plan.events.size(),[&](const PlaybackEvent &e){
            cancel.check();
            if(!e.pitch && !e.expression && wanted.contains(e.id))
                emit(e.id,{e.on && !e.midiReleased},e.frame);
        });
        return result;
    }
    for(const auto &e:plan.events){cancel.check();if(e.on && !e.pitch && !e.expression && wanted.contains(e.id)){const auto address=key(e.channel,e.midi);relevant.insert(address);addresses.emplace(e.id,address);}}
    auto remove=[&](Group &g,std::uint64_t id,std::uint64_t frame){g.down.erase(id);g.released.erase(id);g.unprotected.erase(id);g.captured.erase(id);emit(id,{},frame);};
    auto release=[&](Group &g,std::uint64_t id,std::uint64_t frame){auto state=states[id];if(!state.active || state.released)return;state.released=true;g.down.erase(id);
        if(g.sustain || (g.sostenuto && state.sostenuto)){g.released.insert(id);if(!state.sostenuto)g.unprotected.insert(id);emit(id,state,frame);}else remove(g,id,frame);
    };
    auto clear=[&](Group &g,std::uint64_t frame,bool killed=false){if(killed){for(const auto id:g.known)emit(id,{false,false,false,true},frame);g.down.clear();g.released.clear();g.unprotected.clear();}else{while(!g.down.empty())remove(g,*g.down.begin(),frame);while(!g.released.empty())remove(g,*g.released.begin(),frame);}g.captured.clear();};
    auto control=[&](Group &g,unsigned cc,unsigned value,std::uint64_t frame){
        if(cc==120){clear(g,frame,true);return;}
        if(cc==64){const bool down=value>=64;if(g.sustain==down)return;g.sustain=down;if(!down)while(!g.unprotected.empty())remove(g,*g.unprotected.begin(),frame);return;}
        if(cc==66){const bool down=value>=64;if(g.sostenuto==down)return;g.sostenuto=down;
            if(down){for(const auto id:g.down){auto state=states[id];state.sostenuto=true;g.captured.insert(id);emit(id,state,frame);}}
            else {while(!g.captured.empty()){const auto id=*g.captured.begin();g.captured.erase(id);auto state=states[id];state.sostenuto=false;if(state.released && !g.sustain)remove(g,id,frame);else {if(state.released)g.unprotected.insert(id);emit(id,state,frame);}}}return;
        }
        if(cc==121){g.sustain=g.sostenuto=false;while(!g.released.empty())remove(g,*g.released.begin(),frame);while(!g.captured.empty()){const auto id=*g.captured.begin();g.captured.erase(id);auto state=states[id];state.sostenuto=false;emit(id,state,frame);}return;}
        if(cc==123){while(!g.down.empty())release(g,*g.down.begin(),frame);}
    };
    std::size_t note=0,midi=0;
    while(note<plan.events.size() || midi<plan.midiEvents.size()){
        cancel.check();const auto nf=note<plan.events.size()?plan.events[note].frame:UINT64_MAX,cf=midi<plan.midiEvents.size()?plan.midiEvents[midi].frame:UINT64_MAX;
        if(cf<=nf){const auto &e=plan.midiEvents[midi++];const auto address=key(e.channel,e.address);if(!relevant.contains(address))continue;auto &g=groups[address];
            if(e.kind==2){clear(g,e.frame);groups.erase(address);}else if(e.kind==1){clear(g,e.frame);g.sustain=g.sostenuto=false;for(const auto &c:plan.midiInitial[e.value].prefix)if(c.kind==MidiControlKind::Controller)control(g,c.controller,c.value,e.frame);}else if(e.kind==0 && e.messageKind==MidiControlKind::Controller)control(g,e.controller,e.value,e.frame);
        }else{const auto &e=plan.events[note++];if(e.pitch || e.expression || !wanted.contains(e.id))continue;const auto address=addresses.find(e.id);if(address==addresses.end())continue;auto &g=groups[address->second];
            if(e.on){g.known.insert(e.id);MidiGateState state{true,e.midiReleased,e.midiSostenuto && g.sostenuto};if(state.released && !g.sustain && !state.sostenuto){emit(e.id,{},e.frame);continue;}if(state.released){g.released.insert(e.id);if(!state.sostenuto)g.unprotected.insert(e.id);}else g.down.insert(e.id);if(state.sostenuto)g.captured.insert(e.id);emit(e.id,state,e.frame);}
            else release(g,e.id,e.frame);
        }
    }
    return result;
}
}
