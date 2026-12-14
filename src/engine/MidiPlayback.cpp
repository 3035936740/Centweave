// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/MidiPlayback.h"
#include "core/PedalAutomation.h"
#include "core/ClipSourceWindow.h"
#include "engine/PluginProgramSchedule.h"
#include "engine/MidiProgramTimeline.h"
#include "engine/MidiControlTimeline.h"
#include "engine/CompiledPluginSysEx.h"
#include "instruments/sampler/SamplerTempo.h"
#include <map>
#include <set>
#include <tuple>
#include <algorithm>
#include <numeric>
namespace cw {
namespace {
constexpr std::uint64_t rackPedalContext=tempoAuditionScope(31)-1;

bool noteEndsAt(const Note &note,const Beat &target) {
    const auto &start=note.start;
    const auto &duration=note.duration;
    // Split whole beats from the fractions. The validated denominators are
    // at most 1e9, so the common denominator and fractional sum fit in int64.
    const auto divisor=std::gcd(start.denominator,duration.denominator);
    const auto leftScale=duration.denominator/divisor;
    const auto rightScale=start.denominator/divisor;
    const auto denominator=start.denominator*leftScale;
    const auto fraction=(start.numerator%start.denominator)*leftScale+
                        (duration.numerator%duration.denominator)*rightScale;
    const auto whole=start.numerator/start.denominator+duration.numerator/duration.denominator+fraction/denominator;
    if(whole!=target.numerator/target.denominator)return false;
    const auto remainder=fraction%denominator;
    const auto reduced=std::gcd(remainder,denominator);
    const auto targetRemainder=target.numerator%target.denominator;
    const auto targetReduced=std::gcd(targetRemainder,target.denominator);
    return remainder/reduced==targetRemainder/targetReduced && denominator/reduced==target.denominator/targetReduced;
}
}
bool midiNoteEndAnchorMatches(const Note &note,const Beat &anchor) {
    if(noteEndsAt(note,anchor))return true;
    // Older captures stored the endpoint rounded to millionths of a beat.
    const auto end=note.start.value()+note.duration.value();
    return end<=1000000 && Beat::fromDouble(end)==anchor;
}
bool anchoredPhysicalMidiRelease(const Note &note){
    if(!note.midiKeyRelease || !note.midiKeyRelease->logicalEndAnchor)return false;
    const auto &release=*note.midiKeyRelease;
    return release.startAnchor==note.start && midiNoteEndAnchorMatches(note,*release.logicalEndAnchor) &&
        release.at.value()>=note.start.value() && release.at.value()<=note.start.value()+note.duration.value();
}
std::uint64_t midiClipContext(const std::string &clip,unsigned cycle) {
    std::uint64_t hash=14695981039346656037ull;
    for(unsigned char c:clip){hash^=c;hash*=1099511628211ull;}
    for(unsigned i=0;i<4;++i){hash^=(cycle>>(8*i))&255;hash*=1099511628211ull;}
    return hash && hash<rackPedalContext?hash:1;
}
std::uint64_t midiRuntimeId(const Clip &clip,const ClipNote &occurrence){
    std::uint64_t hash=14695981039346656037ull;
    auto byte=[&](unsigned char value){hash^=value;hash*=1099511628211ull;};
    auto number=[&](std::uint64_t value){for(unsigned i=0;i<8;++i){byte(value&255);value>>=8;}};
    auto text=[&](const std::string &value){number(value.size());for(unsigned char c:value)byte(c);};
    text(clip.id);text(occurrence.note->id);number(occurrence.repeatIndex);
    return 1+(hash%((std::uint64_t(1)<<62)-1));
}
std::vector<MidiClipNote> midiClipNotes(const Clip &clip,const Pattern &pattern,const PlaybackCancellation &cancel,
    std::vector<ClipNote> *killedNotes,bool physicalPrefix) {
    if(killedNotes)killedNotes->clear();
    std::vector<MidiClipNote> result;
    const auto ordinary=clipNotes(clip,pattern);
    const double source=clip.sourceOffset.value();
    if(source<=0 || pattern.midiControls.empty()){for(const auto &n:ordinary)result.push_back({n});return result;}
    using Group=std::pair<std::string,unsigned>;
    auto group=[&](const auto &n){return Group{clip.channelId.empty()?n.channelId:clip.channelId,n.midiChannel};};
    std::set<Group> controlled;
    const auto sourceWindow=clipSourceWindow(clip);
    for(const auto &c:pattern.midiControls)
        if(clip.includesChannel(c.channelId) && !c.consumed && beatDifferenceLess(beatDifference(c.at,clip.sourceOffset),sourceWindow))controlled.insert(group(c));
    struct SourceEvent {double at;unsigned kind;const Note *note=nullptr;const MidiControlEvent *cc=nullptr;std::uint64_t releaseOrder=0;};
    std::vector<SourceEvent> events;
    std::set<const Note *> boundaryEnds;
    for(const auto &n:pattern.notes)if(clip.includesChannel(n.channelId) && !n.muted && n.velocity>0 && controlled.contains(group(n)) && n.start.value()<source){
        events.push_back({n.start.value(),2,&n});
        const auto *physical=physicalPrefix && !pattern.midiCaptureId.empty() &&
            n.midiCaptureId==pattern.midiCaptureId && anchoredPhysicalMidiRelease(n)?&*n.midiKeyRelease:nullptr;
        if(physical){
            const auto relative=beatDifference(physical->at,clip.sourceOffset);
            if(!relative.whole && !relative.numerator)boundaryEnds.insert(&n);
            if(relative.whole<0 || boundaryEnds.contains(&n))
                events.push_back({physical->at.value(),1,&n,nullptr,physical->order});
        }else if(noteEndsAt(n,clip.sourceOffset)){
            boundaryEnds.insert(&n);
            events.push_back({source,1,&n});
        }else{
            const auto end=n.start.value()+n.duration.value();
            if(end<=source)events.push_back({end,1,&n});
        }
    }
    for(const auto &c:pattern.midiControls)if(clip.includesChannel(c.channelId) && !c.consumed && c.kind==MidiControlKind::Controller){
        const auto at=c.at.value();
        // Include pedal transitions that can hold or release an old key at
        // the boundary. Fresh onsets still enter through the normal schedule.
        const bool boundaryPedal=at==source && (c.controller==64 || c.controller==66 || c.controller==121);
        if(at<source || boundaryPedal)events.push_back({at,0,nullptr,&c});
    }
    std::stable_sort(events.begin(),events.end(),[](const auto &a,const auto &b){return a.at<b.at || (a.at==b.at && a.kind<b.kind);});
    // At a trim, a same-beat Sostenuto edge must see the keys that were
    // actually down when it arrived. Use receipt order only for complete,
    // anchored source groups; legacy/edited groups retain the musical order.
    auto captureOrder=[&](const SourceEvent &event)->std::uint64_t{
        if(pattern.midiCaptureId.empty())return 0;
        if(event.cc)return event.cc->orderAt==event.cc->at?event.cc->order:0;
        const auto &note=*event.note;if(note.midiCaptureId!=pattern.midiCaptureId)return 0;
        if(event.kind==2)return note.midiOrderAt==note.start?note.midiOrder:0;
        if(event.releaseOrder)return event.releaseOrder;
        if(boundaryEnds.contains(&note) && note.midiOffOrderAt==clip.sourceOffset)return note.midiOffOrder;
        return midiNoteEndAnchorMatches(note,note.midiOffOrderAt)?note.midiOffOrder:0;
    };
    for(std::size_t first=0;first<events.size();){
        cancel.check();auto last=first+1;while(last<events.size() && events[last].at==events[first].at)++last;
        std::map<Group,std::vector<std::size_t>> groups;
        for(auto i=first;i<last;++i)groups[events[i].cc?group(*events[i].cc):group(*events[i].note)].push_back(i);
        for(const auto &[unused,positions]:groups){
            bool complete=true;std::set<std::uint64_t> orders;
            for(const auto i:positions){const auto order=captureOrder(events[i]);if(!order || !orders.insert(order).second){complete=false;break;}}
            if(!complete || positions.size()<2)continue;
            std::vector<SourceEvent> ordered;ordered.reserve(positions.size());for(const auto i:positions)ordered.push_back(events[i]);
            std::stable_sort(ordered.begin(),ordered.end(),[&](const auto &a,const auto &b){return captureOrder(a)<captureOrder(b);});
            for(std::size_t i=0;i<positions.size();++i)events[positions[i]]=ordered[i];
        }
        first=last;
    }
    struct Pedal {bool sustain=false,sostenuto=false;};
    struct Held {bool released=false,captured=false;};
    std::map<Group,Pedal> pedals;std::map<const Note *,Held> held;
    std::map<const Note *,bool> killed;std::size_t killWork=0;
    auto reap=[&](const Group &g){const auto &p=pedals[g];std::erase_if(held,[&](const auto &v){return group(*v.first)==g && v.second.released && !p.sustain && !(p.sostenuto && v.second.captured);});};
    for(const auto &e:events){cancel.check();
        if(e.kind==2){held[e.note]={};if(killedNotes)killed[e.note]=false;}
        else if(e.kind==1){if(auto it=held.find(e.note);it!=held.end()){it->second.released=true;reap(group(*e.note));}}
        else {const auto &c=*e.cc;const auto g=group(c);auto &p=pedals[g];
            if(c.controller==120){if(killedNotes)for(auto &[note,dead]:killed){cancel.check();if(++killWork>4000000)throw std::runtime_error("Trimmed MIDI kill operation limit exceeded");if(group(*note)==g)dead=true;}std::erase_if(held,[&](const auto &v){return group(*v.first)==g;});continue;}
            if(c.controller==64)p.sustain=c.value>=64;
            if(c.controller==66){const bool down=c.value>=64;
                if(down!=p.sostenuto)for(auto &[note,state]:held)if(group(*note)==g)state.captured=down && !state.released;
                p.sostenuto=down;
            }
            if(c.controller==121){p={};for(auto &[note,state]:held)if(group(*note)==g)state.captured=false;}
            if(c.controller>=123)for(auto &[note,state]:held)if(group(*note)==g)state.released=true;
            reap(g);
        }
    }
    for(const auto &n:ordinary){cancel.check();
        if(boundaryEnds.contains(n.note))continue;
        if(n.note->start.value()<source && controlled.contains(group(*n.note))){
            const auto found=held.find(n.note);if(found==held.end())continue;
            result.push_back({n,found->second.released,found->second.captured});
        }else result.push_back({n});
    }
    const double length=clip.length.value(),period=clip.repeat?clip.loopLength.value():length;
    const auto heldCycles=clipCycleCount(clip);
    for(const auto &[note,state]:held)if(boundaryEnds.contains(note) || note->start.value()+note->duration.value()<=source){
        for(unsigned cycle=0;cycle<heldCycles;++cycle){cancel.check();
            if(result.size()>=100000)throw std::runtime_error("Clip exceeds note instance limit");
            const double base=cycle*period,window=std::min(period,length-base);
            result.push_back({{note,base,base+window,source-note->start.value(),cycle},true,state.captured});
        }
    }
    if(killedNotes)for(const auto &[note,dead]:killed)if(dead){
        for(unsigned cycle=0;cycle<heldCycles;++cycle){cancel.check();if(result.size()+killedNotes->size()>=100000)throw std::runtime_error("Clip exceeds combined note/kill instance limit");const auto base=cycle*period,window=std::min(period,length-base);killedNotes->push_back({note,base,base+window,source-note->start.value(),cycle});}
    }
    return result;
}
namespace {
void compilePedalAutomation(const Document &document,RenderPlan &plan,double rate,const PlaybackCancellation &cancel) {
    using Frame=std::uint64_t;
    auto frame=[&](double beat){return Frame(std::llround(plan.tempo.secondsAt(beat)*rate));};
    struct Curve {unsigned controller;std::vector<std::pair<Frame,unsigned>> values;};
    std::vector<std::vector<Curve>> curves(document.channels.size());
    std::size_t valueCount=0;
    for(const auto &lane:document.automation) {
        const auto *pedal=pedalAutomationTarget(lane.parameter);
        if(!pedal || !lane.enabled || lane.outsideArrangement || lane.points.empty())continue;
        const auto rack=std::ranges::find(document.channels,lane.channelId,&Channel::id);
        if(rack==document.channels.end())continue;
        Curve curve{pedal->controller,{}};
        const auto append=[&](double beat,double normalized) {
            const auto at=frame(beat);
            const auto value=unsigned(std::lround(std::clamp(normalized,0.,1.)*127));
            if(!curve.values.empty() && curve.values.back().first==at)curve.values.back().second=value;
            else if(curve.values.empty() || curve.values.back().second!=value) {
                if(++valueCount>1000000)throw std::runtime_error("Pedal automation event limit exceeded");
                curve.values.emplace_back(at,value);
            }
        };
        for(std::size_t i=0;i<lane.points.size();++i) {
            cancel.check();
            const auto &point=lane.points[i];
            const double start=point.at.value();
            append(start,point.value);
            if(i+1==lane.points.size())break;
            const auto &next=lane.points[i+1];
            const auto shape=point.shape==AutomationShape::Inherit?
                (lane.step?AutomationShape::Hold:AutomationShape::Linear):point.shape;
            if(shape==AutomationShape::Hold || point.value==next.value)continue;
            // Use the same shape as the editor, emitting only changes in the
            // seven-bit value. Bound the work even on very long arrangements.
            constexpr int subdivisions=256;
            for(int step=1;step<subdivisions;++step) {
                const double fraction=double(step)/subdivisions;
                append(std::lerp(start,next.at.value(),fraction),
                    std::lerp(point.value,next.value,automationShapeFraction(shape,fraction)));
            }
        }
        curves[std::size_t(rack-document.channels.begin())].push_back(std::move(curve));
    }
    if(std::ranges::all_of(curves,[](const auto &rack){return rack.empty();}))return;

    using Key=std::tuple<std::size_t,std::uint64_t,unsigned>;
    struct Scope {std::size_t begin=SIZE_MAX,end=SIZE_MAX;};
    std::map<Key,Scope> scopes;
    const bool wire=plan.pluginSysEx && plan.pluginSysEx->wireExport;
    std::vector<bool> scoped(document.channels.size(),wire);
    for(std::size_t i=0;i<plan.midiEvents.size();++i) {
        cancel.check();
        const auto &e=plan.midiEvents[i];
        if(curves[e.channel].empty() || (e.kind!=1 && e.kind!=2))continue;
        scoped[e.channel]=true;
        auto &scope=scopes[{e.channel,e.address.context,e.address.channel}];
        (e.kind==1?scope.begin:scope.end)=i;
    }
    // Unscoped rack notes share one pedal state through every clip and gap.
    // Keep independent source/program scopes where the existing MIDI plan has them.
    std::vector<bool> hasScope(document.channels.size());
    for(auto &e:plan.events) {
        cancel.check();
        if(curves[e.channel].empty() || !e.on || e.pitch || e.expression || e.velocity<=0)continue;
        e.midi.context=scoped[e.channel]?e.playback.scope:rackPedalContext;
        scopes.try_emplace(Key{e.channel,e.midi.context,e.midi.channel});
        hasScope[e.channel]=true;
    }
    for(std::size_t channel=0;channel<curves.size();++channel)
        if(!curves[channel].empty() && !scoped[channel] && !hasScope[channel])
            scopes.try_emplace(Key{channel,rackPedalContext,0});
    std::map<std::uint64_t,std::pair<Frame,Frame>> windows;
    if(std::ranges::find(scoped,true)!=scoped.end())for(const auto &clip:document.clips) {
        if(clip.muted)continue;
        const auto count=clipCycleCount(clip);
        const double length=clip.length.value(),period=clip.repeat?clip.loopLength.value():length;
        for(unsigned cycle=0;cycle<count;++cycle) {
            cancel.check();
            const double start=clip.start.value()+cycle*period;
            windows.emplace(midiClipContext(clip.id,cycle),std::pair{frame(start),
                frame(start+std::min(period,length-cycle*period))});
        }
    }
    const auto push=[&](RenderPlan::MidiEvent message) {
        message.pedalAutomation=true;
        if(plan.midiEvents.size()>=1000000)throw std::runtime_error("Playback MIDI controller event limit exceeded");
        plan.midiEvents.push_back(message);
    };
    const auto after=[](const Curve &curve,Frame at) {
        return std::upper_bound(curve.values.begin(),curve.values.end(),at,
            [](Frame position,const auto &point){return position<point.first;});
    };
    for(const auto &[key,scope]:scopes) {
        cancel.check();
        const auto [rack,context,midiChannel]=key;
        const auto window=windows.find(context);
        if(scoped[rack] && window==windows.end())continue;
        const auto begin=window==windows.end()?0:window->second.first;
        auto end=window==windows.end()?plan.length+1:window->second.second;
        if(end<=begin)continue;
        const auto originalEnd=end;
        for(const auto &curve:curves[rack]) {
            if(curve.controller==67)continue;
            const auto boundary=after(curve,originalEnd-1);
            const auto held=boundary==curve.values.begin()?curve.values.front().second:std::prev(boundary)->second;
            if(held<64)continue;
            const auto release=std::find_if(boundary,curve.values.end(),[](const auto &point){return point.second<64;});
            end=std::max(end,release==curve.values.end()?plan.length+1:release->first+1);
        }
        const MidiControlAddress address{context,midiChannel};
        if(scope.begin==SIZE_MAX) {
            RenderPlan::MidiInitial initial;
            initial.channel=rack;
            initial.midiChannel=midiChannel;
            const auto index=unsigned(plan.midiInitial.size());
            plan.midiInitial.push_back(std::move(initial));
            push({begin,rack,address,1,0,index});
        } else plan.midiEvents[scope.begin].frame=begin;
        if(scope.end==SIZE_MAX)push({end,rack,address,2});
        else plan.midiEvents[scope.end].frame=end;

        for(const auto &curve:curves[rack]) {
            auto next=after(curve,begin);
            auto value=next==curve.values.begin()?curve.values.front().second:std::prev(next)->second;
            push({begin,rack,address,0,curve.controller,value});
            for(;next!=curve.values.end() && next->first<end;++next) {
                cancel.check();
                if(next->second==value)continue;
                value=next->second;
                push({next->first,rack,address,0,curve.controller,value});
            }
        }
    }
}
}

void compileMidiPlayback(const Document &document,RenderPlan &plan,double rate,const PlaybackCancellation &cancel,const std::set<std::string> &independent) {
    auto frame=[&](double beat){return std::uint64_t(std::llround(plan.tempo.secondsAt(beat)*rate));};
    auto programChannels=pluginProgramChannels(document,cancel);programChannels.insert(independent.begin(),independent.end());
    std::set<std::uint64_t> contexts;
    for(const auto &clip:document.clips){
        if(clip.muted)continue;cancel.check();
        const auto pattern=std::find_if(document.patterns.begin(),document.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
        using Group=std::pair<std::size_t,unsigned>;
        std::map<Group,std::vector<const MidiControlEvent *>> groups;
        const auto sourceWindow=clipSourceWindow(clip);
        for(const auto &event:pattern->midiControls)if(clip.includesChannel(event.channelId) && !event.consumed &&
            beatDifferenceLess(beatDifference(event.at,clip.sourceOffset),sourceWindow)){
            cancel.check();
            const auto &track=clip.channelId.empty()?event.channelId:clip.channelId;
            const auto channel=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==track;})-document.channels.begin();
            groups[{std::size_t(channel),event.midiChannel}].push_back(&event);
        }
        for(const auto &note:pattern->notes){
            if(!clip.includesChannel(note.channelId))continue;
            cancel.check();const auto &id=clip.channelId.empty()?note.channelId:clip.channelId;
            if(note.muted || note.velocity<=0 || !programChannels.contains(id))continue;
            const auto channel=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            groups.try_emplace(Group{std::size_t(channel-document.channels.begin()),note.midiChannel});
        }
        for(const auto &e:pattern->masterExpression){
            if(!clip.includesChannel(e.channelId))continue;
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c==document.channels.end() || (!isPluginKind(c->kind) && c->kind!="sf2" && c->kind!="sampler"))throw std::runtime_error("Independent manager-expression playback is not yet available for this instrument");
            groups.try_emplace(std::pair{std::size_t(c-document.channels.begin()),e.midiChannel});
        }
        for(const auto &e:pattern->masterPitch){
            if(!clip.includesChannel(e.channelId))continue;
            const auto &id=clip.channelId.empty()?e.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c!=document.channels.end() && programChannels.contains(id))groups.try_emplace(std::pair{std::size_t(c-document.channels.begin()),e.midiChannel});
        }
        for(const auto &state:pattern->pluginInputStates){
            if(!clip.includesChannel(state.channelId))continue;
            const auto &id=clip.channelId.empty()?state.channelId:clip.channelId;
            const auto c=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;});
            if(c==document.channels.end())throw std::runtime_error("Initial plugin input target missing");
            const auto index=std::size_t(c-document.channels.begin());
            if(std::none_of(groups.begin(),groups.end(),[&](const auto &g){return g.first.first==index;}))groups.try_emplace(Group{index,0});
        }
        if(plan.pluginSysEx)for(std::size_t i=0;i<plan.pluginSysEx->timeline.contexts.size();++i){
            cancel.check();
            const auto &ctx=plan.pluginSysEx->timeline.contexts[i];if(ctx.clipId!=clip.id)continue;
            const auto channel=plan.pluginSysEx->bindings[i].channel;
            if(std::none_of(groups.begin(),groups.end(),[&](const auto &g){return g.first.first==channel;}))groups.try_emplace(Group{channel,0});
        }
        if(groups.empty())continue;
        const double length=clip.length.value(),period=clip.repeat?clip.loopLength.value():length,source=clip.sourceOffset.value();
        const auto cycles=clipCycleCount(clip);
        if(period<=0 || cycles>4096)throw std::runtime_error("Too many controller clip repetitions");
        const MasterPitchTimeline masters(*pattern,clip);
        const MasterExpressionTimeline masterExpressions(*pattern,clip);
        std::map<Group,std::size_t> initial;
        std::set<Group> pedalOnly;
        std::map<Group,std::pair<std::optional<double>,std::optional<double>>> prefixResets;
        for(const auto &[group,events]:groups){
            initial[group]=plan.midiInitial.size();RenderPlan::MidiInitial entry;entry.channel=group.first;entry.midiChannel=group.second;
            for(auto *e:events){cancel.check();if(beatDifference(e->at,clip.sourceOffset).whole<0){entry.prefix.push_back({e->controller,e->value,e->kind});if(e->kind==MidiControlKind::Controller){if(e->controller==120)entry.prefixKillBeat=e->at.value();if(e->controller==121)prefixResets[group].first=e->at.value();if(e->controller==74)prefixResets[group].second=e->at.value();}}}
            const auto &channel=document.channels[group.first];
            // The VST2 bridge accepts live CCs but cannot checkpoint arbitrary
            // controller state. Pedal-only clips can use the same gate/soft
            // fallback as rack lanes. Never discard a program or trimmed prefix.
            if(channel.kind=="vst2" && !programChannels.contains(channel.id) &&
               entry.prefix.empty() && !events.empty() && std::ranges::all_of(events,[](const auto *event){
                   return event->kind==MidiControlKind::Controller &&
                          std::ranges::find(pianoPedals,event->controller,&PedalAutomationTarget::controller)!=pianoPedals.end();
               }))pedalOnly.insert(group);
            // Passive mapped controls can start at their first event. An
            // independent receiver or a trimmed prefix still needs its history.
            entry.lazyControlScope=channel.kind=="vst3" && !programChannels.contains(channel.id) &&
                entry.prefix.empty() && !events.empty() && std::all_of(events.begin(),events.end(),[](const auto *event){
                    return event->kind==MidiControlKind::Controller && isLivePluginPerformanceController(event->controller);
                });
            plan.midiInitial.push_back(std::move(entry));
        }
        for(unsigned cycle=0;cycle<cycles;++cycle){
            cancel.check();const auto context=midiClipContext(clip.id,cycle);
            if(!contexts.insert(context).second)throw std::runtime_error("MIDI Clip context identity collision");
            const double start=clip.start.value()+cycle*period,window=std::min(period,length-cycle*period);
            const auto exactWindow=clipSourceWindow(clip,cycle);
            const auto beginFrame=frame(start),endFrame=frame(start+window);if(endFrame<=beginFrame)continue;
            for(const auto &[group,events]:groups){
                MidiControlAddress address{context,group.second};
                RenderPlan::MidiEvent begin{beginFrame,group.first,address,1,0,unsigned(initial[group])};
                const auto &resets=prefixResets[group];if(resets.first)begin.pressureReset=std::llround(plan.tempo.secondsAt(start+*resets.first-source)*rate);if(resets.second)begin.brightnessReset=std::llround(plan.tempo.secondsAt(start+*resets.second-source)*rate);
                begin.lazyControlScope=plan.midiInitial[begin.value].lazyControlScope;
                begin.pedalAutomation=pedalOnly.contains(group);
                if(!begin.lazyControlScope)plan.midiEvents.push_back(begin);
                auto firstControl=UINT64_MAX;
                for(auto *e:events){
                    cancel.check();const auto relative=beatDifference(e->at,clip.sourceOffset);
                    if(relative.whole<0 || !beatDifferenceLess(relative,exactWindow))continue;
                    // A musically in-range message may round to the exclusive
                    // end sample. Keep it inside its own context, never after
                    // that context's end event or in the next repeat's scope.
                    RenderPlan::MidiEvent compiled{std::clamp(frame(start+e->at.value()-source),beginFrame,endFrame-1),group.first,address,0,e->controller,e->value,e->kind};
                    compiled.pedalAutomation=begin.pedalAutomation;
                    firstControl=std::min(firstControl,compiled.frame);
                    compiled.sourceBeat=e->at.value();compiled.sourceIndex=std::size_t(e-pattern->midiControls.data());
                    if(!pattern->midiCaptureId.empty() && e->order && e->orderAt==e->at)compiled.captureOrder=e->order;
                    if(e->kind==MidiControlKind::ProgramChange && (isPluginKind(document.channels[group.first].kind)))
                        compiled.pluginProgramReceiver=pluginProgramReceiverKey(document.channels[group.first].id,address,e->id);
                    plan.midiEvents.push_back(compiled);
                    if(plan.midiEvents.size()>1000000)throw std::runtime_error("Playback MIDI controller event limit exceeded");
                }
                if(begin.lazyControlScope){
                    if(firstControl==UINT64_MAX)continue;
                    begin.frame=firstControl;
                    plan.midiEvents.push_back(begin);
                }
                const auto master=masters.at(document.channels[group.first].id,group.second);
                if(!master.empty() && programChannels.contains(document.channels[group.first].id)){
                    const auto first=std::lower_bound(master.begin(),master.end(),source,
                        [](const auto *event,double at){return event->at.value()<at;});
                    RenderPlan::MidiEvent pending{beginFrame,group.first,address,3};
                    pending.masterCents=first==master.begin()?0:(*(first-1))->cents;
                    pending.sourceBeat=source;
                    auto flush=[&]{
                        if(plan.midiEvents.size()>=1000000)
                            throw std::runtime_error("Playback master pitch event limit exceeded");
                        plan.midiEvents.push_back(pending);
                    };
                    // The pitch compiler uses the final value at each sample.
                    // Send that same value once, even when many beats round to it.
                    for(auto it=first;it!=master.end() && (*it)->at.value()<source+window;++it){
                        cancel.check();
                        const auto at=std::max(frame(start+(*it)->at.value()-source),beginFrame);
                        // The clip end is exclusive in the full-Hz timeline too.
                        // Moving this bend earlier would detune the last sample.
                        if(at>=endFrame)break;
                        if(at!=pending.frame)flush();
                        pending.frame=at;
                        pending.masterCents=(*it)->cents;
                        pending.sourceBeat=(*it)->at.value();
                    }
                    flush();
                }
                for(bool brightness:{false,true}){
                    const auto values=masterExpressions.at(document.channels[group.first].id,group.second,brightness);
                    if(values.empty())continue;
                    const auto first=std::lower_bound(values.begin(),values.end(),source,[](const auto *event,double at){return event->at.value()<at;});
                    RenderPlan::MidiEvent pending{beginFrame,group.first,address,brightness?5u:4u};
                    pending.masterValue=first==values.begin()?(brightness?64./127:0):(*(first-1))->value;
                    pending.sourceBeat=source;
                    auto flush=[&]{if(plan.midiEvents.size()>=1000000)throw std::runtime_error("Playback manager expression event limit exceeded");plan.midiEvents.push_back(pending);};
                    for(auto it=first;it!=values.end() && (*it)->at.value()<source+window;++it){
                        cancel.check();const auto at=std::max(frame(start+(*it)->at.value()-source),beginFrame);
                        if(at>=endFrame)break;
                        if(at!=pending.frame)flush();
                        pending.frame=at;pending.masterValue=(*it)->value;pending.sourceBeat=(*it)->at.value();
                    }
                    flush();
                }
                RenderPlan::MidiEvent end{endFrame,group.first,address,2};
                end.lazyControlScope=begin.lazyControlScope;
                end.pedalAutomation=begin.pedalAutomation;
                plan.midiEvents.push_back(end);
                if(plan.midiEvents.size()>1000000)throw std::runtime_error("Playback MIDI controller event limit exceeded");
            }
        }
    }
    compilePedalAutomation(document,plan,rate,cancel);
    std::stable_sort(plan.midiEvents.begin(),plan.midiEvents.end(),[](const auto &a,const auto &b){
        const auto order=[](unsigned kind){return kind==2?0:kind==1?1:2;};
        return a.frame<b.frame || (a.frame==b.frame && order(a.kind)<order(b.kind));
    });
    // Reserve 16 live-input and 16 unscoped playback channels; they must never share state.
    std::array<unsigned,32> active{};
    for(const auto &event:plan.midiEvents){if(event.kind==1 && ++active[event.channel]>96)throw std::runtime_error("Too many simultaneous MIDI controller contexts (96 per instrument)");if(event.kind==2)--active[event.channel];}
}
namespace {
using Key=std::tuple<std::size_t,std::uint64_t,unsigned>;
Key key(std::size_t channel,MidiControlAddress address){return {channel,address.context,address.channel};}
struct Pedals {unsigned sustain=0,sostenuto=0;std::int64_t pressureReset=INT64_MIN,brightnessReset=INT64_MIN;};
}
MidiChase chaseMidiPlayback(const RenderPlan &plan,std::uint64_t frame,bool inclusive) {
    std::map<Key,Pedals> controls;std::map<std::uint64_t,PlaybackEvent> held;
    auto matches=[](const PlaybackEvent &note,const Key &id){return key(note.channel,note.midi)==id;};
    auto removeReleased=[&](const Key &id){const auto pedals=controls[id];std::erase_if(held,[&](const auto &entry){const auto &n=entry.second;return matches(n,id) && n.midiReleased && pedals.sustain<64 && !(pedals.sostenuto>=64 && n.midiSostenuto);});};
    auto control=[&](const Key &id,unsigned cc,unsigned value,std::int64_t at){
        auto &p=controls[id];
        if(cc==120){std::erase_if(held,[&](const auto &entry){return matches(entry.second,id);});return;}
        if(cc==64)p.sustain=value;
        if(cc==66){if((p.sostenuto>=64)!=(value>=64))for(auto &[unused,n]:held)if(matches(n,id))n.midiSostenuto=value>=64 && !n.midiReleased;p.sostenuto=value;}
        if(cc==121){p.sustain=p.sostenuto=0;p.pressureReset=at;for(auto &[unused,n]:held)if(matches(n,id))n.midiSostenuto=false;}
        if(cc==74)p.brightnessReset=at;
        if(cc==123)for(auto &[unused,n]:held)if(matches(n,id))n.midiReleased=true;
        removeReleased(id);
    };
    std::size_t ni=0,ci=0;
    auto before=[&](std::uint64_t at){return at<frame || (inclusive && at==frame);};
    while(ni<plan.events.size() || ci<plan.midiEvents.size()){
        const auto nf=ni<plan.events.size()?plan.events[ni].frame:UINT64_MAX;
        const auto cf=ci<plan.midiEvents.size()?plan.midiEvents[ci].frame:UINT64_MAX;
        if(!before(std::min(nf,cf)))break;
        if(cf<=nf){const auto &e=plan.midiEvents[ci++];const auto id=key(e.channel,e.address);
            if(e.kind==2){std::erase_if(held,[&](const auto &entry){return matches(entry.second,id);});controls.erase(id);}
            else if(e.kind==1){controls[id]={};for(const auto &message:plan.midiInitial[e.value].prefix)if(message.kind==MidiControlKind::Controller)control(id,message.controller,message.value,message.controller==121?e.pressureReset:e.brightnessReset);}
            else if(e.kind==0 && e.messageKind==MidiControlKind::Controller)control(id,e.controller,e.value,std::int64_t(e.frame));
        }else{const auto &e=plan.events[ni++];auto found=held.find(e.id);
            if(e.expression){if(found!=held.end()){if(e.expression==1){found->second.pressure=e.expressionValue;found->second.pressureFrame=e.expressionFrame;}else if(e.expression==2){found->second.brightness=e.expressionValue;found->second.brightnessFrame=e.expressionFrame;}else if(e.expression==3)found->second.volume=e.expressionValue;}}
            else if(e.pitch){if(found!=held.end()){auto &n=found->second;n.hz=e.hz;n.hasPitchHistory=e.hasPitchHistory;n.pitchOriginFrame=e.pitchOriginFrame;n.pitchAnchorFrame=e.pitchAnchorFrame;n.frequencySeconds=e.frequencySeconds;}}
            else if(e.on){held[e.id]=e;if(e.midiReleased)removeReleased(key(e.channel,e.midi));}
            else if(found!=held.end()){
                auto &n=found->second;n.midiReleased=true;const auto id=key(n.channel,n.midi);const auto p=controls.find(id);
                if(p==controls.end() || (p->second.sustain<64 && !(p->second.sostenuto>=64 && n.midiSostenuto)))held.erase(found);
            }
        }
    }
    MidiChase result;
    consumeChasedNotes(plan,frame,held,[&](const PlaybackEvent &note){result.notes.push_back(note);});
    for(const auto &[id,p]:controls)result.contexts.push_back({std::get<0>(id),{std::get<1>(id),std::get<2>(id)},p.sostenuto,{},p.pressureReset,p.brightnessReset});
    return result;
}
bool dispatchMidiPlayback(IInstrument &instrument,const RenderPlan &plan,const RenderPlan::MidiEvent &e) {
    if(e.kind==4 || e.kind==5)return instrument.setPlaybackMasterExpression(e.address,e.masterValue,e.kind==5);
    if(e.kind==3)return instrument.setPlaybackMasterPitch(e.address,e.masterCents);
    if(e.kind==2){instrument.endMidiControls(e.address);return true;}
    if(e.kind==1){
        if(e.lazyControlScope)return instrument.beginMidiControls(e.address);
        const auto &state=plan.midiInitial[e.value].state;const bool restored=e.pluginProgramReceiver && instrument.usesPreparedProgramReceivers()?instrument.restoreMidiProgramReceiverState(e.address,state,e.pluginProgramReceiver):instrument.restoreMidiControlState(e.address,state);if(!restored)return false;instrument.setMidiExpressionResets(e.address,e.pressureReset,e.brightnessReset);return true;
    }
    if(e.messageKind==MidiControlKind::ProgramChange && e.pluginProgramReceiver && instrument.usesPreparedProgramReceivers())return instrument.selectMidiProgramReceiver(e.address,e.pluginProgramReceiver,e.controller);
    return e.messageKind==MidiControlKind::ProgramChange?instrument.programChange(e.address,e.controller):instrument.controlChangeAt(e.address,e.controller,e.value,std::int64_t(e.frame));
}
void checkPedalPlaybackCapabilities(std::array<std::uint32_t,3> &unsupported,const IInstrument &instrument,std::size_t rack) {
    for(std::size_t pedal=0;pedal<pianoPedals.size();++pedal)
        if(!instrument.supportsMidiController(pianoPedals[pedal].controller))
            unsupported[pedal]|=std::uint32_t(1)<<rack;
}

