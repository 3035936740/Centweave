// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPosition.h"
#include "core/Paths.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackNoteDispatch.h"
#include "engine/PluginProgramDispatch.h"
#include "engine/CompiledPluginSysEx.h"
#include "engine/ScopedDspDenormals.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/OutputRouting.h"
#include "plugins/PreparedProgramInstrument.h"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <optional>
#include <thread>
#include <unordered_map>
namespace cw {
namespace {
bool sameReceiverPrefixes(const CompiledPluginSysEx &a,const CompiledPluginSysEx &b) {
    if(!a.document || !b.document || a.bindings!=b.bindings ||
       a.timeline.contexts.size()!=a.bindings.size() || b.timeline.contexts.size()!=b.bindings.size())return false;
    for(std::size_t i=0;i<a.bindings.size();++i) {
        const auto &x=a.timeline.contexts[i],&y=b.timeline.contexts[i];
        const auto receiver=[](const auto &c){
            return std::tie(c.clipId,c.channelId,c.cycle,c.start,c.end,c.sourceOffset,c.sourceEnd,c.prefixCount);
        };
        if(receiver(x)!=receiver(y) || x.prefixCount>x.source.size() || y.prefixCount>y.source.size())return false;
        for(std::size_t j=0;j<x.prefixCount;++j) {
            if(x.source[j]>=a.timeline.sources.size() || y.source[j]>=b.timeline.sources.size() ||
               a.timeline.sources[x.source[j]]!=b.timeline.sources[y.source[j]])return false;
        }
    }
    return true;
}
}
std::optional<PluginProgramPlanPatch> preparePluginProgramPlanPatch(const RenderPlan &before,std::shared_ptr<const RenderPlan> after,std::size_t channel,
        const Channel *source,double rate,const std::filesystem::path &root){
    if(!after || channel>=32)return {};
    const auto &next=*after;
    if(bool(before.pluginSysEx)!=bool(next.pluginSysEx))return {};
    if(before.pluginSysEx && (before.pluginSysEx->wireExport || next.pluginSysEx->wireExport))return {};
    const bool commandsChanged=before.pluginSysEx && !before.pluginSysEx->sameCommands(*next.pluginSysEx);
    if(commandsChanged && (!source || !sameReceiverPrefixes(*before.pluginSysEx,*next.pluginSysEx)))return {};
    if(before.tempo!=next.tempo || before.meters!=next.meters || before.length!=next.length ||
       before.loopStart!=next.loopStart || before.loopEnd!=next.loopEnd || before.sourceTransportBeatOffset!=next.sourceTransportBeatOffset ||
       before.sourceTransportFrameOffset!=next.sourceTransportFrameOffset ||
       before.midiInitial!=next.midiInitial || before.pluginProgramHistories.size()!=next.pluginProgramHistories.size() ||
       before.pluginProgramReceivers.size()!=next.pluginProgramReceivers.size())return {};
    // Keep the prepared bank, its held voices and manual Read/Touch guards.
    // Curve values may change prospectively, but a new target on this bank
    // would require validation and storage for every program receiver.
    bool automationChanged=false;
    const auto targetsChannel=[channel](const auto &lane){return !lane.isEffect() && lane.channel==channel;};
    for(std::size_t i=0;i<std::max(before.pluginAutomation.size(),next.pluginAutomation.size());++i){
        const bool oldTarget=i<before.pluginAutomation.size() && targetsChannel(before.pluginAutomation[i]);
        const bool newTarget=i<next.pluginAutomation.size() && targetsChannel(next.pluginAutomation[i]);
        if(oldTarget!=newTarget)return {};
        if(!oldTarget)continue;
        const auto &a=before.pluginAutomation[i],&b=next.pluginAutomation[i];
        if(a.parameter!=b.parameter || a.latencyOffset!=b.latencyOffset ||
           a.curve.points.empty()!=b.curve.points.empty())return {};
        automationChanged|=a.curve!=b.curve;
    }
    for(std::size_t i=0;i<before.pluginProgramReceivers.size();++i){
        const auto &a=before.pluginProgramReceivers[i],&b=next.pluginProgramReceivers[i];
        if(a.key!=b.key || a.channel!=b.channel || a.address!=b.address || a.history!=b.history || a.event!=b.event ||
           a.selectedAt!=b.selectedAt || a.retireAt!=b.retireAt || a.audibleAt!=b.audibleAt || a.clipId!=b.clipId ||
           a.cycle!=b.cycle || a.modeChannels!=b.modeChannels || a.modePrograms!=b.modePrograms)return {};
    }
    bool changedHistory=false;
    for(std::size_t i=0;i<before.pluginProgramHistories.size();++i){
        const auto &a=before.pluginProgramHistories[i],&b=next.pluginProgramHistories[i];
        if(a.channel!=b.channel || a.midiChannel!=b.midiChannel || a.patternId!=b.patternId || a.captureId!=b.captureId ||
           bool(a.input)!=bool(b.input) || (a.input && a.input->state!=b.input->state))return {};
        if(a.channel!=channel || a==b)continue;
        if(!source)return {};
        changedHistory=true;
    }
    if(changedHistory || commandsChanged)for(std::size_t i=0;i<before.pluginProgramReceivers.size();++i){
        const auto &receiver=before.pluginProgramReceivers[i];
        if(receiver.channel!=channel)continue;
        // A future CC can require a live, remapped Program receiver. Rebuild
        // instead of patching events into a receiver constructed by reload.
        const bool hasProgram=receiver.event!=SIZE_MAX;
        if(retainsPluginProgramControls(source->kind,before.pluginProgramHistories[receiver.history],hasProgram)!=
           retainsPluginProgramControls(source->kind,next.pluginProgramHistories[receiver.history],hasProgram))return {};
        const auto a=compilePluginProgramPreparation(before,i,*source,root,rate);
        const auto b=compilePluginProgramPreparation(next,i,*source,root,rate);
        if(!a.samePresetInput(b))return {};
    }
    auto select=[&](const RenderPlan &p){auto out=std::make_shared<std::vector<RenderPlan::PluginDispatch>>();
        for(const auto &d:p.pluginDispatch){
            std::uint64_t frame=0;std::size_t c=0;
            if(d.sysEx){
                if(d.midi || !p.pluginSysEx || d.index>=p.pluginSysEx->timeline.events.size())return decltype(out){};
                const auto &e=p.pluginSysEx->timeline.events[d.index];
                if(e.context>=p.pluginSysEx->timeline.contexts.size() || e.context>=p.pluginSysEx->bindings.size() || e.source>=p.pluginSysEx->timeline.sources.size())return decltype(out){};
                frame=e.frame;c=p.pluginSysEx->bindings[e.context].channel;
            }else{
                if(d.midi?d.index>=p.midiEvents.size():d.index>=p.events.size())return decltype(out){};
                frame=d.midi?p.midiEvents[d.index].frame:p.events[d.index].frame;
                c=d.midi?p.midiEvents[d.index].channel:p.events[d.index].channel;
            }
            if(frame!=d.frame || c>=32)return decltype(out){};
            if(c==channel)out->push_back(d);
        }return out;};
    const auto old=select(before);auto replacement=select(next);std::size_t i=0;
    if(!old || !replacement)return {};
    for(;i<old->size() && i<replacement->size();++i){
        const auto &a=(*old)[i],&b=(*replacement)[i];
        if(a.frame!=b.frame || a.midi!=b.midi || a.sysEx!=b.sysEx || a.captureOrdered!=b.captureOrdered)break;
        if(a.sysEx) {
            // Indices can change when a packet is deleted. Compare the actual
            // command in dispatch order and guard the earlier of both times.
            const auto &x=before.pluginSysEx->timeline,&y=next.pluginSysEx->timeline;
            const auto &u=x.events[a.index],&v=y.events[b.index];
            if(u.context!=v.context || x.sources[u.source]!=y.sources[v.source])break;
        } else if(a.midi?before.midiEvents[a.index]!=next.midiEvents[b.index]:before.events[a.index]!=next.events[b.index])break;
    }
    auto deadline=UINT64_MAX;
    if(i<old->size())deadline=(*old)[i].frame;
    if(i<replacement->size())deadline=std::min(deadline,(*replacement)[i].frame);
    return PluginProgramPlanPatch{&before,std::move(after),std::move(replacement),deadline,automationChanged};
}
bool PreparedProgramPosition::supportsPlannedControls(const RenderPlan &next)const {
    const auto *receiver=dynamic_cast<const PreparedProgramInstrument *>(source_.get());
    if(!receiver)return false;
    for(const auto &e:next.midiEvents){
        if(e.channel!=channel_ || e.kind!=0 || e.messageKind!=MidiControlKind::Controller)continue;
        for(const auto &r:next.pluginProgramReceivers)if(r.channel==channel_ && r.address.context==e.address.context && r.selectedAt<=e.frame)
            if(!receiver->supportsPlannedController(r.key,e.address,e.controller,e.value))return false;
    }
    return true;
}
bool PreparedProgramPosition::canAdoptNotePlan(const PluginProgramPlanPatch &patch)const noexcept{
    return !failed_ && !postroll_ && patch.plan && patch.dispatch && eventPlan_.get()==patch.expected && frame_<patch.safeUntil;
}
void PreparedProgramPosition::adoptNotePlan(PluginProgramPlanPatch &patch)noexcept{
    eventPlan_.swap(patch.plan);dispatch_.swap(patch.dispatch);
    if(patch.automationChanged)automationApplied_=false;
    cursor_=std::lower_bound(dispatch_->begin(),dispatch_->end(),frame_,[](const auto &d,std::uint64_t frame){return d.frame<frame;})-dispatch_->begin();
}
bool PreparedProgramPosition::copyOutputBus(std::size_t bus,float *out,int frames)const{
    if(failed_ || !out || frames<1 || frames!=rendered_ || bus>=(mappedPorts_?mappedOutputCount_:buses_.size()))return false;
    const auto physical=mappedPorts_?outputOrder_[bus]:bus;
    if(physical==missingPluginPort)std::fill_n(out,frames*2,0.f);
    else std::copy_n(buses_[physical].data(),frames*2,out);
    return true;
}
bool PreparedProgramPosition::mapPorts(std::span<const PluginInputBus> inputs,std::span<const PluginOutputBus> outputs,
                                      bool allowAuxiliaryChanges,bool matchMainOutputByRole){
    const auto physicalPorts=source_->outputBusInfo();
    const bool mappedOutputs=matchMainOutputByRole?mapInstrumentMainOutput(outputs,physicalPorts,outputOrder_):
        mapPluginPortOrder(outputs,physicalPorts,outputOrder_,allowAuxiliaryChanges);
    mappedPorts_=mappedOutputs && mapPluginPortOrder(inputs,source_->inputBusInfo(),inputOrder_);
    unassignedOutputInfo_.clear();
    additionalOutputs_.clear();
    mappedOutputCount_=outputs.size();
    missingOutputs_=0;
    unassignedOutputs_=0;
    if(mappedPorts_){
        std::uint32_t assigned=0;
        for(std::size_t bus=0;bus<mappedOutputCount_;++bus){
            const auto physical=outputOrder_[bus];
            if(physical==missingPluginPort)missingOutputs_|=std::uint32_t(1)<<bus;
            else assigned|=std::uint32_t(1)<<physical;
        }
        const auto physicalOutputs=std::min(buses_.size(),outputOrder_.size());
        const auto physicalMask=(std::uint64_t(1)<<physicalOutputs)-1;
        unassignedOutputs_=std::uint32_t(physicalMask)&~assigned;
        for(std::size_t bus=0;bus<std::min(physicalOutputs,physicalPorts.size());++bus){
            if(!(unassignedOutputs_&(std::uint32_t(1)<<bus)))continue;
            const auto &port=physicalPorts[bus];
            unassignedOutputInfo_.push_back(port);
            const auto identity=vst3OutputIdentity(port);
            if(std::count_if(physicalPorts.begin(),physicalPorts.end(),[&](const auto &other){
                return vst3OutputIdentity(other)==identity;
            })==1)additionalOutputs_.push_back({identity,bus});
        }
    }
    sumMappedOutputs_=mappedPorts_ && (unassignedOutputs_!=0 || missingOutputs_!=0);
    return mappedPorts_;
}
bool PreparedProgramPosition::hasAdditionalVst3Output(const Vst3OutputIdentity &identity) const noexcept{
    return std::any_of(additionalOutputs_.begin(),additionalOutputs_.end(),
                       [&](const auto &port){return port.identity==identity;});
}
bool PreparedProgramPosition::matchesVst3OutputLayout(const PreparedProgramPosition &other) const noexcept {
    return missingOutputs_==other.missingOutputs_ && additionalOutputs_.size()==other.additionalOutputs_.size() &&
        std::all_of(other.additionalOutputs_.begin(),other.additionalOutputs_.end(),
                    [&](const auto &port){return hasAdditionalVst3Output(port.identity);});
}
void PreparedProgramPosition::copyAdditionalVst3Output(const Vst3OutputIdentity &identity,float *out,int frames) const noexcept{
    if(!failed_ && rendered_==frames){
        const auto found=std::find_if(additionalOutputs_.begin(),additionalOutputs_.end(),
                                     [&](const auto &port){return port.identity==identity;});
        if(found!=additionalOutputs_.end()){
            std::copy_n(buses_[found->physical].data(),frames*2,out);
            return;
        }
    }
    std::fill_n(out,frames*2,0.f);
}
void PreparedProgramPosition::sumMappedOutputs(float *out,int frames) const noexcept {
    if(!sumMappedOutputs_)return;
    std::fill_n(out,frames*2,0.f);
    for(std::size_t bus=0;bus<mappedOutputCount_;++bus){
        if(outputOrder_[bus]==missingPluginPort)continue;
        const auto &samples=buses_[outputOrder_[bus]];
        for(int i=0;i<frames*2;++i)out[i]+=samples[i];
    }
}
const RenderPlan::MidiEvent *PreparedProgramPosition::restartMidiEvent(const RenderPlan::PluginDispatch &ref) const noexcept {
    if(!ref.midi || ref.sysEx || ref.index>=eventPlan_->midiEvents.size())return nullptr;
    const auto &event=eventPlan_->midiEvents[ref.index];
    if(event.kind>=2 && event.kind<=5)return &event;
    if(event.kind==1){
        if(event.lazyControlScope || event.value>=eventPlan_->midiInitial.size() ||
           !eventPlan_->midiInitial[event.value].state.empty())return nullptr;
        return program_->canSelectProgramDuringRestart(event.address,event.pluginProgramReceiver)?&event:nullptr;
    }
    if(event.kind)return nullptr;
    if(event.messageKind==MidiControlKind::ProgramChange)
        return (program_->canSelectProgramDuringRestart(event.address,event.pluginProgramReceiver) ||
                program_->restartProgramDependencies(event.address,event.pluginProgramReceiver,event.controller))?&event:nullptr;
    return event.messageKind==MidiControlKind::Controller?&event:nullptr;
}
bool PreparedProgramPosition::dispatchRestartMidi(const RenderPlan::MidiEvent &event){
    if(event.kind==3)return program_->applyPlaybackMasterPitch(event.address,event.masterCents,true);
    if(event.kind==4 || event.kind==5)
        return program_->setMasterExpression(event.address,event.masterValue,event.kind==5,true,true);
    if(event.kind==2)return program_->endProgramScope(event.address,true);
    if(event.kind==1){
        const auto &state=eventPlan_->midiInitial[event.value].state;
        if(!program_->openProgramScope(event.address,state,event.pluginProgramReceiver,true))return false;
        program_->setMidiExpressionResets(event.address,event.pressureReset,event.brightnessReset);
        return true;
    }
    if(event.messageKind==MidiControlKind::ProgramChange)
        return program_->selectProgram(event.address,event.pluginProgramReceiver,event.controller,true);
    return program_->applyControlChange(event.address,event.controller,event.value,true);
}
static const PlaybackEvent *restartNoteEvent(const RenderPlan &plan,const RenderPlan::PluginDispatch &ref,double rate) noexcept {
    if(ref.midi || ref.sysEx || ref.index>=plan.events.size())return nullptr;
    const auto &event=plan.events[ref.index];
    if(event.pitch || event.expression || !event.on)return &event;
    // A chased gate depends on additional state owned by the incoming position.
    if(!event.pluginProgramReceiver || event.midiReleased || event.midiSostenuto)return nullptr;
    const auto history=event.historyAt(event.frame,rate);
    return history.seconds==0 && history.frequencySeconds==0 && history.sampleOffsetSeconds==0?&event:nullptr;
}
unsigned PreparedProgramPosition::restartContinuationFrames(std::uint64_t projectFrame,unsigned frames) const noexcept {
    if(failed_ || postroll_ || draining_ || projectFrame!=frame_ ||
       !source_->processingSuspendedForRestart() || !program_->voices_->hasContinuousRestartReceiver())return 0;
    if(cursor_<dispatch_->size() && (*dispatch_)[cursor_].frame<frame_)return 0;
    const auto end=frame_+frames;
    for(auto i=cursor_;i<dispatch_->size() && (*dispatch_)[i].frame<end;++i){
        const auto &ref=(*dispatch_)[i];
        if(ref.sysEx){
            const auto event=resolvePreparedSysEx(*eventPlan_,ref);
            if(event && event->channel==channel_)continue;
        }else if(restartMidiEvent(ref) || restartNoteEvent(*eventPlan_,ref,rate_))continue;
        return ref.frame>frame_?unsigned(ref.frame-frame_):0;
    }
    return frames;
}
unsigned PreparedProgramPosition::drainRestartAudio(float *out,int frames,std::uint64_t projectFrame,bool keepOtherReceivers) noexcept {
    const auto silence=[&]{
        std::fill_n(out,frames*2,0.f);
        for(auto &bus:buses_)std::fill_n(bus.data(),frames*2,0.f);
        rendered_=frames;
        return 0u;
    };
    if(failed_)return silence();
    const auto continued=keepOtherReceivers?restartContinuationFrames(projectFrame,unsigned(frames)):0;
    if(continued){
        // The incoming position replays its own history. Supported events
        // in this interval apply only to the still-running receivers here.
        try{
            if(!renderBlock(out,int(continued),{},true,true))return silence();
            if(continued==unsigned(frames))return restartRenderPrefix_;
        }catch(...){failed_=true;}
        if(failed_)return silence();
    }
    const auto remaining=frames-int(continued);
    const auto drained=program_->drainRestartAudio(out+2*continued,remaining,projectFrame+continued,keepOtherReceivers);
    for(std::size_t bus=0;bus<buses_.size();++bus)
        program_->copyOutputBus(bus,buses_[bus].data()+2*continued,remaining);
    const auto prefix=continued && restartRenderPrefix_<continued?restartRenderPrefix_:continued+drained;
    if(continued && prefix<continued){
        std::fill_n(out+2*prefix,2*(unsigned(frames)-prefix),0.f);
        for(auto &bus:buses_)std::fill_n(bus.data()+2*prefix,2*(unsigned(frames)-prefix),0.f);
    }
    sumMappedOutputs(out,frames);
    rendered_=frames;
    return prefix;
}
std::optional<std::uint64_t> PreparedProgramPosition::suspendedRestartReceiver(std::span<const std::uint64_t> keys) const noexcept {
    if(failed_ || postroll_ || draining_)return {};
    return program_->voices_->suspendedRestartReceiver(keys);
}
unsigned PreparedProgramPosition::drainSuspendedRestartReceiverAudio(float *out,int frames,std::uint64_t key) noexcept {
    if(failed_ || postroll_ || draining_ || frames<1 || frames>256)return 0;
    const auto drained=program_->drainRestartAudio(out,frames,frame_,false,key);
    for(std::size_t bus=0;bus<buses_.size();++bus)
        if(!program_->copyOutputBus(bus,buses_[bus].data(),frames))return 0;
    frame_+=unsigned(frames);
    rendered_=frames;
    restartRenderPrefix_=drained;
    return drained;
}
bool PreparedProgramPosition::applyAutomationAt(std::uint64_t controlFrame,bool healthyOnly) {
    if(automationApplied_ && automationFrame_==controlFrame)return true;
    for(std::size_t i=0;i<automationLanes_.size();++i){
        const auto index=automationLanes_[i]-plan_->pluginAutomation.data();
        const auto &curve=eventPlan_->pluginAutomation[index];
        if(curve.curve.points.empty() ||
           !automationReads_[i].load(std::memory_order_relaxed) || manualReads_[i].held)continue;
        if(!program_->applyAutomationParameter(curve.parameter,
               curve.controlValueAt(controlFrame),healthyOnly))
            return false;
    }
    automationApplied_=true;
    automationFrame_=controlFrame;
    return true;
}
std::uint64_t PreparedProgramPosition::skipIdleReplay(std::uint64_t limit) {
    if(manualValueCount_ || failed_ || postroll_ || draining_)return 0;
    if(cursor_<dispatch_->size())limit=std::min(limit,(*dispatch_)[cursor_].frame);
    const auto skipped=program_->skipIdleReplayBlocks(frame_,limit);
    if(skipped && automationEnabled_){
        // No receiver processed this interval. Keep the last cached value
        // before the destination; automation that starts there is still pending.
        const auto end=frame_+skipped;
        const auto &boundaries=eventPlan_->pluginAutomationFrames;
        const auto next=std::lower_bound(boundaries.begin(),boundaries.end(),end);
        auto controlFrame=((end-1)/32)*32;
        if(next!=boundaries.begin())controlFrame=std::max(controlFrame,*std::prev(next));
        if(!applyAutomationAt(controlFrame)){
            failed_=true;
            return 0;
        }
    }
    frame_+=skipped;
    return skipped;
}
void PreparedProgramPosition::RestartReceiverProof::capture(std::uint64_t key,unsigned bus,std::uint64_t at,
                                                           std::span<const float> pcm)noexcept{
    const auto receiver=std::find(keys.begin(),keys.end(),key);
    const auto buses=samples.size()/keys.size();
    if(receiver==keys.end() || bus>=buses || at<start || at-start>frames || pcm.size()>2*(frames-(at-start))){
        valid=false;
        return;
    }
    auto &output=samples[std::size_t(receiver-keys.begin())*buses+bus];
    std::copy(pcm.begin(),pcm.end(),output.begin()+2*(at-start));
}
bool PreparedProgramPosition::prepareRestartReceiverProof(std::array<std::uint64_t,2> keys){
    if(!keys[0] || !keys[1] || keys[0]==keys[1] || !mappedPorts_ || missingOutputs_ || unassignedOutputs_ ||
       buses_.empty() || buses_.size()>8 || mappedOutputCount_!=buses_.size())return false;
    for(std::size_t bus=0;bus<buses_.size();++bus)if(outputOrder_[bus]!=bus)return false;
    auto proof=std::make_unique<RestartReceiverProof>();
    proof->keys=keys;
    proof->samples.resize(keys.size()*buses_.size());
    restartReceiverProof_=std::move(proof);
    return true;
}
std::optional<unsigned> PreparedProgramPosition::compareRestartReceiverProof(const PreparedProgramPosition &other,
                                                                             int frames)const noexcept{
    const auto *a=restartReceiverProof_.get(),*b=other.restartReceiverProof_.get();
    if(!a || !b || !a->valid || !b->valid || rendered_!=frames || other.rendered_!=frames ||
       a->frames!=unsigned(frames) || b->frames!=unsigned(frames) || a->start!=b->start ||
       a->keys!=b->keys || a->samples.size()!=b->samples.size())return {};
    unsigned audible=0;
    const auto buses=a->samples.size()/a->keys.size();
    for(std::size_t plane=0;plane<a->samples.size();++plane){
        const auto &samples=a->samples[plane];
        const auto end=samples.begin()+2*frames;
        if(!std::equal(samples.begin(),end,b->samples[plane].begin()))return {};
        if(std::any_of(samples.begin(),end,[](float sample){return std::abs(sample)>1e-6f;}))
            audible|=1u<<(plane/buses);
    }
    return audible;
}
bool PreparedProgramPosition::matchesRestartReceiverOutput(std::uint64_t key,std::size_t bus,
                                                           std::span<const float> pcm)const noexcept {
    const auto *proof=restartReceiverProof_.get();
    if(!proof || !proof->valid || pcm.empty() || pcm.size()>2*proof->frames ||
       unsigned(rendered_)!=proof->frames)return false;
    const auto receiver=std::find(proof->keys.begin(),proof->keys.end(),key);
    const auto buses=proof->samples.size()/proof->keys.size();
    if(receiver==proof->keys.end() || bus>=buses)return false;
    const auto &samples=proof->samples[std::size_t(receiver-proof->keys.begin())*buses+bus];
    return std::equal(pcm.begin(),pcm.end(),samples.begin());
}
bool PreparedProgramPosition::render(float *out,int frames,std::span<const float *const> inputs,bool keepOtherReceivers,
                                     bool captureRestartProof){
    if(!out){rendered_=0;failed_=true;return false;}
    if(captureRestartProof && restartReceiverProof_ && frames>=1 && frames<=256){
        auto &proof=*restartReceiverProof_;
        proof.start=frame_;
        proof.frames=unsigned(frames);
        proof.valid=true;
        for(auto &samples:proof.samples)std::fill_n(samples.begin(),2*frames,0.f);
        auto &voices=*program_->voices_;
        voices.setReceiverOutputTap([](void *state,std::uint64_t key,unsigned bus,std::uint64_t at,
                                       std::span<const float> pcm)noexcept{
            static_cast<RestartReceiverProof *>(state)->capture(key,bus,at,pcm);
        },&proof);
        struct ClearTap {
            PluginProgramVoices &voices;
            ~ClearTap(){voices.setReceiverOutputTap(nullptr,nullptr);}
        } clear{voices};
        return renderBlock(out,frames,inputs,keepOtherReceivers);
    }
    return renderBlock(out,frames,inputs,keepOtherReceivers);
}
std::uint64_t PreparedProgramPosition::restartMissingFrame(std::uint64_t key,std::uint64_t frame)const noexcept{
    return program_->voices_->restartMissingFrame(key,frame);
}
bool PreparedProgramPosition::renderMissingReceiverAudio(float *out,int frames,const PreparedProgramPosition &outgoing){
    if(!out || mirrorOnly_ || draining_ || postroll_)return false;
    return renderBlock(out,frames,{},false,false,&outgoing);
}
bool PreparedProgramPosition::renderBlock(float *out,int frames,std::span<const float *const> inputs,bool keepOtherReceivers,
                                          bool continueHealthyDuringRestart,const PreparedProgramPosition *recoverFrom){
    rendered_=0;
    if(frames<1 || frames>256){failed_=true;return false;}
    if(out)std::fill_n(out,frames*2,0.f);
    const auto fail=[&]{
        failed_=true;
        if(out)std::fill_n(out,frames*2,0.f);
        return false;
    };
    if(failed_ || frame_>std::uint64_t(INT64_MAX)-unsigned(frames) ||
       (!inputs.empty() && inputs.size()!=source_->inputBusCount()))return fail();
    restartRenderPrefix_=unsigned(frames);
    std::array<IInstrument *,32> sources{};sources[channel_]=source_.get();
    int liveEnd=frames;
    for(int offset=0;offset<frames;){
        auto count=unsigned(liveEnd-offset);
        source_->setEventProjectFrame(std::int64_t(frame_));
        source_->setTransportSamplePosition(std::int64_t(frame_)-plan_->sourceTransportFrameOffset);
        for(std::size_t i=0;i<automationLanes_.size();++i){auto &manual=manualReads_[i];
            if(manual.held && manual.releaseFrame<=frame_){manual.held=false;manual.releaseFrame=UINT64_MAX;automationApplied_=false;}
            else if(manual.held && manual.releaseFrame!=UINT64_MAX)count=unsigned(std::min<std::uint64_t>(count,manual.releaseFrame-frame_));
        }
        if(automationEnabled_ && !draining_){
            count=std::min(count,unsigned(32-frame_%32));
            const auto &boundaries=eventPlan_->pluginAutomationFrames;
            const auto boundary=std::upper_bound(boundaries.begin(),boundaries.end(),frame_);
            auto controlFrame=(frame_/32)*32;if(boundary!=boundaries.begin())controlFrame=std::max(controlFrame,*std::prev(boundary));
            if(boundary!=boundaries.end())count=unsigned(std::min<std::uint64_t>(count,*boundary-frame_));
            if(!applyAutomationAt(controlFrame,continueHealthyDuringRestart))return fail();
        }
        if(continueHealthyDuringRestart){
            while(cursor_<dispatch_->size() && (*dispatch_)[cursor_].frame==frame_){
                const auto &ref=(*dispatch_)[cursor_];
                if(ref.sysEx){
                    const auto event=resolvePreparedSysEx(*eventPlan_,ref);
                    if(!event || event->channel!=channel_ ||
                       !program_->applyContextSysEx(event->context,{&event->message,1},true))return fail();
                }else if(const auto *midi=restartMidiEvent(ref)){
                    if(!dispatchRestartMidi(*midi))return fail();
                }else{
                    const auto *note=restartNoteEvent(*eventPlan_,ref,rate_);
                    if(!note)return fail();
                    if(note->on && !note->pitch && !note->expression){
                        if(note->inputMasterCents &&
                           !program_->applyPlaybackMasterPitch(note->midi,*note->inputMasterCents,true))return fail();
                        if(!program_->startProgramNote(note->pluginProgramReceiver,note->id,note->hz,note->velocity,
                               note->historyAt(frame_,rate_),note->midi,note->mpeMember,true))return fail();
                    }else if(program_->hasRunningNote(note->id)){
                        if(note->expression==1 && source_->supportsPressure())
                            program_->setExpression(note->id,note->expressionValue,false,true);
                        else if(note->expression==2 && source_->supportsBrightness())
                            program_->setExpression(note->id,note->expressionValue,true,true);
                        else if(note->pitch)program_->setPitch(note->id,note->hz);
                        else if(!note->expression)program_->noteOff(note->id);
                    }
                }
                ++cursor_;
            }
        }else if(!postroll_ && !draining_ && !dispatchPreparedProgramFrame(sources,*eventPlan_,*dispatch_,frame_,rate_,cursor_))return fail();
        if(!postroll_ && !draining_ && cursor_<dispatch_->size())count=unsigned(std::min<std::uint64_t>(count,(*dispatch_)[cursor_].frame-frame_));
        if(!count)return fail();
        const double beat=plan_->tempo.beatAt(double(frame_)/rate_),bpm=plan_->tempo.bpmAt(beat);
        int numerator=4,denominator=4;for(const auto &meter:plan_->meters){if(meter.at.value()>beat)break;numerator=meter.numerator;denominator=meter.denominator;}
        // A retiring recorder releases notes without changing the transport
        // context of audio already queued by the outgoing receiver.
        const bool playing=!postroll_ || draining_;
        source_->setTransport(bpm,beat-plan_->sourceTransportBeatOffset,numerator,denominator,playing,playing && looping_.load(std::memory_order_relaxed),plan_->tempo.beatAt(double(plan_->loopStart)/rate_)-plan_->sourceTransportBeatOffset,plan_->tempo.beatAt(double(plan_->loopEnd)/rate_)-plan_->sourceTransportBeatOffset);
        const double last=plan_->tempo.beatAt(double(frame_+count-1)/rate_);
        source_->setTempoIncrement(count>1?(plan_->tempo.bpmAt(last)-bpm)/(count-1):0);
        for(std::size_t bus=0;bus<source_->inputBusCount();++bus)
            if(!source_->setAudioInputBus(mappedPorts_?inputOrder_[bus]:bus,inputs.empty() || !inputs[bus]?nullptr:inputs[bus]+offset*2))return fail();
        if(out)program_->renderBlock(out+offset*2,int(count),keepOtherReceivers,continueHealthyDuringRestart,
                                    recoverFrom?recoverFrom->program_:nullptr);
        else program_->replayBlock(int(count));
        if(source_->takeProcessingError())return fail();
        if(out)for(std::size_t bus=0;bus<buses_.size();++bus)
            if(!source_->copyOutputBus(bus,buses_[bus].data()+offset*2,int(count)))return fail();
        frame_+=count;offset+=int(count);
        if(source_->processingSuspendedForRestart()){
            restartRenderPrefix_=unsigned(offset)-count+source_->restartRenderPrefix();
            // A later event can require replay without invalidating the healthy
            // receivers' earlier events in this block. Stop dispatch exactly
            // at that boundary, then drain the already queued audio.
            if(keepOtherReceivers && source_->restartRenderPrefix()==count && offset<liveEnd){
                if(!continueHealthyDuringRestart){
                    liveEnd=offset+int(restartContinuationFrames(frame_,unsigned(frames-offset)));
                    continueHealthyDuringRestart=true;
                }
                if(offset<liveEnd)continue;
            }
            if(offset<frames){
                const auto drained=out?program_->drainRestartAudio(out+2*offset,frames-offset,frame_,keepOtherReceivers)
                                      :program_->drainReplayRestartAudio(frames-offset,frame_);
                if(out)for(std::size_t bus=0;bus<buses_.size();++bus)
                    program_->copyOutputBus(bus,buses_[bus].data()+2*offset,frames-offset);
                if(restartRenderPrefix_==unsigned(offset))restartRenderPrefix_+=drained;
                frame_+=unsigned(frames-offset);
            }
            // A later bridge reply can still need draining, but it is not
            // contiguous with the output before the first restart gap.
            if(out){
                const auto validSamples=2*restartRenderPrefix_;
                const auto missingSamples=2*unsigned(frames)-validSamples;
                std::fill_n(out+validSamples,missingSamples,0.f);
                for(auto &bus:buses_)std::fill_n(bus.data()+validSamples,missingSamples,0.f);
            }
            break;
        }
    }
    if(out){sumMappedOutputs(out,frames);rendered_=frames;}
    expireManualValues();
    return true;
}
void PreparedProgramPosition::allowDeferredClapRestarts() {
    program_->allowDeferredClapRestarts();
}
bool PreparedProgramPosition::canRenderDeferredClapRestart()const noexcept {
    return program_->canRenderDeferredClapRestart();
}
std::optional<std::uint32_t> PreparedProgramPosition::releaseTailFrames() const noexcept {
    return program_->releaseTailFrames(frame_);
}
std::optional<std::uint64_t> PreparedProgramPosition::remainingReleaseFrames() const noexcept {
    return program_->remainingReleaseFrames();
}
void PreparedProgramPosition::endTimeline(){
    if(postroll_)return;postroll_=true;
    source_->setEventProjectFrame(std::int64_t(frame_));
    for(const auto &r:plan_->pluginProgramReceivers)if(r.channel==channel_)source_->endMidiControls(r.address);
    source_->releaseAllNotes();
}
bool PreparedProgramPosition::setAutomationRead(std::uint32_t id,bool enabled)noexcept{
    bool found=false;for(std::size_t i=0;i<automationLanes_.size();++i)if(automationLanes_[i]->parameter==id){
        automationReads_[i].store(enabled,std::memory_order_relaxed);found=true;
    }return found;
}
PreparedProgramPosition::ManualValue *PreparedProgramPosition::manualValue(std::uint32_t id)noexcept{
    for(std::size_t i=0;i<manualValueCount_;++i)if((*manualValues_)[i].id==id)return &(*manualValues_)[i];return nullptr;
}
void PreparedProgramPosition::expireManualValues()noexcept{
    for(std::size_t i=0;i<manualValueCount_;){
        if(!(*manualValues_)[i].transferableAt(frame_))(*manualValues_)[i]=(*manualValues_)[--manualValueCount_];
        else ++i;
    }
}
std::unique_ptr<PreparedProgramPosition> PreparedProgramPosition::manualMirror(std::size_t channel,IInstrument &origin,double rate){
    if(channel>=32 || !std::isfinite(rate) || rate<8000 || rate>384000)throw std::invalid_argument("Invalid manual mirror configuration");
    auto snapshot=origin.playbackParameterValues();
    if(snapshot.size()>pluginParameterCapacity)throw std::invalid_argument("Manual mirror parameter limit exceeded");
    auto result=std::unique_ptr<PreparedProgramPosition>(new PreparedProgramPosition);
    static std::atomic<std::uint64_t> nextEpoch{1};
    result->mirrorEpoch_=nextEpoch.fetch_add(1,std::memory_order_relaxed);
    result->mirrorOnly_=true;result->channel_=channel;result->rate_=rate;
    result->plan_=std::make_shared<const RenderPlan>();
    result->mirrorParameters_.reserve(snapshot.size());
    for(const auto &p:snapshot){
        if(p.id==UINT32_MAX || p.programSelector || !origin.supportsParameterAutomation(p.id))continue;
        result->mirrorParameters_.push_back({p.id,p.value,std::isfinite(p.value) && p.value>=0 && p.value<=1});
    }
    std::sort(result->mirrorParameters_.begin(),result->mirrorParameters_.end(),[](const auto &a,const auto &b){return a.id<b.id;});
    if(std::adjacent_find(result->mirrorParameters_.begin(),result->mirrorParameters_.end(),[](const auto &a,const auto &b){return a.id==b.id;})!=result->mirrorParameters_.end())
        throw std::invalid_argument("Duplicate manual mirror parameter");
    return result;
}
bool PreparedProgramPosition::supportsMirroredParameter(std::uint32_t id)const noexcept{
    const auto p=std::lower_bound(mirrorParameters_.begin(),mirrorParameters_.end(),id,[](const auto &p,auto key){return p.id<key;});
    return mirrorOnly_ && p!=mirrorParameters_.end() && p->id==id;
}
bool PreparedProgramPosition::observeManualParameter(std::uint32_t id,double value)noexcept{
    if(!mirrorOnly_ || !std::isfinite(value) || value<0 || value>1)return false;
    const auto p=std::lower_bound(mirrorParameters_.begin(),mirrorParameters_.end(),id,[](const auto &p,auto key){return p.id<key;});
    if(p==mirrorParameters_.end() || p->id!=id)return false;p->value=value;p->known=true;return true;
}
bool PreparedProgramPosition::lastManualValue(std::uint32_t id,double &value)const noexcept{
    if(!mirrorOnly_)return program_->lastAutomationValue(id,value);
    const auto p=std::lower_bound(mirrorParameters_.begin(),mirrorParameters_.end(),id,[](const auto &p,auto key){return p.id<key;});
    if(p==mirrorParameters_.end() || p->id!=id || !p->known)return false;value=p->value;return true;
}
bool PreparedProgramPosition::advanceManualClock(std::uint64_t frame)noexcept{
    if(!mirrorOnly_ || frame<frame_ || frame>=UINT64_MAX-1)return false;
    frame_=frame;expireManualValues();return true;
}
bool PreparedProgramPosition::mirroredManualActive(std::uint32_t id)const noexcept{
    if(!mirrorOnly_)return false;
    for(std::size_t i=0;i<manualValueCount_;++i){const auto &v=(*manualValues_)[i];if(v.id==id && v.releaseFrame>frame_)return true;}return false;
}
bool PreparedProgramPosition::inheritOrdinaryRestartMirror(const PreparedProgramPosition &old,IInstrument &receiver,
        const RenderPlan &plan,std::uint64_t at) noexcept {
    if(!mirrorOnly_ || !old.mirrorOnly_ || channel_!=old.channel_ || rate_!=old.rate_ ||
       manualValueCount_ || at<old.frame_)return false;
    frame_=at;
    try{
        for(std::size_t i=0;i<old.manualValueCount_;++i){
            const auto &held=(*old.manualValues_)[i];
            if(held.releaseFrame<=at || std::none_of(plan.pluginAutomation.begin(),plan.pluginAutomation.end(),
                [&](const auto &curve){
                    return !curve.isEffect() && curve.channel==channel_ && curve.parameter==held.id &&
                        !curve.curve.points.empty();
                }))continue;
            if(!supportsMirroredParameter(held.id))return false;
            if(held.hasValue){
                // A controller snapshot can differ from the processor and
                // MIDI checkpoint applied during this handoff.
                if(!receiver.setAutomationParameter(held.id,held.value))return false;
                observeManualParameter(held.id,held.value);
            }
            (*manualValues_)[manualValueCount_++]=held;
        }
        // An already queued Touch release addresses this same surface when
        // the replacement publishes the same automatable parameter IDs.
        if(std::ranges::equal(mirrorParameters_,old.mirrorParameters_,{},
                             [](const auto &p){return p.id;},[](const auto &p){return p.id;}))
            mirrorEpoch_=old.mirrorEpoch_;
        manualHistory_.store(old.hasManualHistory() || manualValueCount_!=0,std::memory_order_relaxed);
        return true;
    }catch(...){return false;}
}
std::uint32_t PreparedProgramPosition::mirroredReleaseFrames(std::uint32_t frames)const noexcept{
    if(mirrorOnly_)for(std::size_t i=0;i<manualValueCount_;++i){const auto until=(*manualValues_)[i].releaseFrame;if(until>frame_ && until!=UINT64_MAX)frames=std::uint32_t(std::min<std::uint64_t>(frames,until-frame_));}return frames;
}
void PreparedProgramPosition::clearMirroredManualState(bool resetClock)noexcept{
    if(!mirrorOnly_)return;
    manualValueCount_=0;
    if(resetClock){frame_=0;manualHistory_.store(false,std::memory_order_relaxed);}
}
std::vector<std::uint32_t> PreparedProgramPosition::manualParameterIds()const{
    if(!mirrorOnly_)return program_->automationParameterIds();
    std::vector<std::uint32_t> result;for(const auto &p:mirrorParameters_)result.push_back(p.id);return result;
}
bool PreparedProgramPosition::inheritManualState(const PreparedProgramPosition &previous)noexcept{
    if(mirrorOnly_ || failed_ || postroll_ || previous.failed_ || previous.postroll_ || channel_!=previous.channel_ || rate_!=previous.rate_ || manualValueCount_)return false;
    try{
        for(std::size_t i=0;i<previous.manualValueCount_;++i){
            const auto &v=(*previous.manualValues_)[i];
            if(v.transferableAt(previous.frame_) && !source_->supportsParameterAutomation(v.id))return false;
        }
        for(std::size_t i=0;i<previous.manualValueCount_;++i){
            const auto &v=(*previous.manualValues_)[i];
            if(!v.transferableAt(previous.frame_))continue;
            if(v.hasValue && !source_->setAutomationParameter(v.id,v.value)){failed_=true;return false;}
            auto next=v;next.valueFrame=v.valueFrame==previous.frame_?frame_:UINT64_MAX;
            const auto remaining=v.remainingAt(previous.frame_);
            next.releaseFrame=remaining==UINT64_MAX?UINT64_MAX:frame_+remaining;
            (*manualValues_)[manualValueCount_++]=next;
            for(std::size_t k=0;k<automationLanes_.size();++k)
                if(remaining && automationLanes_[k]->parameter==v.id)manualReads_[k]={true,next.valueFrame,next.releaseFrame};
        }
        if(previous.hasManualHistory())manualHistory_.store(true,std::memory_order_relaxed);
        return true;
    }catch(...){failed_=true;return false;}
}
void PreparedProgramPosition::recordInheritedManualState(ProgramManualHistory &history) const noexcept {
    for(std::size_t i=0;i<manualValueCount_ && history.complete();++i){
        const auto &value=(*manualValues_)[i];
        if(!value.transferableAt(frame_))continue;
        history.appendInherited(frame_,{value.id,value.value,value.hasValue,value.remainingAt(frame_),value.verifiedNonLane},
                               !hasAutomationLane(value.id),value.valueFrame==frame_);
    }
}
bool PreparedProgramPosition::applyManualHistoryEntry(const ProgramManualHistory::Entry &entry,bool verified){
    if(entry.frame!=frame_)return false;
    if(!entry.inherited){
        const auto &edit=entry.edit;
        return edit.read?setManualRead(edit.id,edit.flag):
            setManualParameter(edit.id,edit.value,edit.flag,false,verified && entry.needsConfirmation);
    }
    const auto &value=*entry.inherited;
    if(manualValue(value.id) || manualValueCount_==manualValues_->size() || !source_->supportsParameterAutomation(value.id) ||
       (value.hasValue && !source_->setAutomationParameter(value.id,value.value)))return false;
    const auto valueFrame=entry.inheritedAtBoundary?frame_:UINT64_MAX;
    const auto release=value.remainingFrames==UINT64_MAX?UINT64_MAX:frame_+value.remainingFrames;
    (*manualValues_)[manualValueCount_++]={value.id,value.value,value.hasValue,valueFrame,release,
        value.verifiedNonLane || (value.hasValue && verified && entry.needsConfirmation)};
    for(std::size_t i=0;i<automationLanes_.size();++i)
        if(value.remainingFrames && automationLanes_[i]->parameter==value.id)manualReads_[i]={true,valueFrame,release};
    manualHistory_.store(true,std::memory_order_relaxed);
    return true;
}
bool PreparedProgramPosition::restoreRestartOverride(const ProgramRestartOverride &value,bool verifiedNonLane) {
    const auto lane=std::find_if(automationLanes_.begin(),automationLanes_.end(),[&](const auto *curve){
        return curve->parameter==value.id;
    });
    if(lane==automationLanes_.end() && !verifiedNonLane)return true;
    if(manualValueCount_==manualValues_->size() || !source_->supportsParameterAutomation(value.id) ||
       (value.hasValue && !source_->setAutomationParameter(value.id,value.value)))return false;
    const auto release=value.remainingFrames==UINT64_MAX?UINT64_MAX:frame_+value.remainingFrames;
    (*manualValues_)[manualValueCount_++]={value.id,value.value,value.hasValue,UINT64_MAX,release,
        value.hasValue && verifiedNonLane && lane==automationLanes_.end()};
    manualHistory_.store(true,std::memory_order_relaxed);
    if(value.remainingFrames && lane!=automationLanes_.end())manualReads_[std::size_t(lane-automationLanes_.begin())]={true,UINT64_MAX,release};
    return true;
}
bool PreparedProgramPosition::inheritRestartAutomation(const PreparedProgramPosition &previous,std::uint64_t outgoingFrame) noexcept {
    if(mirrorOnly_ || failed_ || postroll_ || previous.failed_ || previous.postroll_ ||
       channel_!=previous.channel_ || rate_!=previous.rate_ || manualValueCount_)return false;
    // An arbitrary parameter gesture can itself be a restart command.
    // Carry timeline holds and previously verified values.
    try{
        for(std::size_t i=0;i<previous.manualValueCount_;++i){
            const auto &value=(*previous.manualValues_)[i];
            if(!value.transferableAt(outgoingFrame))continue;
            if(!restoreRestartOverride({value.id,value.value,value.hasValue,value.remainingAt(outgoingFrame)},value.verifiedNonLane))return false;
        }
    }catch(...){return false;}
    return true;
}
void PreparedProgramPosition::captureRestartAutomation(std::uint64_t outgoingFrame,std::vector<ProgramRestartOverride> &saved) const {
    if(mirrorOnly_ || failed_ || postroll_)return;
    outgoingFrame=std::max(frame_,outgoingFrame);
    for(std::size_t i=0;i<manualValueCount_;++i){
        const auto &value=(*manualValues_)[i];
        if(value.releaseFrame<=outgoingFrame)continue;
        const auto hasLane=std::any_of(automationLanes_.begin(),automationLanes_.end(),[&](const auto *curve){
            return curve->parameter==value.id;
        });
        if(!hasLane)continue;
        const auto remaining=value.releaseFrame==UINT64_MAX?UINT64_MAX:value.releaseFrame-outgoingFrame;
        saved.push_back({value.id,value.value,value.hasValue,remaining});
    }
}
std::size_t PreparedProgramPosition::captureVerifiedRestartAutomation(std::uint64_t outgoingFrame,
        std::span<ProgramRestartOverride,manualValueCapacity> saved) const noexcept {
    if(mirrorOnly_ || failed_ || postroll_)return 0;
    outgoingFrame=std::max(frame_,outgoingFrame);
    std::size_t count=0;
    for(std::size_t i=0;i<manualValueCount_;++i){
        const auto &value=(*manualValues_)[i];
        if(!value.transferableAt(outgoingFrame))continue;
        saved[count++]={value.id,value.value,value.hasValue,value.remainingAt(outgoingFrame)};
    }
    return count;
}
bool PreparedProgramPosition::restoreRestartAutomation(std::span<const ProgramRestartOverride> saved,bool verifiedNonLane) noexcept {
    if(mirrorOnly_ || failed_ || postroll_ || manualValueCount_)return false;
    try {
        for(const auto &value:saved)if(!restoreRestartOverride(value,verifiedNonLane))return false;
    } catch(...) {return false;}
    return true;
}
bool PreparedProgramPosition::confirmReplayControls(){
    if(!program_->confirmReplayControls())return false;
    for(std::size_t i=0;i<manualValueCount_;++i){
        auto &value=(*manualValues_)[i];
        if(value.hasValue && !hasAutomationLane(value.id))value.verifiedNonLane=true;
    }
    return true;
}
bool PreparedProgramPosition::canContinueRestartReceivers() const noexcept {
    return !failed_ && !postroll_ && !draining_ && program_ && program_->voices_->hasContinuousRestartReceiver();
}
bool PreparedProgramPosition::setManualParameter(std::uint32_t id,double value,bool hold,bool healthyOnly,bool verifiedNonLane){
    expireManualValues();auto *cached=manualValue(id);
    if(failed_ || postroll_ || !std::isfinite(value) || value<0 || value>1 ||
       !(mirrorOnly_?supportsMirroredParameter(id):source_->supportsParameterAutomation(id)) ||
       (!cached && (hold || verifiedNonLane) && manualValueCount_==manualValues_->size()))return false;
    if(mirrorOnly_){if(!observeManualParameter(id,value))return false;}
    else if(!program_->applyAutomationParameter(id,value,healthyOnly))return false;
    if(!healthyOnly)manualHistory_.store(true,std::memory_order_relaxed);
    if((hold || verifiedNonLane) && !cached){
        cached=&(*manualValues_)[manualValueCount_++];*cached={id};cached->releaseFrame=frame_;
    }
    if(cached){
        cached->verifiedNonLane=verifiedNonLane || (cached->verifiedNonLane && cached->value==value);
        cached->value=value;cached->hasValue=true;cached->valueFrame=frame_;
        if(hold)cached->releaseFrame=UINT64_MAX;
    }
    for(std::size_t i=0;i<automationLanes_.size();++i)if(automationLanes_[i]->parameter==id){
        auto &manual=manualReads_[i];manual.valueFrame=frame_;
        if(hold){manual.held=true;manual.releaseFrame=UINT64_MAX;}
    }
    return true;
}
bool PreparedProgramPosition::hasAutomationLane(std::uint32_t id)const noexcept{
    return std::any_of(automationLanes_.begin(),automationLanes_.end(),[&](const auto *lane){
        return lane->parameter==id && !lane->curve.points.empty();
    });
}
bool PreparedProgramPosition::setManualRead(std::uint32_t id,bool enabled,bool healthyOnly){
    expireManualValues();if(failed_ || postroll_ || (id!=UINT32_MAX && !(mirrorOnly_?supportsMirroredParameter(id):source_->supportsParameterAutomation(id))) || (id==UINT32_MAX && !enabled))return false;
    if(!enabled){
        auto *value=manualValue(id);
        if(!value){if(manualValueCount_==manualValues_->size())return false;value=&(*manualValues_)[manualValueCount_++];*value={id};value->hasValue=lastManualValue(id,value->value);}
        value->releaseFrame=UINT64_MAX; // A new Begin cancels a queued one-sample release.
        if(!healthyOnly)manualHistory_.store(true,std::memory_order_relaxed);
    }else for(std::size_t i=0;i<manualValueCount_;){auto &v=(*manualValues_)[i];if(id!=UINT32_MAX && v.id!=id){++i;continue;}
        if(v.valueFrame==frame_){v.releaseFrame=frame_+1;++i;}
        else if(v.verifiedNonLane){v.releaseFrame=frame_;++i;}
        else v=(*manualValues_)[--manualValueCount_];
    }
    for(std::size_t i=0;i<automationLanes_.size();++i)if(id==UINT32_MAX || automationLanes_[i]->parameter==id){
        auto &manual=manualReads_[i];if(!enabled){manual.held=true;manual.releaseFrame=UINT64_MAX;}
        else if(manual.held){if(manual.valueFrame==frame_)manual.releaseFrame=frame_+1;else{manual.held=false;manual.releaseFrame=UINT64_MAX;automationApplied_=false;}}
    }return true;
}
struct PluginProgramPositionJob::Impl {
    const std::thread::id owner=std::this_thread::get_id();
    std::stop_source stop;
    struct Relay {std::stop_source *source;void operator()()const noexcept{source->request_stop();}};
    std::optional<std::stop_callback<Relay>> relay;
    std::unique_ptr<PreparedProgramPosition> position;
    std::thread processing;
    std::atomic<bool> done{false};std::atomic<std::uint64_t> progress{0};
    std::exception_ptr failure; // Processing writes, control reads after join.
    Phase phase=Phase::Replaying;std::string error;
    std::atomic<std::uint64_t> target{0};
    std::uint64_t generation=0,parkFrame=0;
    std::atomic<bool> awaitingConfirmation{false};
    bool stale=false;
    void releasePark()noexcept{
        if(!parkFrame)return;
        awaitingConfirmation.store(false,std::memory_order_release);
        awaitingConfirmation.notify_one();
    }
    bool cancelledBeforeStart(){
        if(phase!=Phase::AwaitingManualConfirmation || !stop.stop_requested())return false;
        phase=Phase::Cancelled;
        done.store(true,std::memory_order_release);
        if(stale)error="Stale plugin program position request";
        return true;
    }
    bool traceTiming=false,notifyRestartOwner=false,keepVst3Processing=false;
    std::atomic<std::uint64_t> directRestartProbeFrame{UINT64_MAX};
    std::atomic<bool> replayRestartDetected{false};
    OpeningAudio *openingAudio=nullptr;
    std::optional<RestartCursor> restartCursor;
    const ProgramManualHistory *manualHistory=nullptr;
    std::size_t manualCursor=0;
    std::atomic<std::uint64_t> confirmedManualBefore{UINT64_MAX};
    std::uint64_t manualPass=0;
    bool offeredEarlyPosition=false; // Replay owner, preserved across retries.
    ReplayTiming timing{};
    void control()const{if(std::this_thread::get_id()!=owner)throw std::logic_error("Program position job requires its control owner");}
};
ProgramManualHistory::Snapshot ProgramManualHistory::published(std::uint64_t expected)const noexcept{
    const auto start=std::uint32_t(expected);
    if(size_.load(std::memory_order_acquire)<=start || pass()!=expected)return {};
    const auto previous=readers_.fetch_add(1,std::memory_order_acq_rel);
    if(!(previous&recyclingBit)){
        const auto end=size_.load(std::memory_order_acquire);
        if(start<end && pass()==expected)return {this,{entries_.data()+start,end-start}};
    }
    releaseSnapshot();
    return {};
}
void ProgramManualHistory::clear()noexcept{
    for(auto &word:discarded_)word.store(0,std::memory_order_relaxed);
    size_=0;pass_=0;confirmedBefore_=0;complete_=true;
}
void ProgramManualHistory::beginPass()noexcept{
    const auto next=(pass_.load(std::memory_order_relaxed)&0xffffffff00000000ull)+(1ull<<32);
    auto start=size_.load(std::memory_order_relaxed);
    std::uint32_t noReaders=0;
    const bool recycle=start && readers_.compare_exchange_strong(noReaders,recyclingBit,std::memory_order_acq_rel);
    if(recycle){
        for(std::size_t word=0;word<(start+wordBits-1)/wordBits;++word)
            discarded_[word].store(0,std::memory_order_relaxed);
        size_.store(0,std::memory_order_relaxed);
        start=0;
    }
    // A reader spanning the boundary retains the immutable old entries.
    // In that case start an append-only pass and retry recycling next wrap.
    confirmedBefore_.store(0,std::memory_order_relaxed);
    pass_.store(next|start,std::memory_order_release);
    complete_.store(true,std::memory_order_release);
    if(recycle)readers_.fetch_and(~recyclingBit,std::memory_order_release);
}
void ProgramManualHistory::append(Entry entry)noexcept{
    if(!complete())return;
    const auto next=size_.load(std::memory_order_relaxed);
    const auto start=std::uint32_t(pass_.load(std::memory_order_relaxed));
    if(next==entries_.size() || (next>start && entry.frame<entries_[next-1].frame)){invalidate();return;}
    entries_[next]=std::move(entry);
    size_.store(next+1,std::memory_order_release);
}
void ProgramManualHistory::append(std::uint64_t frame,ProgramRestartEdit edit,bool needsConfirmation)noexcept{
    append({frame,edit,needsConfirmation,std::nullopt,false});
}
void ProgramManualHistory::appendInherited(std::uint64_t frame,ProgramRestartOverride value,bool needsConfirmation,bool atBoundary)noexcept{
    append({frame,{},needsConfirmation,value,atBoundary});
}
bool ProgramManualHistory::discarded(const Entry &entry)const noexcept{
    if(!entry.needsConfirmation)return false;
    const auto index=std::size_t(&entry-entries_.data());
    return discarded_[index/wordBits].load(std::memory_order_acquire)&(std::uint64_t(1)<<(index%wordBits));
}
std::uint64_t ProgramManualHistory::confirmedBefore(std::uint64_t expected)const noexcept{
    const auto frame=confirmedBefore_.load(std::memory_order_acquire);
    return complete(expected)?frame:0;
}
void ProgramManualHistory::discardUnconfirmedFrom(std::uint64_t expected,std::uint64_t confirmedBefore)noexcept{
    const auto snapshot=published(expected);
    const auto entries=snapshot.entries();
    if(entries.empty())return;
    const auto first=std::lower_bound(entries.begin(),entries.end(),confirmedBefore,
        [](const Entry &entry,std::uint64_t frame){return entry.frame<frame;});
    auto index=std::size_t(entries.data()-entries_.data())+std::size_t(first-entries.begin());
    const auto end=std::size_t(entries.data()-entries_.data())+entries.size();
    // This mask covers the existing suffix only. Authored entries ignore it,
    // and a later write at the same frame gets its own, unmarked index.
    while(index<end){
        const auto offset=index%wordBits;
        const auto count=std::min(end-index,wordBits-offset);
        const auto mask=(UINT64_MAX>>(wordBits-count))<<offset;
        discarded_[index/wordBits].fetch_or(mask,std::memory_order_release);
        index+=count;
    }
    confirmedBefore_.store(confirmedBefore,std::memory_order_release);
}
bool ProgramManualHistory::hasUnconfirmed(std::uint64_t confirmedBefore)const noexcept{
    const auto snapshot=published();
    const auto entries=snapshot.entries();
    const auto first=std::lower_bound(entries.begin(),entries.end(),confirmedBefore,
        [](const Entry &entry,std::uint64_t frame){return entry.frame<frame;});
    return std::any_of(first,entries.end(),[this](const Entry &entry){return entry.needsConfirmation && !discarded(entry);});
}
void PluginProgramPositionJob::OpeningAudio::captureReceiver(std::uint64_t key,unsigned bus,std::uint64_t frame,
                                                          std::span<const float> pcm)noexcept{
    if(frame<firstFrame){
        // Playback history warms the state but never occupies reserve storage.
        if(pcm.size()/2>firstFrame-frame)receiverLayoutValid=false;
        return;
    }
    const auto receiver=std::find(receiverKeys.begin(),receiverKeys.end(),key);
    if(receiver==receiverKeys.end() || bus>=buses || frame>endFrame() || pcm.size()>2*(endFrame()-frame)){
        receiverLayoutValid=false;
        return;
    }
    std::copy(pcm.begin(),pcm.end(),receiverAt(unsigned(receiver-receiverKeys.begin()),logicalBus[bus],frame));
}
PluginProgramPositionJob::PluginProgramPositionJob(std::shared_ptr<const RenderPlan> plan,std::size_t channel,
        const Channel &source,const std::filesystem::path &root,double rate,std::uint64_t frame,std::uint64_t generation,
        const std::filesystem::path &worker,std::uint32_t bridgeFrames,std::stop_token external,bool offline,bool looping,PluginProgramPresetCache *cache,
        std::span<const std::pair<std::uint32_t,bool>> reads,std::optional<std::uint32_t> fixedLatency,
        PluginWorkerAudioClient::Standby *standby,bool traceTiming,bool notifyRestartOwner,
        const std::function<std::uint64_t(std::uint64_t)> &selectReplayTarget,
        std::optional<RestartCursor> restartCursor,std::uint32_t initialLatencyFloor,
        const ProgramManualHistory *manualHistory,std::uint64_t confirmedManualBefore,
        std::optional<std::uint64_t> manualPass,bool awaitManualConfirmation,
        std::optional<OpeningCapture> opening):impl_(std::make_unique<Impl>()){
    auto &s=*impl_;s.relay.emplace(external,Impl::Relay{&s.stop});const auto cancel=s.stop.get_token();
    auto check=[&]{if(cancel.stop_requested())throw PluginPresetPreparationCancelled{};};check();
    if(!plan || channel>=32 || !std::isfinite(rate) || rate<8000 || rate>384000 || frame>plan->length || frame>INT64_MAX)
        throw std::runtime_error("Invalid program preparation position");
    auto &result=s.position;result=std::unique_ptr<PreparedProgramPosition>(new PreparedProgramPosition);
    result->plan_=std::move(plan);result->eventPlan_=result->plan_;result->channel_=channel;result->rate_=rate;
    result->looping_=looping;
    for(const auto &curve:result->plan_->pluginAutomation){
        check();
        if(!curve.isEffect() && curve.channel==channel)result->automationLanes_.push_back(&curve);
    }
    const auto laneCount=result->automationLanes_.size();
    if(laneCount){
        result->manualReads_=std::make_unique<PreparedProgramPosition::ManualRead[]>(laneCount);
        result->automationReads_=std::make_unique<std::atomic<bool>[]>(laneCount);
        for(std::size_t i=0;i<laneCount;++i)result->automationReads_[i].store(true,std::memory_order_relaxed);
    }
    // Set immutable reconstruction policy before any DSP history is replayed.
    for(std::size_t i=0;i<reads.size();++i){const auto [id,enabled]=reads[i];
        for(std::size_t j=0;j<i;++j)if(reads[j].first==id)throw std::invalid_argument("Duplicate program automation read policy");
        if(!result->setAutomationRead(id,enabled))throw std::invalid_argument("Program automation read target is unavailable");
    }
    result->source_=prepareForwardPluginProgramInstrument(*result->plan_,channel,source,root,rate,worker,
        bridgeFrames,offline,cancel,cache,standby,fixedLatency,initialLatencyFloor);
    result->program_=dynamic_cast<PreparedProgramInstrument *>(result->source_.get());if(!result->program_)throw std::runtime_error("Prepared position requires a program receiver bank");
    for(const auto *curve:result->automationLanes_){
        if(!result->source_->supportsParameterAutomation(curve->parameter))throw std::runtime_error("Program position automation parameter is unavailable or selects a preset");
        if(!curve->curve.points.empty())result->automationEnabled_=true;
    }
    auto dispatch=std::make_shared<std::vector<RenderPlan::PluginDispatch>>();
    for(const auto &r:result->plan_->pluginDispatch){check();
        const auto c=r.sysEx?result->plan_->pluginSysEx->bindings[result->plan_->pluginSysEx->timeline.events[r.index].context].channel:
            r.midi?result->plan_->midiEvents[r.index].channel:result->plan_->events[r.index].channel;
        if(c==channel)dispatch->push_back(r);
    }
    result->dispatch_=std::move(dispatch);
    result->buses_.resize(result->source_->outputBusCount());check();
    if(selectReplayTarget){
        frame=selectReplayTarget(frame);
        if(frame>result->plan_->length || frame>INT64_MAX)
            throw std::runtime_error("Invalid adjusted program preparation position");
    }
    if(opening){
        if(source.kind!="vst3" || (looping && frame>result->plan_->loopEnd) || frame!=opening->audio.endFrame() ||
           opening->outputs.size()!=opening->audio.buses || !result->mapPorts(opening->inputs,opening->outputs))
            throw std::runtime_error("Opening playback reserve layout differs");
        auto &audio=opening->audio;
        if(!audio.receiverKeys.empty()){
            if(audio.buses>audio.logicalBus.size() || audio.buses!=result->buses_.size())
                throw std::runtime_error("Opening receiver reserve output count differs");
            for(unsigned bus=0;bus<audio.buses;++bus){
                const auto physical=result->outputOrder_[bus];
                if(physical>=audio.buses)throw std::runtime_error("Opening receiver reserve port differs");
                audio.logicalBus[physical]=bus;
            }
            result->program_->voices_->setReceiverOutputTap(
                [](void *state,std::uint64_t key,unsigned bus,std::uint64_t at,std::span<const float> pcm)noexcept{
                    static_cast<OpeningAudio *>(state)->captureReceiver(key,bus,at,pcm);
                },&audio);
        }
        s.openingAudio=&audio;
    }
    s.keepVst3Processing=source.kind=="vst3" && worker.empty() && !opening;
    s.restartCursor=restartCursor;
    s.manualHistory=manualHistory;
    if(manualHistory)s.manualPass=manualPass.value_or(manualHistory->pass());
    s.confirmedManualBefore=confirmedManualBefore;
    s.target=frame;s.generation=generation;s.traceTiming=traceTiming;s.notifyRestartOwner=notifyRestartOwner;
    if(awaitManualConfirmation)s.phase=Phase::AwaitingManualConfirmation;
    else startReplay();
}
PluginProgramPositionJob::PluginProgramPositionJob(std::unique_ptr<PreparedProgramPosition> position,
        std::uint64_t frame,std::uint64_t generation,bool directVst3,const ProgramManualHistory *manualHistory,
        std::optional<std::uint64_t> manualPass,std::uint64_t confirmedManualBefore,bool parkForConfirmation,
        std::optional<std::uint64_t> directRestartProbeFrame)
        :impl_(std::make_unique<Impl>()){
    if(!position || frame<=position->frame_ || frame>position->plan_->length || frame>INT64_MAX)
        throw std::invalid_argument("Invalid continuation of a prepared program position");
    auto &s=*impl_;
    s.progress=position->frame_;
    s.position=std::move(position);
    s.keepVst3Processing=directVst3;
    s.directRestartProbeFrame=directRestartProbeFrame.value_or(UINT64_MAX);
    s.notifyRestartOwner=true;
    s.manualHistory=manualHistory;
    s.confirmedManualBefore=confirmedManualBefore;
    if(manualHistory)s.manualPass=manualPass.value_or(manualHistory->pass());
    s.target=frame;
    s.generation=generation;
    if(parkForConfirmation){
        s.parkFrame=frame;
        s.awaitingConfirmation.store(true,std::memory_order_relaxed);
    }
    startReplay();
}
void PluginProgramPositionJob::startReplay(){
    auto &s=*impl_;
    const auto cancel=s.stop.get_token();
    auto replay=[state=&s,cancel]{auto &s=*state;auto &result=s.position;
        auto check=[&]{if(cancel.stop_requested())throw PluginPresetPreparationCancelled{};};
        if(s.traceTiming)s.timing.started=std::chrono::steady_clock::now();
        try{
            result->source_->setPlaybackPreparation(true,cancel,true);
            for(;;){
                auto target=s.target.load(std::memory_order_acquire);
                if(result->frame_>=target){
                    if(!s.parkFrame || target!=s.parkFrame)break;
                    // A private checkpoint cannot be published. Hold the
                    // worker's queued bridge audio until replay continues.
                    s.awaitingConfirmation.wait(true,std::memory_order_acquire);
                    check();
                    continue;
                }
                auto idleLimit=target,renderLimit=target;
                if(s.restartCursor && (!s.offeredEarlyPosition || s.restartCursor->offerAfterRetry)){
                    const auto &cursor=*s.restartCursor;
                    const auto audioFrame=cursor.published->load(std::memory_order_acquire)+cursor.prefix;
                    if(cursor.tryCommittedBoundary){
                        // A warm standby normally chases completed audio only.
                        // Promotion raises its target beyond the live cursor.
                        if(audioFrame<target){
                            if(result->frame_==audioFrame &&
                               s.target.compare_exchange_strong(target,audioFrame,std::memory_order_acq_rel)){
                                s.offeredEarlyPosition=true;
                                break;
                            }
                            if(result->frame_<audioFrame)idleLimit=renderLimit=audioFrame;
                        }
                    }else{
                        if(result->frame_>=audioFrame && result->frame_-audioFrame>=cursor.lead &&
                           s.target.compare_exchange_strong(target,result->frame_,std::memory_order_acq_rel)){
                            s.offeredEarlyPosition=true;
                            break;
                        }
                        // Do not jump past the first block that may be offered to
                        // the live cursor. The normal iteration still validates it.
                        if(audioFrame<idleLimit && cursor.lead<idleLimit-audioFrame){
                            const auto earliest=audioFrame+cursor.lead;
                            if(earliest>result->frame_){
                                const auto distance=earliest-result->frame_;
                                idleLimit=std::min(idleLimit,result->frame_+(distance+255)/256*256);
                            }
                        }
                    }
                }
                check();
                if(s.manualHistory){
                    const auto snapshot=s.manualHistory->published(s.manualPass);
                    if(!s.manualHistory->complete(s.manualPass))throw std::runtime_error("Manual control history is incomplete");
                    const auto entries=snapshot.entries();
                    const auto confirmedBefore=s.confirmedManualBefore.load(std::memory_order_acquire);
                    while(s.manualCursor<entries.size()){
                        const auto &entry=entries[s.manualCursor];
                        // Keep the entry at a parked replay boundary for
                        // the continuation, even when it is still unverified.
                        if(entry.frame>=target)break;
                        if(entry.needsConfirmation && (entry.frame>=confirmedBefore || s.manualHistory->discarded(entry))){
                            ++s.manualCursor;
                            continue;
                        }
                        if(entry.frame>result->frame_)break;
                        if(!result->applyManualHistoryEntry(entry,confirmedBefore!=UINT64_MAX))
                            throw std::runtime_error("Could not replay a manual control at its original frame");
                        ++s.manualCursor;
                    }
                    if(s.manualCursor<entries.size()){
                        renderLimit=std::min(renderLimit,entries[s.manualCursor].frame);
                        idleLimit=std::min(idleLimit,renderLimit);
                    }
                }
                const auto first=result->frame_;
                auto *capture=s.openingAudio;
                if(capture && first<capture->firstFrame){
                    // Use the same replay boundary as an ordinary seek so DSP and PDC
                    // at the first audible sample already reflect the full history.
                    renderLimit=std::min(renderLimit,capture->firstFrame);
                    idleLimit=std::min(idleLimit,renderLimit);
                    capture=nullptr;
                }
                if(const auto skipped=capture?0:result->skipIdleReplay(idleLimit)){
                    s.timing.idleFramesSkipped+=skipped;
                    s.progress.store(result->frame_,std::memory_order_release);
                    continue;
                }
                const auto count=int(std::min<std::uint64_t>(256,renderLimit-first));
                const bool rendered=result->renderBlock(capture?capture->at(0,first):nullptr,count,{});
                // Direct processing can see that a private trial has failed before
                // the control thread receives its SDK restart callback. Wake it
                // before stopping this instance so a verified spare can take over.
                const auto probeFrame=s.directRestartProbeFrame.load(std::memory_order_relaxed);
                if(probeFrame!=UINT64_MAX && result->source_->processingSuspendedForRestart()){
                    s.replayRestartDetected.store(true,std::memory_order_release);
                    notifyPluginRestartOwner();
                    throw std::runtime_error("Plugin restarted during speculative control replay");
                }
                if(first<=probeFrame && probeFrame<result->frame_){
                    // Some processors send an output parameter whose controller
                    // raises the restart. Service that feedback on the owner as
                    // soon as the edit has rendered, before replay finishes.
                    notifyPluginRestartOwner();
                }
                if(!rendered){
                    check();
                    const auto *reason=result->source_->processingErrorReason();
                    throw std::runtime_error(reason==mappedMidiControlOrderError?reason:"Plugin program position replay failed");
                }
                if(s.openingAudio && (result->restartRenderPrefix()!=unsigned(count) ||
                   result->source_->takeRestartRequest() || result->source_->processingSuspendedForRestart()))
                    throw std::runtime_error("The opening playback reserve requested a restart");
                if(capture){
                    for(unsigned bus=0;bus<capture->buses;++bus)
                        if(!result->copyOutputBus(bus,capture->at(bus+1,first),count))
                            throw std::runtime_error("Opening playback reserve output was unavailable");
                    if(!capture->receiverLayoutValid)
                        throw std::runtime_error("Opening playback reserve receiver layout differs");
                    // Once the mix and individual receivers are complete,
                    // playback can read this block while we prepare later ones.
                    capture->readyThrough.store(result->frame_,std::memory_order_release);
                }
                s.progress.store(result->frame_,std::memory_order_release);
            }
            if(s.traceTiming)s.timing.rendered=std::chrono::steady_clock::now();
            check();
            // Join the replay owner before publication. The next owner continues
            // the same VST3 processing stream, including its voice and delay state.
            if(!s.keepVst3Processing)result->source_->stopProcessing();
            result->source_->setPlaybackPreparation(false);
            check();
        }catch(...){s.failure=std::current_exception();try{result->source_->stopProcessing();result->source_->setPlaybackPreparation(false);}catch(...){}}
        if(s.traceTiming)s.timing.stopped=std::chrono::steady_clock::now();
        s.done.store(true,std::memory_order_release);
        // The owner can join and publish now. Polling alone can miss the first handoff frame.
        if(s.notifyRestartOwner)notifyPluginRestartOwner();
    };
    s.done.store(false,std::memory_order_relaxed);
    s.phase=Phase::Replaying;
    // A direct VST3 wrap to frame zero has no DSP, no parked checkpoint
    // and no stopProcessing call. Finish its bookkeeping on the control
    // owner. A newly scheduled thread could miss the next short loop even
    // though it would not render a single sample. pump() still publishes it.
    if(s.keepVst3Processing && !s.parkFrame && !s.target.load(std::memory_order_relaxed) &&
       !s.position->frame_){
        replay();
        return;
    }
    try { s.processing=std::thread(std::move(replay)); }
    catch(...){
        // A retry can fail after the preceding worker was joined. Leave no
        // replay for pump() to wait on, and propagate the launch exception.
        s.phase=Phase::Failed;
        s.done.store(true,std::memory_order_release);
        s.error="Could not start plugin program position replay";
        throw;
    }
}
void PluginProgramPositionJob::startWithConfirmedManualBefore(std::uint64_t frame){
    auto &s=*impl_;s.control();
    if(s.phase!=Phase::AwaitingManualConfirmation)throw std::logic_error("Position replay is already started");
    if(s.cancelledBeforeStart())return;
    s.confirmedManualBefore=frame;
    startReplay();
}
bool PluginProgramPositionJob::startDirectRestartTrial(std::uint64_t frame,std::uint64_t firstUnverified,
                                                       std::optional<std::uint64_t> probeFrame){
    auto &s=*impl_;s.control();
    if(s.phase!=Phase::Ready || !s.keepVst3Processing || !s.manualHistory ||
       s.position->frame_>firstUnverified || firstUnverified>=frame ||
       (probeFrame && (*probeFrame!=firstUnverified || *probeFrame>=frame)))return false;
    if(!probeFrame)s.directRestartProbeFrame.store(UINT64_MAX,std::memory_order_relaxed);
    return extend(frame,UINT64_MAX,std::nullopt,probeFrame);
}
bool PluginProgramPositionJob::extend(std::uint64_t frame,std::optional<std::uint64_t> confirmedBefore,
                                     std::optional<RestartCursor> cursor,std::optional<std::uint64_t> probeFrame){
    auto &s=*impl_;s.control();
    if((s.phase!=Phase::Replaying && s.phase!=Phase::Ready && s.phase!=Phase::AwaitingManualConfirmation) || !s.position ||
       s.stop.stop_requested() || frame<=s.target.load(std::memory_order_relaxed) ||
       frame>s.position->plan_->length || frame>INT64_MAX || (cursor && s.phase!=Phase::Ready))return false;
    if(probeFrame && (!s.keepVst3Processing || !s.manualHistory ||
                     *probeFrame<s.progress.load(std::memory_order_acquire) || *probeFrame>=frame))return false;
    if(probeFrame)s.directRestartProbeFrame.store(*probeFrame,std::memory_order_relaxed);
    if(cursor){
        // Ready means the previous replay thread has been joined.
        s.restartCursor=cursor;
        s.offeredEarlyPosition=false;
    }
    if(confirmedBefore)s.confirmedManualBefore.store(*confirmedBefore,std::memory_order_release);
    s.target.store(frame,std::memory_order_release);
    s.releasePark();
    if(s.phase==Phase::Ready)startReplay();
    return true;
}
bool PluginProgramPositionJob::resume(std::unique_ptr<PreparedProgramPosition> &position,std::uint64_t frame,
                                       std::optional<std::uint64_t> probeFrame,std::optional<std::uint64_t> confirmedBefore){
    auto &s=*impl_;s.control();
    if(s.phase!=Phase::Consumed || !position || s.stop.stop_requested() ||
       frame<=position->frame_ || frame>position->plan_->length || frame>INT64_MAX)return false;
    if(probeFrame && (!s.keepVst3Processing || !s.manualHistory ||
                     *probeFrame<position->frame_ || *probeFrame>=frame))return false;
    if(confirmedBefore && (!s.manualHistory || *confirmedBefore!=position->frame_ ||
       *confirmedBefore>s.confirmedManualBefore.load(std::memory_order_relaxed)))return false;
    if(confirmedBefore)s.confirmedManualBefore.store(*confirmedBefore,std::memory_order_relaxed);
    s.directRestartProbeFrame=probeFrame.value_or(UINT64_MAX);
    s.position=std::move(position);
    s.target.store(frame,std::memory_order_release);
    try { startReplay(); }
    catch(...){position=std::move(s.position);throw;}
    return true;
}
PluginProgramPositionJob::~PluginProgramPositionJob(){
    if(std::this_thread::get_id()!=impl_->owner)std::terminate();
    cancel();if(impl_->processing.joinable())impl_->processing.join();
}
void PluginProgramPositionJob::cancel()noexcept{
    impl_->stop.request_stop();
    impl_->releasePark();
}
PluginProgramPositionJob::Status PluginProgramPositionJob::status()const{
    const auto &s=*impl_;s.control();return {s.phase,s.progress.load(std::memory_order_acquire),s.target.load(std::memory_order_acquire),s.generation,s.error};
}
PluginProgramPositionJob::ReplayTiming PluginProgramPositionJob::replayTiming()const{
    const auto &s=*impl_;s.control();
    if(s.processing.joinable())return {};
    return s.timing;
}
bool PluginProgramPositionJob::finished()const noexcept{return impl_->done.load(std::memory_order_acquire);}
bool PluginProgramPositionJob::replayRestartDetected()const noexcept{
    return impl_->replayRestartDetected.load(std::memory_order_acquire);
}
void PluginProgramPositionJob::pump(){
    auto &s=*impl_;s.control();
    if(s.cancelledBeforeStart() || s.phase!=Phase::Replaying)return;
    auto tick=[&]{if(!s.error.empty())return;
        try{
            s.position->source_->mainThreadTick();
            if(s.position->source_->takeRestartRequest())throw std::runtime_error("Plugin metadata changed during position preparation");
            s.position->source_->takeTailChange();
        }catch(const std::exception &e){s.error=e.what();cancel();}
        catch(...){s.error="Plugin control callback failed during position preparation";cancel();}
    };
    if(!s.done.load(std::memory_order_acquire)){
        tick();
        if(!s.done.load(std::memory_order_acquire))return;
    }
    if(s.processing.joinable())s.processing.join();
    tick();
    if(s.stale){s.phase=Phase::Cancelled;s.error="Stale plugin program position request";}
    else if(!s.error.empty())s.phase=Phase::Failed;
    else if(s.failure){
        try{std::rethrow_exception(s.failure);}
        catch(const PluginPresetPreparationCancelled &){s.phase=Phase::Cancelled;}
        catch(const std::exception &e){s.phase=Phase::Failed;s.error=e.what();}
        catch(...){s.phase=Phase::Failed;s.error="Plugin program position replay failed";}
    }else if(s.stop.stop_requested())s.phase=Phase::Cancelled;
    else if(s.position->frame_<s.target.load(std::memory_order_acquire)){
        startReplay();
        return;
    }else s.phase=Phase::Ready;
    s.position->rendered_=0;
}
std::unique_ptr<PreparedProgramPosition> PluginProgramPositionJob::take(std::uint64_t expectedGeneration){
    auto &s=*impl_;s.control();
    if(expectedGeneration!=s.generation){s.stale=true;cancel();}
    if(s.phase!=Phase::Ready)return {};
    if(s.stop.stop_requested()){s.phase=Phase::Cancelled;if(s.stale)s.error="Stale plugin program position request";s.position.reset();return {};}
    s.phase=Phase::Consumed;return std::move(s.position);
}
std::size_t PluginProgramPositionJob::replayedManualEntries()const{
    const auto &s=*impl_;s.control();
    return s.manualCursor;
}
static std::unique_ptr<PreparedProgramPosition> finishProgramPositionPreparation(
        PluginProgramPositionJob &job,std::atomic<std::uint64_t> *progress=nullptr) {
    for(;;){
        job.pump();const auto state=job.status();if(progress)progress->store(state.frame,std::memory_order_release);
        if(state.phase==PluginProgramPositionJob::Phase::Ready)return job.take(0);
        if(state.phase==PluginProgramPositionJob::Phase::Cancelled)throw PluginPresetPreparationCancelled{};
        if(state.phase==PluginProgramPositionJob::Phase::Failed)throw std::runtime_error(state.error);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
OrdinaryVst3RestartOpening::OrdinaryVst3RestartOpening(std::unique_ptr<IInstrument> instrument,
        std::uint64_t firstFrame,unsigned frames,unsigned buses)
    :instrument_(std::move(instrument)),firstFrame_(firstFrame),capacity_(frames),buses_(buses),
     samples_(2*std::size_t(capacity_)*(1+buses_)),readyThrough_(firstFrame),consumedThrough_(firstFrame){}
OrdinaryVst3RestartOpening::~OrdinaryVst3RestartOpening() {
    if(replay_.joinable()){
        replay_.request_stop();
        replay_.join();
    }
}
bool OrdinaryVst3RestartOpening::covers(std::uint64_t first,unsigned frames) const noexcept {
    const auto through=readyThrough_.load(std::memory_order_acquire);
    return first>=consumedThrough_.load(std::memory_order_relaxed) && first<through && frames<=through-first;
}
void OrdinaryVst3RestartOpening::copy(unsigned plane,std::uint64_t frame,float *out,unsigned frames) const noexcept {
    const auto offset=unsigned((frame-firstFrame_)%capacity_);
    const auto first=std::min(frames,capacity_-offset);
    const auto *samples=samples_.data()+2*std::size_t(plane)*capacity_;
    std::copy_n(samples+2*offset,2*first,out);
    if(first<frames)std::copy_n(samples,2*(frames-first),out+2*first);
}
void OrdinaryVst3RestartOpening::write(unsigned plane,std::uint64_t frame,const float *input,unsigned frames) noexcept {
    const auto offset=unsigned((frame-firstFrame_)%capacity_);
    const auto first=std::min(frames,capacity_-offset);
    auto *samples=samples_.data()+2*std::size_t(plane)*capacity_;
    std::copy_n(input,2*first,samples+2*offset);
    if(first<frames)std::copy_n(input+2*first,2*(frames-first),samples);
}
void OrdinaryVst3RestartOpening::consumeThrough(std::uint64_t frame) noexcept {
    const auto through=std::min(frame,readyThrough_.load(std::memory_order_relaxed));
    if(through>consumedThrough_.load(std::memory_order_relaxed))
        consumedThrough_.store(through,std::memory_order_release);
}
void OrdinaryVst3RestartOpening::reclaimFinished() noexcept {
    if(!finished_.load(std::memory_order_acquire))return;
    if(replay_.joinable())replay_.join();
    instrument_.reset();
}
void OrdinaryVst3RestartOpening::signalPrefix() noexcept {
    prefixComplete_.store(true,std::memory_order_release);
    prefixComplete_.notify_one();
}
static bool ordinaryRestartMidiSupported(const RenderPlan &plan,const RenderPlan::MidiEvent &event,
        const std::optional<MidiParameterMap> &mapping,std::span<const RenderPlan::PluginCurve *const> lanes) {
    if(event.kind==1)return event.value<plan.midiInitial.size() && plan.midiInitial[event.value].prefix.empty();
    if(event.kind==2)return true;
    if(event.kind || event.messageKind!=MidiControlKind::Controller || event.address.channel>=16 ||
       (event.controller!=7 && event.controller!=10 && event.controller!=11) || !mapping)return false;
    const auto id=(*mapping)[event.address.channel][event.controller].id;
    return id!=UINT32_MAX && !std::ranges::any_of(lanes,[id](const auto *lane){return lane->parameter==id;});
}
std::unique_ptr<OrdinaryVst3RestartOpening> prepareOrdinaryVst3RestartOpeningAudio(
        const Channel &source,std::shared_ptr<const RenderPlan> planOwner,std::size_t channel,const IInstrument &origin,
        const std::filesystem::path &assetRoot,double rate,bool looping,std::uint64_t startFrame,bool extend) {
    if(!planOwner)return {};
    const auto &plan=*planOwner;
    if(channel>=32 || source.kind!="vst3" ||
       !std::isfinite(rate) || rate<8000 || rate>384000 || plan.pluginSysEx ||
       plan.sourceTransportFrameOffset || plan.sourceTransportBeatOffset ||
       (looping && (plan.loopEnd<=plan.loopStart || startFrame>=plan.loopEnd)) ||
       (!looping && startFrame>=plan.length) ||
       std::ranges::any_of(plan.pluginProgramReceivers,[channel](const auto &receiver){return receiver.channel==channel;}))return {};
    const auto edits=directVst3ProjectEditWatermark(origin);
    if(!edits || origin.processingSuspendedForRestart())return {};
    const auto prefix=std::min<std::uint64_t>(std::uint64_t(rate*.5),32768u);
    if(startFrame>std::uint64_t(INT64_MAX)-prefix)return {};
    const auto prefixFrames=unsigned(looping?prefix:std::min(plan.length-startFrame,prefix));
    if(prefixFrames<256)return {};
    const auto prefixEnd=startFrame+prefixFrames;
    const auto maxFrame=std::uint64_t(INT64_MAX);
    auto endFrame=extend?(looping?maxFrame:std::min(plan.length,maxFrame)):prefixEnd;
    const auto loopSpan=looping?plan.loopEnd-plan.loopStart:0;
    if(loopSpan && endFrame>plan.loopEnd &&
       (std::ranges::any_of(plan.loopMidi,[channel](const auto &state){return state.channel==channel && state.sostenuto>=64;}) ||
        std::ranges::any_of(plan.loopHeld,[channel](const auto &note){return note.channel==channel && note.midiSostenuto;}))){
        if(prefixEnd>plan.loopEnd)return {};
        endFrame=plan.loopEnd;
    }
    try{
        const auto inputs=origin.inputBusInfo();
        const auto outputs=origin.outputBusInfo();
        if(inputs.size()!=origin.inputBusCount() || outputs.empty() || outputs.size()>8 ||
           outputs.size()!=origin.outputBusCount())return {};
        const auto latency=origin.latencyFrames();

        std::vector<const RenderPlan::PluginCurve *> lanes;
        for(const auto &lane:plan.pluginAutomation)
            if(!lane.isEffect() && lane.channel==channel && !lane.curve.points.empty())lanes.push_back(&lane);
        auto originMapping=origin.midiParameterMap();
        const auto reachableEnd=looping?std::min(prefixEnd,plan.loopEnd):prefixEnd;
        for(const auto &event:plan.midiEvents){
            if(event.frame>=reachableEnd)break;
            if(event.channel==channel && !ordinaryRestartMidiSupported(plan,event,originMapping,lanes))return {};
        }

        // An ordinary native receiver shares its DSP across all MIDI addresses.
        // Independent Program replay would split a note and passive CC sent on
        // different MIDI channels into distinct receivers.
        const auto path=pathFromUtf8(source.asset);
        auto instrument=makePlugin(path.is_relative()?assetRoot/path:path,rate,source.preset,source.pluginState);
        if(!directVst3ProjectEditWatermark(*instrument) || instrument->latencyFrames()!=latency ||
           !samePluginPortLayout(inputs,instrument->inputBusInfo()) ||
           !samePluginPortLayout(outputs,instrument->outputBusInfo()))return {};
        const auto privateState=directVst3ShadowState(*instrument);
        if(!privateState || privateState->latencyRestart)return {};
        auto mapping=instrument->midiParameterMap();
        const bool append=endFrame>prefixEnd;
        const auto capacity=append?unsigned(std::min({std::uint64_t(rate*2),std::uint64_t{96000},endFrame-startFrame})):prefixFrames;
        auto opening=std::unique_ptr<OrdinaryVst3RestartOpening>(
            new OrdinaryVst3RestartOpening(std::move(instrument),startFrame,capacity,unsigned(outputs.size())));
        auto replay=[state=opening.get(),planOwner=std::move(planOwner),channel,rate,looping,loopSpan,startFrame,
                     prefixEnd,endFrame,append,privateRevision=privateState->editRevision,
                     lanes=std::move(lanes),mapping=std::move(mapping),
                     originMapping=std::move(originMapping)](std::stop_token cancel){
            const auto &plan=*planOwner;
            auto *instrument=state->instrument_.get();
            const auto stopped=[&]{return cancel.stop_requested() || state->abandoned_.load(std::memory_order_acquire);};
            const auto render=[&]{
                const auto dispatchControl=[&](const RenderPlan::MidiEvent &event){
                    if(event.channel!=channel)return true;
                    if(!ordinaryRestartMidiSupported(plan,event,originMapping,lanes))return false;
                    if(!event.kind && (!mapping || (*mapping)[event.address.channel][event.controller].id!=
                            (*originMapping)[event.address.channel][event.controller].id))return false;
                    return dispatchMidiPlayback(*instrument,plan,event);
                };
                std::uint64_t loopOffset=0;
                const auto applyAutomation=[&](std::uint64_t control){
                    return std::ranges::all_of(lanes,[&](const auto *lane){
                        return instrument->setAutomationParameter(lane->parameter,
                            lane->controlValueAt(control,loopOffset?plan.loopStart:0));
                    });
                };
                const auto loopStart=plan.tempo.beatAt(double(plan.loopStart)/rate);
                const auto loopEnd=plan.tempo.beatAt(double(plan.loopEnd)/rate);
                const bool automated=!plan.pluginAutomation.empty() || !plan.eqAutomation.empty();
                auto midi=plan.midiEvents.begin();
                auto note=plan.events.begin();
                const auto loopMidi=std::lower_bound(midi,plan.midiEvents.end(),plan.loopStart,
                    [](const auto &event,std::uint64_t frame){return event.frame<frame;});
                const auto loopNote=std::lower_bound(note,plan.events.end(),plan.loopStart,
                    [](const auto &event,std::uint64_t frame){return event.frame<frame;});
                const auto restoreHeld=[&](const PlaybackEvent &held,std::uint64_t frame){
                    if(!restorePlaybackNote(*instrument,held,frame,rate,loopOffset))return false;
                    restoreExpressions(*instrument,held);
                    return true;
                };
                ScopedDspDenormals denormals;
                // A cold seek chases controls and voices through the target sample,
                // then applies Read when the first post-seek segment is rendered.
                if(startFrame){
                    instrument->silence();
                    instrument->clearMidiControls();
                    if(!plan.midiEvents.empty()){
                        const auto chase=chaseMidiPlayback(plan,startFrame,true);
                        if(std::ranges::any_of(chase.contexts,[channel](const auto &state){
                               return state.channel==channel && state.sostenuto>=64;
                           }) || std::ranges::any_of(chase.notes,[channel](const auto &held){
                               return held.channel==channel && held.midiSostenuto;
                           }))return false;
                        for(;midi!=plan.midiEvents.end() && midi->frame<=startFrame;++midi)
                            if(!dispatchControl(*midi))return false;
                        for(const auto &held:chase.notes)if(held.channel==channel)
                            instrument->prefetchNoteWithHistory(held.hz,held.historyAt(startFrame,rate),true);
                        for(const auto &held:chase.notes)
                            if(held.channel==channel && !restoreHeld(held,startFrame))return false;
                        for(const auto &held:chase.notes)
                            if(held.channel==channel && held.midiReleased)instrument->noteOff(held.id);
                        note=std::upper_bound(note,plan.events.end(),startFrame,
                            [](std::uint64_t frame,const auto &event){return frame<event.frame;});
                    }else{
                        // Keep the plain seek's held-note order, including held notes
                        // on other tracks that affect iteration order in the map.
                        std::unordered_map<std::uint64_t,PlaybackEvent> held;
                        for(;note!=plan.events.end() && note->frame<=startFrame;++note){
                            const auto &event=*note;
                            if(event.expression || event.pitch){
                                const auto previous=held.find(event.id);
                                if(previous==held.end())continue;
                                auto &state=previous->second;
                                if(event.expression==1){
                                    state.pressure=event.expressionValue;
                                    state.pressureFrame=event.expressionFrame;
                                }else if(event.expression==3){
                                    state.volume=event.expressionValue;
                                }else if(event.expression==2){
                                    state.brightness=event.expressionValue;
                                    state.brightnessFrame=event.expressionFrame;
                                }else{
                                    state.hz=event.hz;
                                    state.hasPitchHistory=event.hasPitchHistory;
                                    state.pitchOriginFrame=event.pitchOriginFrame;
                                    state.pitchAnchorFrame=event.pitchAnchorFrame;
                                    state.frequencySeconds=event.frequencySeconds;
                                }
                            }else if(event.on)held[event.id]=event;
                            else held.erase(event.id);
                        }
                        for(const auto &[id,state]:held)if(state.channel==channel){
                            instrument->prefetchNoteWithHistory(state.hz,state.historyAt(startFrame,rate),true);
                            if(!restoreHeld(state,startFrame))return false;
                        }
                    }
                }
                std::array<float,512> pcm;
                for(std::uint64_t transportFrame=startFrame;transportFrame<endFrame;){
                    if(stopped())return false;
                    const bool wrap=looping && transportFrame-loopOffset==plan.loopEnd;
                    if(wrap){
                        // Match the ordinary wrap without resetting the native DSP or its delay.
                        instrument->silence();
                        instrument->clearMidiControls(true);
                        for(const auto &state:plan.loopMidi)if(state.channel==channel){
                            if(!instrument->restoreMidiControlState(state.address,state.state))return false;
                            instrument->setMidiExpressionResets(state.address,state.pressureReset,state.brightnessReset);
                        }
                        loopOffset+=loopSpan;
                        midi=loopMidi;note=loopNote;
                    }
                    const auto frame=transportFrame-loopOffset;
                    const auto automation=std::upper_bound(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end(),frame);
                    auto control=(frame/32)*32;
                    if(automation!=plan.pluginAutomationFrames.begin())control=std::max(control,*std::prev(automation));
                    // Match ordinary playback's Read → MIDI → notes → Read order.
                    if(((wrap && !plan.loopHeld.empty()) || (midi!=plan.midiEvents.end() && midi->frame==frame) ||
                        (note!=plan.events.end() && note->frame==frame)) && !applyAutomation(control))return false;
                    if(wrap){
                        for(const auto &held:plan.loopHeld)
                            if(held.channel==channel && !restoreHeld(held,plan.loopStart))return false;
                        for(const auto &held:plan.loopHeld)
                            if(held.channel==channel && held.midiReleased)instrument->noteOff(held.id);
                    }
                    for(;midi!=plan.midiEvents.end() && midi->frame==frame;++midi)
                        if(!dispatchControl(*midi))return false;
                    for(;note!=plan.events.end() && note->frame==frame;++note){
                        if(note->channel!=channel)continue;
                        if(note->expression)dispatchExpression(*instrument,*note);
                        else if(note->pitch)instrument->setPitch(note->id,note->hz);
                        else if(!note->on)instrument->noteOff(note->id);
                        else if(!restorePlaybackNote(*instrument,*note,frame,rate,loopOffset) ||
                                ((note->midiReleased || note->midiSostenuto) &&
                                 !instrument->restoreMidiNoteState(note->id,note->midiReleased,note->midiSostenuto)))return false;
                    }
                    if(!applyAutomation(control))return false;
                    const auto limit=transportFrame<prefixEnd?prefixEnd:endFrame;
                    auto stop=std::min(limit-loopOffset,frame+256);
                    if(looping)stop=std::min(stop,plan.loopEnd);
                    if(automated)stop=std::min(stop,(frame/32+1)*32);
                    if(automation!=plan.pluginAutomationFrames.end())stop=std::min(stop,*automation);
                    const auto tempo=std::upper_bound(plan.tempoFrames.begin(),plan.tempoFrames.end(),frame);
                    if(tempo!=plan.tempoFrames.end())stop=std::min(stop,*tempo);
                    if(midi!=plan.midiEvents.end())stop=std::min(stop,midi->frame);
                    if(note!=plan.events.end())stop=std::min(stop,note->frame);
                    if(stop<=frame)return false;
                    const auto beat=plan.tempo.beatAt(double(frame)/rate);
                    int numerator=4,denominator=4;
                    for(const auto &meter:plan.meters){
                        if(meter.at.value()>beat)break;
                        numerator=meter.numerator;denominator=meter.denominator;
                    }
                    const auto bpm=plan.tempo.bpmAt(beat);
                    const auto count=int(stop-frame);
                    const auto blockEnd=transportFrame+unsigned(count);
                    // A slot is writable after the callback finishes every
                    // read of the previous block stored there.
                    while(blockEnd-state->consumedThrough_.load(std::memory_order_acquire)>state->capacity_){
                        if(stopped())return false;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    if(stopped())return false;
                    instrument->setEventProjectFrame(std::int64_t(frame));
                    instrument->setTransportSamplePosition(std::int64_t(frame));
                    instrument->setTransportLoopOffset(loopOffset);
                    instrument->setTransport(bpm,beat,numerator,denominator,true,looping,loopStart,loopEnd);
                    const auto lastBeat=plan.tempo.beatAt(double(stop-1)/rate);
                    instrument->setTempoIncrement(count>1?(plan.tempo.bpmAt(lastBeat)-bpm)/(count-1):0.);
                    // Keep SDK block sizes independent of the physical ring seam.
                    instrument->render(pcm.data(),count);
                    const auto after=directVst3ShadowState(*instrument);
                    if(instrument->takeProcessingError() || instrument->takeRestartRequest() ||
                       instrument->processingSuspendedForRestart() || !after ||
                       after->editRevision!=privateRevision)return false;
                    const auto writePlane=[&](unsigned plane){
                        const auto block=std::span(pcm.data(),2*std::size_t(count));
                        if(!std::ranges::all_of(block,[](float sample){return std::isfinite(sample);}))return false;
                        state->write(plane,transportFrame,pcm.data(),unsigned(count));
                        return true;
                    };
                    if(!writePlane(0))return false;
                    for(unsigned bus=0;bus<state->buses_;++bus)
                        if(!instrument->copyOutputBus(bus,pcm.data(),count) || !writePlane(bus+1))return false;
                    transportFrame=blockEnd;
                    if(append){
                        // Publish only after every output plane is complete.
                        state->readyThrough_.store(transportFrame,std::memory_order_release);
                        if(transportFrame==prefixEnd)state->signalPrefix();
                    }
                }
                return true;
            };
            bool completed=false;
            try{completed=render();}catch(...){}
            try{
                instrument->stopProcessing();
                if(!append && completed && !instrument->takeProcessingError() &&
                   !instrument->takeRestartRequest() && !instrument->processingSuspendedForRestart())
                    state->readyThrough_.store(endFrame,std::memory_order_release);
            }catch(...){}
            if(!state->prefixComplete_.load(std::memory_order_relaxed))state->signalPrefix();
            state->finished_.store(true,std::memory_order_release);
        };
        if(append){
            opening->replay_=std::jthread(std::move(replay));
            opening->prefixComplete_.wait(false,std::memory_order_acquire);
        }else replay({});
        if(!opening->covers(startFrame,prefixFrames) ||
           origin.latencyFrames()!=latency || origin.processingSuspendedForRestart() ||
           directVst3ProjectEditWatermark(origin)!=edits)return {};
        opening->reclaimFinished();
        return opening;
    }catch(...){
        return {}; // Optional reserve preparation leaves the origin untouched.
    }
}
std::unique_ptr<PreparedProgramPosition> preparePluginProgramPosition(std::shared_ptr<const RenderPlan> plan,std::size_t channel,
        const Channel &source,const std::filesystem::path &root,double rate,std::uint64_t frame,
        const std::filesystem::path &worker,std::uint32_t bridgeFrames,std::stop_token cancel,std::atomic<std::uint64_t> *progress,bool offline,bool looping,PluginProgramPresetCache *cache,
        std::span<const std::pair<std::uint32_t,bool>> reads,std::optional<std::uint32_t> fixedLatency,std::uint32_t initialLatencyFloor){
    if(progress)progress->store(0,std::memory_order_release);
    PluginProgramPositionJob job(std::move(plan),channel,source,root,rate,frame,0,worker,bridgeFrames,cancel,offline,
        looping,cache,reads,fixedLatency,nullptr,false,false,{},std::nullopt,initialLatencyFloor);
    return finishProgramPositionPreparation(job,progress);
}
}
