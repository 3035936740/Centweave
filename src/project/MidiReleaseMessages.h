// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/MidiPlayback.h"
#include "core/ChannelSolo.h"
#include "engine/PluginProgramDispatch.h"
#include "engine/CompiledPluginSysEx.h"
#include <set>
#include <unordered_map>
namespace cw {
struct MidiReleaseMessage {
    std::uint64_t order=0;
    unsigned velocity=0;
    bool zeroVelocityNoteOn=false;
    std::uint64_t frame=UINT64_MAX;
    double sourceBeat=0;
};
// Preserve the source document. Only the export copy re-enables recorded pedal
// bytes whose note lifetimes will be represented by their physical releases.
inline Document midiPhysicalControlProjection(const Document &source,const std::atomic<bool> *cancel){
    auto result=source;
    for(auto &pattern:result.patterns){
        if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");
        std::set<std::pair<std::string,unsigned>> lanes;
        for(const auto &note:pattern.notes)if(anchoredPhysicalMidiRelease(note) && !pattern.midiCaptureId.empty() && note.midiCaptureId==pattern.midiCaptureId &&
            note.midiKeyRelease->at.value()<note.start.value()+note.duration.value())lanes.emplace(note.channelId,note.midiChannel);
        for(auto &control:pattern.midiControls)if(control.kind==MidiControlKind::Controller && (control.controller==64 || control.controller==66) && lanes.contains({control.channelId,control.midiChannel}))
            control.consumed=false;
    }
    return result;
}
struct MidiPhysicalChase {bool active=false,released=false,sostenuto=false;};
// Resolve source-prefix state at the original physical endpoints. The real plan
// keeps its logical endpoints and all post-release expression points.
inline std::unordered_map<std::uint64_t,MidiPhysicalChase> midiPhysicalChases(const Document &document,const std::atomic<bool> *cancel){
    std::unordered_map<std::uint64_t,MidiPhysicalChase> result;
    auto check=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");};
    for(const auto &clip:document.clips){
        check();if(clip.muted || clip.sourceOffset.value()<=0)continue;
        const auto pattern=std::find_if(document.patterns.begin(),document.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
        if(pattern==document.patterns.end())throw std::runtime_error("MIDI source Clip context missing");
        if(pattern->midiCaptureId.empty())continue;
        std::set<std::string> targets;
        for(const auto &note:pattern->notes)if(anchoredPhysicalMidiRelease(note) && note.midiCaptureId==pattern->midiCaptureId &&
            note.start.value()<clip.sourceOffset.value() && note.midiKeyRelease->at.value()<clip.sourceOffset.value() &&
            note.start.value()+note.duration.value()>clip.sourceOffset.value())targets.insert(note.id);
        if(targets.empty())continue;
        for(const auto &occurrence:midiClipNotes(clip,*pattern))if(targets.contains(occurrence.note->id)){
            check();if(result.size()>=1000000)throw std::runtime_error("MIDI export schedule capacity exceeded");
            result.emplace(midiRuntimeId(clip,occurrence),MidiPhysicalChase{});
        }
        for(const auto &occurrence:midiClipNotes(clip,*pattern,{},nullptr,true))if(targets.contains(occurrence.note->id)){
            check();const auto found=result.find(midiRuntimeId(clip,occurrence));
            if(found!=result.end())found->second={true,occurrence.midiReleased,occurrence.midiSostenuto};
        }
    }
    return result;
}
// Offline only. Match source identity and the actual compiled release anchor;
// cropped/chased/context-cleanup releases must keep their synthetic semantics.
inline std::unordered_map<std::uint64_t,MidiReleaseMessage> midiReleaseMessages(
    const Document &document,const std::atomic<bool> *cancel=nullptr){
    auto check=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");};
    std::unordered_map<std::uint64_t,MidiReleaseMessage> result;
    const TempoMap tempo(document);
    const bool solo=std::any_of(document.channels.begin(),document.channels.end(),[](const auto &c){return c.solo;});
    for(const auto &clip:document.clips){
        check();if(clip.muted)continue;
        const auto pattern=std::find_if(document.patterns.begin(),document.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
        if(pattern==document.patterns.end())throw std::runtime_error("MIDI source Clip context missing");
        if(pattern->midiCaptureId.empty() || std::none_of(pattern->notes.begin(),pattern->notes.end(),[](const auto &n){return n.midiKeyRelease.has_value();}))continue;
        for(const auto &occurrence:midiClipNotes(clip,*pattern)){
            check();const auto &note=*occurrence.note;
            if(!note.midiKeyRelease || note.midiCaptureId!=pattern->midiCaptureId)continue;
            const auto &release=*note.midiKeyRelease;
            const bool direct=release.startAnchor==note.start && note.midiOffOrder && release.order==note.midiOffOrder &&
               release.at==note.midiOffOrderAt && midiNoteEndAnchorMatches(note,release.at);
            if(!direct && !anchoredPhysicalMidiRelease(note))continue;
            const auto &channelId=clip.channelId.empty()?note.channelId:clip.channelId;
            const auto channel=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==channelId;});
            if(channel==document.channels.end() || channelMutedByMix(channel->muted, channel->solo, solo))continue;
            const auto delta=release.at.value()-note.start.value()-occurrence.elapsed;
            if(!direct && occurrence.elapsed>0 && delta<0)continue; // Reconstructed as a released/latched chase at the trim.
            const auto local=occurrence.start+delta;
            if(!direct && (local<occurrence.start || local>occurrence.end))continue;
            const auto releaseFrame=direct?UINT64_MAX:std::uint64_t(std::llround(tempo.secondsAt(clip.start.value()+local)*48000));
            if(result.size()>=1000000)throw std::runtime_error("MIDI export schedule capacity exceeded");
            if(!result.emplace(midiRuntimeId(clip,occurrence),MidiReleaseMessage{release.order,release.velocity,release.zeroVelocityNoteOn,releaseFrame,release.at.value()}).second)
                throw std::runtime_error("Runtime note identity collision");
        }
    }
    return result;
}
// Export plans are never published to the audio engine. Keep all held-note
// pitch/expression events; move only the physical gate, then repair index refs.
inline void applyMidiPhysicalReleaseSchedule(RenderPlan &plan,const Document &document,const std::atomic<bool> *cancel){
    const auto messages=midiReleaseMessages(document,cancel);bool changed=false;
    const auto chases=midiPhysicalChases(document,cancel);
    std::unordered_map<std::uint64_t,std::pair<std::uint64_t,bool>> onsets;
    for(const auto &event:plan.events)if(event.on && !event.pitch && !event.expression)onsets.emplace(event.id,std::pair{event.frame,event.elapsedSeconds>0});
    for(auto &event:plan.events.edit()){
        if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");
        if(const auto chase=chases.find(event.id);chase!=chases.end()){
            if(!chase->second.active){changed=true;continue;}
            if(event.on && !event.pitch && !event.expression){event.midiReleased=chase->second.released;event.midiSostenuto=chase->second.sostenuto;changed=true;}
        }
        if(event.on || event.pitch || event.expression)continue;
        const auto found=messages.find(event.id);
        if(found==messages.end() || found->second.frame==UINT64_MAX || found->second.frame>event.frame)continue;
        const auto onset=onsets.find(event.id);
        if(onset==onsets.end() || found->second.frame<onset->second.first ||
           (found->second.frame==onset->second.first && !onset->second.second))continue; // Fresh notes keep the minimum gate; chased notes already began before the trim.
        event.frame=found->second.frame;event.captureOrder=found->second.order;event.playback.sourceBeat=found->second.sourceBeat;changed=true;
    }
    if(!changed)return;
    std::vector<std::size_t> order,indices(plan.events.size(),SIZE_MAX);order.reserve(plan.events.size());
    for(std::size_t i=0;i<plan.events.size();++i){const auto chase=chases.find(plan.events[i].id);if(chase==chases.end() || chase->second.active)order.push_back(i);}
    std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){
        if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("MIDI export cancelled");
        return plan.events[a].frame<plan.events[b].frame;
    });
    std::vector<PlaybackEvent> events;events.reserve(plan.events.size());
    for(const auto index:order){indices[index]=events.size();events.push_back(std::move(plan.events.edit()[index]));}
    plan.events=std::move(events);
    std::erase_if(plan.pluginDispatch,[&](const auto &ref){return !ref.midi && !ref.sysEx && indices.at(ref.index)==SIZE_MAX;});
    for(auto &ref:plan.pluginDispatch)if(!ref.midi && !ref.sysEx){ref.index=indices.at(ref.index);ref.frame=plan.events[ref.index].frame;}
    std::stable_sort(plan.pluginDispatch.begin(),plan.pluginDispatch.end(),[](const auto &a,const auto &b){return a.frame<b.frame;});
    if(plan.pluginSysEx)orderPluginSysExDispatch(plan,{});
}
inline MidiReleaseMessage midiReleaseMessage(const std::unordered_map<std::uint64_t,MidiReleaseMessage> &messages,
                                            const PlaybackEvent *event){
    if(!event || event->on || event->pitch || event->expression || !event->captureOrder)return {};
    const auto found=messages.find(event->id);
    return found!=messages.end() && found->second.order==event->captureOrder?found->second:MidiReleaseMessage{};
}
}
