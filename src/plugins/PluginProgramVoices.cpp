// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramVoices.h"
#include "engine/DirectSourceRender.h"
#include "plugins/DirectPluginThread.h"
#include "plugins/OutputRouting.h"
#include "plugins/RemoteInstrument.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
namespace cw {
namespace {
std::atomic<std::uint64_t> nextProgramGroupIdentity{1};

template<bool Mix>
bool processFiniteSamples(const float *source,float *output,unsigned count) noexcept{
    unsigned i=0;
#if defined(_M_X64) || defined(__SSE2__)
    const auto exponentMask=_mm_set1_epi32(0x7f800000);
    auto invalid=_mm_setzero_si128();
    for(;i+4<=count;i+=4){
        auto samples=_mm_loadu_ps(source+i);
        if constexpr(Mix){
            samples=_mm_add_ps(_mm_loadu_ps(output+i),samples);
            _mm_storeu_ps(output+i,samples);
        }
        const auto exponent=_mm_and_si128(_mm_castps_si128(samples),exponentMask);
        invalid=_mm_or_si128(invalid,_mm_cmpeq_epi32(exponent,exponentMask));
    }
    if(_mm_movemask_epi8(invalid))return false;
#endif
    for(;i<count;++i){
        float sample=source[i];
        if constexpr(Mix){
            output[i]+=sample;
            sample=output[i];
        }
        if(!std::isfinite(sample))return false;
    }
    return true;
}

std::vector<PluginOutputBus> receiverPorts(const IInstrument &instrument){
    auto ports=instrument.outputBusInfo();
    if(ports.empty() && instrument.outputBusCount()==1)ports.push_back({0,"Main",2,true,false});
    if(ports.empty() || ports.size()>32 || ports.size()!=instrument.outputBusCount())throw std::runtime_error("Invalid program receiver output layout");
    if(!ports[0].main)throw std::runtime_error("Program receiver main output must be first");
    for(std::size_t b=0;b<ports.size();++b){
        if(!ports[b].channels || ports[b].channels>8 || (ports[b].stableId && ports[b].id==UINT32_MAX))throw std::runtime_error("Invalid program receiver output identity");
        for(std::size_t a=0;a<b;++a)if(ports[b].stableId && ports[a].stableId && ports[b].id==ports[a].id)throw std::runtime_error("Duplicate program receiver output identity");
    }
    return ports;
}
}
PluginProgramVoices::PluginProgramVoices(const IInstrument &prototype,std::optional<std::uint32_t> fixedLatency)
    :latency_(fixedLatency.value_or(prototype.latencyFrames())),outputs_(receiverPorts(prototype)){
    identity_=nextProgramGroupIdentity.fetch_add(1,std::memory_order_relaxed);
    if(!identity_)throw std::runtime_error("Program receiver group identity exhausted");
    if(prototype.latencyFrames()>latency_)throw std::runtime_error("Initial program receiver exceeds the current latency budget");
    if(latency_>480000)throw std::runtime_error("Program receiver latency exceeds limit");
    slots_.reserve(maxReceivers);
    mixed_.resize(outputs_.size());
}
PluginProgramVoices::PluginProgramVoices(std::vector<Receiver> receivers,std::optional<std::uint32_t> fixedLatency){
    identity_=nextProgramGroupIdentity.fetch_add(1,std::memory_order_relaxed);
    if(!identity_)throw std::runtime_error("Program receiver group identity exhausted");
    if(receivers.empty() || receivers.size()>maxReceivers)throw std::runtime_error("Invalid program receiver count");
    for(const auto &r:receivers){
        if(!r.instrument)throw std::runtime_error("Missing program receiver");
        latency_=std::max(latency_,r.instrument->latencyFrames());
    }
    if(fixedLatency){
        if(latency_>*fixedLatency)throw std::runtime_error("Initial program receiver exceeds the current latency budget");
        latency_=*fixedLatency;
    }
    if(latency_>480000)throw std::runtime_error("Program receiver latency exceeds limit");
    slots_.reserve(maxReceivers);
    for(auto &r:receivers){
        if(find(r.key)!=slots_.size())throw std::runtime_error("Duplicate program receiver identity");
        auto ports=receiverPorts(*r.instrument);
        if(slots_.empty())outputs_=ports;
        Slot s;
        if(!mapPluginPortOrder(outputs_,ports,s.outputOrder))
            throw std::runtime_error("Program receiver output identities differ");
        s.key=r.key;s.audibleAt=r.audibleAt;s.tail=r.unknownTail?std::nullopt:r.instrument->tailFrames();s.delays.resize(ports.size());
        s.followTailChanges=r.followTailChanges;
        s.preparationFrames=r.discardPreparationAudio?latency_:0;
        for(auto &delay:s.delays)delay.prepare(latency_-r.instrument->latencyFrames());
        s.instrument=std::move(r.instrument);slots_.push_back(std::move(s));
    }
    mixed_.resize(outputs_.size());
}
std::unique_ptr<PluginProgramVoices::PreparedReceiver> PluginProgramVoices::prepareReceiver(Receiver &&receiver,bool discardPreparationAudio)const{
    if(std::this_thread::get_id()!=owner_)throw std::runtime_error("Program receiver preparation requires its control owner");
    if(!receiver.instrument)throw std::runtime_error("Missing program receiver");
    const auto latency=receiver.instrument->latencyFrames();
    if(latency>latency_)throw std::runtime_error("New program receiver exceeds the current latency budget");
    if(receiver.audibleAt>UINT64_MAX-latency_)throw std::runtime_error("Program receiver audible frame overflow");
    auto prepared=std::unique_ptr<PreparedReceiver>(new PreparedReceiver(identity_));
    prepared->receiverKey_=receiver.key;
    auto &slot=prepared->slot_;
    if(!mapPluginPortOrder(outputs_,receiverPorts(*receiver.instrument),slot.outputOrder))
        throw std::runtime_error("Program receiver output identities differ");
    slot.key=receiver.key;slot.audibleAt=receiver.audibleAt;
    slot.preparationFrames=discardPreparationAudio?latency_:0;
    slot.tail=receiver.unknownTail?std::nullopt:receiver.instrument->tailFrames();slot.delays.resize(outputs_.size());
    slot.followTailChanges=receiver.followTailChanges;
    for(auto &delay:slot.delays)delay.prepare(latency_-latency);
    slot.instrument=std::move(receiver.instrument);return prepared;
}
bool PluginProgramVoices::adoptReceiver(PreparedReceiver &prepared)noexcept{
    if(failed_ || prepared.adopted_ || prepared.identity_!=identity_ || !prepared.slot_.instrument || find(prepared.slot_.key)!=slots_.size())return false;
    auto empty=std::find_if(slots_.begin(),slots_.end(),[](const auto &s){return !s.instrument || (s.finished && !s.held);});
    if(empty==slots_.end()){
        if(slots_.size()==maxReceivers)return false;
        slots_.emplace_back();empty=slots_.end()-1; // Capacity reserved at construction.
    }
    if(empty->instrument)prepared.retiredKey_=empty->key;
    std::swap(*empty,prepared.slot_);prepared.adopted_=true;rendered_=0;return true;
}
std::unique_ptr<IInstrument> PluginProgramVoices::PreparedReceiver::takeRetired(){
    if(std::this_thread::get_id()!=owner_ || !adopted_)throw std::runtime_error("Program receiver reclaim requires acknowledged control ownership");
    if(slot_.instrument)slot_.instrument->stopProcessing();
    return std::move(slot_.instrument);
}
std::size_t PluginProgramVoices::find(std::uint64_t key)const noexcept{
    return std::find_if(slots_.begin(),slots_.end(),[&](const auto &s){return s.key==key;})-slots_.begin();
}
PluginProgramVoices::Voice *PluginProgramVoices::voice(std::uint64_t id)noexcept{
    if(!id)return nullptr;auto it=std::find_if(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;});return it==voices_.end()?nullptr:&*it;
}
void PluginProgramVoices::beginTail(Slot &s)noexcept{
    if(!s.retired || s.held || s.retained || s.tailStarted)return;
    s.tailStarted=true;s.tailRendered=0;
    s.remaining=!s.tail || *s.tail==UINT32_MAX?UINT64_MAX:std::uint64_t(*s.tail)+latency_;
    if(!s.remaining && !s.followTailChanges)s.finished=true;
}
void PluginProgramVoices::refreshTail(Slot &s)noexcept{
    if(!s.followTailChanges || !s.instrument->takeAudioTailChange(s.tail))return;
    tailChanged_=true;
    if(s.tailStarted){
        const auto budget=s.tail && *s.tail!=UINT32_MAX?std::uint64_t(*s.tail)+latency_:UINT64_MAX;
        s.remaining=budget==UINT64_MAX?budget:budget-std::min(budget,s.tailRendered);
    }
}
bool PluginProgramVoices::activate(std::uint64_t key)noexcept{
    if(failed_)return false;
    const auto i=find(key);if(i==slots_.size())return false;auto &s=slots_[i];
    if(!s.instrument || s.retired || s.finished)return false;s.active=true;return true;
}
bool PluginProgramVoices::retire(std::uint64_t key)noexcept{
    const auto i=find(key);if(i==slots_.size())return false;auto &s=slots_[i];
    if(!s.instrument)return false;
    if(!s.active){s.retired=true;s.finished=true;return true;}
    s.retired=true;beginTail(s);return true;
}
bool PluginProgramVoices::abandonReceiver(std::uint64_t key)noexcept{
    const auto index=find(key);if(index==slots_.size() || !slots_[index].instrument)return false;
    auto &slot=slots_[index];for(auto &voice:voices_)if(voice.id && voice.slot==index)voice={};
    slot.held=0;slot.active=false;slot.retired=slot.finished=true;slot.retained=false;slot.remaining=0;rendered_=0;return true;
}
bool PluginProgramVoices::retain(std::uint64_t key,bool enabled)noexcept{
    if(failed_)return false;
    const auto i=find(key);if(i==slots_.size())return false;auto &s=slots_[i];
    if(!s.instrument || !s.active || s.finished)return false;
    s.retained=enabled;if(enabled){s.tailStarted=false;s.remaining=0;}else beginTail(s);return true;
}
bool PluginProgramVoices::noteOn(std::uint64_t key,std::uint64_t id,double hz,double velocity,MidiControlAddress address){
    const auto i=find(key);
    if(failed_ || !id || voice(id) || i==slots_.size() || !std::isfinite(hz) || hz<=0 || !std::isfinite(velocity) || velocity<0 || velocity>1 || address.channel>15)return false;
    auto &s=slots_[i];if(!s.instrument || !s.active || s.retired || s.finished)return false;
    auto free=std::find_if(voices_.begin(),voices_.end(),[](const auto &v){return !v.id;});if(free==voices_.end())return false;
    if(!s.instrument->noteOnWithMidi(id,hz,velocity,address))return false;
    *free={id,i};++s.held;return true;
}
bool PluginProgramVoices::markTailUnknown(std::uint64_t key)noexcept{
    if(failed_)return false;const auto i=find(key);if(i==slots_.size())return false;
    auto &s=slots_[i];if(!s.instrument || s.finished)return false;
    s.followTailChanges=false;s.tail.reset();if(s.tailStarted)s.remaining=UINT64_MAX;return true;
}
bool PluginProgramVoices::noteOff(std::uint64_t id){
    if(failed_)return false;
    auto *v=voice(id);if(!v)return false;auto &s=slots_[v->slot];s.instrument->noteOff(id);
    // A bounded SDK/IPC queue can reject Note Off. Preserve the routing owner
    // while that receiver still reports the physical key held.
    if(s.instrument->isNoteHeld(id))return s.instrument->isMpeNoteOffDeferred(id);
    *v={};--s.held;beginTail(s);return true;
}
std::optional<std::uint64_t> PluginProgramVoices::noteReceiver(std::uint64_t id) noexcept {
    const auto *v=voice(id);return v?std::optional(slots_[v->slot].key):std::nullopt;
}
bool PluginProgramVoices::setPitch(std::uint64_t id,double hz){
    if(failed_)return false;
    auto *v=voice(id);if(!v || !std::isfinite(hz) || hz<=0)return false;auto &s=slots_[v->slot];if(!s.instrument->supportsLivePitch())return false;s.instrument->setPitch(id,hz);return true;
}
bool PluginProgramVoices::setExpression(std::uint64_t id,unsigned type,double value){
    if(failed_)return false;
    auto *v=voice(id);if(!v || !std::isfinite(value) || value<0 || value>1)return false;auto &source=*slots_[v->slot].instrument;
    return type==1?source.supportsPressure() && source.setPressure(id,value):type==2 && source.supportsBrightness() && source.setBrightness(id,value);
}
void PluginProgramVoices::recordFailure(std::uint64_t key,const char *reason,std::optional<IsolatedDiagnostics> isolated)noexcept{
    if(failurePublished_.load(std::memory_order_relaxed))return;
    failure_.receiverKey=key;failure_.isolated=isolated;
    if(!reason)reason="Plugin receiver processing failed.";
    std::size_t n=0;for(;n+1<failure_.reason.size() && reason[n];++n)failure_.reason[n]=reason[n];
    failure_.reason[n]=0;failurePublished_.store(true,std::memory_order_release);
}
bool PluginProgramVoices::fail(float *output,int frames)noexcept{
    recordFailure(0,"Plugin receiver processing failed.");
    failed_=true;error_.store(true);rendered_=0;if(output && frames>0 && frames<=256)std::fill_n(output,frames*2,0.f);return false;
}
bool PluginProgramVoices::render(float *output,int frames,std::uint64_t projectFrame,bool keepOtherReceivers,
                                 bool continueHealthyDuringRestart,const PluginProgramVoices *recoverFrom,
                                 MonitorWorkers workers){
    if(failed_){if(output && frames>0 && frames<=256)std::fill_n(output,frames*2,0.f);return false;}
    if(!output || frames<1 || frames>256)return fail(output,frames);
    restartRenderPrefix_=unsigned(frames);
    rendered_=0;for(auto &bus:mixed_)std::fill_n(bus.data(),frames*2,0.f);
    if(restartDrainEnded_){
        restartRenderPrefix_=0;
        std::fill_n(output,frames*2,0.f);
        rendered_=frames;
        return true;
    }
    unsigned latestPrefix=0;
    try{
        std::array<DirectSourceRender::Block,maxMonitorWorkers> jobs;
        std::size_t firstJob=0,endJobs=0;
        if(frames<32 || continueHealthyDuringRestart || recoverFrom || receiverOutputTap_)workers={};
        for(auto &s:slots_)if(s.instrument && s.active && !s.finished){
            const auto index=std::size_t(&s-slots_.data());
            if(!workers.empty() && index>=endJobs){
                // Keep this slot on the caller, launch only consecutive live
                // siblings that are certain to need exactly the same block.
                // Don't touch a dispatched receiver again before its join.
                firstJob=endJobs=index+1;
                while(endJobs<slots_.size() && endJobs-firstJob<std::min(workers.size(),jobs.size())){
                    auto &next=slots_[endJobs];
                    if(!next.instrument || !next.active || next.finished || next.retired ||
                       next.tailStarted || next.restartQueueEnded)break;
                    const auto lane=endJobs-firstJob;
                    refreshTail(next);
                    jobs[lane].begin(*workers[lane],*next.instrument,frames);
                    ++endJobs;
                }
            }
            auto *job=index>=firstJob && index<endJobs?&jobs[index-firstJob]:nullptr;
            if(!job)refreshTail(s);
            beginTail(s);if(s.finished)continue;
            // A dynamic-tail receiver may report a longer tail during this block.
            // Render through it before applying the current output boundary.
            const auto count=!s.followTailChanges && s.tailStarted && s.remaining!=UINT64_MAX?
                int(std::min<std::uint64_t>(frames,s.remaining)):frames;
            if(s.audibleAt>UINT64_MAX-latency_)return fail(output,frames);
            const auto absoluteFirst=s.audibleAt && s.audibleAt+latency_>projectFrame?
                std::min<std::uint64_t>(count,s.audibleAt+latency_-projectFrame):0;
            // A retained DSP may still contain note-free preparation output.
            // Count from actual adoption/first render, including frame zero and
            // delayed admission, rather than the original request's timestamp.
            const auto first=std::max<std::uint64_t>(absoluteFirst,std::min<std::uint32_t>(count,s.preparationFrames));
            unsigned valid=0;
            const bool drainSuspended=continueHealthyDuringRestart && s.instrument->processingSuspendedForRestart();
            if(!s.restartQueueEnded){
                if(drainSuspended){
                    valid=std::min(unsigned(count),s.instrument->takeRestartAudio(scratch_.data(),unsigned(count)));
                }else{
                    stopped_=false;
                    if(job)job->collect(scratch_.data());
                    else s.instrument->render(scratch_.data(),count);
                    if(s.instrument->takeProcessingError()){
                        recordFailure(s.key,s.instrument->processingErrorReason(),isolatedDiagnostics(*s.instrument));
                        return fail(output,frames);
                    }
                    valid=unsigned(count);
                    if(s.instrument->processingSuspendedForRestart() && !s.instrument->completedAudioBeforeRestart())
                        valid=std::min(valid,s.instrument->restartRenderPrefix());
                }
            }
            refreshTail(s);
            const auto audibleFrames=s.tailStarted?int(std::min<std::uint64_t>(count,s.remaining)):count;
            unsigned receiverPrefix=unsigned(frames);
            if(valid<unsigned(count)){
                const auto delay=s.delays.front().delayFrames();
                const auto buffered=delay-s.restartMissingFrames;
                // The receiver is explicitly muted before its audible
                // start, so it cannot cut another receiver's valid PCM there.
                const auto available=std::max(valid+buffered,unsigned(first));
                // A dynamic tail may render a full block to observe changes.
                // Ignore an invalid suffix only if all of its final output,
                // including compensation, is already accounted for.
                const bool tailCovered=s.tailStarted && s.remaining<=unsigned(count) &&
                    available>=unsigned(audibleFrames);
                if(!tailCovered){
                    restartRenderPrefix_=std::min(restartRenderPrefix_,available);
                    receiverPrefix=std::min(receiverPrefix,available);
                    s.restartQueueEnded=true;
                    s.restartMissingAt=std::min(s.restartMissingAt,projectFrame+available);
                    s.restartMissingFrames+=std::min(buffered,unsigned(count)-valid);
                }
            }
            latestPrefix=std::max(latestPrefix,receiverPrefix);
            const auto end=2u*unsigned(audibleFrames);
            auto start=std::min(2u*unsigned(first),end);
            if(recoverFrom){
                const auto missing=recoverFrom->restartMissingFrame(s.key,projectFrame,std::size_t(&s-slots_.data()));
                const auto recoveryOffset=missing>projectFrame?
                    std::min<std::uint64_t>(audibleFrames,missing-projectFrame):0;
                start=std::max(start,2u*unsigned(recoveryOffset));
            }
            for(std::size_t b=0;b<mixed_.size();++b){
                // render() is the aggregate, not bus zero. Multi-output hosts
                // must supply every individual bus, including the main one.
                if(valid && mixed_.size()>1 &&
                   !s.instrument->copyOutputBus(s.outputOrder[b],scratch_.data(),drainSuspended?int(valid):count))
                    return fail(output,frames);
                std::fill(scratch_.begin()+2*valid,scratch_.begin()+2*count,0.f);
                s.delays[b].process(scratch_.data(),count);
                // Every destination is initially zero and checked after each addition.
                // Inaudible samples still need validation.
                if(!processFiniteSamples<false>(scratch_.data(),nullptr,start) ||
                   !processFiniteSamples<true>(scratch_.data()+start,mixed_[b].data()+start,end-start) ||
                   !processFiniteSamples<false>(scratch_.data()+end,nullptr,2u*unsigned(count)-end))
                    return fail(output,frames);
                if(receiverOutputTap_ && start<end)
                    receiverOutputTap_(receiverOutputTapState_,s.key,unsigned(b),projectFrame+start/2,
                                       std::span<const float>(scratch_.data()+start,end-start));
            }
            s.preparationFrames-=std::min<std::uint32_t>(count,s.preparationFrames);
            if(s.tailStarted){
                s.tailRendered+=unsigned(count);
                if(s.remaining!=UINT64_MAX){
                    s.remaining-=std::min<std::uint64_t>(count,s.remaining);
                    if(!s.remaining)s.finished=true;
                }
            }
        }
    }catch(...){return fail(output,frames);}
    std::fill_n(output,frames*2,0.f);
    if(keepOtherReceivers && restartRenderPrefix_<unsigned(frames))restartRenderPrefix_=latestPrefix;
    const auto validSamples=2*restartRenderPrefix_;
    for(auto &bus:mixed_){
        // A handoff requires the complete old mix. While waiting for the
        // replacement, still emit each receiver's original queued audio.
        std::fill(bus.begin()+validSamples,bus.begin()+frames*2,0.f);
        if(!processFiniteSamples<true>(bus.data(),output,validSamples))return fail(output,frames);
    }
    if(restartRenderPrefix_<unsigned(frames))restartDrainEnded_=true;
    rendered_=frames;return true;
}
bool PluginProgramVoices::copyOutputBus(std::size_t bus,float *out,int frames)const noexcept{
    if(!out || bus>=mixed_.size() || frames<1 || frames!=rendered_)return false;std::copy_n(mixed_[bus].data(),frames*2,out);return true;
}
std::optional<std::uint64_t> PluginProgramVoices::suspendedRestartReceiver(std::span<const std::uint64_t> keys) const noexcept {
    std::optional<std::uint64_t> suspended;
    for(const auto key:keys){
        const auto index=find(key);
        if(index==slots_.size())return {};
        const auto &slot=slots_[index];
        if(!slot.instrument || !slot.active || slot.finished || !slot.instrument->processingSuspendedForRestart())continue;
        if(suspended)return {};
        suspended=key;
    }
    return suspended;
}
unsigned PluginProgramVoices::drainRestartAudio(float *output,int frames,std::uint64_t projectFrame,bool keepOtherReceivers,
                                                 std::optional<std::uint64_t> suspendedReceiver) noexcept {
    // Draining advances the output clock without running the old DSP. Even
    // if the queue covers this block, its live receivers cannot resume later.
    restartContinuityLost_=true;
    const auto samples=frames*2;
    std::fill_n(output,samples,0.f);
    for(auto &bus:mixed_)std::fill_n(bus.data(),samples,0.f);
    rendered_=frames;
    if(restartDrainEnded_)return 0;
    unsigned contiguous=unsigned(frames),latestPrefix=0;
    bool contributing=false;
    for(auto &slot:slots_)if(slot.instrument && slot.active && !slot.finished){
        if(suspendedReceiver && (slot.key!=*suspendedReceiver || !slot.instrument->processingSuspendedForRestart()))continue;
        const auto remaining=slot.tailStarted?slot.remaining:UINT64_MAX;
        const auto count=unsigned(std::min<std::uint64_t>(frames,remaining));
        if(!count)continue;
        contributing=true;
        const auto queued=slot.restartQueueEnded?0u:slot.instrument->takeRestartAudio(scratch_.data(),count);
        // A partial reply ends the contiguous prefix. A later reply belongs
        // to the abandoned position, so never slide it into a future block.
        if(queued<count)slot.restartQueueEnded=true;
        const auto delay=slot.delays.front().delayFrames();
        const auto delayed=delay-std::min(delay,slot.restartMissingFrames);
        unsigned validPrefix=std::min(count,queued+delayed);
        const auto audible=slot.audibleAt?slot.audibleAt+latency_:0;
        const auto first=std::max<std::uint64_t>(std::min<unsigned>(count,slot.preparationFrames),
            audible>projectFrame?std::min<std::uint64_t>(count,audible-projectFrame):0);
        for(std::size_t bus=0;bus<mixed_.size();++bus){
            auto valid=queued;
            if(valid && mixed_.size()>1 && !slot.instrument->copyOutputBus(slot.outputOrder[bus],scratch_.data(),int(valid))){
                valid=0;
                validPrefix=std::min(validPrefix,delayed);
            }
            std::fill(scratch_.begin()+2*valid,scratch_.begin()+2*count,0.f);
            slot.delays[bus].process(scratch_.data(),int(count));
            for(auto n=2*first;n<2*count;++n)if(std::isfinite(scratch_[n]))mixed_[bus][n]+=scratch_[n];
        }
        const auto available=suspendedReceiver?validPrefix:std::max(validPrefix,unsigned(first));
        if(suspendedReceiver)contiguous=std::min(contiguous,available);
        if(available<count){
            contiguous=std::min(contiguous,available);
            slot.restartMissingAt=std::min(slot.restartMissingAt,projectFrame+available);
        }
        latestPrefix=std::max(latestPrefix,available<count?available:unsigned(frames));
        slot.restartMissingFrames+=std::min(delay-slot.restartMissingFrames,count-queued);
        slot.preparationFrames-=std::min(count,slot.preparationFrames);
        if(slot.tailStarted && remaining!=UINT64_MAX){
            slot.remaining-=count;
            slot.finished=slot.remaining==0;
        }
    }
    const auto validFrames=keepOtherReceivers?latestPrefix:contributing?contiguous:0u;
    restartDrainEnded_=validFrames<unsigned(frames);
    for(auto &bus:mixed_){
        const auto validSamples=2*validFrames;
        std::fill(bus.begin()+validSamples,bus.begin()+samples,0.f);
        for(unsigned n=0;n<validSamples;++n){
            if(!std::isfinite(bus[n]))bus[n]=0;
            const auto sum=output[n]+bus[n];
            if(std::isfinite(sum))output[n]=sum;
        }
    }
    return validFrames;
}
std::uint64_t PluginProgramVoices::restartMissingFrame(std::uint64_t key,std::uint64_t projectFrame,std::size_t hint) const noexcept {
    // Matched banks usually have the same slot order. Fall back to the stable key.
    const auto index=hint<slots_.size() && slots_[hint].key==key?hint:find(key);
    const auto *outgoing=index<slots_.size()?&slots_[index]:nullptr;
    // A drained bank can no longer activate a future receiver.
    if(restartContinuityLost_ && (!outgoing || !outgoing->active))return projectFrame;
    return outgoing?outgoing->restartMissingAt:UINT64_MAX;
}
bool PluginProgramVoices::markInactiveRestartReceiverMissing(std::uint64_t key,std::uint64_t frame) noexcept {
    const auto index=find(key);
    if(index==slots_.size() || slots_[index].active)return false;
    auto &receiver=slots_[index];
    receiver.restartMissingAt=std::min(receiver.restartMissingAt,frame);
    return true;
}
bool PluginProgramVoices::hasContinuousRestartReceiver() const noexcept {
    return !failed_ && !restartDrainEnded_ && !restartContinuityLost_ &&
        std::any_of(slots_.begin(),slots_.end(),[](const Slot &slot){
            return slot.instrument && slot.active && !slot.finished && !slot.restartQueueEnded &&
                   !slot.instrument->processingSuspendedForRestart();
        });
}
bool PluginProgramVoices::hasActiveRenderers() const noexcept {
    return std::any_of(slots_.begin(),slots_.end(),[](const auto &slot){
        return slot.instrument && slot.active && !slot.finished;
    });
}
std::optional<std::uint64_t> PluginProgramVoices::remainingReleaseFrames() const noexcept {
    std::uint64_t remaining=0;
    bool unknown=false;
    for(const auto &slot:slots_)if(slot.instrument && slot.active && !slot.finished){
        if(!slot.tailStarted || !slot.tail)unknown=true;
        else if(slot.remaining==UINT64_MAX)return UINT64_MAX;
        else remaining=std::max(remaining,slot.remaining);
    }
    if(unknown)return std::nullopt;
    return remaining;
}
bool PluginProgramVoices::finished(std::uint64_t key)const noexcept{const auto i=find(key);return i!=slots_.size() && slots_[i].finished;}
std::uint64_t PluginProgramVoices::completedReceiverMask()const noexcept{
    std::uint64_t completed=0;
    for(std::size_t i=0;i<slots_.size();++i){
        const auto &slot=slots_[i];
        if(slot.finished && !slot.restartQueueEnded)completed|=std::uint64_t(1)<<i;
    }
    return completed;
}
std::size_t PluginProgramVoices::heldVoices()const noexcept{std::size_t n=0;for(const auto &s:slots_)n+=s.held;return n;}
bool PluginProgramVoices::isNoteHeld(std::uint64_t id)const noexcept{
    return id && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;});
}
void PluginProgramVoices::releaseAllNotes(std::uint64_t throughId){
    for(auto &v:voices_)if(v.id && v.id<=throughId)noteOff(v.id);
}
void PluginProgramVoices::releaseReceiverNotes(std::uint64_t key){
    const auto i=find(key);if(i==slots_.size())return;
    for(auto &v:voices_)if(v.id && v.slot==i)noteOff(v.id);
}
void PluginProgramVoices::forgetReceiverNotes(std::uint64_t key)noexcept{
    const auto i=find(key);if(i==slots_.size())return;
    for(auto &v:voices_)if(v.id && v.slot==i)v={};slots_[i].held=0;
}
void PluginProgramVoices::forgetReleasedReceiverNotes(std::uint64_t key)noexcept{
    const auto i=find(key);
    if(i==slots_.size())return;
    auto &slot=slots_[i];
    for(auto &v:voices_)if(v.id && v.slot==i && !slot.instrument->isNoteHeld(v.id)){
        v={};
        --slot.held;
    }
    beginTail(slot);
}
void PluginProgramVoices::silence(){
    for(auto &s:slots_)if(s.instrument){s.instrument->silence();for(auto &d:s.delays)d.reset();s.held=0;s.retired=s.active;s.finished=s.active;s.retained=false;}
    voices_={};rendered_=0;restartDrainEnded_=false;
}
void PluginProgramVoices::stopProcessing(){for(auto &s:slots_)if(s.instrument)s.instrument->stopProcessing();stopped_=true;}
#ifdef _WIN64
namespace {
void retireDirectInput(DirectPluginPool &pool,std::unique_ptr<IInstrument> &source) noexcept {
    if(!source)return;
    auto *owner=directPluginOwner(*source);
    if(!owner)return;
    // Serialize closes with private MIDI activation, including on other SDK loops.
    try{
        pool.submitMidiTask(*owner,true,[p=std::move(source)](std::promise<void> *done) mutable {
            p.reset();
            done->set_value();
        });
    }catch(...){/* Native deleters preserve affinity if queuing fails. */}
}
}
PluginProgramVoices::PreparedReceiver::~PreparedReceiver(){
    // Stop can leave the last submission in the queue without another callback.
    // After adoption this slot may instead hold an outgoing, still processing DSP.
    if(retirementPool_ && !adopted_ && std::this_thread::get_id()==owner_)
        retireDirectInput(*retirementPool_,slot_.instrument);
}
void PluginProgramVoices::retireDirectInputs(DirectPluginPool &pool) noexcept {
    if(!stopped_ || std::this_thread::get_id()!=owner_)return;
    // Mixed banks also contain instances that must close here. Keep the
    // original synchronous order instead of racing their module teardown.
    for(const auto &s:slots_)if(s.instrument && !directPluginOwner(*s.instrument))return;
    for(auto &s:slots_)retireDirectInput(pool,s.instrument);
}
#endif
std::unique_ptr<IInstrument> PluginProgramVoices::extractFinished(std::uint64_t key){
    if(std::this_thread::get_id()!=owner_ || !stopped_)throw std::runtime_error("Program receiver reclaim requires its quiescent control owner");
    const auto i=find(key);if(i==slots_.size() || !slots_[i].finished || slots_[i].held)return {};return std::move(slots_[i].instrument);
}
}
