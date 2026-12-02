// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/SamplerTempoPreparation.h"
#include "engine/AudioEngine.h"
#include "engine/Sf2RestorePreparation.h"
#include "engine/Sf2HistoryReplay.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SamplerInstrument.h"
#include <algorithm>
#include <array>
#include <cmath>
namespace cw {
static std::optional<TempoOnset> tempoOnset(const PlaybackEvent &event,std::uint64_t at,double rate,std::uint64_t cycle) noexcept{
    if(at>INT64_MAX || !std::isfinite(rate) || rate<=0)return {};
    const auto history=event.historyAt(at,rate);const auto age=history.seconds*rate;
    if(!std::isfinite(age) || age<0 || age>1e15)return {};
    const auto position=std::int64_t(at),origin=event.playback.valid?event.playback.originFrame:position-std::int64_t(std::llround(age));
    return TempoOnset{event.id,event.playback.valid?event.playback.scope:0,origin,position,
        history.sampleOffsetSeconds,event.hz,cycle,false,event.tempoPitchFromIdentity};
}
bool isSamplerTempoPreparationEvent(const PlaybackEvent &event) noexcept{
    return event.tempoPitchFromIdentity || (event.on && !event.pitch && !event.expression);
}
void dispatchSamplerTempoPitch(IInstrument &instrument,const PlaybackEvent &event,double rate,std::uint64_t cycle){
    if(event.tempoPitchFromIdentity)
        if(auto *sampler=dynamic_cast<SamplerInstrument *>(&instrument))
            if(const auto key=tempoOnset(event,event.frame,rate,cycle);key && sampler->adoptPreparedTempoPitch(*key))return;
    instrument.setPitch(event.id,event.hz);
}
static bool canPrepare(const SamplerInstrument &sampler,const PlaybackEvent &event) noexcept{
    return !event.tempoPitchFromIdentity || sampler.canPrepareTempoPitch(event.hz);
}
// A pitch handoff can fall back to an in-place retarget. Never let it
// exhaust the batch's reservation for required Note Ons.
class TempoPitchCandidates {
    std::array<TempoOnset,SamplerInstrument::maxExtraOpeningTempoStarts> keys_{};
    std::size_t count_=0;
public:
    void add(const PlaybackEvent &event,std::uint64_t at,double rate,std::uint64_t cycle) noexcept{
        if(count_==keys_.size())return;
        if(auto key=tempoOnset(event,at,rate,cycle))keys_[count_++]=*key;
    }
    void appendTo(std::vector<TempoOnset> &keys,std::size_t limit) const{
        const auto available=std::min(count_,limit-keys.size());
        keys.insert(keys.end(),keys_.begin(),keys_.begin()+available);
    }
};
TempoOnsetRequest requestSamplerTempoPlayback(SamplerInstrument &sampler,const PlaybackEvent &event,std::uint64_t at,double rate,std::uint64_t cycle) noexcept{
    if(!canPrepare(sampler,event))return TempoOnsetRequest::Unavailable;
    const auto key=tempoOnset(event,at,rate,cycle);
    return key?sampler.tryRequestTempoOnset(*key,true):TempoOnsetRequest::Unavailable;
}
SamplerInstrument *advanceSamplerTempoPlayback(IInstrument &instrument,std::uint64_t cycle,std::int64_t frame,std::uint64_t generation,std::optional<std::uint64_t> auditionGeneration,bool allowFutureCycles,std::uint64_t loopEnd) noexcept{
    auto *sampler=dynamic_cast<SamplerInstrument *>(&instrument);
    if(!sampler || !sampler->tempoPreparationCapacity() || !sampler->usesStreaming())return nullptr;
    sampler->advanceTempoOnsets(cycle,frame,generation,auditionGeneration,allowFutureCycles,loopEnd);
    return sampler;
}
void prepareSamplerLoopOnsets(SamplerInstrument &sampler,const RenderPlan &plan,std::size_t channel,double rate,
    const PlaybackCancellation &cancel,unsigned openingFrames){
    const auto capacity=sampler.tempoPreparationCapacity();
    const auto extra=openingFrames?SamplerInstrument::maxExtraOpeningTempoStarts:0u;
    const auto limit=capacity+extra;
    const auto length=plan.loopEnd-plan.loopStart;
    std::vector<TempoOnset> keys;
    keys.reserve(limit);
    TempoPitchCandidates pitchStarts;
    auto add=[&](const PlaybackEvent &event,std::uint64_t at,std::uint64_t cycle){
        cancel.check();
        if(event.channel!=channel || !canPrepare(sampler,event))return true;
        if(event.tempoPitchFromIdentity){pitchStarts.add(event,at,rate,cycle);return true;}
        const auto age=cycle+at-plan.loopStart;
        if(keys.size()>=capacity && age>=openingFrames && at!=plan.loopStart)return false;
        if(keys.size()==limit){
            if(age<openingFrames || age==0)
                throw std::runtime_error("Tempo loop boundary exceeds prepared onset capacity");
            return false;
        }
        const auto key=tempoOnset(event,at,rate,cycle);
        if(!key)throw std::invalid_argument("Invalid tempo loop onset history");
        keys.push_back(*key);
        return true;
    };
    // If the adopting callback crosses another seam, that pass has no time
    // for background refill. Stage it against a cycle relative to adoption.
    for(std::uint64_t cycle=0;;cycle+=length){
        const auto before=keys.size();
        for(const auto &event:plan.loopHeld)
            if(!add(event,plan.loopStart,cycle))break;
        const auto end=cycle?plan.loopStart+std::min(length,openingFrames-cycle):plan.loopEnd;
        for(auto i=plan.loopEvent;i<plan.events.size() && plan.events[i].frame<end;++i){
            const auto &event=plan.events[i];
            if(isSamplerTempoPreparationEvent(event) && !add(event,event.frame,cycle))break;
        }
        if(!length || keys.size()==before || cycle+length>=openingFrames)break;
    }
    pitchStarts.appendTo(keys,limit);
    sampler.prepareTempoOnsets(keys,[&]{cancel.check();},extra);
}
// Seek and initial preparation own the instrument before the device does.
void prepareSamplerLoopEntrance(SamplerInstrument &sampler,const RenderPlan &plan,std::size_t channel,
    double rate,unsigned openingFrames,const PlaybackCancellation *cancel){
    const auto noteLimit=sampler.tempoLoopEntranceCapacity();
    const auto bendLimit=sampler.tempoLoopEntranceBendCapacity();
    const auto end=plan.loopStart+std::min<std::uint64_t>(openingFrames,plan.loopEnd-plan.loopStart);
    std::vector<TempoOnset> keys;
    keys.reserve(noteLimit+bendLimit);
    TempoPitchCandidates bends;
    const auto add=[&](const PlaybackEvent &event,std::uint64_t at){
        if(cancel)cancel->check();
        if(event.channel!=channel)return;
        if(event.tempoPitchFromIdentity){
            if(canPrepare(sampler,event))bends.add(event,at,rate,0);
        }else if(keys.size()<noteLimit){
            if(auto key=tempoOnset(event,at,rate,0))keys.push_back(*key);
        }
    };
    for(const auto &event:plan.loopHeld){
        if(keys.size()==noteLimit)break;
        add(event,plan.loopStart);
    }
    for(auto i=plan.loopEvent;i<plan.events.size() && plan.events[i].frame<end;++i)
        if(isSamplerTempoPreparationEvent(plan.events[i]))add(plan.events[i],plan.events[i].frame);
    bends.appendTo(keys,keys.size()+bendLimit);
    sampler.prepareTempoLoopEntrance(keys,[&]{if(cancel)cancel->check();});
}

void prepareSamplerTempoPlayback(IInstrument &instrument,const RenderPlan &plan,std::size_t channel,double rate,std::uint64_t from,const PlaybackCancellation *cancel,unsigned openingFrames,std::uint64_t endFrame){
    auto *sampler=dynamic_cast<SamplerInstrument *>(&instrument);
    if(!sampler || !sampler->tempoPreparationCapacity())return;
    const auto capacity=sampler->tempoPreparationCapacity();
    const auto extra=openingFrames?SamplerInstrument::maxExtraOpeningTempoStarts:0u;
    std::vector<TempoOnset> keys;keys.reserve(capacity+extra);
    TempoPitchCandidates pitchStarts;
    auto add=[&](const PlaybackEvent &event,std::uint64_t at,std::uint64_t cycle){
        if(event.tempoPitchFromIdentity){pitchStarts.add(event,at,rate,cycle);return;}
        const auto key=tempoOnset(event,at,rate,cycle);
        if(!key)throw std::invalid_argument("Invalid tempo onset history");
        keys.push_back(*key);
    };
    auto collect=[&](auto begin,std::uint64_t end,std::uint64_t cycle,std::uint64_t ordinaryFrom){
        for(auto it=begin; it!=plan.events.end() && it->frame<end && keys.size()<capacity+extra; ++it){
            if(cancel)cancel->check();
            const auto &event=*it;
            if(event.channel!=channel || !isSamplerTempoPreparationEvent(event) || !canPrepare(*sampler,event))continue;
            if(keys.size()>=capacity && event.frame-ordinaryFrom>=openingFrames)break;
            add(event,event.frame,cycle);
        }
    };
    const auto first=std::lower_bound(plan.events.begin(),plan.events.end(),from,
        [](const PlaybackEvent &event,auto frame){return event.frame<frame;});
    collect(first,endFrame,0,from);

    // A cursor at or beyond the exclusive loop end wraps before rendering
    // even its first sample. Match the audio owner's first cycle offset,
    // which includes any overshoot, then advance by ordinary loop lengths.
    if(endFrame==plan.loopEnd && plan.loopEnd>plan.loopStart){
        const auto length=plan.loopEnd-plan.loopStart;
        const auto firstWrap=std::max(from,plan.loopEnd);
        const auto beforeWrap=firstWrap-from;
        auto remaining=openingFrames-std::min<std::uint64_t>(openingFrames,beforeWrap);
        for(auto cycle=firstWrap-plan.loopStart; remaining && keys.size()<capacity+extra; cycle+=length){
            const auto before=keys.size();
            for(const auto &event:plan.loopHeld){
                if(cancel)cancel->check();
                if(keys.size()==capacity+extra)break;
                if(event.channel==channel)add(event,plan.loopStart,cycle);
            }
            const auto window=std::min(length,remaining);
            collect(plan.events.begin()+plan.loopEvent,plan.loopStart+window,cycle,plan.loopStart);
            if(keys.size()==before)break;
            remaining-=window;
        }
    }
    pitchStarts.appendTo(keys,capacity+extra);
    sampler->prepareTempoOnsets(keys,[&]{if(cancel)cancel->check();},extra);
    if(openingFrames && plan.explicitLoopRange && plan.loopEnd>plan.loopStart)
        prepareSamplerLoopEntrance(*sampler,plan,channel,rate,openingFrames,cancel);
}
std::uint64_t prepareSamplerTempoHandoff(SamplerInstrument &sampler,const RenderPlan &plan,double rate,std::uint64_t cycle,
    std::uint64_t frame,std::uint64_t lookahead,bool looping,const PlaybackCancellation &cancel,
    std::optional<std::size_t> channel,std::uint64_t refillLead){
    const auto capacity=sampler.tempoPreparationCapacity();
    const auto extra=SamplerInstrument::maxExtraOpeningTempoStarts;
    std::vector<TempoOnset> keys;
    keys.reserve(capacity+extra);
    bool deferred=false;
    auto preparedThrough=frame+lookahead;
    TempoPitchCandidates pitchStarts;
    auto add=[&](const PlaybackEvent &event,std::uint64_t at,std::uint64_t iteration){
        cancel.check();
        if(deferred || (channel && event.channel!=*channel) || !canPrepare(sampler,event))return;
        if(event.tempoPitchFromIdentity){pitchStarts.add(event,at,rate,iteration);return;}
        const auto key=tempoOnset(event,at,rate,iteration);
        if(!key)throw std::runtime_error("Invalid tempo sampler onset during source transition");
        if(std::find(keys.begin(),keys.end(),*key)!=keys.end())return;
        if(keys.size()>=capacity){
            // Reserve burst slots for events the refill worker cannot reach
            // in time. Once a start has enough lead, the remaining starts
            // also have enough lead in the unfolded transport.
            const auto timelineFrame=at+(iteration-cycle);
            if(refillLead && timelineFrame>=frame && timelineFrame-frame>=refillLead){
                preparedThrough=timelineFrame;
                deferred=true;
                return;
            }
            if(keys.size()==capacity+extra)
                throw std::runtime_error("Tempo sampler source transition exceeds onset capacity");
        }
        keys.push_back(*key);
    };
    auto visit=[&](std::uint64_t begin,std::uint64_t end,std::uint64_t iteration){
        auto event=std::lower_bound(plan.events.begin(),plan.events.end(),begin,
            [](const auto &value,auto at){return value.frame<at;});
        for(;!deferred && event!=plan.events.end() && event->frame<end;++event){
            cancel.check();
            if(isSamplerTempoPreparationEvent(*event))add(*event,event->frame,iteration);
        }
    };
    const auto end=looping?std::min(frame+lookahead,plan.loopEnd):frame+lookahead;
    visit(frame,end,cycle);
    if(!deferred && looping && plan.loopEnd>plan.loopStart && frame<plan.loopEnd){
        const auto distance=plan.loopEnd-frame;
        const auto length=plan.loopEnd-plan.loopStart;
        // Visit only the elapsed window after adoption. Both timed score
        // edits and replacement sources use this same unfolded clock, even
        // when a single window reaches more than one loop seam.
        for(auto elapsed=distance;!deferred && elapsed<lookahead;elapsed+=length){
            const auto before=keys.size();
            const auto iteration=cycle+(elapsed-distance)+length;
            for(const auto &event:plan.loopHeld){
                if(deferred)break;
                add(event,plan.loopStart,iteration);
            }
            visit(plan.loopStart,plan.loopStart+std::min(length,lookahead-elapsed),iteration);
            // A complete empty pass cannot contribute to later passes.
            if(keys.size()==before)break;
        }
    }
    pitchStarts.appendTo(keys,capacity+extra);
    sampler.prepareTempoOnsets(keys,[&]{cancel.check();},extra);
    return preparedThrough;
}
static std::uint64_t refillMargin(const PlaybackCursorSnapshot &cursor) noexcept {
    return std::max(std::uint64_t(257),std::uint64_t(cursor.callbackFrames)*3);
}
static std::uint64_t submitMargin(const PlaybackCursorSnapshot &cursor) noexcept {
    return std::max(std::uint64_t(256),std::uint64_t(cursor.callbackFrames)*2);
}
static bool canSubmit(const PlaybackCursorSnapshot &cursor,std::uint64_t frame) noexcept {
    return cursor.frame<frame && frame-cursor.frame>submitMargin(cursor);
}
static bool sameTempoTimeline(const PlaybackCursorSnapshot &anchor,const PlaybackCursorSnapshot &cursor) noexcept {
    return cursor.accepting && cursor.mode==PlaybackCursorMode::Playing && cursor.loop==anchor.loop &&
        cursor.loopStart==anchor.loopStart && cursor.loopEnd==anchor.loopEnd &&
        cursor.epoch==anchor.epoch && cursor.generation==anchor.generation &&
        cursor.transportIteration==anchor.transportIteration && cursor.sampleRate==anchor.sampleRate &&
        cursor.frame>=anchor.frame;
}
static std::uint64_t tempoAdoptionDeadline(const PlaybackPlanUpdate &update,const PlaybackCursorSnapshot &anchor) noexcept {
    const auto end=std::min(update.plan.length,update.previousLinearEnd);
    const auto fade=update.replaySourceMask?std::uint64_t(update.sourceWarmFrames)+256:0;
    return std::min({end-std::min(end,fade),update.safeUntil,anchor.loop?anchor.loopEnd:UINT64_MAX});
}
bool retargetPreparedTempoOnsets(PlaybackPlanUpdate &update,const PlaybackCursorSnapshot &clock) noexcept {
    if(!update.adoptionTime)return false;
    auto &time=*update.adoptionTime;
    if(!time.preparedTempoOnsetsThrough || !sameTempoTimeline(time.anchor,clock))return false;
    const auto deadline=tempoAdoptionDeadline(update,time.anchor);
    const auto refill=refillMargin(clock);
    if(!deadline || time.preparedTempoOnsetsThrough<refill)return false;
    const auto lastAdoption=std::min(deadline-1,time.preparedTempoOnsetsThrough-refill);
    if(time.frame>lastAdoption || !canSubmit(clock,lastAdoption))return false;
    time.frame=std::max(time.frame,clock.frame+submitMargin(clock)+1);
    return true;
}
void prepareLinearTempoOnsets(PlaybackPlanUpdate &update,const Document &document,
    const PlaybackCompileContext &context,const PlaybackCancellation &cancel){
    const bool standalone=update.hasTimedTempoOnsets();
    if(!standalone && (!update.linearProgramReplacement || (update.tempoLoopOnsets.empty() && !update.replaySourceMask)))return;
    cancel.check();
    const auto clock=context.renderCursor?context.renderCursor->read():std::nullopt;
    if(!clock || !clock->accepting || clock->mode!=PlaybackCursorMode::Playing ||
       (!standalone && clock->loop) || clock->generation!=context.generation)throw PlaybackCompileStale{};
    const auto deadline=tempoAdoptionDeadline(update,*clock);
    const auto fade=update.replaySourceMask?std::uint64_t(update.sourceWarmFrames)+256:0;
    const bool mayRetarget=standalone && !update.sourceMask && !context.offline;
    const auto refillLead=mayRetarget?refillMargin(*clock):0;
    if(!update.adoptionTime){
        const auto lead=standalone?refillMargin(*clock):linearProgramPreparationLead(*clock);
        if(clock->frame>=deadline || lead>=deadline-clock->frame){
            if(standalone){
                if(clock->loop && deadline==clock->loopEnd)throw SourceLoopWindowMiss{*clock};
                throw PlaybackCompileStale{};
            }
            throw std::runtime_error("The tempo sampler update cannot be prepared before the plugin handoff deadline");
        }
        update.adoptionTime=PlaybackPlanUpdate::AdoptionTime{*clock,clock->frame+lead};
    }
    auto &time=*update.adoptionTime;
    const auto &anchor=time.anchor;
    if(time.frame>=deadline || !sameTempoTimeline(anchor,*clock) ||
       !canSubmit(*clock,mayRetarget?deadline-1:time.frame))throw PlaybackCompileStale{};
    const auto lookahead=std::max(std::uint64_t(clock->callbackFrames)*4,std::uint64_t(std::ceil(context.rate*(standalone?.1:.05))));
    auto preparedThrough=time.frame+lookahead;
    if((clock->replayMask&update.replaySourceMask)!=update.replaySourceMask ||
       (context.sourcePreviewControlMask&update.replaySourceMask))
        throw std::runtime_error("Tempo sampler history is unavailable while live MIDI controls are active");
    std::erase_if(update.tempoLoopOnsets,[&](const auto &entry){return update.replaySourceMask&(std::uint32_t(1)<<entry.channel);});
    for(auto &source:update.sources)if(update.replaySourceMask&(std::uint32_t(1)<<source.channel)){
        auto *sampler=static_cast<SamplerInstrument *>(source.instrument.get());
        BuiltinHistoryReplay replay(update.plan,source.channel,std::move(source.instrument),context.rate,
            cancel,Sf2ReplayMode::EngineTimeline,anchor.transportIteration);
        if(anchor.replayOrigin!=Sf2ReplayOrigin::Linear)
            replay.startAt(anchor.replayFrame,anchor.replayOrigin==Sf2ReplayOrigin::Seek,cancel);
        replay.advanceTo(time.frame,cancel);
        if(context.offline)prepareSamplerTempoHandoff(*sampler,update.plan,context.rate,anchor.transportIteration,
            time.frame,std::max(fade,lookahead),false,cancel,source.channel);
        else replay.prepareStreamingHandoff(std::max(fade,lookahead),false,true,cancel);
        source.instrument=replay.takeInstrument();
        source.replayFrame=time.frame;
    }
    for(auto &entry:update.tempoLoopOnsets){
        cancel.check();
        const auto &channel=document.channels[entry.channel];
        const auto file=channel.asset==context.overrideAsset && channel.kind==context.overrideKind?
            context.sourceOverride:std::filesystem::path{};
        auto staging=makeBuiltinInstrument(channel,context.sourceRoot,context.rate,true,file,&document);
        auto &sampler=dynamic_cast<SamplerInstrument &>(*staging);
        const auto channelReady=prepareSamplerTempoHandoff(sampler,update.plan,context.rate,clock->transportIteration,
            time.frame,lookahead,clock->loop,cancel,entry.channel,refillLead);
        preparedThrough=std::min(preparedThrough,channelReady);
        auto batch=std::make_shared<TempoOnsetBatch>();
        sampler.swapTempoOnsets(*batch);
        entry.batch=std::move(batch);
    }
    cancel.check();
    const auto latest=context.renderCursor->read();
    if(!latest)throw PlaybackCompileStale{};
    if(mayRetarget){
        // Onset keys do not depend on the handoff frame. Both owners can fit
        // the same batch to their current cursor while preserving refill lead.
        time.preparedTempoOnsetsThrough=preparedThrough;
        if(!retargetPreparedTempoOnsets(update,*latest)){
            time.preparedTempoOnsetsThrough=0;
            throw PlaybackCompileStale{};
        }
    }else if(!sameTempoTimeline(anchor,*latest) || !canSubmit(*latest,time.frame))throw PlaybackCompileStale{};
}
}
