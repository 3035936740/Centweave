// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackCompiler.h"
#include "engine/Sf2RestorePreparation.h"
#include "engine/SamplerTempoPreparation.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
namespace cw {
bool onlyMidiEventsAndPluginRoutesChanged(const Document &before,const Document &after){
    if(before.patterns.size()!=after.patterns.size() || before.channels.size()!=after.channels.size() ||
       before.mixer.size()!=after.mixer.size())return false;
    const auto sameEvents=[](const Pattern &a,const Pattern &b){
        return a.midiControls==b.midiControls && a.midiSysEx==b.midiSysEx;
    };
    if(std::equal(before.patterns.begin(),before.patterns.end(),after.patterns.begin(),sameEvents))return false;
    // Compare the rest of the authored document on the compiler thread.
    auto normalized=after;
    for(std::size_t i=0;i<before.patterns.size();++i) {
        normalized.patterns[i].midiControls=before.patterns[i].midiControls;
        normalized.patterns[i].midiSysEx=before.patterns[i].midiSysEx;
    }
    for(std::size_t channel=0;channel<before.channels.size();++channel){
        const auto &prior=before.channels[channel];
        auto &next=normalized.channels[channel];
        next.pluginOutputRoutes=prior.pluginOutputRoutes;
        next.pluginOutputIds=prior.pluginOutputIds;
        next.vst3OutputIdentities=prior.vst3OutputIdentities;
    }
    for(std::size_t bus=0;bus<before.mixer.size();++bus){
        const auto &prior=before.mixer[bus].effects;
        auto &next=normalized.mixer[bus].effects;
        if(prior.size()!=next.size())return false;
        for(std::size_t slot=0;slot<prior.size();++slot)next[slot].inputRoutes=prior[slot].inputRoutes;
    }
    return normalized==before;
}
struct PlaybackCompiler::Impl {
    struct Request {
        std::shared_ptr<const Document> before;
        PlaybackCompileContext context;
        std::unique_ptr<Result> result;
    };
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping=false;
    std::optional<Request> pending;
    std::unique_ptr<Result> ready;
    std::atomic<std::uint64_t> revision{0},running{0},cancelled{0};
    std::thread worker;
    Impl():worker([this]{run();}){}
    ~Impl(){
        revision.fetch_add(1,std::memory_order_acq_rel);
        {std::lock_guard lock(mutex);stopping=true;}
        wake.notify_one();worker.join();
    }
    void run(){
        for(;;){
            std::optional<Request> request;
            {std::unique_lock lock(mutex);wake.wait(lock,[&]{return stopping || pending.has_value();});
                if(stopping)return;request=std::move(pending);pending.reset();}
            auto result=std::move(request->result);
            const auto ticket=result->ticket;
            running.store(ticket,std::memory_order_release);
            result->compilerThread=std::this_thread::get_id();
            const auto start=std::chrono::steady_clock::now();
            try{
                const auto &after=*result->after;
                const auto &context=request->context;
                const PlaybackCancellation cancel{&revision,ticket};
                cancel.check();
                if(!request->before){
                    const auto live=AudioEngine::liveArrangementScore(after);
                    result->stoppedScore=std::make_unique<RenderPlan>(
                        compilePlayback(live?*live:after,context.rate,cancel));
                    result->error.clear();
                }else{
                    const auto &before=*request->before;
                    result->sourceChange=context.prepareLoopActivation ||
                        (!compatiblePlaybackDocuments(before,after) && compatiblePlaybackUpdate(before,after,context.allowNative));
                    cancel.check();
                    result->midiEventsOnly=!result->loopBoundary && !result->sourceChange &&
                                           onlyMidiEventsAndPluginRoutesChanged(before,after);
                    result->update=compilePlaybackChange(before,after,context,result->loopBoundary,cancel);
                    if(result->update)prepareBuiltinSourceReplacement(*result->update,before,context,cancel);
                    if(result->update)prepareAutomaticSf2Restore(*result->update,before,after,context,cancel);
                    if(result->update)prepareLinearTempoOnsets(*result->update,after,context,cancel);
                    if(!result->update)result->error="Playback update requires a compatible source and routing graph.";
                    else result->error.clear();
                }
            }catch(const PlaybackCompileCancelled &){cancelled.fetch_add(1,std::memory_order_relaxed);result.reset();}
            catch(const SourceLoopWindowMiss &miss){result->retryMidi=true;result->retryAfterLoop=miss.cursor;result->error.clear();}
            catch(const PlaybackCompileStale &){result->retryMidi=true;result->error.clear();}
            catch(const std::exception &e){
                // Keep the preallocated diagnostic if copying e.what() fails.
                try{if(*e.what())result->error=e.what();}catch(...){}
            }
            catch(...){/* Retain the default diagnostic for unknown exceptions. */}
            if(result)result->milliseconds=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
            std::unique_ptr<Result> displaced;
            {std::lock_guard lock(mutex);if(result && ticket==revision.load(std::memory_order_acquire)){displaced=std::move(ready);ready=std::move(result);}}
            running.store(0,std::memory_order_release);
            // Large retired plans/snapshots are destroyed outside the mutex and off the audio thread.
        }
    }
};
PlaybackCompiler::PlaybackCompiler():impl_(std::make_unique<Impl>()){}
PlaybackCompiler::~PlaybackCompiler()=default;
std::uint64_t PlaybackCompiler::submit(std::shared_ptr<const Document> before,std::shared_ptr<const Document> after,PlaybackCompileContext context,bool loopBoundary){
    if(!before || !after)throw std::invalid_argument("Missing playback document snapshot");
    return enqueue(std::move(before),std::move(after),std::move(context),loopBoundary);
}
std::uint64_t PlaybackCompiler::submitStopped(std::shared_ptr<const Document> after,double rate){
    if(!after || !(rate>0))throw std::invalid_argument("Missing stopped score or sample rate");
    PlaybackCompileContext context;
    context.rate=rate;
    return enqueue({},std::move(after),std::move(context),false);
}
std::uint64_t PlaybackCompiler::enqueue(std::shared_ptr<const Document> before,std::shared_ptr<const Document> after,
                                        PlaybackCompileContext context,bool loopBoundary){
    // Allocate on the caller before superseding a published or running request.
    // The worker can report allocation failure using this result and diagnostic.
    auto prepared=std::make_unique<Result>();
    prepared->error="Playback preparation failed.";
    prepared->generation=context.generation;
    prepared->loopBoundary=loopBoundary;
    prepared->after=std::move(after);
    auto &p=*impl_;const auto ticket=p.revision.fetch_add(1,std::memory_order_acq_rel)+1;
    prepared->ticket=ticket;
    std::optional<Impl::Request> displaced;std::unique_ptr<Result> result;
    {std::lock_guard lock(p.mutex);displaced=std::move(p.pending);p.pending=Impl::Request{std::move(before),std::move(context),std::move(prepared)};result=std::move(p.ready);}
    p.wake.notify_one();return ticket;
}
void PlaybackCompiler::cancel(){
    auto &p=*impl_;p.revision.fetch_add(1,std::memory_order_acq_rel);
    std::optional<Impl::Request> displaced;std::unique_ptr<Result> result;
    {std::lock_guard lock(p.mutex);displaced=std::move(p.pending);p.pending.reset();result=std::move(p.ready);}
}
std::unique_ptr<PlaybackCompiler::Result> PlaybackCompiler::take(){
    std::unique_lock lock(impl_->mutex,std::try_to_lock);if(!lock)return {};return std::move(impl_->ready);
}
std::uint64_t PlaybackCompiler::runningTicket() const noexcept {return impl_->running.load(std::memory_order_acquire);}
std::uint64_t PlaybackCompiler::cancelledJobs() const noexcept {return impl_->cancelled.load(std::memory_order_relaxed);}
LoopPlaybackPreview::LoopPlaybackPreview(AudioEngine &engine,std::shared_ptr<const Document> actual,Kind kind)
    :engine_(engine),kind_(kind),actual_(std::move(actual)),desired_(actual_),generation_(engine.playbackGeneration()){
    if(!actual_)throw std::invalid_argument("Missing loop preview baseline");
}
LoopPlaybackPreview::~LoopPlaybackPreview(){compiler_.cancel();if(queued_)queued_->cancel();}
void LoopPlaybackPreview::fail(std::string error){compiler_.cancel();ticket_=0;ready_.reset();if(queued_)queued_->cancel();error_=std::move(error);}
void LoopPlaybackPreview::request(std::shared_ptr<const Document> desired,bool cancelUnapplied){
    if(!desired)throw std::invalid_argument("Missing loop preview snapshot");
    if(*desired_==*desired)return;
    desired_=std::move(desired);error_.clear();restoring_=false;boundaryFallback_=false;
    if(cancelUnapplied){
        compiler_.cancel();ticket_=0;ready_.reset();
        if(queued_)queued_->cancel();
    }
}
void LoopPlaybackPreview::restore(std::shared_ptr<const Document> baseline){
    if(!baseline)throw std::invalid_argument("Missing loop preview restoration");
    if(restoring_ && *desired_==*baseline)return;
    desired_=std::move(baseline);restoring_=true;error_.clear();
    compiler_.cancel();ticket_=0;ready_.reset();if(queued_)queued_->cancel();
}
void LoopPlaybackPreview::retry(){error_.clear();}
void LoopPlaybackPreview::resetStopped(){
    compiler_.cancel();ticket_=0;ready_.reset();
    if(queued_){if(queued_->phase()==LoopPlaybackPublication::Phase::Adopted){actual_=queuedAfter_;++adoptions_;queued_.reset();}else queued_->cancel();}
    if(!engine_.playbackUpdatePending())queued_.reset();
    if(!queued_)queuedAfter_.reset();
    desired_=actual_;restoring_=false;error_.clear();generation_=engine_.playbackGeneration();
}
void LoopPlaybackPreview::pump(){
    // Only this owner pumps SDK control callbacks/reclamation. Audio never waits.
    try{engine_.mainThreadTick();}catch(const std::exception &e){fail(e.what());return;}
    if(engine_.playbackGeneration()!=generation_){fail("Loop preview engine changed; stop and prepare the committed project.");if(queued_)queued_->cancel();return;}
    if(queued_){
        using Phase=LoopPlaybackPublication::Phase;
        // Cancel the displaced preview, not the replacement restoration plan.
        // Result::after retains the exact desired snapshot submitted to compile.
        if(restoring_ && queuedAfter_!=desired_)queued_->cancel();
        const auto phase=queued_->phase();
        if(phase==Phase::Queued || phase==Phase::Applying || (phase==Phase::Cancelled && engine_.playbackUpdatePending()))return;
        if(phase==Phase::Adopted){actual_=queuedAfter_;++adoptions_;}
        const bool failed=phase==Phase::Failed,unexpected=phase==Phase::Rejected && !restoring_;
        const bool retryBoundary=unexpected && queuedLive_ && queuedAfter_==desired_;
        queued_.reset();queuedAfter_.reset();
        if(failed){fail("Loop preview audio failed; stop and prepare the committed project.");return;}
        if(retryBoundary)boundaryFallback_=true;
        else if(unexpected){fail("Loop preview publication rejected; original playback retained.");return;}
    }
    if(!error_.empty())return;
    if(auto result=compiler_.take())if(result->ticket==ticket_)ready_=std::move(result);
    if(ready_){
        const bool live=kind_==Kind::LiveEdit && !ready_->loopBoundary;
        if(live && (ready_->retryMidi || !ready_->error.empty())){
            boundaryFallback_=true;ready_.reset();ticket_=0;
        }else if(ready_->retryMidi){ready_.reset();ticket_=0;}
        else if(!ready_->error.empty()){fail(ready_->error);return;}
        else {
            try{
                if(!ready_->update)throw std::runtime_error("Loop preview has no compiled plan");
                if(!ready_->update->loopPublication)ready_->update->loopPublication=std::make_shared<LoopPlaybackPublication>();
                ready_->update->automationOnlyLoop=kind_==Kind::Automation;
                // A linear score edit needs the same claim/cancel acknowledgement
                // as a future MIDI edit. Never advance actual_ on enqueue alone.
                queuedLive_=live && !ready_->update->loopBoundary;
                if(queuedLive_ && !ready_->update->hasGuardedNativeUpdate())
                    ready_->update->futureMidiPublication=true;
                const auto receipt=ready_->update->loopPublication;
                const auto result=engine_.queueCompiledPlayback(ready_->update,ready_->generation);
                if(result==PlaybackQueueResult::Busy)return;
                if(result==PlaybackQueueResult::Queued){queued_=receipt;queuedAfter_=ready_->after;ready_.reset();ticket_=0;return;}
                if(queuedLive_){boundaryFallback_=true;ready_.reset();ticket_=0;}
                else if(result==PlaybackQueueResult::Stale){ready_.reset();ticket_=0;}
                else {fail("Loop preview exceeds the current playback graph; snapshot retained.");return;}
            }catch(const std::exception &e){fail(e.what());return;}
        }
    }
    if(ticket_ || engine_.playbackUpdatePending())return;
    if(*actual_==*desired_){restoring_=false;return;}
    // Recording and restoration still require a complete loop. For ordinary
    // edits publish at the next safe block, falling back for private MIDI state.
    const bool atBoundary=kind_!=Kind::LiveEdit || restoring_ || boundaryFallback_;
    try{auto context=engine_.playbackCompileContext();ticket_=compiler_.submit(actual_,desired_,std::move(context),atBoundary);}
    catch(const std::exception &e){fail(e.what());}
}
}