void applyPedalPlaybackFallback(RenderPlan &plan,const std::array<std::uint32_t,3> &unsupported,
                                const PlaybackCancellation &cancel) {
    if(std::ranges::all_of(unsupported,[](auto mask){return mask==0;}))return;
    std::uint32_t gates=0,soft=0;
    for(const auto &message:plan.midiEvents) {
        if(message.kind || !message.pedalAutomation)continue;
        const auto rack=std::uint32_t(1)<<message.channel;
        if(message.controller==64)gates|=rack&unsupported[0];
        if(message.controller==66)gates|=rack&unsupported[1];
        if(message.controller==67)soft|=rack&unsupported[2];
    }
    if(!(gates|soft))return;

    const auto emulate=[&](const RenderPlan::MidiEvent &e) {
        const auto mask=e.controller==67?soft:gates;
        return e.kind==0 && e.pedalAutomation && (mask&(std::uint32_t(1)<<e.channel));
    };
    struct Held {std::size_t release=SIZE_MAX;bool captured=false;};
    struct Pedals {
        bool sustain=false,sostenuto=false;
        unsigned soft=0;
        std::map<std::uint64_t,Held> notes;
    };
    std::map<Key,Pedals> groups;
    std::unordered_map<std::uint64_t,Pedals *> owner;
    // CC67 velocity belongs to a MIDI scope, but the fallback gain is shared
    // by the rack. Closing one clip must not lift another clip's soft pedal.
    const auto updateSoftGain=[&](const RenderPlan::MidiEvent &e) {
        unsigned level=0;
        for(auto it=groups.lower_bound(Key{e.channel,0,0});it!=groups.end() && std::get<0>(it->first)==e.channel;++it)
            level=std::max(level,it->second.soft);
        auto &curve=plan.automation[e.channel][2];
        const double frame=double(e.frame);
        const double gain=1.-.25*double(level)/127.;
        // The patch may ignore strike velocity. Smoothly attenuate
        // the rack output while this fallback pedal is down.
        const double current=curve.valueAt(frame,1.);
        while(!curve.points.empty() && curve.points.back().frame>=frame)curve.points.pop_back();
        curve.points.push_back({frame,current,0,AutomationShape::Linear});
        curve.points.push_back({frame+64,gain,0,AutomationShape::Hold});
    };
    bool timingChanged=false;
    const auto release=[&](Pedals &pedal,std::uint64_t at,bool closing) {
        for(auto it=pedal.notes.begin();it!=pedal.notes.end();) {
            auto &voice=it->second;
            if(voice.release!=SIZE_MAX && (closing || (!pedal.sustain && !(pedal.sostenuto && voice.captured)))) {
                auto &off=plan.events[voice.release];
                timingChanged|=off.frame!=at;
                off.frame=at;
                owner.erase(it->first);
                it=pedal.notes.erase(it);
            } else ++it;
        }
    };
    std::vector<bool> keep(plan.midiEvents.size(),true);
    std::set<Key> remaining,synthetic;
    for(std::size_t i=0;i<plan.midiEvents.size();++i) {
        const auto &e=plan.midiEvents[i];
        const auto id=key(e.channel,e.address);
        if(emulate(e))keep[i]=false;
        else if(e.pedalAutomation && (e.kind==1 || e.kind==2))synthetic.insert(id);
        else remaining.insert(id);
    }
    std::size_t ni=0,mi=0;
    while(ni<plan.events.size() || mi<plan.midiEvents.size()) {
        cancel.check();
        if(mi<plan.midiEvents.size() && (ni==plan.events.size() || plan.midiEvents[mi].frame<=plan.events[ni].frame)) {
            const auto &e=plan.midiEvents[mi++];
            const auto id=key(e.channel,e.address);
            if(e.kind==2) {
                if(const auto group=groups.find(id);group!=groups.end()) {
                    auto &pedal=group->second;
                    release(pedal,e.frame,true);
                    for(const auto &[voice,unused]:pedal.notes)owner.erase(voice);
                    const bool restoreSoft=pedal.soft!=0;
                    groups.erase(group);
                    if(restoreSoft)updateSoftGain(e);
                }
                continue;
            }
            if(!emulate(e))continue;
            auto &pedal=groups[id];
            if(e.controller==67) {
                pedal.soft=e.value;
                updateSoftGain(e);
                continue;
            }
            const bool down=e.value>=64;
            if(e.controller==64) {
                if(pedal.sustain==down)continue;
                pedal.sustain=down;
            } else {
                if(pedal.sostenuto==down)continue;
                pedal.sostenuto=down;
                for(auto &[unused,voice]:pedal.notes)voice.captured=down && voice.release==SIZE_MAX;
            }
            if(!down)release(pedal,e.frame,false);
        } else {
            const auto index=ni++;
            auto &e=plan.events[index];
            if(e.pitch || e.expression || !((gates|soft)&(std::uint32_t(1)<<e.channel)))continue;
            if(e.on) {
                if(e.velocity<=0)continue;
                const auto id=key(e.channel,e.midi);
                auto &pedal=groups[id];
                // A receiver without CC67 still gets a softer subsequent strike.
                e.velocity*=1.-.25*double(pedal.soft)/127.;
                if(gates&(std::uint32_t(1)<<e.channel)) {
                    pedal.notes.try_emplace(e.id);
                    owner.emplace(e.id,&pedal);
                }
            } else if(const auto found=owner.find(e.id);found!=owner.end()) {
                auto &pedal=*found->second;
                auto note=pedal.notes.find(e.id);
                if(pedal.sustain || (pedal.sostenuto && note->second.captured))note->second.release=index;
                else {pedal.notes.erase(note);owner.erase(found);}
            }
        }
    }
    for(auto &[unused,pedal]:groups)release(pedal,plan.length,true);
    for(std::size_t i=0;i<plan.midiEvents.size();++i) {
        const auto &e=plan.midiEvents[i];
        if(e.pedalAutomation && (e.kind==1 || e.kind==2) && !remaining.contains(key(e.channel,e.address)))
            keep[i]=false;
    }
    for(auto &e:plan.events) {
        const auto id=key(e.channel,e.midi);
        if(synthetic.contains(id) && !remaining.contains(id))e.midi.context=UINT64_MAX;
    }

    // Preserve references used by private plugin receivers on other tracks.
    std::vector<std::size_t> midiIndices(plan.midiEvents.size(),SIZE_MAX),noteIndices;
    std::size_t next=0;
    for(std::size_t i=0;i<keep.size();++i)if(keep[i]) {
        midiIndices[i]=next;
        if(next!=i)plan.midiEvents[next]=std::move(plan.midiEvents[i]);
        ++next;
    }
    plan.midiEvents.resize(next);
    if(timingChanged) {
        noteIndices.resize(plan.events.size());
        std::vector<std::size_t> order(plan.events.size());
        std::iota(order.begin(),order.end(),0);
        const auto priority=[](const PlaybackEvent &e){return e.expression?3:e.pitch?2:e.on?1:0;};
        std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){
            const auto &x=plan.events[a],&y=plan.events[b];
            return std::pair{x.frame,priority(x)}<std::pair{y.frame,priority(y)};
        });
        std::vector<PlaybackEvent> sorted;
        sorted.reserve(order.size());
        for(const auto index:order) {
            noteIndices[index]=sorted.size();
            sorted.push_back(std::move(plan.events[index]));
        }
        plan.events=std::move(sorted);
    }
    bool dispatchTimingChanged=false;
    for(auto &ref:plan.pluginDispatch) {
        if(ref.sysEx)continue;
        if(ref.midi)ref.index=midiIndices[ref.index];
        else if(timingChanged) {
            ref.index=noteIndices[ref.index];
            dispatchTimingChanged|=ref.frame!=plan.events[ref.index].frame;
            ref.frame=plan.events[ref.index].frame;
        }
    }
    std::erase_if(plan.pluginDispatch,[](const auto &ref){return ref.index==SIZE_MAX;});
    if(dispatchTimingChanged)
        std::stable_sort(plan.pluginDispatch.begin(),plan.pluginDispatch.end(),
                         [](const auto &a,const auto &b){return a.frame<b.frame;});
    plan.loopEvent=std::ranges::lower_bound(plan.events,plan.loopStart,{},&PlaybackEvent::frame)-plan.events.begin();
    auto loop=chaseMidiPlayback(plan,plan.loopStart,false);
    plan.loopHeld=std::move(loop.notes);
    plan.loopMidi=std::move(loop.contexts);
}

