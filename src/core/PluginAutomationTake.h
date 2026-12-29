// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/PluginAutomationTarget.h"
#include "core/EffectAutomationTarget.h"
#include "core/EqAutomationTarget.h"
#include "plugins/PluginEditEvents.h"
#include <algorithm>
#include <string_view>
#include <unordered_map>
namespace cw {
// The host's mode selectors use these indices.
enum class AutomationWriteMode {Touch=0,Write=1,Latch=2};
// Main-thread transaction. Audio events must be mapped to project beats before capture.
// No live document mutation: finish validates a candidate before committing its curves.
class PluginAutomationTake {
    struct Segment {double start=0,end=0;bool moved=false;std::vector<AutomationPoint> points;std::optional<double> firstValueAt;};
    struct Target {std::uint32_t id;double initial,last;bool touching=false;std::optional<AutomationLane> original;std::vector<Segment> segments;bool moving=false,effectPending=false;};
    Document baseline_;
    std::string takeId_=newId();
    std::string channel_;
    std::optional<std::size_t> eqBus_;
    struct LoopWindow {std::int64_t start,end;std::uint64_t startFrame,endFrame;double startSeconds,endSeconds;};
    std::optional<LoopWindow> loop_;
    static std::int64_t ticks(double beat){return std::llround(canonical(beat)*1000000);}
    double foldedBeat(double beat)const{
        const auto at=ticks(beat);if(!loop_ || at<loop_->end)return canonical(beat);
        return double(loop_->start+(at-loop_->start)%(loop_->end-loop_->start))/1000000;
    }
    double recordingSeconds(double beat)const{
        const auto at=ticks(beat);if(!loop_ || at<loop_->end)return tempo_.secondsAt(beat);
        const auto length=loop_->end-loop_->start,passes=(at-loop_->start)/length;
        return tempo_.secondsAt(foldedBeat(beat))+double(passes)*(loop_->endSeconds-loop_->startSeconds);
    }
    double recordingBeat(double seconds)const{
        if(!loop_ || seconds<loop_->endSeconds)return tempo_.beatAt(seconds);
        const auto length=loop_->endSeconds-loop_->startSeconds;const auto passes=std::floor((seconds-loop_->startSeconds)/length);
        return tempo_.beatAt(loop_->startSeconds+(seconds-loop_->startSeconds-passes*length))+passes*double(loop_->end-loop_->start)/1000000;
    }
    // A loop can begin inside an idle interval. Carry its outgoing shape
    // across the fold so the first change of the next pass stays on time.
    static std::pair<double,AutomationShape> segmentAt(const Segment &s,double at,bool step){
        const auto next=std::upper_bound(s.points.begin(),s.points.end(),at,[](double b,const auto &p){return b<p.at.value();});
        if(next==s.points.begin())return {s.points.front().value,s.points.front().shape};
        const auto &a=*std::prev(next);
        if(next==s.points.end() || step || a.shape==AutomationShape::Hold)return {a.value,a.shape};
        return {a.value+(next->value-a.value)*(at-a.at.value())/(next->at.value()-a.at.value()),a.shape};
    }
    std::vector<Segment> foldSegments(const std::vector<Segment> &segments,bool step)const{
        std::vector<Segment> result;const auto lo=loop_->start,hi=loop_->end,length=hi-lo;
        for(const auto &s:segments){
            auto at=ticks(s.start);const auto end=ticks(s.end);
            while(at<end){
                // A later complete traversal replaces every earlier traversal
                // of this same gesture. Retain the intro and last full/partial passes.
                if(at>=lo && end-at>2*length)at=lo+((end-lo)/length-1)*length;
                const auto cycle=at<lo?0:(at-lo)/length;
                const auto boundary=lo+(cycle+1)*length,stop=std::min(end,boundary);
                const auto projected=at<hi?at:lo+(at-lo)%length;
                const auto last=stop==boundary?stop-1:stop; // Loop end is exclusive.
                if(result.size()>=10000)throw std::runtime_error("Loop automation segment capacity exceeded");
                Segment piece{double(projected)/1000000,double(projected+last-at)/1000000,true,{}};
                const auto [value,shape]=segmentAt(s,double(at)/1000000,step);
                // At slow tempos the last legal tick can contain a whole
                // sample. Hold its single knot up to the exclusive boundary.
                point(piece,piece.start,value,last==at?AutomationShape::Hold:shape);
                if(last>at){
                    for(const auto &p:s.points)if(ticks(p.at.value())>at && ticks(p.at.value())<last)
                        point(piece,double(projected+ticks(p.at.value())-at)/1000000,p.value,p.shape);
                    point(piece,double(projected+last-at)/1000000,segmentAt(s,double(last)/1000000,step).first);
                }
                result.push_back(std::move(piece));
                at=stop;
            }
        }return result;
    }
    std::string parameterKey(std::uint32_t id) const {return eqBus_?eqAutomationKey({*eqBus_,id/3,static_cast<EqParameter>(id%3)}):"plugin:"+std::to_string(id);}
    bool validValue(std::uint32_t id,double value) const {return eqBus_?id<maxEqBands * 3 && validEqAutomationValue(static_cast<EqParameter>(id%3),value):id!=UINT32_MAX && std::isfinite(value) && value>=0 && value<=1;}
    AutomationWriteMode mode_;
    double start_,latest_,sampleRate_;
    TempoMap tempo_;
    bool failed_=false;
    std::vector<Target> targets_;
    // Keep presentation order, but never scan the entire parameter list for
    // every event from a large plugin or for every Read flag at take start.
    std::unordered_map<std::uint32_t,std::size_t> indices_;
    const Target *findTarget(std::uint32_t id) const {
        const auto it=indices_.find(id);
        return it==indices_.end()?nullptr:&targets_[it->second];
    }
    static double canonical(double beat){return Beat::fromDouble(beat).value();}
    static void point(Segment &segment,double beat,double value,AutomationShape shape=AutomationShape::Inherit){
        if(!segment.points.empty() && segment.points.back().at.value()==beat){
            segment.points.back().value=value;
            segment.points.back().shape=shape;
        }else{
            if(segment.points.size()>=9996)throw std::runtime_error("Automation take point capacity exceeded");
            segment.points.push_back({newId(),Beat::fromDouble(beat),value,shape});
        }
        segment.end=beat;
    }
    // Keep the unswept pieces in the original shape's phase. Compute the
    // suffix before changing the prefix: both cuts can be in one segment.
    static void trimCurve(AutomationLane &lane,double left,AutomationPoint &right){
        const auto portion=[](const AutomationPoint &a,const AutomationPoint &b,double at,bool prefix)
            ->std::shared_ptr<const AutomationSection>{
            if(a.shape<AutomationShape::Smooth)return {};
            const auto *original=a.sectionTo(b);
            if(!original && a.value==b.value)return {};
            AutomationSection slice=original?*original:AutomationSection{0,1,a.value,b.value};
            const double f=automationBeatFraction(a.shape,at,a.at.value(),b.at.value(),original);
            const double cut=std::lerp(slice.begin,slice.end,f);
            if(prefix)slice.end=cut;else slice.begin=cut;
            if(!(slice.begin<slice.end))return {};
            return std::make_shared<const AutomationSection>(slice);
        };
        auto &points=lane.points;
        const auto after=std::ranges::upper_bound(points,right.at.value(),{},[](const auto &p){return p.at.value();});
        if(after!=points.begin() && after!=points.end()){
            const auto &a=*std::prev(after);
            right.shape=a.shape;
            right.section=right.at==a.at?a.section:portion(a,*after,right.at.value(),false);
        }
        const auto first=std::ranges::lower_bound(points,left,{},[](const auto &p){return p.at.value();});
        if(first!=points.begin()){
            auto &a=*std::prev(first);
            // A saved tail point may still carry a slice from a deleted
            // neighbour. Its extension up to a new guard is always flat.
            if(first==points.end())a.section.reset();
            else if(left<first->at.value())a.section=portion(a,*first,left,true);
        }
    }
    double originalValue(const Target &target,double beat) const {
        return target.original ? automationValueAtBeat(*target.original,beat,target.initial):target.initial;
    }
public:
    PluginAutomationTake(const Document &document,std::string channel,AutomationWriteMode mode,double at,
                         const std::vector<std::pair<std::uint32_t,double>> &parameters,double sampleRate=48000,std::optional<std::size_t> eqBus=std::nullopt,std::optional<std::pair<Beat,Beat>> loop=std::nullopt,std::optional<std::uint64_t> originFrame=std::nullopt)
        :baseline_(document),channel_(std::move(channel)),eqBus_(eqBus),mode_(mode),start_(canonical(at)),latest_(start_),sampleRate_(sampleRate),tempo_(document){
        validate(document);
        if(!std::isfinite(sampleRate) || sampleRate<8000 || sampleRate>384000 || !std::isfinite(at) || at<0 || at>1000000 || parameters.empty() ||
           parameters.size()>(mode==AutomationWriteMode::Write?512u:pluginParameterCapacity) ||
           (mode!=AutomationWriteMode::Touch && mode!=AutomationWriteMode::Write && mode!=AutomationWriteMode::Latch))
            throw std::invalid_argument("Invalid automation take start");
        const auto source=std::find_if(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==channel_;});
        if(eqBus_ && (!channel_.empty() || *eqBus_>=document.mixer.size()))throw std::invalid_argument("Invalid EQ take bus");
        if(loop){
            const auto lo=ticks(loop->first.value()),hi=ticks(loop->second.value());
            if(lo<0 || hi-lo<3 || hi>1000000000000ll)throw std::invalid_argument("Invalid automation loop range");
            const auto first=std::llround(tempo_.secondsAt(double(lo)/1000000)*sampleRate_),last=std::llround(tempo_.secondsAt(double(hi)/1000000)*sampleRate_);
            if(first<0 || last<=first)throw std::invalid_argument("Automation loop has no sample interval");
            loop_=LoopWindow{lo,hi,std::uint64_t(first),std::uint64_t(last),tempo_.secondsAt(double(lo)/1000000),tempo_.secondsAt(double(hi)/1000000)};
        }
        if(originFrame){start_=latest_=beatAtFrame(*originFrame);if(start_>1000000)throw std::invalid_argument("Invalid automation take origin frame");}
        if(!eqBus_ && !effectLocation(document,channel_) && (source==document.channels.end() || (!isPluginKind(source->kind))))throw std::invalid_argument("Automation take requires plugin instrument or effect");
        indices_.reserve(parameters.size());
        targets_.reserve(parameters.size());
        for(const auto &[id,value]:parameters){
            if(!validValue(id,value) || !indices_.emplace(id,targets_.size()).second)throw std::invalid_argument("Invalid automation take parameter");
            Target target{id,value,value};
            if(mode_==AutomationWriteMode::Write){target.segments.push_back({start_,start_,true,{}});point(target.segments.back(),start_,value);}
            targets_.push_back(std::move(target));
        }
        for(const auto &lane:document.automation){
            if(lane.channelId!=channel_)continue;
            std::optional<std::uint32_t> id;
            if(eqBus_){
                const auto eq=eqAutomationTarget(lane.parameter);
                if(eq && eq->bus==*eqBus_)id=std::uint32_t(3*eq->band)+std::uint32_t(eq->parameter);
            }else id=pluginAutomationId(lane.parameter);
            if(!id)continue;
            if(const auto it=indices_.find(*id);it!=indices_.end())targets_[it->second].original=lane;
        }
    }
    // A wheel tick, reset or numeric edit on a host control can have no
    // button gesture. Only the host knows it is an intentional user edit.
    // Keep native plugin feedback on the strict capture path below.
    bool captureControl(const PluginEditEvent &event,double at){
        if(mode_==AutomationWriteMode::Touch && event.kind==PluginEditKind::Value && !touchingParameter(event.parameter))
            return capture({PluginEditKind::Begin,event.parameter},at) && capture(event,at) &&
                   capture({PluginEditKind::End,event.parameter},at);
        return capture(event,at);
    }
    bool capture(const PluginEditEvent &event,double at){
        if(failed_)return false;
        if(event.kind==PluginEditKind::GroupBegin || event.kind==PluginEditKind::GroupEnd)return true;
        try{
            if(!std::isfinite(at) || at<0 || at>1000000)throw std::invalid_argument("Invalid automation take time");
            const auto beat=canonical(at);if(beat<start_ || beat<latest_)throw std::invalid_argument("Automation take clock moved backwards");latest_=beat;
            const auto match=indices_.find(event.parameter);
            if(match==indices_.end())return true; // Unarmed parameter is not part of this take.
            auto *target=&targets_[match->second];
            if(event.kind==PluginEditKind::Begin){
                if(target->touching)throw std::invalid_argument("Duplicate automation gesture");
                target->touching=true;
                if(mode_==AutomationWriteMode::Touch){
                    if(target->segments.size()>=4096)throw std::runtime_error("Automation gesture capacity exceeded");
                    target->segments.push_back({beat,beat,false,{}});
                }
            }else if(event.kind==PluginEditKind::End){
                if(!target->touching)throw std::invalid_argument("Unmatched automation gesture end");
                target->touching=false;
                target->moving=false;
                if(mode_==AutomationWriteMode::Touch && target->segments.back().moved)
                    point(target->segments.back(),beat,target->last);
            }else if(event.kind==PluginEditKind::Value){
                if(!validValue(event.parameter,event.value))throw std::invalid_argument("Invalid automation take value");
                if(mode_!=AutomationWriteMode::Touch){
                    // Write starts at record-in. Latch starts on the first
                    // actual edit. Both hold between gestures and interpolate
                    // during a drag. An explicit Hold needs no extra knot.
                    if(target->segments.empty())target->segments.push_back({beat,beat,true,{}});
                    auto &segment=target->segments.back();
                    if(!target->moving && beat>segment.end)segment.points.back().shape=AutomationShape::Hold;
                    target->moving=target->touching;
                }
                target->last=event.value;
                if(mode_!=AutomationWriteMode::Touch || target->touching){
                    auto &segment=target->segments.back();
                    if(!segment.firstValueAt){
                        segment.firstValueAt=beat;
                        // Begin owns the gesture, but only movement punches the
                        // lane. A synthetic point at Begin would pull the last
                        // loop pass back toward the pre-recording curve.
                        if(mode_==AutomationWriteMode::Touch)segment.start=beat;
                    }
                    segment.moved=true;
                    point(segment,beat,event.value);
                }
            }
            return true;
        }catch(...){failed_=true;return false;}
    }
    bool looping()const noexcept{return loop_.has_value();}
    // Capture clock is monotonically unfolded; musical tempo inside each loop repeats.
    double beatAtFrame(std::uint64_t frame)const{
        if(!loop_ || frame<loop_->endFrame){if(loop_ && frame==loop_->startFrame)return double(loop_->start)/1000000;return canonical(tempo_.beatAt(double(frame)/sampleRate_));}
        const auto length=loop_->endFrame-loop_->startFrame,passes=1+(frame-loop_->endFrame)/length,residual=(frame-loop_->endFrame)%length;
        const auto musical=residual?tempo_.beatAt(double(loop_->startFrame+residual)/sampleRate_):double(loop_->start)/1000000;
        return canonical(musical+double(passes)*double(loop_->end-loop_->start)/1000000);
    }
    std::optional<double> completedEndAtFrame(std::uint64_t frame)const{
        if(!loop_ || frame<loop_->endFrame)return {};
        const auto passes=(frame-loop_->endFrame)/(loop_->endFrame-loop_->startFrame);
        const auto end=double(loop_->end)/1000000+double(passes)*double(loop_->end-loop_->start)/1000000;
        if(end>1000000)throw std::runtime_error("Automation preview exceeds project time range");
        const auto result=canonical(end);return result>start_?std::optional<double>{result}:std::nullopt;
    }
    bool armedParameter(std::uint32_t id) const {return findTarget(id)!=nullptr;}
    // The editor may already have changed the receiver when the host rejects
    // its timestamp. Track that independently of the recorded curve.
    void setEffectEditPending(std::uint32_t id,bool pending){
        if(const auto it=indices_.find(id);it!=indices_.end())targets_[it->second].effectPending=pending;
    }
    bool effectEditPending(std::uint32_t id) const {
        const auto *target=findTarget(id);
        return target && target->effectPending;
    }
    bool touchingParameter(std::uint32_t id) const {
        const auto *target=findTarget(id);
        return !failed_ && target && target->touching;
    }
    bool readsParameter(std::uint32_t id) const {
        const auto *target=findTarget(id);
        if(failed_ || !target)return true;
        if(mode_==AutomationWriteMode::Latch)return target->segments.empty();
        return mode_==AutomationWriteMode::Touch && !target->touching;
    }
    bool skippedDetachedParameters() const {
        return std::any_of(targets_.begin(),targets_.end(),[](const auto &target){
            return target.original && target.original->outsideArrangement &&
                std::any_of(target.segments.begin(),target.segments.end(),[](const auto &s){return s.moved;});
        });
    }
    // A released insert or a wheel-only punch has no outstanding manual
    // override. Instruments still use their recorded Value history.
    template<class Visitor> void visitEditedParameters(Visitor &&visit) const {
        const bool effect=effectLocation(baseline_,channel_).has_value();
        for(const auto &target:targets_){
            if(effect){
                if(!target.effectPending)continue;
            }else if(target.last==target.initial && std::none_of(target.segments.begin(),target.segments.end(),
                     [](const auto &segment){return segment.firstValueAt.has_value();}))continue;
            const bool detached=target.original && target.original->outsideArrangement;
            const bool automated=target.original && !detached && target.original->enabled && !target.original->points.empty();
            visit(target.id,target.initial,automated,detached);
        }
    }
    void invalidate(){failed_=true;}
    bool failed() const {return failed_;}
private:
    // Caller can preserve unrelated live edits. Conflicting target/source edits are rejected.
    Document renderSnapshot(const Document &current,double end,bool preview) const {
        if(failed_ || !std::isfinite(end) || end<0 || end>1000000 || (preview?canonical(end)<start_:canonical(end)<latest_))throw std::runtime_error("Automation take invalid; no curves committed");
        if(loop_ && (current.bpm!=baseline_.bpm || current.tempo!=baseline_.tempo || current.loopRange!=baseline_.loopRange || current.loopStart!=baseline_.loopStart || current.loopEnd!=baseline_.loopEnd))throw std::runtime_error("Automation loop clock changed during take");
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
            // A detached clip still owns the unique parameter key. Preserve the
            // asset in the browser and keep recording the other parameters.
            if(target.segments.empty() || (target.original && target.original->outsideArrangement))continue;
            const auto parameter=parameterKey(target.id);
            auto currentLane=std::find_if(current.automation.begin(),current.automation.end(),[&](const auto &lane){return lane.channelId==channel_ && lane.parameter==parameter;});
            if(target.original ? currentLane==current.automation.end() || *currentLane!=*target.original : currentLane!=current.automation.end())throw std::runtime_error("Automation target curve changed during take");
            auto segments=target.segments;
            if(preview){
                std::vector<Segment> captured;captured.reserve(segments.size());
                for(std::size_t i=0;i<segments.size();++i){auto segment=std::move(segments[i]);
                    if(segment.start>=stop)continue;
                    segment.moved=mode_==AutomationWriteMode::Write || (segment.firstValueAt && *segment.firstValueAt<stop);
                    if(!segment.moved)continue;
                    const bool cut=segment.end>=stop;
                    segment.points.erase(std::remove_if(segment.points.begin(),segment.points.end(),[&](const auto &p){return p.at.value()>=stop;}),segment.points.end());
                    if(segment.points.empty())continue;
                    const bool open=mode_!=AutomationWriteMode::Touch || (target.touching && i+1==segments.size());
                    segment.end=segment.points.back().at.value();
                    if(cut || open){
                        // A future discrete event may have marked this point as
                        // Hold. Its outgoing shape is outside the completed pass.
                        segment.points.back().shape=AutomationShape::Inherit;
                        point(segment,stop,segment.points.back().value);
                    }
                    captured.push_back(std::move(segment));
                }segments=std::move(captured);
            }else if(!segments.empty() && (mode_!=AutomationWriteMode::Touch || target.touching))point(segments.back(),stop,target.last);
            // An instantaneous Touch or a Latch edit at Stop is a real event.
            // Preserve a minimum sample interval so the continuous curve can represent it.
            if(mode_!=AutomationWriteMode::Write)for(auto &segment:segments)if(segment.moved && segment.end==segment.start){
                const auto frame=std::ceil(recordingSeconds(segment.start)*sampleRate_)+1;
                auto segmentEnd=canonical(std::max(segment.start+epsilon,recordingBeat(frame/sampleRate_)));
                // Beat::fromDouble rounds: expand outward if that shrank the span below one sample.
                if((recordingSeconds(segmentEnd)-recordingSeconds(segment.start))*sampleRate_<1)segmentEnd=canonical(segmentEnd+epsilon);
                if(segmentEnd>1000000)throw std::runtime_error("Instant automation touch exceeds project time range");
                point(segment,segmentEnd,segment.points.back().value);
            }
            // A completed-pass preview cannot borrow a fraction of an
            // instantaneous gesture from beyond its exclusive cutoff.
            // Reject empty gestures before folding. A nonempty span can
            // become a single knot when the exclusive loop end is removed.
            std::erase_if(segments,[&](const Segment &s){return !s.moved || s.end<=s.start || (preview && s.end>stop);});
            if(segments.empty())continue;
            if(loop_)segments=foldSegments(segments,target.original && target.original->step);
            AutomationLane lane=target.original.value_or(AutomationLane{"automation-take:"+takeId_+":"+std::to_string(target.id)+":lane",channel_,parameter,true,false,{}});lane.enabled=true;
            for(const auto &segment:segments){
                const auto left=std::max(0.,canonical(segment.start-epsilon));
                // At the final legal beat the recorded endpoint owns the knot.
                const auto right=canonical(std::min(1000000.,segment.end+epsilon));
                const auto leftValue=automationValueAtBeat(lane,left,target.initial);
                // Finishing a take enables the lane. Get its actual suffix
                // even if Read was off when the recording began.
                const auto rightValue=loop_ || (target.original && !target.original->enabled)
                    ?automationValueAtBeat(lane,right,target.initial):originalValue(target,right);
                AutomationPoint suffix{newId(),Beat::fromDouble(right),rightValue};
                trimCurve(lane,left,suffix);
                lane.points.erase(std::remove_if(lane.points.begin(),lane.points.end(),[&](const auto &p){return p.at.value()>=left && p.at.value()<=right;}),lane.points.end());
                if(left<segment.start)lane.points.push_back({newId(),Beat::fromDouble(left),leftValue,
                    segment.start==segment.end?AutomationShape::Hold:AutomationShape::Inherit});
                lane.points.insert(lane.points.end(),segment.points.begin(),segment.points.end());
                if(right>segment.end)lane.points.push_back(std::move(suffix));
                std::sort(lane.points.begin(),lane.points.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
            }
            std::sort(lane.points.begin(),lane.points.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
            std::vector<std::string_view> originalIds;
            if(target.original){originalIds.reserve(target.original->points.size());for(const auto &p:target.original->points)originalIds.push_back(p.id);std::sort(originalIds.begin(),originalIds.end());}
            std::int64_t previousTick=-1;unsigned ordinal=0;
            for(auto &p:lane.points){const auto at=ticks(p.at.value());ordinal=at==previousTick?ordinal+1:0;previousTick=at;
                if(!std::binary_search(originalIds.begin(),originalIds.end(),std::string_view(p.id)))
                    p.id="automation-take:"+takeId_+":"+std::to_string(target.id)+":"+std::to_string(at)+":"+std::to_string(ordinal);
            }
            auto destination=std::find_if(result.automation.begin(),result.automation.end(),[&](const auto &a){return a.channelId==channel_ && a.parameter==parameter;});
            if(destination==result.automation.end())result.automation.push_back(std::move(lane));else *destination=std::move(lane);
        }
        validate(result);return result;
    }
public:
    // A historical, exclusive cutoff; never consumes the live gestures or
    // interpolates from events belonging to a not-yet-completed pass.
    Document snapshot(const Document &current,double end)const{return renderSnapshot(current,end,true);}
    Document finish(const Document &current,double end)const{return renderSnapshot(current,end,false);}
};
}
