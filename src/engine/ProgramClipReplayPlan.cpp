// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/ProgramClipReplayPlan.h"
#include "engine/PluginProgramSchedule.h"
#include "engine/MidiPlayback.h"
#include "core/ClipSourceWindow.h"
#include <algorithm>
#include <map>
#include <set>
#include <cmath>
namespace cw { namespace {
Beat privateBeat(double value){
    // Preserve sub-sample placement when adding the private time origin. This
    // approximation is confined to the replay copy, never the project model.
    if(!std::isfinite(value) || value<0 || value>1000000)throw std::runtime_error("Program replay musical time exceeds limit");
    const auto denominator=std::min<std::int64_t>(1000000000,std::int64_t(std::floor(999999999999./std::max(1.,value))));
    return Beat(std::llround(value*denominator),denominator);
}
}
ProgramClipReplayPlan compileProgramClipReplayPlan(const Document &document,const RenderPlan &original,double rate,const PlaybackCancellation &cancel){
    cancel.check();if(!std::isfinite(rate) || rate<8000 || rate>384000)throw std::runtime_error("Invalid program replay sample rate");
    auto channels=pluginProgramChannels(document,cancel);
    for(const auto &r:original.pluginProgramReceivers)if(r.channel<document.channels.size())channels.insert(document.channels[r.channel].id);
    auto targets=[&](const Clip &clip){
        if(clip.muted)return false;
        const auto p=std::find_if(document.patterns.begin(),document.patterns.end(),[&](const auto &p){return p.id==clip.patternId;});
        if(p==document.patterns.end())throw std::runtime_error("Program replay pattern missing");
        return std::any_of(p->pluginInputStates.begin(),p->pluginInputStates.end(),[&](const auto &s){return channels.contains(clip.channelId.empty()?s.channelId:clip.channelId);}) ||
            std::any_of(p->notes.begin(),p->notes.end(),[&](const auto &n){return channels.contains(clip.channelId.empty()?n.channelId:clip.channelId);}) ||
            std::any_of(p->midiControls.begin(),p->midiControls.end(),[&](const auto &e){return !e.consumed && channels.contains(clip.channelId.empty()?e.channelId:clip.channelId);}) ||
            std::any_of(p->masterExpression.begin(),p->masterExpression.end(),[&](const auto &e){return channels.contains(clip.channelId.empty()?e.channelId:clip.channelId);}) ||
            std::any_of(p->masterPitch.begin(),p->masterPitch.end(),[&](const auto &e){return channels.contains(clip.channelId.empty()?e.channelId:clip.channelId);}) ||
            std::any_of(p->midiSysEx.begin(),p->midiSysEx.end(),[&](const auto &e){return channels.contains(clip.channelId.empty()?e.channelId:clip.channelId);});
    };
    bool trimmed=false;double beforeZero=0;
    for(const auto &clip:document.clips){cancel.check();if(clip.sourceOffset.value()>0 && targets(clip)){trimmed=true;beforeZero=std::max(beforeZero,clip.sourceOffset.value()-clip.start.value());}}
    if(!trimmed){auto plan=std::make_shared<RenderPlan>(original);plan->length=std::max(plan->length,plan->loopEnd);return {std::move(plan),0};}
    const double bpm=original.tempo.bpmAt(0);
    // An integer number of 32-frame automation quanta keeps the old project
    // sampling grid stable after changing the private render origin.
    const auto prefix=std::uint64_t(std::ceil(beforeZero*60/bpm*rate/32))*32;
    const double shift=double(prefix)/rate*bpm/60;
    auto copy=document;copy.bpm=bpm;
    for(auto &p:copy.tempo)p.at=privateBeat(p.at.value()+shift);
    for(auto &m:copy.markers)m.at=privateBeat(m.at.value()+shift);
    for(auto &a:copy.automation)for(auto &p:a.points)p.at=privateBeat(p.at.value()+shift);
    for(auto &a:copy.audioComps)a.at=privateBeat(a.at.value()+shift);
    copy.loopStart=privateBeat(copy.loopStart.value()+shift);copy.loopEnd=privateBeat(copy.loopEnd.value()+shift);
    copy.clips.clear();std::set<std::string> ids;
    for(const auto &c:document.channels){ids.insert(c.id);if(c.recordedTakes){ids.insert(c.recordedTakes->id);for(const auto &region:c.recordedTakes->regions)ids.insert(region.id);}}
    for(const auto &p:document.patterns){cancel.check();ids.insert(p.id);for(const auto &n:p.notes)ids.insert(n.id);for(const auto &e:p.midiControls)ids.insert(e.id);for(const auto &e:p.masterPitch)ids.insert(e.id);for(const auto &e:p.masterExpression)ids.insert(e.id);for(const auto &e:p.midiSysEx)ids.insert(e.id);}
    for(const auto &c:document.clips)ids.insert(c.id);
    for(const auto &p:document.tempo)ids.insert(p.id);
    for(const auto &m:document.markers)ids.insert(m.id);
    for(const auto &a:document.automation){ids.insert(a.id);for(const auto &p:a.points)ids.insert(p.id);}
    for(const auto &m:document.mixer)for(const auto &effect:m.effects)ids.insert(effect.id);
    for(const auto &a:document.audioComps){ids.insert(a.id);for(const auto &t:a.takes)ids.insert(t.id);for(const auto &s:a.sections)ids.insert(s.id);}
    std::map<std::uint64_t,std::uint64_t> audible;
    for(const auto &clip:document.clips){
        cancel.check();
        if(!targets(clip)){auto shifted=clip;shifted.start=privateBeat(clip.start.value()+shift);copy.clips.push_back(std::move(shifted));continue;}
        const double length=clip.length.value(),period=clip.repeat?clip.loopLength.value():length,source=clip.sourceOffset.value();
        const auto cycles=clipCycleCount(clip);
        if(period<=0 || cycles>4096)throw std::runtime_error("Too many program replay repetitions");
        for(unsigned cycle=0;cycle<cycles;++cycle){
            cancel.check();auto expanded=clip;expanded.id=clip.id+":source-replay:"+std::to_string(cycle);
            while(ids.contains(expanded.id))expanded.id+='~';ids.insert(expanded.id);
            const double start=clip.start.value()+cycle*period;
            expanded.start=privateBeat(std::max(0.,start-source+shift));
            const auto exactEnd=exactClipSourceEnd(clip,cycle);
            expanded.length=exactEnd?*exactEnd:privateBeat(source+std::min(period,length-cycle*period));
            expanded.sourceOffset=Beat{};expanded.repeat=false;
            const auto context=midiClipContext(expanded.id,0);
            const auto visible=std::uint64_t(std::llround(original.tempo.secondsAt(start)*rate))+prefix;
            if(!audible.emplace(context,visible).second)throw std::runtime_error("Program replay context collision");
            copy.clips.push_back(std::move(expanded));
        }
    }
    auto plan=std::make_shared<RenderPlan>(original.pluginSysEx?compilePluginSysExPlayback(copy,rate,channels,cancel):compilePluginReplay(copy,rate,channels,cancel));
    // Keep the authoritative project's fractional sample boundaries, rather
    // than rounding automation a second time through the private Beat copy.
    plan->pluginAutomation=original.pluginAutomation;
    for(auto &lane:plan->pluginAutomation){
        for(auto &point:lane.curve.points)point.frame+=double(prefix);
        if(lane.curve.musicalSampleRate>0)lane.curve.musicalFrameOffset+=double(prefix);
    }
    plan->pluginAutomationFrames=original.pluginAutomationFrames;
    for(auto &frame:plan->pluginAutomationFrames)frame+=prefix;
    plan->sourceTransportBeatOffset=shift;
    plan->sourceTransportFrameOffset=std::int64_t(prefix);
    plan->loopStart=original.loopStart+prefix;plan->loopEnd=original.loopEnd+prefix;
    plan->length=std::max({plan->length,original.length+prefix,plan->loopEnd});
    for(auto &r:plan->pluginProgramReceivers){cancel.check();if(const auto it=audible.find(r.address.context);it!=audible.end())r.audibleAt=it->second;}
    return {std::move(plan),prefix};
}
}