static void prepareMidiPlaybackImpl(RenderPlan &plan,const std::vector<std::unique_ptr<IInstrument>> &instruments,
    std::uint32_t prevalidated){
    auto owned=[&](std::size_t channel){return channel<32 && (prevalidated&(std::uint32_t(1)<<channel));};
    struct Preparation {
        const std::vector<std::unique_ptr<IInstrument>> &sources;std::size_t count=0;
        ~Preparation(){for(std::size_t i=0;i<count;++i)if(sources[i])sources[i]->setMidiControlPreparation(false);}
    } preparation{instruments};
    for(const auto &instrument:instruments){
        if(instrument)instrument->setMidiControlPreparation(true);
        else if(!owned(preparation.count))throw std::runtime_error("MIDI playback source missing");
        ++preparation.count;
    }
    std::array<std::uint32_t,3> unsupported{};
    for(std::size_t rack=0;rack<instruments.size();++rack)
        if(!owned(rack) && instruments[rack])checkPedalPlaybackCapabilities(unsupported,*instruments[rack],rack);
    applyPedalPlaybackFallback(plan,unsupported);
    auto require=[](bool ok){if(!ok)throw std::runtime_error("Instrument does not support this MIDI controller or controller state restoration");};
    // Baseline receivers may also own released pre-trim voices that are absent
    // from the visible note list. Never silently fall back to a fresh Note On.
    for(const auto &r:plan.pluginProgramReceivers)
        if(r.channel>=instruments.size() || (!owned(r.channel) &&
           (!instruments[r.channel] || !instruments[r.channel]->usesPreparedProgramReceivers())))
            throw std::runtime_error("Plugin program playback is not prepared; original events are retained.");
    if(plan.midiEvents.empty())return;
    for(const auto &e:plan.midiEvents)if((e.kind==4 || e.kind==5) && !owned(e.channel)){
        auto *source=instruments[e.channel].get();
        if(!source || !source->supportsPlaybackMasterExpression(e.address,e.kind==5))throw std::runtime_error("Instrument cannot preserve independent manager expression; original events are retained");
    }
    for(const auto &e:plan.midiEvents)if(e.kind==0 && !owned(e.channel))require(e.messageKind==MidiControlKind::ProgramChange?instruments[e.channel]->supportsMidiProgramChange():instruments[e.channel]->supportsMidiController(e.controller));
    std::vector<bool> usedInitial(plan.midiInitial.size());
    for(const auto &e:plan.midiEvents)if(e.kind==1)usedInitial[e.value]=true;
    for(std::size_t index=0;index<plan.midiInitial.size();++index) {
        auto &initial=plan.midiInitial[index];
        if(!usedInitial[index] || owned(initial.channel) || initial.lazyControlScope)continue;
        auto &instrument=*instruments[initial.channel];
        const MidiControlAddress scratch{UINT64_MAX,initial.midiChannel};
        require(instrument.beginMidiControls(scratch));
        for(const auto &message:initial.prefix){const bool program=message.kind==MidiControlKind::ProgramChange;require(program?instrument.supportsMidiProgramChange():instrument.supportsMidiController(message.controller));require(program?instrument.programChange(scratch,message.controller):instrument.controlChange(scratch,message.controller,message.value));}
        initial.state=instrument.midiControlState(scratch);require(!initial.state.empty());instrument.endMidiControls(scratch);
    }
    // Validate stateful RPN/NRPN sequences across the entire plan before audio starts.
    for(const auto &e:plan.midiEvents)if(!owned(e.channel))require(dispatchMidiPlayback(*instruments[e.channel],plan,e));
    for(auto &instrument:instruments)if(instrument)instrument->clearMidiControls();
    for(const auto &e:plan.midiEvents){if(e.frame>=plan.loopStart)break;if(!owned(e.channel))require(dispatchMidiPlayback(*instruments[e.channel],plan,e));}
    auto chase=chaseMidiPlayback(plan,plan.loopStart,false);plan.loopHeld=std::move(chase.notes);plan.loopMidi=std::move(chase.contexts);
    for(auto &context:plan.loopMidi)if(!owned(context.channel))context.state=instruments[context.channel]->midiControlState(context.address);
    for(auto &instrument:instruments)if(instrument)instrument->clearMidiControls();
}
void prepareMidiPlayback(RenderPlan &plan,const std::vector<std::unique_ptr<IInstrument>> &instruments,
    std::span<IInstrument *const> independentPrograms){
    std::uint32_t independent=0;
    if(independentPrograms.size()>instruments.size())throw std::runtime_error("Independent program sources exceed channel count");
    for(std::size_t i=0;i<independentPrograms.size();++i)if(independentPrograms[i]){
        if(!independentPrograms[i]->usesPreparedProgramReceivers())throw std::runtime_error("Independent program source is not prepared");
        independent|=std::uint32_t(1)<<i;
    }
    prepareMidiPlaybackImpl(plan,instruments,independent);
}
void prepareMidiPlaybackWithDeferredSources(RenderPlan &plan,const std::vector<std::unique_ptr<IInstrument>> &instruments,
    std::uint32_t deferred){
    prepareMidiPlaybackImpl(plan,instruments,deferred);
}
}
