// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SamplerTempo.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sampler/SampleFileReader.h"
#include "engine/TempoWarp.h"
#include "instruments/sampler/TempoOnsetPool.h"
#include <samplerate.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <exception>
#include <semaphore>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <thread>
namespace cw {
namespace {
constexpr unsigned maxOnsetHelpers=2;
std::counting_semaphore<maxOnsetHelpers> onsetHelperSlots{maxOnsetHelpers};
}
SampleAsset prepareTempoSample(const std::filesystem::path &path,double rate,const SamplerSettings &settings){
    validateSampler(settings);
    if(!std::isfinite(rate) || rate<8000 || rate>384000 || rate!=std::floor(rate))
        throw std::invalid_argument("Invalid tempo sample output rate");
    SampleFileReader source(path);
    const auto &info=source.info();
    const auto first=settings.startSeconds*info.sampleRate;
    const auto end=settings.endSeconds?settings.endSeconds*info.sampleRate:double(info.frames);
    if(!std::isfinite(first) || !std::isfinite(end) || first<0 || end>info.frames+1e-6 || end-first<2)
        throw std::invalid_argument("Invalid tempo sample region");
    const auto begin=std::uint64_t(first),last=std::min(info.frames,std::uint64_t(end)),frames=last-begin;
    const auto ratio=rate/info.sampleRate;
    const auto outputFrames=std::ceil(double(frames)*ratio);
    if(outputFrames<2 || outputFrames>33554432)throw std::invalid_argument("Tempo sample output exceeds prepared PCM capacity");
    const auto capacity=std::size_t(outputFrames);
    constexpr std::size_t blockFrames=8192;
    source.seek(begin);
    SampleAsset prepared;
    prepared.sampleRate=int(rate);
    prepared.stereo.resize(2*capacity);
    if(rate==info.sampleRate){
        for(std::size_t offset=0;offset<capacity;){
            const auto count=std::min(blockFrames,capacity-offset);
            source.read(std::span(prepared.stereo).subspan(2*offset,2*count));
            offset+=count;
        }
    }else{
        int error=0;
        std::unique_ptr<SRC_STATE,decltype(&src_delete)> converter(src_new(SRC_SINC_MEDIUM_QUALITY,2,&error),&src_delete);
        if(!converter)throw std::runtime_error(std::string("Cannot prepare tempo sample-rate converter: ")+src_strerror(error));
        std::array<float,2*blockFrames> input;
        std::uint64_t remaining=frames;
        std::size_t produced=0;
        while(remaining){
            const auto count=std::size_t(std::min<std::uint64_t>(blockFrames,remaining));
            source.read(std::span(input).first(2*count));
            remaining-=count;
            SRC_DATA data{};
            data.data_in=input.data();
            data.input_frames=long(count);
            data.data_out=prepared.stereo.data()+2*produced;
            data.output_frames=long(capacity-produced);
            data.src_ratio=ratio;
            data.end_of_input=remaining==0;
            error=src_process(converter.get(),&data);
            if(error)throw std::runtime_error(std::string("Tempo source sample-rate conversion failed: ")+src_strerror(error));
            if(data.input_frames_used!=data.input_frames)throw std::runtime_error("Tempo sample-rate conversion did not consume the selected audio");
            produced+=std::size_t(data.output_frames_gen);
        }
        if(produced<2)throw std::runtime_error("Tempo sample-rate conversion produced fewer than two frames");
        prepared.stereo.resize(2*produced);
    }
    if(settings.reverse)for(std::size_t i=0,n=prepared.frames();i<n/2;++i){std::swap(prepared.stereo[i*2],prepared.stereo[(n-1-i)*2]);std::swap(prepared.stereo[i*2+1],prepared.stereo[(n-1-i)*2+1]);}
    return prepared;
}
void prepareSamplerPlaybackContext(IInstrument &source,std::uint64_t id,const PlaybackVoiceIdentity &identity,std::int64_t at,const NotePlaybackHistory &history) noexcept{if(auto *sampler=dynamic_cast<SamplerInstrument *>(&source))sampler->prepareTempoContext(id,identity,at,history);}
void SamplerInstrument::prepareTempoContext(std::uint64_t id,const PlaybackVoiceIdentity &identity,std::int64_t at,const NotePlaybackHistory &history) noexcept{
    if(!settings_.tempoSync)return;
    tempoContextAudition_=false;
    if(at<0){tempoContextId_=0;return;}
    tempoContextId_=id;tempoContextFrame_=at;tempoContextOffset_=history.sampleOffsetSeconds;tempoContextScope_=identity.valid?identity.scope:0;tempoContextCycle_=identity.valid?identity.iteration:0;
    const auto age=history.seconds*sampleRate_;
    tempoContextOrigin_=identity.valid?identity.originFrame:std::isfinite(age) && age>=0 && age<1e15?at-std::int64_t(std::llround(age)):at;
}
void SamplerInstrument::prepareTempoOnsets(std::span<const TempoOnset> keys,const std::function<void()> &cancelCheck,unsigned extraStarts){
    prepareTempoBatch(tempoPrepared_,keys,cancelCheck,extraStarts);
}
void SamplerInstrument::prepareTempoLoopEntrance(std::span<const TempoOnset> keys,const std::function<void()> &cancelCheck){
#ifndef CW_TEMPO_INVERSE_WORKER
    const auto bendCapacity=tempoLoopEntranceBendCapacity();
    const auto capacity=tempoLoopEntranceCapacity()+bendCapacity;
    prepareTempoBatch(tempoLoopEntrance_,keys.first(std::min<std::size_t>(keys.size(),capacity)),cancelCheck,bendCapacity);
#else
    // The experimental inverse worker's in-flight tickets cannot be copied.
    (void)keys;(void)cancelCheck;
#endif
}
void SamplerInstrument::prepareTempoLoopCopies(std::span<const TempoOnsetBatch::Entry> seeds,
    const std::function<void()> &cancelCheck,std::span<TempoOnsetBatch::Entry *const> reused){
    // Keep the current seeds and their playable copies intact until the
    // replacement is complete. Only consumed slots can lend their workspace.
    decltype(tempoLoopReady_) replacements{};
    for(std::size_t i=0;i<seeds.size();++i){
        if(cancelCheck)cancelCheck();
        const auto &seed=!reused.empty() && reused[i]?*reused[i]:seeds[i];
        auto &current=tempoLoopReady_[i];
        if(current.available && current.processor && current.key==seed.key)continue;
        auto &ready=replacements[i];
        ready.key=seed.key;
        ready.available=false;
        if(!current.available)ready.processor=std::move(current.processor);
        if(!seed.processor->hasReusablePrimedOnset())continue;
        const auto &key=seed.key;
        const auto factor=*pitchStep(key.hz);
        try{
            if(!ready.processor)ready.processor=warped_[0]->onsetSiblingFactory()(factor);
            ready.available=ready.processor->reusePrimedOnset(*seed.processor,key.origin,key.at,key.offset,factor);
        }catch(const std::bad_alloc &){
            // The immutable seed remains usable when spare capacity is unavailable.
        }
    }
    if(cancelCheck)cancelCheck();
    for(std::size_t i=0;i<seeds.size();++i)
        if(replacements[i].key.id)tempoLoopReady_[i]=std::move(replacements[i]);
    for(std::size_t i=seeds.size();i<tempoLoopReady_.size();++i)tempoLoopReady_[i]={};
}
void SamplerInstrument::prepareTempoBatch(TempoOnsetBatch &batch,std::span<const TempoOnset> keys,
    const std::function<void()> &cancelCheck,unsigned extraStarts) {
    if(!settings_.tempoSync)return;
    if(cancelCheck)cancelCheck();
    const bool playbackBatch=&batch==&tempoPrepared_;
    const auto capacity=settings_.tempoVoices+std::min(maxExtraOpeningTempoStarts,extraStarts);
    const auto count=std::min<std::size_t>(keys.size(),capacity);
    bool reusable=batch.entries.size()==count;
    for(std::size_t i=0;reusable && i<count;++i)reusable=batch.entries[i].available && batch.entries[i].key==keys[i];
    if(reusable){
        if(!playbackBatch)prepareTempoLoopCopies(batch.entries,cancelCheck);
        return;
    }
    constexpr auto maxTasks=32+maxExtraOpeningTempoStarts;
    struct Task {std::size_t entry,group;double factor;};
    std::array<Task,maxTasks> tasks;
    std::array<std::size_t,maxTasks> groupLeaders;
    std::size_t taskCount=0,groupCount=0;
    std::vector<TempoOnsetBatch::Entry> prepared;prepared.reserve(count);
    std::array<TempoOnsetBatch::Entry *,32+maxExtraOpeningTempoStarts> reused{};
    std::size_t reusedCount=0;
    for(const auto &key:keys){
        if(cancelCheck)cancelCheck();
        if(prepared.size()==capacity)break;
        const auto factor=pitchStep(key.hz);
        if(!key.id || key.at<0 || !std::isfinite(key.offset) || key.offset<0 || key.offset>86400 || !factor){
            if(!playbackBatch)continue;
            throw std::invalid_argument("Invalid tempo onset preparation request");
        }
        if(std::any_of(prepared.begin(),prepared.end(),[&](const auto &entry){return entry.key==key;}))continue;
        const auto existing=std::find_if(batch.entries.begin(),batch.entries.end(),
            [&](const auto &entry){return entry.available && entry.key==key;});
        if(existing!=batch.entries.end()){
            reused[prepared.size()]=&*existing;
            ++reusedCount;
            prepared.push_back({key,{},true});
            continue;
        }
        // IDs and timeline positions can differ while the priming reads match.
        const auto groupEnd=groupLeaders.begin()+groupCount;
        const auto leader=std::find_if(groupLeaders.begin(),groupEnd,[&](std::size_t index){
            const auto &task=tasks[index];
            const auto &other=prepared[task.entry].key;
            return task.factor==*factor && other.offset==key.offset &&
                   warped_.front()->onsetTimelineMatches(key.origin,key.at,other.origin,other.at,key.offset);
        });
        const auto group=std::size_t(leader-groupLeaders.begin());
        if(leader==groupEnd)groupLeaders[groupCount++]=taskCount;
        tasks[taskCount++]={prepared.size(),group,*factor};
        prepared.push_back({key,{},true});
    }
    if(taskCount){
        std::atomic<bool> stop{false};
        std::atomic<std::size_t> next{0};
        // Only the preparation owner invokes the supplied callback. The helper
        // checks an atomic cancellation flag at the same DSP block boundaries.
        struct CancellationContext {
            std::atomic<bool> &stop;
            const std::function<void()> *check;
            std::exception_ptr error;
        };
        const auto prime=[&](bool owner,std::exception_ptr &failure) noexcept {
            CancellationContext state{stop,owner && cancelCheck?&cancelCheck:nullptr,{}};
            const TempoStretchVoice::PrimingCancellation cancellation{&state,[](void *data) noexcept {
                auto &s=*static_cast<CancellationContext *>(data);
                if(s.stop.load(std::memory_order_acquire))return true;
                if(s.check)try{(*s.check)();}catch(...){
                    s.error=std::current_exception();
                    s.stop.store(true,std::memory_order_release);
                    return true;
                }
                return false;
            }};
            try{
                while(!stop.load(std::memory_order_acquire)){
                    const auto group=next.fetch_add(1,std::memory_order_relaxed);
                    if(group>=groupCount)break;
                    const TempoStretchVoice *primedSibling=tempoNativeStart_.get();
                    for(auto i=groupLeaders[group];i<taskCount;++i){
                        const auto [entry,taskGroup,factor]=tasks[i];
                        if(taskGroup!=group)continue;
                        auto &target=prepared[entry];
                        const auto &key=target.key;
                        target.processor=warped_[0]->preparedAt(key.origin,key.at,key.offset,factor,&cancellation,primedSibling);
                        if(state.error)std::rethrow_exception(state.error);
                        if(!target.processor)return;
                        if(!primedSibling || primedSibling==tempoNativeStart_.get())primedSibling=target.processor.get();
                    }
                }
            }catch(...){
                failure=std::current_exception();
                stop.store(true,std::memory_order_release);
            }
        };
        std::exception_ptr ownerError;
        std::array<std::exception_ptr,maxOnsetHelpers> helperErrors;
        std::array<std::jthread,maxOnsetHelpers> helpers;
        const auto cpuCount=std::thread::hardware_concurrency();
        // Distinct pitches cannot share the expensive part of priming.
        // Limit helper threads across simultaneous project preparations.
        const auto parallelism=cpuCount>=6 ? 3u : cpuCount>=4 ? 2u : 1u;
        const auto wanted=(taskCount>=4 || groupCount>=3)
            ? std::min<std::size_t>(parallelism,groupCount)-1 : 0;
        for(std::size_t i=0;i<wanted && onsetHelperSlots.try_acquire();++i){
            try{
                helpers[i]=std::jthread([&,i]{
                    prime(false,helperErrors[i]);
                    onsetHelperSlots.release();
                });
            }catch(const std::system_error &){
                onsetHelperSlots.release();
                break;
            }catch(...){
                onsetHelperSlots.release();
                stop.store(true,std::memory_order_release);
                throw;
            }
        }
        prime(true,ownerError);
        for(auto &helper:helpers)if(helper.joinable())helper.join();
        if(ownerError)std::rethrow_exception(ownerError);
        for(const auto &error:helperErrors)if(error)std::rethrow_exception(error);
    }
    // No destructive action until the entire replacement has been prepared and
    // cancellation checked again after the final expensive DSP operation.
    // An identical batch also leaves unrelated future refill requests intact.
    if(cancelCheck)cancelCheck();
    if(reusedCount==prepared.size() && reusedCount==batch.entries.size()){
        if(!playbackBatch)prepareTempoLoopCopies(batch.entries,cancelCheck);
        return;
    }
    if(playbackBatch){
        if(tempoRefill_)tempoRefill_->reset();
        if(tempoAuditionRefill_)tempoAuditionRefill_->reset();
    }else prepareTempoLoopCopies(prepared,cancelCheck,reused);
    // Move reusable processors only once the replacement can be committed.
    for(std::size_t i=0;i<prepared.size();++i)
        if(reused[i])prepared[i].processor=std::move(reused[i]->processor);
    batch.hasFutureCycles=std::any_of(prepared.begin(),prepared.end(),
        [](const auto &entry){return entry.key.cycle!=0;});
    batch.entries.swap(prepared);
}
void SamplerInstrument::swapTempoOnsets(TempoOnsetBatch &batch,std::optional<std::uint64_t> cycle) noexcept {
    if(cycle){
        for(auto &entry:batch.entries)entry.key.cycle+=*cycle;
    }
    std::swap(tempoPrepared_,batch);
}
void SamplerInstrument::swapLoopRangePreparation(SamplerInstrument &prepared) noexcept {
    std::swap(tempoLoopEntrance_,prepared.tempoLoopEntrance_);
    tempoLoopReady_.swap(prepared.tempoLoopReady_);
    std::swap(nextLoopPreparation_,prepared.tempoPrepared_);
    nextLoopPreparationReady_=true;
}
bool SamplerInstrument::canAdoptTempoTimeline(const SamplerInstrument &prepared) const noexcept {
    return settings_.tempoSync && settings_==prepared.settings_ &&
        sampleRate_==prepared.sampleRate_ && sameTempoWorkspace(prepared);
}
void SamplerInstrument::adoptTempoTimeline(SamplerInstrument &prepared) noexcept {
    finishColdTempoStarts();
    prepared.finishColdTempoStarts();
    detachTempoFollowers();
    prepared.detachTempoFollowers();
    // The outgoing score has already been rewound. Any sounding audition
    // retains its processor; its next use as a score slot needs the new map.
    for(std::size_t i=0;i<settings_.tempoVoices;++i){
        const bool carried=voices_[i].id && voices_[i].auditionPool;
        if(carried)tempoHome_[i].swap(prepared.warped_[i]);
        else warped_[i].swap(prepared.warped_[i]);
        foreignTempo_[i]=carried;
    }
    tempoRefill_.swap(prepared.tempoRefill_);
    tempoColdWorkers_.swap(prepared.tempoColdWorkers_);
    tempoNativeStart_.swap(prepared.tempoNativeStart_);
    nativeTempoBlock_.swap(prepared.nativeTempoBlock_);
    recentTempoStarts_.swap(prepared.recentTempoStarts_);
    std::swap(nextTempoStart_,prepared.nextTempoStart_);
    std::swap(tempoIdentityMapping_,prepared.tempoIdentityMapping_);
    std::swap(tempoTimeline_,prepared.tempoTimeline_);

    const auto inUse=[&](const TempoOnsetPool *pool){
        return pool && (std::any_of(voices_.begin(),voices_.begin()+settings_.tempoVoices,[&](const auto &voice){
            return voice.id && voice.auditionPool==pool;
        }) || std::any_of(pendingAudition_.begin(),pendingAudition_.end(),[&](const auto &claim){
            return claim.id && claim.pool==pool;
        }));
    };
    std::size_t kept=0;
    for(std::size_t i=0;i<retainedAuditionPoolCount_;++i){
        auto &pool=retainedAuditionPools_[i];
        if(inUse(pool.get())){
            if(kept!=i)pool.swap(retainedAuditionPools_[kept]);
            ++kept;
        }else pool.swap(prepared.retainedAuditionPools_[i]);
    }
    // Each retained pool owns at least one of the at most 32 sounding voices
    // or 32 pending claims, including the outgoing primary pool if needed.
    if(inUse(tempoAuditionRefill_.get()))tempoAuditionRefill_.swap(retainedAuditionPools_[kept++]);
    retainedAuditionPoolCount_=kept;
    tempoAuditionRefill_.swap(prepared.tempoAuditionRefill_);
    swapLoopRangePreparation(prepared);
}
void SamplerInstrument::beginPreparedRangeLoop(std::uint64_t cycle) noexcept {
    if(!nextLoopPreparationReady_)return;
    nextLoopPreparationReady_=false;
    swapTempoOnsets(nextLoopPreparation_,cycle);
}
const SamplerInstrument::PendingAudition *SamplerInstrument::pendingTempoAudition(std::uint64_t id,std::uint64_t scope) const noexcept {
    for(const auto &claim:pendingAudition_)if(id && claim.id==id && claim.scope==scope)return &claim;
    return nullptr;
}
bool SamplerInstrument::registerTempoAuditionStart(const TempoOnset &key) noexcept {
    if(!key.audition || key.pitchTransition || !key.id || !tempoAuditionRefill_ ||
       pendingTempoAudition(key.id,key.scope))return false;
    for(auto &claim:pendingAudition_)if(!claim.id){
        claim={key.id,key.scope,tempoAuditionRefill_.get(),newVoiceEnvelope_,end_};
        if(requestTempoOnset(key))return true;
        claim={};return false;
    }
    return false;
}
void SamplerInstrument::forgetTempoAuditionStart(const TempoOnset &key) noexcept {
    for(auto &claim:pendingAudition_)if(key.id && claim.id==key.id && claim.scope==key.scope){claim={};return;}
}
TempoOnsetPool *SamplerInstrument::tempoPool(const TempoOnset &key) const noexcept {
    if(!key.audition)return tempoRefill_.get();
    if(const auto *saved=pendingTempoAudition(key.id,key.scope))return saved->pool;
    if(key.pitchTransition){
        const auto *voice=editVoice(key.id);
        if(voice && voice->midi.context==key.scope && voice->auditionPool)return voice->auditionPool;
    }
    return tempoAuditionRefill_.get();
}
TempoOnsetRequest SamplerInstrument::tryRequestTempoOnset(const TempoOnset &key,bool batchScoreFrame) noexcept {
    if(!settings_.tempoSync)return TempoOnsetRequest::Unavailable;
    auto *pool=tempoPool(key);
    const auto pitch=key.audition && pool?pool->pitchFactor(key.hz,sampleRate_):pitchStep(key.hz);
    if(!pitch)return TempoOnsetRequest::Unavailable;
    for(const auto &entry:tempoPrepared_.entries)if(entry.available && entry.key==key)return TempoOnsetRequest::Accepted;
    return pool?pool->tryRequest(key,batchScoreFrame):TempoOnsetRequest::Unavailable;
}
void SamplerInstrument::flushScoreTempoOnsets() noexcept {
    if(tempoRefill_)tempoRefill_->flushRequests();
}
bool SamplerInstrument::cancelTempoOnset(const TempoOnset &key) noexcept{
    auto *pool=tempoPool(key);
    return pool && pool->cancel(key);
}
bool SamplerInstrument::noteOnPreparedTempo(const TempoOnset &key,double velocity,MidiControlAddress address) noexcept {
    if(!key.audition || key.pitchTransition || !readyTempoOnset(key))return false;
    tempoContextId_=key.id;tempoContextScope_=key.scope;tempoContextCycle_=key.cycle;
    tempoContextOrigin_=key.origin;tempoContextFrame_=key.at;tempoContextOffset_=key.offset;tempoContextAudition_=true;
    const auto accepted=noteOnWithMidi(key.id,key.hz,velocity,address);
    tempoContextId_=0;tempoContextAudition_=false;
    if(accepted)forgetTempoAuditionStart(key);
    return accepted;
}
bool SamplerInstrument::readyTempoOnset(const TempoOnset &key) const noexcept {
    for(const auto &entry:tempoPrepared_.entries)if(entry.available && entry.key==key)return true;
    const auto *pool=tempoPool(key);
    return pool && pool->ready(key);
}
void SamplerInstrument::advanceTempoOnsets(std::uint64_t cycle,std::int64_t frame,std::uint64_t generation,std::optional<std::uint64_t> auditionGeneration,bool allowFutureCycles,std::uint64_t loopEnd) noexcept{
    if(!allowFutureCycles && tempoPrepared_.hasFutureCycles){
        for(auto &entry:tempoPrepared_.entries)
            if(entry.key.cycle>cycle)entry.available=false;
        // Keep ownership until an off-thread batch replacement.
        tempoPrepared_.hasFutureCycles=false;
    }
    if(tempoRefill_)tempoRefill_->advance(cycle,frame,generation,{},allowFutureCycles,loopEnd);
    if(tempoAuditionRefill_)tempoAuditionRefill_->advance(cycle,frame,generation,auditionGeneration);
    for(std::size_t i=0;i<retainedAuditionPoolCount_;++i)
        if(auto &pool=retainedAuditionPools_[i])pool->advance(cycle,frame,generation,auditionGeneration);
}
TempoOnsetPoolStats SamplerInstrument::tempoOnsetPoolStats() const noexcept{return tempoRefill_?tempoRefill_->stats():TempoOnsetPoolStats{};}
TempoOnsetPoolStats SamplerInstrument::tempoAuditionOnsetPoolStats() const noexcept{
    return tempoAuditionRefill_?tempoAuditionRefill_->stats():TempoOnsetPoolStats{};
}
bool SamplerInstrument::takeTempoProcessor(const TempoOnset &key,std::unique_ptr<TempoStretchVoice> &voice) noexcept{
    for(auto &entry:tempoPrepared_.entries)if(entry.available && entry.key==key){
        voice.swap(entry.processor);entry.available=false;
        if(tempoRefill_)tempoRefill_->recycle(entry.processor);
        return true;
    }
    auto *pool=tempoPool(key);
    return pool && pool->take(key,voice);
}
bool SamplerInstrument::canPrepareTempoPitch(double hz) const noexcept{
    if(!settings_.tempoSync || !tempoIdentityMapping_)return false;
    const auto step=pitchStep(hz);
    return step && *step!=1;
}
bool SamplerInstrument::canPrepareTempoAuditionPitch(TempoOnset start,double targetHz) const noexcept{
    start.pitchTransition=true;
    const auto *pool=tempoPool(start);
    if(!pool || !pool->identityMapping())return false;
    const auto target=pool->pitchFactor(targetHz,sampleRate_);
    return target && *target!=1 && pool->pitchFactor(start.hz,sampleRate_)==1.;
}
unsigned SamplerInstrument::tempoAuditionPitchCapacity() const noexcept{
    return tempoAuditionRefill_?tempoAuditionRefill_->auditionPitchCapacity():0;
}
bool SamplerInstrument::adoptPreparedTempoPitch(const TempoOnset &key) noexcept{
    if(!key.audition && !canPrepareTempoPitch(key.hz))return false;
    auto *v=editVoice(key.id);
    if(!v || v->stage==Stage::Release)return false;
    if(key.audition ? (!key.pitchTransition || v->midi.context!=key.scope)
                   : (v->playback.scope!=key.scope || v->playback.iteration!=key.cycle))return false;
    if(tempoFollowerMask_)detachTempoFollowers();
    auto &voice=warped_[std::size_t(v-voices_.data())];
    // Already-spectral voices retain their phase, even if they passed unity.
    if(!voice->matchesIdentityVoice(key.origin,key.at,key.offset))return false;
    const auto factor=v->auditionPool?v->auditionPool->pitchFactor(key.hz,sampleRate_):pitchStep(key.hz);
    if(!factor || *factor==1)return false;
    if(!takeTempoProcessor(key,voice)){
        const auto ready=takeTempoLoopEntrance(key,voice,*factor);
        if(auto *pool=tempoPool(key))pool->cancel(key);
        if(!ready)return false;
    }
    v->step=*factor;
    v->position=voice->sourceFrame();
    tempoPreparedPitchStarts_.fetch_add(1,std::memory_order_relaxed);
    return true;
}
bool SamplerInstrument::takeTempoLoopEntrance(const TempoOnset &key,std::unique_ptr<TempoStretchVoice> &voice,double factor) noexcept {
    if(!key.cycle || key.audition)return false;
    auto entranceKey=key;
    entranceKey.cycle=0;
    const auto &seeds=tempoLoopEntrance_.entries;
    for(std::size_t i=0;i<seeds.size();++i){
        const auto &seed=seeds[i];
        if(seed.key!=entranceKey)continue;
        auto &ready=tempoLoopReady_[i];
        if(ready.available && ready.processor && ready.key==entranceKey){
            voice.swap(ready.processor);
            ready.available=false;
            return true;
        }
        return voice->reusePrimedOnset(*seed.processor,key.origin,key.at,key.offset,factor);
    }
    return false;
}
bool SamplerInstrument::sharePreparedTempo(unsigned slot,unsigned owner,const TempoOnset &key,double factor) noexcept {
    if(!tempoSharedBlocks_ || owner>=slot || !voices_[owner].id ||
       (tempoFollowerMask_&(std::uint32_t{1}<<owner)) ||
       !warped_[slot]->canBorrowExactOnset(*warped_[owner],key.origin,key.at,key.offset,factor))return false;
    tempoFollowers_[slot]={owner,0,true};
    tempoFollowerMask_|=std::uint32_t{1}<<slot;
    voices_[slot].position=warped_[owner]->sourceFrame();
    return true;
}
bool SamplerInstrument::startTempoVoice(Voice &v,double hz){
    const auto slot=std::size_t(&v-voices_.data());
    auto &voice=warped_[slot];
    const auto pending=tempoContextId_==v.id;const auto at=pending?tempoContextFrame_:0,origin=pending?tempoContextOrigin_:0;const auto offset=pending?tempoContextOffset_:0;
    const TempoOnset key{v.id,pending?tempoContextScope_:0,origin,at,offset,hz,pending?tempoContextCycle_:0,pending && tempoContextAudition_};tempoContextId_=0;tempoContextAudition_=false;
    if(tempoColdStartCount_ && (tempoColdStarts_[0].key.at!=key.at ||
       tempoColdStarts_[0].key.cycle!=key.cycle))finishColdTempoStarts();
    if(takeTempoProcessor(key,voice)){tempoPreparedStarts_.fetch_add(1,std::memory_order_relaxed);v.position=voice->sourceFrame();return true;}
    auto *pool=tempoPool(key);
    // A live prepared start must never fall back to synchronous priming.
    if(key.audition || !voice)return false;
    const auto reuseReady=[&]{
        // Exact-key delivery takes precedence. Copy a compatible unused
        // preparation without consuming the other note's processor.
        for(const auto &entry:tempoPrepared_.entries)
            if(entry.available && entry.key.canShareScoreStartWith(key) &&
               voice->reusePrimedOnset(*entry.processor,key.origin,key.at,key.offset,v.step))return true;
        return pool && pool->reuseReadyScoreStart(key,*voice,v.step);
    };
    if(pending && (takeTempoLoopEntrance(key,voice,v.step) || reuseReady())){
        if(pool)pool->cancel(key);
        tempoPreparedStarts_.fetch_add(1,std::memory_order_relaxed);
        v.position=voice->sourceFrame();
        return true;
    }
    // The timeline has committed to the synchronous start. A queued or
    // in-flight copy no longer serves this event and can block the next one.
    if(pool && pending)pool->cancel(key);
    tempoPreparationMisses_.fetch_add(1,std::memory_order_relaxed);
    if(tempoSharedBlocks_)for(unsigned owner=0;owner<slot;++owner){
        if(!sharePreparedTempo(unsigned(slot),owner,key,v.step))continue;
        tempoReusedOnsets_.fetch_add(1,std::memory_order_relaxed);
        return true;
    }
    if(tempoNativeStart_ &&
       ((voice->renderState()==tempoNativeStart_->renderState() &&
         voice->reusePrimedOnset(*voice,origin,at,offset,v.step)) ||
        voice->reusePrimedOnset(*tempoNativeStart_,origin,at,offset,v.step))){
        tempoReusedOnsets_.fetch_add(1,std::memory_order_relaxed);
        v.position=voice->sourceFrame();
        return true;
    }
    for(std::size_t i=0;i<settings_.tempoVoices;++i){
        if(&voices_[i]==&v || !voices_[i].id || (tempoFollowerMask_&(std::uint32_t{1}<<i)) ||
           !voice->reusePrimedOnset(*warped_[i],origin,at,offset,v.step))continue;
        tempoReusedOnsets_.fetch_add(1,std::memory_order_relaxed);
        v.position=voice->sourceFrame();
        return true;
    }
    for(std::size_t i=0;i<recentTempoStarts_.size();++i){
        const auto &start=recentTempoStarts_[i];
        if(!start || !voice->reusePrimedOnset(*start,origin,at,offset,v.step))continue;
        nextTempoStart_=(i+1)%recentTempoStarts_.size();
        tempoReusedOnsets_.fetch_add(1,std::memory_order_relaxed);
        v.position=voice->sourceFrame();
        return true;
    }
    if(stageColdTempoStart(v,key))return true;
    return primeColdTempoStart(v,key);
}
bool SamplerInstrument::stageColdTempoStart(Voice &voice,const TempoOnset &key) noexcept {
    const auto slot=std::size_t(&voice-voices_.data());
    auto &processor=*warped_[slot];
    if(!tempoColdWorkers_ || foreignTempo_[slot] || key.audition || key.origin!=key.at ||
       !processor.canStageColdStart(key.at,key.offset,voice.step))return false;

    const auto begin=tempoColdStarts_.begin(),end=begin+tempoColdStartCount_;
    const auto found=std::find_if(begin,end,[&](const auto &group){
        return group.key.offset==key.offset && group.factor==voice.step;
    });
    if(found==end && tempoColdStartCount_==tempoColdStarts_.size()){
        // A fourth independent start uses the original synchronous route.
        finishColdTempoStarts();
        return false;
    }
    // Invalidate any old reusable seed in this slot without reading or
    // changing the independent processor assigned to a helper.
    if(!processor.setOriginFrame(key.origin,key.offset))return false;
    if(found==end){
        auto worker=TempoColdStartWorkers::unavailable;
        if(tempoColdStartCount_ && tempoColdRequestsThisRender_<TempoColdStartWorkers::capacity)
            worker=tempoColdWorkers_->start(key,voice.step);
        *found={key,voice.step,worker};
        ++tempoColdStartCount_;
        if(worker!=TempoColdStartWorkers::unavailable){
            ++tempoColdRequestsThisRender_;
            tempoColdWorkerRequests_.fetch_add(1,std::memory_order_relaxed);
        }
    }
    voice.position=key.offset*sampleRate_;
    voice.coldStartGroup=unsigned(found-begin)+1;
    return true;
}
bool SamplerInstrument::primeColdTempoStart(Voice &v,const TempoOnset &key) noexcept {
    auto &voice=*warped_[std::size_t(&v-voices_.data())];
    if(!voice.setOriginFrame(key.origin,key.offset) || !voice.setPitchFactor(v.step) || !voice.seek(key.at))return false;
    rememberColdTempoStart(v,key);
    return true;
}
void SamplerInstrument::rememberColdTempoStart(Voice &v,const TempoOnset &key) noexcept {
    auto &voice=*warped_[std::size_t(&v-voices_.data())];
    // The original priming state is valid only until this voice renders.
    // Preserve it before the first block so a later start can copy it.
    auto &recent=recentTempoStarts_[nextTempoStart_];
    if(recent && recent->reusePrimedOnset(voice,key.origin,key.at,key.offset,v.step))
        nextTempoStart_=(nextTempoStart_+1)%recentTempoStarts_.size();
    v.position=voice.sourceFrame();
}
std::uint32_t SamplerInstrument::finishColdTempoGroup(unsigned i) noexcept {
    std::uint32_t leaders=0;
    auto &group=tempoColdStarts_[i];
    TempoStretchVoice *leader=nullptr;
    unsigned leaderSlot=0;
    for(unsigned slot=0;slot<settings_.tempoVoices;++slot){
        auto &voice=voices_[slot];
        if(voice.coldStartGroup!=i+1)continue;
        voice.coldStartGroup=0;
        if(!voice.id)continue;
        auto &processor=warped_[slot];
        const auto &key=group.key;
        if(leader && (sharePreparedTempo(slot,leaderSlot,key,voice.step) ||
                      processor->reusePrimedOnset(*leader,key.origin,key.at,key.offset,voice.step))){
            tempoReusedOnsets_.fetch_add(1,std::memory_order_relaxed);
            voice.position=leader->sourceFrame();
            processor->setComputationLane(unsigned((slot*5)%8));
            continue;
        }
        const auto worker=std::exchange(group.worker,TempoColdStartWorkers::unavailable);
        const auto taken=tempoColdWorkers_->take(worker,processor,key,voice.step);
        if(taken!=TempoColdStartWorkers::Take::Unavailable){
            auto &counter=taken==TempoColdStartWorkers::Take::Partial
                ? tempoColdWorkerPartialTakes_ : tempoColdWorkerFullTakes_;
            counter.fetch_add(1,std::memory_order_relaxed);
            rememberColdTempoStart(voice,key);
        }else if(!primeColdTempoStart(voice,key)){
            voice.id=0;
            resamplingError_=true;
            continue;
        }
        processor->setComputationLane(unsigned((slot*5)%8));
        leaders|=std::uint32_t{1}<<slot;
        leader=processor.get();
        leaderSlot=slot;
    }
    // All members can have been released or stolen before any audio.
    tempoColdWorkers_->cancel(group.worker);
    return leaders;
}
void SamplerInstrument::finishColdTempoStarts() noexcept {
    const auto count=std::exchange(tempoColdStartCount_,0u);
    for(unsigned i=0;i<count;++i)finishColdTempoGroup(i);
}
void SamplerInstrument::cancelColdTempoWorkers() noexcept {
    for(unsigned i=0;i<tempoColdStartCount_;++i){
        auto &group=tempoColdStarts_[i];
        tempoColdWorkers_->cancel(std::exchange(group.worker,TempoColdStartWorkers::unavailable));
    }
}
}
