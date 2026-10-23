// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/PluginAutomationTarget.h"
#include "core/EffectAutomationTarget.h"
#include "core/EqAutomationTarget.h"
#include "plugins/PluginEditEvents.h"
#include <algorithm>
namespace cw {
enum class AutomationWriteMode {Touch,Write};
// Main-thread transaction. Audio events must be mapped to project beats before capture.
// No live document mutation: finish validates a candidate before committing its curves.
class PluginAutomationTake {
    struct Segment {double start=0,end=0;bool moved=false;std::vector<AutomationPoint> points;};
    struct Target {std::uint32_t id;double initial,last;bool touching=false;std::optional<AutomationLane> original;std::vector<Segment> segments;};
    Document baseline_;
    std::string channel_;
    std::optional<std::size_t> eqBus_;
    std::string parameterKey(std::uint32_t id) const {return eqBus_?eqAutomationKey({*eqBus_,id/3,static_cast<EqParameter>(id%3)}):"plugin:"+std::to_string(id);}
    bool validValue(std::uint32_t id,double value) const {return eqBus_?id<9 && validEqAutomationValue(static_cast<EqParameter>(id%3),value):id!=UINT32_MAX && std::isfinite(value) && value>=0 && value<=1;}
    AutomationWriteMode mode_;
    double start_,latest_,sampleRate_;
    TempoMap tempo_;
    bool failed_=false;
    std::vector<Target> targets_;
    static double canonical(double beat){return Beat::fromDouble(beat).value();}
    static void point(Segment &segment,double beat,double value){
        if(segment.points.size()>=9996)throw std::runtime_error("Automation take point capacity exceeded");
        if(!segment.points.empty() && segment.points.back().at.value()==beat)segment.points.back().value=value;
        else segment.points.push_back({newId(),Beat::fromDouble(beat),value});
        segment.end=beat;
    }
    double originalValue(const Target &target,double beat) const {
        return target.original ? automationValueAtBeat(*target.original,beat,target.initial):target.initial;
    }
public:
    PluginAutomationTake(const Document &document,std::string channel,AutomationWriteMode mode,double at,
                         const std::vector<std::pair<std::uint32_t,double>> &parameters,double sampleRate=48000,std::optional<std::size_t> eqBus=std::nullopt)
        :baseline_(document),channel_(std::move(channel)),eqBus_(eqBus),mode_(mode),start_(canonical(at)),latest_(start_),sampleRate_(sampleRate),tempo_(document){
        validate(document);
        if(!std::isfinite(sampleRate) || sampleRate<8000 || sampleRate>384000 || !std::isfinite(at) || at<0 || at>1000000 || parameters.empty() || parameters.size()>512 || (mode!=AutomationWriteMode::Touch && mode!=AutomationWriteMode::Write))throw std::invalid_argument("Invalid automation take start");
        const auto source=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==channel_;});
        if(eqBus_ && (!channel_.empty() || *eqBus_>=document.mixer.size()))throw std::invalid_argument("Invalid EQ take bus");
        if(!eqBus_ && !effectLocation(document,channel_) && (source==document.channels.end() || (source->kind!="clap" && source->kind!="vst3")))throw std::invalid_argument("Automation take requires plugin instrument or effect");
        for(const auto &[id,value]:parameters){
            if(!validValue(id,value) || std::any_of(targets_.begin(),targets_.end(),[&](const auto &p){return p.id==id;}))throw std::invalid_argument("Invalid automation take parameter");
            Target target{id,value,value};const auto parameter=parameterKey(id);
            auto old=std::find_if(document.automation.begin(),document.automation.end(),[&](const auto &lane){return lane.channelId==channel_ && lane.parameter==parameter;});
            if(old!=document.automation.end())target.original=*old;
            if(mode_==AutomationWriteMode::Write){target.segments.push_back({start_,start_,true,{}});point(target.segments.back(),start_,value);}
            targets_.push_back(std::move(target));
        }
    }
    bool capture(const PluginEditEvent &event,double at){
        if(failed_)return false;
        if(event.kind==PluginEditKind::GroupBegin || event.kind==PluginEditKind::GroupEnd)return true;
        try{
            if(!std::isfinite(at) || at<0 || at>1000000)throw std::invalid_argument("Invalid automation take time");
            const auto beat=canonical(at);if(beat<start_ || beat<latest_)throw std::invalid_argument("Automation take clock moved backwards");latest_=beat;
            auto target=std::find_if(targets_.begin(),targets_.end(),[&](const auto &p){return p.id==event.parameter;});
            if(target==targets_.end())return true; // Unarmed parameter is not part of this take.
            if(event.kind==PluginEditKind::Begin){
                if(target->touching)throw std::invalid_argument("Duplicate automation gesture");
                target->touching=true;
                if(mode_==AutomationWriteMode::Touch){target->segments.push_back({beat,beat,false,{}});point(target->segments.back(),beat,originalValue(*target,beat));}
            }else if(event.kind==PluginEditKind::End){
                if(!target->touching)throw std::invalid_argument("Unmatched automation gesture end");
                target->touching=false;
                if(mode_==AutomationWriteMode::Touch)point(target->segments.back(),beat,target->last);
            }else if(event.kind==PluginEditKind::Value){
                if(!validValue(event.parameter,event.value))throw std::invalid_argument("Invalid automation take value");
                target->last=event.value;
                if(mode_==AutomationWriteMode::Write || target->touching){auto &segment=target->segments.back();segment.moved=true;point(segment,beat,event.value);}
            }
            return true;
        }catch(...){failed_=true;return false;}
    }
    bool readsParameter(std::uint32_t id) const {
        const auto target=std::find_if(targets_.begin(),targets_.end(),[&](const auto &p){return p.id==id;});
        return failed_ || target==targets_.end() || (mode_==AutomationWriteMode::Touch && !target->touching);
    }
    void invalidate(){failed_=true;}
    bool failed() const {return failed_;}
    // Caller can preserve unrelated live edits. Conflicting target/source edits are rejected.
    Document finish(const Document &current,double end) const {
        if(failed_ || !std::isfinite(end) || end<0 || end>1000000 || canonical(end)<latest_)throw std::runtime_error("Automation take invalid; no curves committed");
        auto result=current;const auto originalSource=std::find_if(baseline_.channels.begin(),baseline_.channels.end(),[&](const auto &c){return c.id==channel_;});
        const auto source=std::find_if(current.channels.begin(),current.channels.end(),[&](const auto &c){return c.id==channel_;});
        if(eqBus_){
            if(*eqBus_>=current.mixer.size() || current.mixer[*eqBus_].eqEnabled!=baseline_.mixer[*eqBus_].eqEnabled)throw std::runtime_error("EQ take bus changed");
        }else if(const auto originalEffect=effectLocation(baseline_,channel_)){
            const auto effect=effectLocation(current,channel_);
            if(!effect)throw std::runtime_error("Automation take effect removed");
            const auto &before=baseline_.mixer[originalEffect->bus].effects[originalEffect->slot];
            const auto &after=current.mixer[effect->bus].effects[effect->slot];
            if(after.asset!=before.asset || after.index!=before.index || after.enabled!=before.enabled)throw std::runtime_error("Automation take effect changed");
        }else if(source==current.channels.end() || originalSource==baseline_.channels.end() || source->kind!=originalSource->kind || source->asset!=originalSource->asset || source->preset!=originalSource->preset)throw std::runtime_error("Automation take source changed");
        const double stop=canonical(end),epsilon=1e-6;
        for(const auto &target:targets_){
            const auto parameter=parameterKey(target.id);
            auto currentLane=std::find_if(current.automation.begin(),current.automation.end(),[&](const auto &lane){return lane.channelId==channel_ && lane.parameter==parameter;});
            if(target.original ? currentLane==current.automation.end() || *currentLane!=*target.original : currentLane!=current.automation.end())throw std::runtime_error("Automation target curve changed during take");
            auto segments=target.segments;
            if(!segments.empty() && (mode_==AutomationWriteMode::Write || target.touching))point(segments.back(),stop,target.last);
            // A moved instantaneous Touch is a real event, not an empty take.
            // Preserve a minimum sample interval so the continuous curve can represent it.
            if(mode_==AutomationWriteMode::Touch)for(auto &segment:segments)if(segment.moved && segment.end==segment.start){
                const auto frame=std::ceil(tempo_.secondsAt(segment.start)*sampleRate_)+1;
                auto end=canonical(std::max(segment.start+epsilon,tempo_.beatAt(frame/sampleRate_)));
                // Beat::fromDouble rounds: expand outward if that shrank the span below one sample.
                if((tempo_.secondsAt(end)-tempo_.secondsAt(segment.start))*sampleRate_<1)end=canonical(end+epsilon);
                if(end>1000000)throw std::runtime_error("Instant automation touch exceeds project time range");
                point(segment,end,segment.points.back().value);
            }
            if(std::none_of(segments.begin(),segments.end(),[](const auto &segment){return segment.moved && segment.end>segment.start;}))continue;
            AutomationLane lane=target.original.value_or(AutomationLane{newId(),channel_,parameter,true,false,{}});lane.enabled=true;
            for(const auto &segment:segments){
                if(!segment.moved || segment.end<=segment.start)continue;
                const auto left=std::max(0.,canonical(segment.start-epsilon)),right=canonical(segment.end+epsilon);
                const auto leftValue=automationValueAtBeat(lane,left,target.initial);
                lane.points.erase(std::remove_if(lane.points.begin(),lane.points.end(),[&](const auto &p){return p.at.value()>=left && p.at.value()<=right;}),lane.points.end());
                if(left<segment.start)lane.points.push_back({newId(),Beat::fromDouble(left),leftValue});
                lane.points.insert(lane.points.end(),segment.points.begin(),segment.points.end());
                if(right<=1000000)lane.points.push_back({newId(),Beat::fromDouble(right),originalValue(target,right)});
            }
            std::sort(lane.points.begin(),lane.points.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
            auto destination=std::find_if(result.automation.begin(),result.automation.end(),[&](const auto &a){return a.channelId==channel_ && a.parameter==parameter;});
            if(destination==result.automation.end())result.automation.push_back(std::move(lane));else *destination=std::move(lane);
        }
        validate(result);return result;
    }
};
}
