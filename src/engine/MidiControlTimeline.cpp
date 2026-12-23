// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/MidiControlTimeline.h"
#include "engine/AudioEngine.h"
#include "engine/MidiPlayback.h"
#include "instruments/sampler/SamplerMidiState.h"
#include <map>
#include <ranges>
#include <tuple>
namespace cw {
MidiControlSnapshot MidiControlTimeline::snapshot(std::uint64_t frame,bool inclusive) const noexcept {
    const auto it=inclusive?std::upper_bound(points.begin(),points.end(),frame,[](auto f,const auto &p){return f<p.frame;}):std::lower_bound(points.begin(),points.end(),frame,[](const auto &p,auto f){return p.frame<f;});
    if(it==points.begin())return {};const auto &p=*(it-1);const auto all=std::span<const std::uint8_t>(bytes);return {all.subspan(p.offset,p.size),all.subspan(p.tailOffset,p.tailSize),p.killFrame,p.prefixKillBeat,p.pressureReset,p.brightnessReset};
}
std::span<const std::uint8_t> MidiControlTimeline::at(std::uint64_t frame,bool inclusive) const noexcept {return snapshot(frame,inclusive).state;}

bool sameMidiChannel(const RenderPlan &a,const RenderPlan &b,std::size_t channel,bool ignoreSourceIndex){
    return firstMidiChannelChange(a,b,channel,ignoreSourceIndex)==UINT64_MAX;
}
std::uint64_t firstMidiChannelChange(const RenderPlan &a,const RenderPlan &b,std::size_t channel,bool ignoreSourceIndex,
    bool ignoreSamplerMix,std::uint64_t fromFrame){
    // These controls change the output mix without reconstructing a stretch voice.
    const auto mix=[&](MidiControlKind kind,unsigned cc){
        return ignoreSamplerMix && kind==MidiControlKind::Controller && (cc==7 || cc==10 || cc==11);
    };
    const auto keep=[&](const auto &event){
        return event.frame>=fromFrame && event.channel==channel && !(event.kind==0 && mix(event.messageKind,event.controller));
    };
    const auto keepPrefix=[&](const auto &command){return !mix(command.kind,command.controller);};
    auto i=a.midiEvents.begin(),j=b.midiEvents.begin();
    for(;;){while(i!=a.midiEvents.end() && !keep(*i))++i;while(j!=b.midiEvents.end() && !keep(*j))++j;
        const auto changed=std::min(i==a.midiEvents.end()?UINT64_MAX:i->frame,j==b.midiEvents.end()?UINT64_MAX:j->frame);
        if(i==a.midiEvents.end() || j==b.midiEvents.end())return changed;
        auto x=*i,y=*j;
        if(x.kind==1 && y.kind==1){
            const auto &u=a.midiInitial[x.value],&v=b.midiInitial[y.value];
            if(u.channel!=v.channel || u.midiChannel!=v.midiChannel || u.prefixKillBeat!=v.prefixKillBeat ||
                (ignoreSamplerMix?!std::ranges::equal(u.prefix|std::views::filter(keepPrefix),v.prefix|std::views::filter(keepPrefix)):
                    u.prefix!=v.prefix))return changed;
            x.value=y.value=0;
        }
        // In a source replacement, changes on another channel can shift
        // pattern row indices without changing this sorted receiver stream.
        if(ignoreSourceIndex)x.sourceIndex=y.sourceIndex;
        if(x!=y)return changed;++i;++j;
    }
}
bool isLivePluginPerformanceController(unsigned controller) noexcept {
    return controller==7 || controller==10 || controller==11 || controller==64 || controller==66;
}
bool sameMidiChannelExceptPerformanceControls(const RenderPlan &a,const RenderPlan &b,std::size_t channel){
    const auto otherEvent=[channel](const auto &event){
        return event.channel==channel && !event.lazyControlScope && !(event.kind==0 && event.messageKind==MidiControlKind::Controller &&
                                           isLivePluginPerformanceController(event.controller));
    };
    return std::ranges::equal(a.midiEvents|std::views::filter(otherEvent),
                              b.midiEvents|std::views::filter(otherEvent),
        [](auto previous,const auto &next){
            // Adding or deleting a controller can renumber the remaining rows.
            previous.sourceIndex=next.sourceIndex;
            // The MIDI initial table can shift when a lazy scope appears.
            if(previous.kind==1 && next.kind==1)previous.value=next.value;
            return previous==next;
        });
}
namespace {
using Key=std::tuple<std::size_t,std::uint64_t,unsigned>;
Key key(std::size_t ch,MidiControlAddress a){return {ch,a.context,a.channel};}
SamplerMidiState prefixState(const std::vector<MidiControlCommand> &prefix){
    SamplerMidiState s;for(const auto &m:prefix)if(m.kind!=MidiControlKind::Controller || !s.apply(m.controller,m.value))throw std::runtime_error("Unsupported sampler MIDI history");return s;
}
}
std::vector<MidiControlTimeline> compileNativeControlTimelines(const RenderPlan &old,RenderPlan &next,std::uint32_t mask,const PlaybackCancellation &cancel,std::span<IInstrument *const> receivers,
        std::span<const std::vector<std::uint8_t>> defaults){
    auto receiver=[&](std::size_t ch){return ch<receivers.size()?receivers[ch]:nullptr;};
    std::map<Key,MidiControlTimeline> lines;
    auto line=[&](std::size_t ch,MidiControlAddress a)->MidiControlTimeline &{auto &v=lines[key(ch,a)];v.channel=ch;v.address=a;return v;};
    for(const auto *plan:std::array<const RenderPlan *,2>{&old,&next}){
        for(const auto &e:plan->midiEvents){cancel.check();if(!(mask&(std::uint32_t(1)<<e.channel)))continue;auto &v=line(e.channel,e.address);v.start=std::min(v.start,e.frame);v.end=std::max(v.end,e.frame+1);}
        plan->events.chasePrefix(plan->events.size(),[&](const auto &e){
            cancel.check();
            if(!e.on || e.pitch || e.expression || !(mask&(std::uint32_t(1)<<e.channel)))return;
            auto &v=line(e.channel,e.midi);
            v.start=std::min(v.start,e.frame);
            if(e.midi.context==UINT64_MAX)v.end=std::max(v.end,plan->length+1);
        });
    }
    struct State {SamplerMidiState value;std::int64_t kill=INT64_MIN;double prefixKill=-1;std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;};
    std::map<Key,State> states;std::size_t totalBytes=0,totalPoints=0;
    auto emit=[&](MidiControlTimeline &v,std::uint64_t frame,bool active,const State &s){
        cancel.check();
        const auto native=s.value.bytes();
        std::vector<std::uint8_t> prepared;
        std::span<const std::uint8_t> data(native.data(),s.value.encodedSize());
        if(active && receiver(v.channel)){
            prepared=receiver(v.channel)->midiControlState(v.address);
            data=prepared;
        }else if(active && v.address.context==UINT64_MAX && v.channel<defaults.size() && !defaults[v.channel].empty()){
            data=defaults[v.channel];
        }
        const auto size=active?data.size():0;
        if(!v.points.empty()){const auto &p=v.points.back();if(p.size==size && p.killFrame==s.kill && p.prefixKillBeat==s.prefixKill && p.pressureReset==s.pressureReset && p.brightnessReset==s.brightnessReset && (!size || std::equal(data.begin(),data.end(),v.bytes.begin()+p.offset)))return;}
        const auto offset=v.bytes.size();std::size_t tailOffset=0,tailSize=0;if(!v.points.empty()){tailOffset=v.points.back().tailOffset;tailSize=v.points.back().tailSize;}
        if(size){if((totalBytes+=size)>16*1024*1024)throw std::runtime_error("MIDI control snapshot byte budget exceeded");v.bytes.insert(v.bytes.end(),data.begin(),data.end());tailOffset=offset;tailSize=size;}
        MidiControlTimeline::Point point{frame,offset,size,tailOffset,tailSize,s.kill,s.prefixKill,s.pressureReset,s.brightnessReset};
        if(!v.points.empty() && v.points.back().frame==frame)v.points.back()=point;
        else {if(++totalPoints>1000000)throw std::runtime_error("MIDI control snapshot point budget exceeded");v.points.push_back(point);}
    };
    next.events.chasePrefix(next.events.size(),[&](const auto &e){
        if(!e.on || e.pitch || e.expression || !(mask&(std::uint32_t(1)<<e.channel)) || e.midi.context!=UINT64_MAX)return;
        auto &v=line(e.channel,e.midi);
        if(!v.points.empty())return;
        if(receiver(e.channel) && !receiver(e.channel)->beginMidiControls(e.midi))
            throw std::runtime_error("Native default MIDI controller failed");
        emit(v,0,true,{});
    });
    for(const auto &e:next.midiEvents){cancel.check();if(e.kind==3)continue;if(!(mask&(std::uint32_t(1)<<e.channel)))continue;auto &v=line(e.channel,e.address);auto &s=states[key(e.channel,e.address)];
        if(e.kind==1){auto &initial=next.midiInitial[e.value];s={};s.prefixKill=initial.prefixKillBeat;s.pressureReset=e.pressureReset;s.brightnessReset=e.brightnessReset;if(auto *r=receiver(e.channel)){r->endMidiControls(e.address);if(!r->beginMidiControls(e.address))throw std::runtime_error("Native MIDI controller initialization failed");for(const auto &m:initial.prefix){cancel.check();if(!(m.kind==MidiControlKind::ProgramChange?r->programChange(e.address,m.controller):r->controlChange(e.address,m.controller,m.value)))throw std::runtime_error("Native MIDI prefix rejected");}initial.state=r->midiControlState(e.address);}else s.value=prefixState(initial.prefix);emit(v,e.frame,true,s);}
        else if(e.kind==2){emit(v,e.frame,false,s);if(receiver(e.channel))receiver(e.channel)->endMidiControls(e.address);}
        else if(e.kind==4 || e.kind==5){auto *r=receiver(e.channel);if(!(r?r->setPlaybackMasterExpression(e.address,e.masterValue,e.kind==5):s.value.setMaster(e.masterValue,e.kind==5)))throw std::runtime_error("Native manager expression history rejected");emit(v,e.frame,true,s);}
        else {if(auto *r=receiver(e.channel)){if(!(e.messageKind==MidiControlKind::ProgramChange?r->programChange(e.address,e.controller):r->controlChange(e.address,e.controller,e.value)))throw std::runtime_error("Native MIDI control history rejected");}else if(e.messageKind!=MidiControlKind::Controller || !s.value.apply(e.controller,e.value))throw std::runtime_error("Unsupported sampler MIDI control update");if(e.messageKind==MidiControlKind::Controller){if(e.controller==120)s.kill=std::int64_t(e.frame);if(e.controller==121)s.pressureReset=std::int64_t(e.frame);if(e.controller==74)s.brightnessReset=std::int64_t(e.frame);}emit(v,e.frame,true,s);}
    }
    std::vector<MidiControlTimeline> result;result.reserve(lines.size());for(auto &[unused,v]:lines)result.push_back(std::move(v));
    std::sort(result.begin(),result.end(),[](const auto &a,const auto &b){return a.start<b.start;});
    auto tree=[&](auto &&self,std::size_t first,std::size_t last)->std::uint64_t{if(first==last)return 0;cancel.check();auto mid=first+(last-first)/2;return result[mid].maxEnd=std::max({result[mid].end,self(self,first,mid),self(self,mid+1,last)});};tree(tree,0,result.size());return result;
}
void prepareRetargetedMidiPlan(RenderPlan &next,const PreparedMidiPlayback &saved,std::uint32_t mask,const std::vector<MidiControlTimeline> &lines,const PlaybackCancellation &cancel,std::uint32_t independentMask){
    for(auto &initial:next.midiInitial){cancel.check();if(initial.lazyControlScope || (independentMask&(std::uint32_t(1)<<initial.channel)))continue;if(mask&(std::uint32_t(1)<<initial.channel)){if(initial.state.empty()){const auto state=prefixState(initial.prefix);const auto bytes=state.bytes();initial.state.assign(bytes.begin(),bytes.begin()+state.encodedSize());}}
        else {const auto it=std::find_if(saved.initial.begin(),saved.initial.end(),[&](const auto &v){return v.channel==initial.channel && v.midiChannel==initial.midiChannel && v.prefix==initial.prefix && v.prefixKillBeat==initial.prefixKillBeat;});if(it==saved.initial.end())throw std::runtime_error("Unprepared unchanged MIDI receiver");initial.state=it->state;}
    }
    auto chase=chaseMidiPlayback(next,next.loopStart,false);next.loopHeld=std::move(chase.notes);next.loopMidi=std::move(chase.contexts);
    std::map<Key,const MidiControlTimeline *> lookup;for(const auto &v:lines)lookup.emplace(key(v.channel,v.address),&v);
    for(auto &state:next.loopMidi){cancel.check();if(independentMask&(std::uint32_t(1)<<state.channel))continue;if(mask&(std::uint32_t(1)<<state.channel)){const auto it=lookup.find(key(state.channel,state.address));if(it==lookup.end())throw std::runtime_error("Missing loop MIDI control timeline");const auto bytes=it->second->at(next.loopStart,false);if(bytes.empty())throw std::runtime_error("Inactive loop MIDI controller");state.state.assign(bytes.begin(),bytes.end());}
        else {const auto it=std::find_if(saved.loop.begin(),saved.loop.end(),[&](const auto &v){return v.channel==state.channel && v.address==state.address;});if(it==saved.loop.end())throw std::runtime_error("Missing unchanged loop MIDI state");state.state=it->state;}
    }
}
}
