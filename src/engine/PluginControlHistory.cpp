// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginControlHistory.h"
#include "core/Paths.h"
#include "engine/PluginPatternInput.h"
#include "plugins/PluginInputState.h"
#include <algorithm>
namespace cw {
static PluginSourceControlHistory compileControlHistory(const Document &d,std::string_view clipId,
        unsigned cycle,std::string_view channelId,const PluginControlBoundary &boundary,
        const std::filesystem::path &root,double rate,const std::filesystem::path &worker,
        std::uint32_t bridgeFrames,const PlaybackCancellation &cancel,bool plugin){
    if(auto projected=projectClipPlayback(d))
        return compileControlHistory(*projected,clipId,cycle,channelId,boundary,root,rate,worker,bridgeFrames,cancel,plugin);
    cancel.check();validate(d);cancel.check();
    if(!std::isfinite(rate) || rate<=0 || rate>768000)throw std::runtime_error("Invalid plugin history sample rate");
    const auto clip=std::find_if(d.clips.begin(),d.clips.end(),[&](const auto &c){return c.id==clipId;});
    const auto source=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==channelId;});
    if(clip==d.clips.end() || source==d.channels.end() || (plugin && source->kind!="clap" && source->kind!="vst3"))
        throw std::runtime_error("Plugin history source context missing");
    if(!clip->channelId.empty() && clip->channelId!=channelId)throw std::runtime_error("Plugin history channel override mismatch");
    const auto pattern=std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &p){return p.id==clip->patternId;});
    const double length=clip->length.value(),period=clip->repeat?clip->loopLength.value():length;
    if(cycle>=clipCycleCount(*clip))throw std::runtime_error("Plugin history repetition outside Clip");
    const double end=clip->sourceOffset.value()+std::min(period,length-cycle*period),at=boundary.at.value();
    if(!std::isfinite(at) || at<0 || at>end)throw std::runtime_error("Plugin history boundary outside source window");
    PluginSourceControlHistory out;out.clipId=clip->id;out.patternId=pattern->id;out.cycle=cycle;
    auto &job=out.preset;job.channelId=source->id;job.kind=source->kind;job.origin=source->pluginState;
    job.index=source->preset;job.rate=rate;job.worker=worker;job.bridgeFrames=bridgeFrames;
    job.plugin=pathFromUtf8(source->asset);if(job.plugin.is_relative())job.plugin=root/job.plugin;job.plugin=job.plugin.lexically_normal();
    if(const auto *state=patternPluginInput(*pattern,*clip,*source)){
        if(!plugin)throw std::runtime_error("MIDI source history cannot represent native plugin initial controls");
        auto retargeted=*state;retargeted.channelId=source->id;
        auto initial=loadPluginInputState(*source,retargeted);job.origin=std::move(initial.origin);job.controls=std::move(initial.controls);
    }
    struct Ref {
        const MidiControlEvent *cc=nullptr;const Pattern::SysExEvent *sysex=nullptr;bool ordered=false;
        double at()const{return cc?cc->at.value():sysex->at.value();}
        const std::string &id()const{return cc?cc->id:sysex->id;}
        std::uint64_t order()const{return cc?cc->order:sysex->order;}
        bool anchored()const{return order() && (cc?cc->orderAt==cc->at:sysex->orderAt==sysex->at);}
    };
    std::vector<Ref> refs;
    auto inScope=[&](const auto &e){return clip->includesChannel(e.channelId) && (clip->channelId.empty()?e.channelId:clip->channelId)==channelId;};
    auto inRange=[&](double beat){return beat<end && (beat<at || (beat==at && (boundary.inclusive || !boundary.eventId.empty())));};
    for(const auto &e:pattern->midiControls){cancel.check();if(!e.consumed && inScope(e) && inRange(e.at.value()))refs.push_back({&e});}
    for(const auto &e:pattern->midiSysEx){cancel.check();if(inScope(e) && inRange(e.at.value()))refs.push_back({nullptr,&e});}
    std::stable_sort(refs.begin(),refs.end(),[&](const auto &a,const auto &b){cancel.check();return a.at()<b.at();});
    for(auto first=refs.begin();first!=refs.end();){
        cancel.check();auto last=std::find_if(first,refs.end(),[&](const auto &r){return r.at()!=first->at();});
        const bool anchored=!pattern->midiCaptureId.empty() && std::all_of(first,last,[](const auto &r){return r.anchored();});
        const bool mixed=std::any_of(first,last,[](const auto &r){return r.cc!=nullptr;}) && std::any_of(first,last,[](const auto &r){return r.sysex!=nullptr;});
        if(mixed && !anchored)throw std::runtime_error("Ambiguous mixed plugin control order; restore capture anchors or separate events");
        if(anchored){
            std::stable_sort(first,last,[](const auto &a,const auto &b){return a.order()<b.order();});
            for(auto it=first;it!=last;++it)it->ordered=true;
        }
        first=last;
    }
    std::size_t count=refs.size();
    if(!boundary.eventId.empty()){
        const auto target=std::find_if(refs.begin(),refs.end(),[&](const auto &r){return r.id()==boundary.eventId && r.at()==at;});
        if(target==refs.end())throw std::runtime_error("Plugin history boundary event missing from context");
        count=std::size_t(target-refs.begin())+(boundary.inclusive?1:0);
    }
    if(count>4096-job.controls.size())throw std::runtime_error("Plugin control history exceeds command capacity");
    std::size_t bytes=0;
    for(std::size_t i=0;i<count;++i){
        cancel.check();const auto &r=refs[i];out.eventIds.push_back(r.id());
        if(r.cc){
            if(r.cc->kind==MidiControlKind::ProgramChange){
                job.controls.emplace_back(MidiProgramMessage{r.cc->midiChannel,r.cc->controller});
                out.lastProgram[r.cc->midiChannel]=PluginSourceControlHistory::ProgramPosition{r.cc->at,r.ordered?r.order():0};
            }
            else job.controls.emplace_back(MidiCCMessage{r.cc->midiChannel,r.cc->controller,r.cc->value});
        }else{
            if(r.sysex->bytes.size()>maxProjectSysExBytes-bytes)throw std::runtime_error("Plugin control history exceeds SysEx capacity");
            bytes+=r.sysex->bytes.size();job.controls.emplace_back(PluginPresetSysEx{r.sysex->bytes});
        }
    }
    cancel.check();return out;
}
PluginSourceControlHistory compilePluginControlHistory(const Document &d,std::string_view clipId,
        unsigned cycle,std::string_view channelId,const PluginControlBoundary &boundary,
        const std::filesystem::path &root,double rate,const std::filesystem::path &worker,
        std::uint32_t bridgeFrames,const PlaybackCancellation &cancel){
    return compileControlHistory(d,clipId,cycle,channelId,boundary,root,rate,worker,bridgeFrames,cancel,true);
}
PluginSourceControlHistory compileMidiSourceControlHistory(const Document &d,std::string_view clipId,
        unsigned cycle,std::string_view channelId,const PluginControlBoundary &boundary,const PlaybackCancellation &cancel){
    return compileControlHistory(d,clipId,cycle,channelId,boundary,{},48000,{},512,cancel,false);
}
} // namespace cw
