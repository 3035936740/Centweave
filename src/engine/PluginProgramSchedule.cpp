// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramSchedule.h"
#include "core/ChannelSolo.h"
#include "core/ClipSourceWindow.h"
#include "engine/MidiPlayback.h"
#include "engine/PluginProgramDispatch.h"
#include "engine/CompiledPluginSysEx.h"
#include "engine/PluginPatternInput.h"
#include <map>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace cw {
std::set<std::string> pluginProgramChannels(const Document &document,const PlaybackCancellation &cancel){
    std::set<std::string> result;
    const bool solo=std::any_of(document.channels.begin(),document.channels.end(),[](const auto &c){return c.solo;});
    for(const auto &clip:document.clips){
        cancel.check();if(clip.muted)continue;
        const auto pattern=std::find_if(document.patterns.begin(),document.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
        if(pattern==document.patterns.end())throw std::runtime_error("Program schedule pattern missing");
        for(const auto &state:pattern->pluginInputStates){
            cancel.check();if(!clip.includesChannel(state.channelId))continue;
            const auto &id=clip.channelId.empty()?state.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && patternPluginInput(*pattern,clip,*c))result.insert(id);
        }
        for(const auto &e:pattern->masterExpression){
            if(!clip.includesChannel(e.channelId))continue;
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && (c->kind=="clap" || c->kind=="vst3"))result.insert(id);
        }
        for(const auto &e:pattern->masterPitch){
            if(!clip.includesChannel(e.channelId))continue;
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && (c->kind=="clap" || c->kind=="vst3"))result.insert(id);
        }
        if(clip.sourceOffset.value()>0){
            auto include=[&](const std::string &id){const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});if(c!=document.channels.end() && (c->kind=="clap" || c->kind=="vst3"))result.insert(id);};
            for(const auto &note:pattern->notes){cancel.check();if(clip.includesChannel(note.channelId) && note.velocity>0)include(clip.channelId.empty()?note.channelId:clip.channelId);}
            for(const auto &event:pattern->midiControls){cancel.check();if(clip.includesChannel(event.channelId) && !event.consumed)include(clip.channelId.empty()?event.channelId:clip.channelId);}
        }
        for(const auto &event:pattern->midiControls){
            cancel.check();if(!clip.includesChannel(event.channelId) || event.consumed)continue;
            const auto &id=clip.channelId.empty()?event.channelId:clip.channelId;
            const auto channel=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            // CLAP raw MIDI controls need private DSP history even without a
            // Program Change or a recorded initial-state snapshot. VST3 mapped
            // passive parameters retain their lightweight state path; ordered
            // pedal capture and increment/reset commands require independent replay.
            if(channel!=document.channels.end() &&
               ((event.kind==MidiControlKind::ProgramChange && (channel->kind=="clap" || channel->kind=="vst3")) ||
                (event.kind==MidiControlKind::Controller && (channel->kind=="clap" || (channel->kind=="vst3" && pluginControllerNeedsHistory(event.controller))))))result.insert(id);
        }
        const auto sourceWindow=clipSourceWindow(clip);
        for(const auto &e:pattern->midiSysEx){cancel.check();if(!clip.includesChannel(e.channelId) || !beatDifferenceLess(beatDifference(e.at,clip.sourceOffset),sourceWindow))continue;
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && !channelMutedByMix(c->muted, c->solo, solo) && (c->kind=="clap" || c->kind=="vst3"))result.insert(id);
        }
    }
    return result;
}
std::uint64_t pluginProgramReceiverKey(std::string_view channel,MidiControlAddress address,std::string_view event){
    std::uint64_t hash=14695981039346656037ull;
    auto byte=[&](unsigned char v){hash^=v;hash*=1099511628211ull;};
    auto number=[&](std::uint64_t value){for(unsigned i=0;i<8;++i){byte(value&255);value>>=8;}};
    auto text=[&](std::string_view value){number(value.size());for(unsigned char c:value)byte(c);};
    text(channel);number(address.context);number(address.channel);text(event);return hash?hash:1;
}
// A channel mode on one port and subsequent notes on other MIDI channels
// must reach the same plugin instance. Keep the destination channels on the
// events. The shared receiver is still private to this Clip occurrence.
static void shareChannelModeReceivers(const Document &document,RenderPlan &plan,const PlaybackCancellation &cancel){
    using Scope=std::pair<std::size_t,std::uint64_t>;
    struct Group {
        std::optional<unsigned> basicChannel;
        std::vector<std::size_t> receivers;
        unsigned baselineCount=0;
        bool separate=false;
    };
    std::map<Scope,Group> groups;
    const auto setsMode=[](unsigned cc){return cc>=124 && cc<=127;};
    for(const auto &dispatch:plan.pluginDispatch){
        if(!dispatch.midi)continue;
        cancel.check();
        const auto &e=plan.midiEvents[dispatch.index];
        if(document.channels[e.channel].kind!="clap")continue;
        if(e.kind==0 && e.messageKind==MidiControlKind::Controller && setsMode(e.controller))
            groups[{e.channel,e.address.context}].basicChannel=e.address.channel;
        if(e.kind==1){
            const auto &prefix=plan.midiInitial[e.value].prefix;
            if(std::any_of(prefix.begin(),prefix.end(),[&](const auto &cc){
                return cc.kind==MidiControlKind::Controller && setsMode(cc.controller);
            }))groups[{e.channel,e.address.context}].basicChannel=e.address.channel;
        }
    }
    std::unordered_map<const RenderPlan::PluginProgramInput *,std::optional<unsigned>> initialModes;
    for(const auto &receiver:plan.pluginProgramReceivers){
        cancel.check();
        if(document.channels[receiver.channel].kind!="clap")continue;
        const auto &input=plan.pluginProgramHistories[receiver.history].input;
        if(!input)continue;
        const auto [profile,inserted]=initialModes.try_emplace(input.get());
        if(inserted){
            using Kind=Pattern::PluginInputControl::Kind;
            for(auto control=input->state.controls.rbegin();control!=input->state.controls.rend();++control){
                cancel.check();
                if(control->kind==Kind::Controller && setsMode(control->number)){
                    profile->second=control->channel;
                    break;
                }
            }
        }
        if(profile->second){
            auto &group=groups[{receiver.channel,receiver.address.context}];
            if(!group.basicChannel)group.basicChannel=profile->second;
        }
    }
    if(groups.empty())return;
    const auto keepSeparate=[&](std::size_t channel,std::uint64_t context){
        if(const auto group=groups.find({channel,context});group!=groups.end())
            group->second.separate=true;
    };
    // Program, CC and SysEx can follow their order on the raw receiver.
    // Independent MPE manager expression needs its own routing.
    for(const auto &e:plan.midiEvents){
        cancel.check();
        if(e.kind>=3)keepSeparate(e.channel,e.address.context);
    }
    for(std::size_t i=0;i<plan.pluginProgramReceivers.size();++i){
        cancel.check();
        const auto &receiver=plan.pluginProgramReceivers[i];
        if(const auto group=groups.find({receiver.channel,receiver.address.context});group!=groups.end()){
            group->second.baselineCount+=receiver.event==SIZE_MAX;
            group->second.receivers.push_back(i);
        }
    }
    std::unordered_map<std::uint64_t,std::uint64_t> redirects;
    for(const auto &entry:groups){
        cancel.check();
        const auto &group=entry.second;
        if(group.separate || group.baselineCount<2 || !group.basicChannel)continue;
        const auto isBaseline=[&](auto i){return plan.pluginProgramReceivers[i].event==SIZE_MAX;};
        auto first=std::find_if(group.receivers.begin(),group.receivers.end(),[&](auto i){
            return isBaseline(i) && plan.pluginProgramReceivers[i].address.channel==*group.basicChannel;
        });
        // A prefix-only mode channel need not have a scheduled receiver.
        if(first==group.receivers.end())first=std::find_if(group.receivers.begin(),group.receivers.end(),isBaseline);
        const auto primaryIndex=*first;
        auto &primary=plan.pluginProgramReceivers[primaryIndex];
        primary.modeChannels=std::uint16_t(1u<<primary.address.channel);
        for(const auto index:group.receivers)if(index!=primaryIndex){
            const auto &other=plan.pluginProgramReceivers[index];
            primary.modeChannels|=std::uint16_t(1u<<other.address.channel);
            primary.modePrograms|=other.event!=SIZE_MAX;
            primary.selectedAt=std::min(primary.selectedAt,other.selectedAt);
            primary.notes+=other.notes;
            primary.lastNoteOn=std::max(primary.lastNoteOn,other.lastNoteOn);
            primary.retireAt=std::max(primary.retireAt,other.retireAt);
            redirects.emplace(other.key,primary.key);
        }
    }
    if(redirects.empty())return;
    const auto redirect=[&](auto &events){
        for(auto &e:events){
            cancel.check();
            if(const auto key=redirects.find(e.pluginProgramReceiver);key!=redirects.end())
                e.pluginProgramReceiver=key->second;
        }
    };
    redirect(plan.events);redirect(plan.loopHeld);
    // Begin/end events still describe the MIDI channel scopes. Route each
    // begin to the shared receiver and close it at the primary scope's end.
    redirect(plan.midiEvents);
    std::erase_if(plan.pluginProgramReceivers,[&](const auto &r){return redirects.contains(r.key);});
    compilePluginProgramDispatch(plan,cancel);
}

