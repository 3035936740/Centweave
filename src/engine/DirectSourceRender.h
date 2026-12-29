// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/ScopedDspDenormals.h"
#include "instruments/IInstrument.h"
#include "platform/RealtimeScheduling.h"
#include "plugins/PluginLocalContext.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <exception>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

namespace cw {
// A worker owns one source or a range of insert slots at a time.
// The audio owner rejoins before reading the result or touching the
// receivers again, including during unwinding.
class DirectSourceRender {
    enum State : unsigned { idle, posted, processing, complete, stopping };
    alignas(64) std::atomic<unsigned> state_{idle};
    using Buffer=std::array<float,512>;
    using Render=void (*)(void *,std::size_t,Buffer &);
    Render render_=nullptr;
    void *context_=nullptr;
    std::size_t index_=0;
    std::exception_ptr error_;
#ifdef CW_WIN64_PLUGIN_CONTEXT
    bool shortPeriod_=false;
#endif
    alignas(64) Buffer audio_{};
    std::thread worker_;

    void run(bool realtime,bool parallelMix) noexcept {
        // An export should never contend for realtime scheduling with
        // the user's running audio device.
        std::optional<MixThreadScheduling> priority;
        if(realtime)priority.emplace(parallelMix);
        ScopedDspDenormals denormals;
#ifdef CW_WIN64_PLUGIN_CONTEXT
        // These lanes can survive a live instrument replacement.
        PluginLocalContext::deviceStarted(true);
#endif
        for(;;){
            auto state=state_.load(std::memory_order_acquire);
            if(state==stopping)break;
            if(state!=posted){
                state_.wait(state,std::memory_order_acquire);
                continue;
            }
            if(!state_.compare_exchange_strong(state,processing,std::memory_order_acquire))continue;
#ifdef CW_WIN64_PLUGIN_CONTEXT
            if(priority)priority->shortPeriod(shortPeriod_);
#endif
            try{render_(context_,index_,audio_);}
            catch(...){error_=std::current_exception();}
            state_.store(complete,std::memory_order_release);
            state_.notify_one();
        }
#ifdef CW_WIN64_PLUGIN_CONTEXT
        PluginLocalContext::deviceStopped();
#endif
    }
    bool finish() noexcept {
        // If the worker hasn't started yet, reclaim the call and do it
        // inline. Never wait for a reschedule just to begin processing.
        unsigned state=posted;
        if(state_.compare_exchange_strong(state,idle,std::memory_order_acquire))return false;
        while(state==processing){
            state_.wait(processing,std::memory_order_acquire);
            state=state_.load(std::memory_order_acquire);
        }
        state_.store(idle,std::memory_order_relaxed);
        return true;
    }
public:
#ifdef CW_WIN64_PLUGIN_CONTEXT
    // The owner changes this only between joined jobs. The release of
    // 'posted' publishes it with the other request fields. Reclaimed work
    // stays on its caller at that caller's existing priority.
    void shortPeriod(bool active) noexcept {shortPeriod_=active;}
#endif
    // The normal low-latency path stays immediate. If several native
    // instruments feed long insert chains, reserve one processing block
    // so the instruments can render concurrently with the previous
    // block's effects. Never stack it on top of a bridge / user buffer.
    static constexpr unsigned overlapFrames(unsigned instruments,unsigned strips,
                                            unsigned sources,unsigned inserts,unsigned total) noexcept {
        constexpr unsigned block=256;
        if(instruments<3 || strips<2 || sources>=block || inserts<16*block || total>480000-block)
            return 0;
        return block;
    }
    // The first slice already has its transport stamp. A single-output
    // receiver reports restart coverage for its most recent call only.
    // Return the valid prefix of the entire segment to the restart fade.
    template<class Stamp>
    static unsigned renderControlGrid(IInstrument &source,Buffer &audio,std::uint64_t frame,int count,Stamp stamp) {
        assert(count>0 && std::size_t(count)*2<=audio.size());
        int at=0;
        while(at<count){
            const int length=std::min(count-at,32-int((frame+at)%32));
            if(at)stamp(at,length);
            if(source.processingSuspendedForRestart())break;
            source.render(audio.data()+2*at,length);
            if(source.processingSuspendedForRestart()){
                at+=source.completedAudioBeforeRestart()?length:int(std::min(unsigned(length),source.restartRenderPrefix()));
                break;
            }
            at+=length;
        }
        if(at<count)std::fill_n(audio.data()+2*at,2*(count-at),0.f);
        return unsigned(at);
    }
    explicit DirectSourceRender(bool realtime=true,bool parallelMix=false)
        :worker_([this,realtime,parallelMix]{run(realtime,parallelMix);}){}
    ~DirectSourceRender(){
        state_.store(stopping,std::memory_order_release);
        state_.notify_one();
        worker_.join();
    }
    // Stack guard on the audio owner. The referenced source / chain
    // callable must outlive its guard. No heap-backed function wrappers.
    class Block {
        DirectSourceRender *owner=nullptr;
        int frames_=0;
        void post(DirectSourceRender &worker,Render render,void *ctx,std::size_t index) noexcept {
            assert(!owner);
            owner=&worker;
            worker.render_=render;
            worker.context_=ctx;
            worker.index_=index;
            worker.state_.store(posted,std::memory_order_release);
            worker.state_.notify_one();
        }
    public:
        Block()=default;
        Block(const Block &)=delete;
        Block &operator=(const Block &)=delete;
        explicit operator bool() const noexcept {return owner!=nullptr;}
        bool ready() const noexcept {return owner && owner->state_.load(std::memory_order_acquire)==complete;}
        void begin(DirectSourceRender &worker,IInstrument &source,int frames) noexcept {
            assert(frames>0 && std::size_t(frames)*2<=worker.audio_.size());
            frames_=frames;
            post(worker,[](void *ctx,std::size_t count,Buffer &audio){
                static_cast<IInstrument *>(ctx)->render(audio.data(),int(count));
            },&source,std::size_t(frames));
        }
        // Inserts write to their own strip. For a source, collect() copies
        // the assembled sub-blocks out of this worker's private buffer.
        template<class Task> void beginTask(DirectSourceRender &worker,Task &task,std::size_t index,int frames=0) noexcept {
            assert(frames>=0 && std::size_t(frames)*2<=worker.audio_.size());
            frames_=frames;
            post(worker,[](void *ctx,std::size_t i,Buffer &audio){
                (*static_cast<const Task *>(ctx))(i,audio);
            },&task,index);
        }
        void collect(float *output=nullptr){
            assert(owner && (frames_>0)==bool(output));
            auto &worker=*owner;
            owner=nullptr;
            if(!worker.finish())worker.render_(worker.context_,worker.index_,worker.audio_);
            else if(worker.error_)std::rethrow_exception(std::exchange(worker.error_,{}));
            if(output)std::copy_n(worker.audio_.data(),2*frames_,output);
        }
        ~Block(){if(owner){owner->finish();owner->error_={};}}
    };
};
} // namespace cw
