// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackCompiler.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
namespace cw {
struct PlaybackCompiler::Impl {
    struct Request {
        std::uint64_t ticket;
        std::shared_ptr<const Document> before,after;
        PlaybackCompileContext context;
        bool loopBoundary;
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
            running.store(request->ticket,std::memory_order_release);
            auto result=std::make_unique<Result>();result->ticket=request->ticket;result->generation=request->context.generation;
            result->loopBoundary=request->loopBoundary;result->sourceChange=!compatiblePlaybackDocuments(*request->before,*request->after) && compatiblePlaybackUpdate(*request->before,*request->after,request->context.allowNative);result->after=request->after;result->compilerThread=std::this_thread::get_id();
            const auto start=std::chrono::steady_clock::now();
            try{
                result->update=compilePlaybackChange(*request->before,*request->after,request->context,request->loopBoundary,{&revision,request->ticket});
                if(!result->update)result->error="Playback update requires a compatible source and routing graph.";
            }catch(const PlaybackCompileCancelled &){cancelled.fetch_add(1,std::memory_order_relaxed);result.reset();}
            catch(const std::exception &e){result->error=e.what();}
            if(result)result->milliseconds=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
            std::unique_ptr<Result> displaced;
            {std::lock_guard lock(mutex);if(result && request->ticket==revision.load(std::memory_order_acquire)){displaced=std::move(ready);ready=std::move(result);}}
            running.store(0,std::memory_order_release);
            // Large retired plans/snapshots are destroyed outside the mutex and off the audio thread.
        }
    }
};
PlaybackCompiler::PlaybackCompiler():impl_(std::make_unique<Impl>()){}
PlaybackCompiler::~PlaybackCompiler()=default;
std::uint64_t PlaybackCompiler::submit(std::shared_ptr<const Document> before,std::shared_ptr<const Document> after,PlaybackCompileContext context,bool loopBoundary){
    if(!before || !after)throw std::invalid_argument("Missing playback document snapshot");
    auto &p=*impl_;const auto ticket=p.revision.fetch_add(1,std::memory_order_acq_rel)+1;
    std::optional<Impl::Request> displaced;std::unique_ptr<Result> result;
    {std::lock_guard lock(p.mutex);displaced=std::move(p.pending);p.pending=Impl::Request{ticket,std::move(before),std::move(after),std::move(context),loopBoundary};result=std::move(p.ready);}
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
}