void compilePluginProgramSchedule(const Document &document,RenderPlan &plan,const PlaybackCancellation &cancel,const std::set<std::string> &independent){
    plan.pluginProgramReceivers.clear();plan.pluginProgramHistories.clear();plan.pluginDispatch.clear();
    if(plan.midiEvents.empty())return;
    auto programChannels=pluginProgramChannels(document,cancel);programChannels.insert(independent.begin(),independent.end());
    if(programChannels.empty())return;
    // An override merges all Pattern lanes into its target. It cannot share a
    // history with an ordinary Clip targeting only that channel's own lane.
    using HistoryKey=std::tuple<std::string,std::string,unsigned,bool>;
    std::map<HistoryKey,std::size_t> histories;
    std::map<std::tuple<std::string,std::string,bool>,std::shared_ptr<const RenderPlan::PluginProgramInput>> inputs;
    std::unordered_map<std::uint64_t,std::size_t> receivers;
    using Scope=std::tuple<std::size_t,std::uint64_t,unsigned>;
    std::map<Scope,std::uint64_t> prefix,current;
    std::unordered_set<std::uint64_t> required;
    for(const auto &e:plan.events){cancel.check();if(e.pluginProgramReceiver)required.insert(e.pluginProgramReceiver);}
    for(const auto &clip:document.clips){
        cancel.check();if(clip.muted)continue;
        const auto pattern=std::find_if(document.patterns.begin(),document.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
        if(pattern==document.patterns.end())throw std::runtime_error("Program schedule pattern missing");
        std::map<std::pair<std::size_t,unsigned>,std::vector<const MidiControlEvent *>> groups;
        for(const auto &e:pattern->midiControls){
            cancel.check();
            if(!clip.includesChannel(e.channelId) || e.consumed)continue;const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && (c->kind=="clap" || c->kind=="vst3"))groups[{std::size_t(c-document.channels.begin()),e.midiChannel}].push_back(&e);
        }
        for(const auto &note:pattern->notes){
            cancel.check();if(!clip.includesChannel(note.channelId))continue;
            const auto &id=clip.channelId.empty()?note.channelId:clip.channelId;
            if(note.velocity<=0 || !programChannels.contains(id))continue;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            groups.try_emplace({std::size_t(c-document.channels.begin()),note.midiChannel});
        }
        for(const auto &e:pattern->masterExpression){
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            if(!clip.includesChannel(e.channelId))continue;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && programChannels.contains(id))groups.try_emplace(std::pair{std::size_t(c-document.channels.begin()),e.midiChannel});
        }
        for(const auto &e:pattern->masterPitch){
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            if(!clip.includesChannel(e.channelId))continue;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && programChannels.contains(id))groups.try_emplace(std::pair{std::size_t(c-document.channels.begin()),e.midiChannel});
        }
        for(const auto &state:pattern->pluginInputStates){
            const auto &id=clip.channelId.empty()?state.channelId:clip.channelId;
            if(!clip.includesChannel(state.channelId))continue;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c==document.channels.end())throw std::runtime_error("Initial plugin input target missing");
            const auto index=std::size_t(c-document.channels.begin());
            if(std::none_of(groups.begin(),groups.end(),[&](const auto &g){return g.first.first==index;}))groups.try_emplace(std::pair{index,0u});
        }
        if(plan.pluginSysEx)for(std::size_t i=0;i<plan.pluginSysEx->timeline.contexts.size();++i){
            cancel.check();
            if(plan.pluginSysEx->timeline.contexts[i].clipId!=clip.id)continue;const auto channel=plan.pluginSysEx->bindings[i].channel;
            if(std::none_of(groups.begin(),groups.end(),[&](const auto &g){return g.first.first==channel;}))groups.try_emplace(std::pair{channel,0u});
        }
        for(const auto &[group,events]:groups){
            if(!programChannels.contains(document.channels[group.first].id))continue;
            const auto &channel=document.channels[group.first];
            const bool redirect = !clip.channelScoped && !clip.channelId.empty();
            const auto [history,created]=histories.try_emplace({pattern->id,channel.id,group.second,redirect},plan.pluginProgramHistories.size());
            if(created){
                RenderPlan::PluginProgramHistory h;h.channel=group.first;h.midiChannel=group.second;h.patternId=pattern->id;h.captureId=pattern->midiCaptureId;
                for(const auto *event:events){cancel.check();h.events.push_back(*event);}
                if(const auto *state=patternPluginInput(*pattern,clip,channel)){
                    const auto [input,fresh]=inputs.try_emplace({pattern->id,channel.id,redirect});
                    if(fresh){
                        auto value=std::make_shared<RenderPlan::PluginProgramInput>();value->state=*state;value->state.channelId=channel.id;
                        for(const auto &event:pattern->midiControls){cancel.check();if(clip.includesChannel(event.channelId) && !event.consumed && (clip.channelId.empty()?event.channelId:clip.channelId)==channel.id)value->events.push_back(event);}
                        input->second=std::move(value);
                    }
                    h.input=input->second;
                }
                plan.pluginProgramHistories.push_back(std::move(h));
            }
            const double period=clip.repeat?clip.loopLength.value():clip.length.value();
            const auto cycles=clipCycleCount(clip);
            if(period<=0 || cycles>4096)throw std::runtime_error("Too many program clip repetitions");
            for(unsigned cycle=0;cycle<cycles;++cycle){
                cancel.check();const auto window=clipSourceWindow(clip,cycle);
                const MidiControlAddress address{midiClipContext(clip.id,cycle),group.second};
                const auto &h=plan.pluginProgramHistories[history->second];
                auto add=[&](std::size_t event){
                    const auto key=pluginProgramReceiverKey(channel.id,address,event==SIZE_MAX?std::string_view{}:std::string_view(h.events[event].id));
                    if(!receivers.emplace(key,plan.pluginProgramReceivers.size()).second)throw std::runtime_error("Program receiver identity collision");
                    plan.pluginProgramReceivers.push_back({key,group.first,address,history->second,event});
                    if(plan.pluginSysEx){plan.pluginProgramReceivers.back().clipId=clip.id;plan.pluginProgramReceivers.back().cycle=cycle;}
                    if(plan.pluginProgramReceivers.size()>1000000)throw std::runtime_error("Program receiver schedule exceeds limit");
                };
                add(SIZE_MAX);
                auto initial=pluginProgramReceiverKey(channel.id,address,{});
                for(const auto &e:h.events)if(e.kind==MidiControlKind::ProgramChange &&
                    beatDifference(e.at,clip.sourceOffset).whole<0)initial=pluginProgramReceiverKey(channel.id,address,e.id);
                if(!prefix.emplace(Scope{group.first,address.context,address.channel},initial).second)throw std::runtime_error("Program receiver context identity collision");
                for(std::size_t i=0;i<h.events.size();++i){
                    if(!(i%256))cancel.check();
                    const auto &e=h.events[i];
                    if(e.kind==MidiControlKind::ProgramChange &&
                       (beatDifferenceLess(beatDifference(e.at,clip.sourceOffset),window) ||
                        required.contains(pluginProgramReceiverKey(channel.id,address,e.id))))add(i);
                }
            }
        }
    }
    auto validate=[&](std::uint64_t key,std::size_t channel,MidiControlAddress address){
        const auto found=receivers.find(key);if(found==receivers.end())throw std::runtime_error("Program receiver binding missing");
        const auto &r=plan.pluginProgramReceivers[found->second];if(r.channel!=channel || r.address!=address)throw std::runtime_error("Program receiver binding scope mismatch");
    };
    for(const auto &event:plan.events){cancel.check();if(event.pluginProgramReceiver){
        validate(event.pluginProgramReceiver,event.channel,event.midi);
        if(event.on && !event.pitch && !event.expression){auto &r=plan.pluginProgramReceivers[receivers.at(event.pluginProgramReceiver)];++r.notes;r.lastNoteOn=std::max(r.lastNoteOn,event.frame);}
    }}
    compilePluginProgramDispatch(plan,cancel);
    for(const auto &dispatch:plan.pluginDispatch){
        if(!dispatch.midi)continue;auto &event=plan.midiEvents[dispatch.index];
        cancel.check();const Scope scope{event.channel,event.address.context,event.address.channel};
        if(event.kind==1){
            if(const auto it=prefix.find(scope);it!=prefix.end()){
                event.pluginProgramReceiver=it->second;validate(it->second,event.channel,event.address);
                plan.pluginProgramReceivers[receivers.at(it->second)].selectedAt=event.frame;current[scope]=it->second;
            }
        }else if(event.pluginProgramReceiver){
            validate(event.pluginProgramReceiver,event.channel,event.address);
            const auto old=current.find(scope);if(old==current.end())throw std::runtime_error("Program receiver message outside its context");
            plan.pluginProgramReceivers[receivers.at(old->second)].retireAt=event.frame;
            plan.pluginProgramReceivers[receivers.at(event.pluginProgramReceiver)].selectedAt=event.frame;old->second=event.pluginProgramReceiver;
        }else if(event.kind==2){
            const auto old=current.find(scope);if(old!=current.end()){plan.pluginProgramReceivers[receivers.at(old->second)].retireAt=event.frame;current.erase(old);}
        }
    }
    if(!current.empty())throw std::runtime_error("Unclosed program receiver context");
    for(auto &r:plan.pluginProgramReceivers){
        if(r.selectedAt==UINT64_MAX)r.retireAt=r.notes?r.lastNoteOn:0;
        else if(r.notes)r.retireAt=std::max(r.retireAt,r.lastNoteOn);
    }
    shareChannelModeReceivers(document,plan,cancel);
}
void attachGlobalAutomationReceivers(const Document &document,RenderPlan &plan,std::uint32_t mask,const PlaybackCancellation &cancel){
    for(const auto &r:plan.pluginProgramReceivers)if(r.channel<32)mask&=~(std::uint32_t(1)<<r.channel);
    if(!mask)return;
    if(plan.pluginSysEx)throw std::runtime_error("Global automation replay cannot merge opaque histories");
    for(std::size_t channel=0;channel<document.channels.size() && channel<32;++channel)if(mask&(std::uint32_t(1)<<channel)){
        cancel.check();const auto &source=document.channels[channel];
        if(source.kind!="clap" && source.kind!="vst3")throw std::runtime_error("Global automation requires a native instrument");
        if(std::any_of(plan.midiEvents.begin(),plan.midiEvents.end(),[&](const auto &e){return e.channel==channel;}))throw std::runtime_error("Global automation control history requires an explicit replay adapter");
        const MidiControlAddress address{midiClipContext("automation:"+source.id,0),0};
        const auto key=pluginProgramReceiverKey(source.id,address,{});
        if(std::any_of(plan.pluginProgramReceivers.begin(),plan.pluginProgramReceivers.end(),[&](const auto &r){return r.key==key;}))throw std::runtime_error("Global receiver identity collision");
        const auto history=plan.pluginProgramHistories.size();
        plan.pluginProgramHistories.push_back({channel,0,"automation:"+source.id,{},{},{}});
        RenderPlan::PluginProgramReceiver receiver;receiver.key=key;receiver.channel=channel;receiver.address=address;receiver.history=history;receiver.selectedAt=0;receiver.globalNotes=true;
        auto bind=[&](auto &event){if(event.channel!=channel)return;event.pluginProgramReceiver=key;event.midi.context=address.context;};
        for(auto &event:plan.events){bind(event);if(event.channel==channel && event.on && !event.pitch && !event.expression){++receiver.notes;receiver.lastNoteOn=std::max(receiver.lastNoteOn,event.frame);}}
        for(auto &event:plan.loopHeld)bind(event);
        plan.pluginProgramReceivers.push_back(std::move(receiver));
        RenderPlan::MidiInitial initial;initial.channel=channel;initial.midiChannel=0;const auto index=plan.midiInitial.size();plan.midiInitial.push_back(std::move(initial));
        RenderPlan::MidiEvent begin;begin.kind=1;begin.channel=channel;begin.address=address;begin.value=unsigned(index);begin.pluginProgramReceiver=key;plan.midiEvents.push_back(begin);
    }
    std::stable_sort(plan.midiEvents.begin(),plan.midiEvents.end(),[](const auto &a,const auto &b){return a.frame<b.frame;});
    compilePluginProgramDispatch(plan,cancel);
}

}
