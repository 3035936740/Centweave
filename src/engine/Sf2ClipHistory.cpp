// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2ClipHistory.h"
#include "engine/MidiPlayback.h"
#include "engine/MidiProgramTimeline.h"
#include "engine/PlaybackCurves.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_set>
#include <unordered_map>
#include <numeric>
#include <type_traits>
namespace cw {
std::uint64_t Sf2ClipHistory::toReplay(std::int64_t frame) const {if(frame< -frameBias || frame>INT64_MAX-frameBias)throw std::out_of_range("SF2 history frame outside replay origin");return std::uint64_t(frame+frameBias);}
std::int64_t Sf2ClipHistory::toProject(std::uint64_t frame) const {if(frame>std::uint64_t(INT64_MAX))throw std::out_of_range("SF2 history frame overflow");return std::int64_t(frame)-frameBias;}
Sf2ClipHistory compileSf2ClipHistory(const Document &d,const std::string &clipId,unsigned cycle,std::size_t channel,double rate,const PlaybackCancellation &cancel){
    if(auto projected=projectClipPlayback(d))return compileSf2ClipHistory(*projected,clipId,cycle,channel,rate,cancel);
    auto current=compilePlayback(d,rate,cancel); // Validate the actual, unchanged project first.
    const auto found=std::find_if(d.clips.begin(),d.clips.end(),[&](const auto &c){return c.id==clipId;});
    if(found==d.clips.end() || found->muted || channel>=d.channels.size() || d.channels[channel].kind!="sf2")throw std::invalid_argument("Invalid SF2 Clip history source");
    const auto &clip=*found;const auto &pattern=*std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
    const double period=clip.repeat?clip.loopLength.value():clip.length.value(),base=clip.start.value()+cycle*period;
    if(cycle>=std::ceil(clip.length.value()/period))throw std::invalid_argument("Invalid SF2 Clip history cycle");
    const double window=std::min(period,clip.length.value()-cycle*period),offset=clip.sourceOffset.value(),origin=base-offset;
    auto rawFrame=[&](double beat){const auto value=current.tempo.secondsAt(beat)*rate;if(!std::isfinite(value) || std::abs(value)>double(INT64_MAX/2))throw std::runtime_error("SF2 history timeline exceeds supported limits");return std::int64_t(std::llround(value));};
    Sf2ClipHistory result;const auto first=rawFrame(origin);if(first<0)result.frameBias=((-first+63)/64)*64;
    result.audibleStart=rawFrame(base);result.audibleEnd=rawFrame(base+window);if(result.audibleEnd<=result.audibleStart)throw std::invalid_argument("SF2 Clip history window is empty");
    auto &p=result.plan;p.channels=current.channels;p.tempo=current.tempo;p.bpm=current.bpm;p.length=result.toReplay(result.audibleEnd);
    const auto scope=midiClipContext(clip.id,cycle);const auto &channelId=d.channels[channel].id;
    auto routed=[&](const auto &event){return clip.includesChannel(event.channelId) && (clip.channelId.empty()?event.channelId:clip.channelId)==channelId;};
    std::set<unsigned> controlled;for(const auto &e:pattern.midiControls)if(!e.consumed && routed(e))controlled.insert(e.midiChannel);
    for(const auto &e:pattern.masterExpression)if(routed(e))controlled.insert(e.midiChannel);
    std::unordered_map<std::uint64_t,const Note *> ids;std::unordered_set<std::uint64_t> prefixIds;std::uint64_t work=0;const MidiProgramTimeline programs(d,pattern,clip);const MasterPitchTimeline masters(pattern,clip);
    std::vector<double> noteBeats,midiBeats;
    const auto pitchBudget=playbackPitchBudget(rate);
    auto addNote=[&](PlaybackEvent e,double beat){
        if(p.events.size()>=pitchBudget)throw std::runtime_error("SF2 history event limit exceeded");
        p.events.push_back(e);
        noteBeats.push_back(beat);
    };
    auto addMidi=[&](RenderPlan::MidiEvent e,double beat){p.midiEvents.push_back(e);midiBeats.push_back(beat);};
    const auto *referenceCurve = referenceAutomation(d);
    for(const auto &n:pattern.notes)if(routed(n) && n.velocity>0){
        cancel.check();const auto id=midiRuntimeId(clip,{&n,0,0,0,cycle});if(!ids.emplace(id,&n).second)throw std::runtime_error("SF2 history note identity collision");
        if(n.start.value()>=offset)continue;
        const double noteOrigin=origin+n.start.value(),endBeat=std::min(noteOrigin+n.duration.value(),base+window);const auto start=rawFrame(noteOrigin),naturalEnd=rawFrame(endBeat);if(naturalEnd<start)continue;
        // A sub-sample key can still be held by a pedal. Preserve its On/Off
        // pair even when both round to one sample; the boundary order decides.
        prefixIds.insert(id);const auto end=std::max(start+1,std::min(naturalEnd,result.audibleStart+1));
        const auto *noteReferenceCurve = (clip.audioSource || pattern.audioClip) &&
            n.pitch.binding == PitchBinding::AbsoluteHz ? nullptr : referenceCurve;
        const auto history = compilePitchHistory(n, p.tempo, d.referenceHz, rate, noteOrigin, start, end,
            0, work, cancel, masters.at(channelId, n.midiChannel), noteReferenceCurve);
        PlaybackEvent on{result.toReplay(start),id,0,n.velocity,true,channel};on.pan=n.pan;on.midi={controlled.contains(n.midiChannel)?scope:UINT64_MAX,n.midiChannel};on.midiProgram=programs.at(channelId,n);on.playback={scope,0,start,n.start.value(),true};history.assign(on,rate,result.frameBias);addNote(on,n.start.value());
        if(naturalEnd<=result.audibleStart){auto off=on;off.frame=result.toReplay(naturalEnd);off.on=false;history.assign(off,rate,result.frameBias);addNote(off,std::min(n.start.value()+n.duration.value(),offset+window));}
        appendNoteExpressions(p.events.edit(),n.pressureCurve,1,0,on,result.toReplay(end),p.tempo,rate,noteOrigin,0,cancel,result.frameBias,true,1.,pitchBudget);
        appendNoteExpressions(p.events.edit(),n.brightnessCurve,2,64./127,on,result.toReplay(end),p.tempo,rate,noteOrigin,0,cancel,result.frameBias,true,1.,pitchBudget);
        appendNoteExpressions(p.events.edit(),n.volumeCurve,3,1.,on,result.toReplay(end),p.tempo,rate,noteOrigin,0,cancel,result.frameBias,true,1.,pitchBudget);
        noteBeats.resize(p.events.size(),0); // Expression actions have end-of-sample priority.
        for(const auto &point:history.points)if(point.frame>start && point.frame<=result.audibleStart && point.frame<naturalEnd){auto event=on;event.frame=result.toReplay(point.frame);event.on=false;event.pitch=true;history.assign(event,rate,result.frameBias);addNote(event,0);}
    }
    auto stamp=[&](std::int64_t &frame){if(frame!=INT64_MIN && frame!=INT64_MAX){if(frame< -result.frameBias || frame>INT64_MAX-result.frameBias)throw std::out_of_range("SF2 history expression clock overflow");frame+=result.frameBias;}};
    // Continue with the actual audible plan's grid, including its crop boundary.
    // A previously started note gets a pitch refresh, never a second Note On.
    for(auto e:current.events)if(e.channel==channel && ids.contains(e.id)){
        cancel.check();e.frame=result.toReplay(std::int64_t(e.frame));if(e.hasPitchHistory){e.pitchAnchorFrame=result.toReplay(std::int64_t(e.pitchAnchorFrame));e.pitchOriginFrame+=result.frameBias;}
        stamp(e.expressionFrame);stamp(e.pressureFrame);stamp(e.brightnessFrame);
        if(e.on && !e.pitch && !e.expression && prefixIds.contains(e.id)){e.on=false;e.pitch=true;e.midiReleased=e.midiSostenuto=false;}
        const auto &n=*ids.at(e.id);addNote(e,e.on?n.start.value():std::min(n.start.value()+n.duration.value(),offset+window));
    }
    for(const auto midiChannel:controlled){
        const auto index=unsigned(p.midiInitial.size());p.midiInitial.push_back({channel,{},{},midiChannel});addMidi({result.toReplay(first),channel,{scope,midiChannel},1,0,index},0);
        for(const auto &e:pattern.midiControls)if(!e.consumed && routed(e) && e.midiChannel==midiChannel && e.at.value()<offset+window){
            cancel.check();const auto beat=origin+e.at.value();auto at=rawFrame(beat);
            if(e.at.value()>=offset)at=std::clamp(at,result.audibleStart,result.audibleEnd-1);
            RenderPlan::MidiEvent event{result.toReplay(at),channel,{scope,e.midiChannel},0,e.controller,e.value,e.kind};
            event.sourceBeat=e.at.value();
            event.sourceIndex=std::size_t(&e-pattern.midiControls.data());
            if(!pattern.midiCaptureId.empty() && e.order && e.orderAt==e.at)event.captureOrder=e.order;
            addMidi(event,event.sourceBeat);
        }
        for(bool brightness:{false,true}){
            if(std::none_of(pattern.masterExpression.begin(),pattern.masterExpression.end(),[&](const auto &e){return routed(e) && e.midiChannel==midiChannel && e.brightness==brightness;}))continue;
            RenderPlan::MidiEvent pending{result.toReplay(first),channel,{scope,midiChannel},brightness?5u:4u};pending.masterValue=brightness?64./127:0;pending.sourceBeat=0;
            auto flush=[&]{addMidi(pending,pending.sourceBeat);};
            for(const auto &e:pattern.masterExpression)if(routed(e) && e.midiChannel==midiChannel && e.brightness==brightness && e.at.value()<offset+window){
                cancel.check();const auto at=rawFrame(origin+e.at.value());if(at>=result.audibleEnd)continue;
                const auto next=result.toReplay(at);if(next!=pending.frame)flush();
                pending.frame=next;pending.masterValue=e.value;pending.sourceBeat=e.at.value();
            }
            flush();
        }
        addMidi({result.toReplay(result.audibleEnd),channel,{scope,midiChannel},2},offset+window);
    }
    if(tooManyNonPitchEvents(p.events) || p.midiEvents.size()>1000000)
        throw std::runtime_error("SF2 history event limit exceeded");
    auto noteOrder=[](const auto &e){return e.expression?3:e.pitch?2:e.on?1:0;};
    auto reorder=[&](auto &events,auto &beats,auto compare){
        std::vector<std::size_t> indices(events.size());std::iota(indices.begin(),indices.end(),0);
        std::stable_sort(indices.begin(),indices.end(),[&](auto a,auto b){return compare(events[a],events[b]);});
        std::remove_reference_t<decltype(events)> sorted;sorted.reserve(events.size());std::vector<double> times;times.reserve(events.size());
        for(auto i:indices){cancel.check();sorted.push_back(std::move(events[i]));times.push_back(beats[i]);}events=std::move(sorted);beats=std::move(times);
    };
    reorder(p.events.edit(),noteBeats,[&](const auto &a,const auto &b){return a.frame<b.frame || (a.frame==b.frame && noteOrder(a)<noteOrder(b));});
    auto midiOrder=[](unsigned kind){return kind==2?0:kind==1?1:2;};
    reorder(p.midiEvents,midiBeats,[&](const auto &a,const auto &b){return a.frame<b.frame || (a.frame==b.frame && midiOrder(a.kind)<midiOrder(b.kind));});
    const auto cut=result.toReplay(result.audibleStart);
    for(std::size_t i=0;i<p.events.size();++i){const auto &e=p.events[i];if(e.frame<=cut)result.boundaryOrder.push_back({e.frame,noteBeats[i],i,e.expression?6u:e.pitch?5u:e.on?4u:3u,false});}
    for(std::size_t i=0;i<p.midiEvents.size();++i){const auto &e=p.midiEvents[i];if(e.frame<=cut)result.boundaryOrder.push_back({e.frame,midiBeats[i],i,e.kind==2?0u:e.kind==1?1u:2u,true});}
    std::stable_sort(result.boundaryOrder.begin(),result.boundaryOrder.end(),sf2HistoryActionBefore);
    cancel.check();return result;
}
}
