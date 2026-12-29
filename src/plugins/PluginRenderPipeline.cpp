// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginRenderPipeline.h"
#include "platform/RealtimeScheduling.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <chrono>
#include <cmath>
#include <iostream>
#include <optional>
#include <future>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
namespace cw {
namespace {
std::atomic<void (*)() noexcept> pluginRestartWakeup{nullptr};
}

void setPluginRestartWakeup(void (*wake)() noexcept) noexcept {
    pluginRestartWakeup.store(wake,std::memory_order_release);
}
void notifyPluginRestartOwner() noexcept {
    if(const auto wake=pluginRestartWakeup.load(std::memory_order_acquire))wake();
}
struct PluginRenderStandby::Storage {
    static constexpr unsigned capacity=64;
    struct Job {
        worker::RenderRequest wire;
        std::uint64_t due=0,enqueued=0,loopOffset=0;
        unsigned validFrames=0;
        bool requestsRestart=false,replay=false;
        std::vector<std::array<float,512>> output;
    };
    std::array<Job,capacity> jobs{};
};
PluginRenderStandby::PluginRenderStandby():storage_(std::make_unique<Storage>()){
    // A sum and one main output cover the common case. Extra buses are
    // allocated by the owner once the replacement publishes its layout.
    for(auto &job:storage_->jobs)job.output.resize(2);
}
PluginRenderStandby::~PluginRenderStandby()=default;

struct PluginRenderPipeline::Impl {
    using Storage=PluginRenderStandby::Storage;
    static constexpr auto capacity=Storage::capacity;
    const unsigned latency,ringFrames;
    PluginWorkerAudioClient &client;
    const std::thread::id owner=std::this_thread::get_id();
    std::unique_ptr<Storage> storage;
    std::array<Storage::Job,capacity> &jobs=storage->jobs;
    Storage::Job partial{};
    std::vector<std::vector<float>> ring;
    std::vector<std::array<float,512>> last;
    std::vector<unsigned char> ready;
    std::array<float,512> result{},bus{};
    std::uint64_t clock=0,discardOutputBefore=0;unsigned lastFrames=0,lastRenderPrefix=0;
    bool restartAudioExhausted=false;
    std::atomic<bool> restartReplySeen{false};
    std::atomic<std::uint64_t> restartTransportCut{UINT64_MAX};
    // Set by the dispatcher after the final worker RPC leaves the client idle.
    // The remaining local queue can retire while the control owner saves state.
    std::atomic<bool> restartWorkerIdle{false};
    bool restarting() const noexcept {
        // The dispatcher closes this gate before invalidating the client's
        // MIDI metadata and after publishing the last readable PCM reply.
        return restartWorkerIdle.load(std::memory_order_acquire) ||
               restartReplySeen.load(std::memory_order_acquire) || client.restartPending();
    }
    // Device callback publishes jobs; dispatcher publishes completed audio. A slot
    // is not reusable until the callback has copied all buses into the delay ring.
    std::atomic<std::uint64_t> written{0},completed{0},settled{0},consumed{0};
    std::atomic<bool> finishing{false},workerFailed{false},completionWaiting{false};
    std::atomic<std::uint64_t> maxRoundTripNs{0},maxQueueNs{0},flightStamp{0};
    std::atomic<bool> failureLatched{false};
    std::uint64_t failureClock=0,failureDue=0,failureQueued=0,failureRoundTripNs=0;Failure latchedFailure=Failure::None;
    // Auto-reset wake flag: set by the device callback without locks or syscalls
    // beyond a futex/WaitOnAddress wake, cleared by the dispatcher.
    std::atomic<std::uint32_t> wake{0};std::thread dispatcher;Failure failure=Failure::None;
    void signal() noexcept {wake.store(1,std::memory_order_release);wake.notify_one();}
    struct CompletionWait {
        Impl &pipeline;
        explicit CompletionWait(Impl &p):pipeline(p){p.completionWaiting.store(true,std::memory_order_release);}
        ~CompletionWait(){pipeline.completionWaiting.store(false,std::memory_order_release);}
        void waitBriefly([[maybe_unused]] std::uint64_t observed) const noexcept {
#ifdef _WIN32
            static_assert(sizeof(pipeline.settled)==sizeof(std::uint64_t));
            // Compare with the value from before the readiness check. A reply
            // published between that check and the wait must return immediately.
            WaitOnAddress(&pipeline.settled,&observed,sizeof(observed),1);
#else
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
        }
    };
    bool waitForPreparation(std::uint32_t timeoutMs,std::stop_token cancel,
                            std::optional<std::uint64_t> outputEnd={}) {
        CompletionWait waiting(*this);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeoutMs);
        const auto end=written.load(std::memory_order_acquire);
        for(;;){
            if(cancel.stop_requested()){failure=Failure::PreparationCancelled;return false;}
            if(workerFailed.load(std::memory_order_acquire)){failure=Failure::WorkerFailure;return false;}
            // The owner can recycle a completed slot before restart publication settles.
            // Only the final drain needs to wait for that publication as well.
            const auto observed=settled.load(std::memory_order_acquire);
            const auto next=outputEnd?completed.load(std::memory_order_acquire):observed;
            if(next==end || (outputEnd && jobs[next%capacity].due>=*outputEnd))return true;
            if(std::chrono::steady_clock::now()>=deadline){failure=Failure::PreparationTimeout;return false;}
            waiting.waitBriefly(observed);
        }
    }
    Impl(PluginWorkerAudioClient &c,unsigned delay,std::unique_ptr<Storage> prepared)
        :latency(delay),ringFrames(delay+512),client(c),
         storage(prepared?std::move(prepared):std::make_unique<Storage>()){
        if(delay<512 || delay>32768 || delay%256)throw std::invalid_argument("Invalid bridge latency");
        const auto buses=client.outputBusInfo().size();
        ring.resize(buses+1);
        last.resize(buses);
        for(auto &job:jobs)job.output.resize(buses+1);
        ready.assign(ringFrames,0);for(auto &page:ring)page.assign(ringFrames*2,0);
        partial.wire.frames=0;
        dispatcher=std::thread([this]{dispatch();});
    }
    ~Impl(){finishing.store(true,std::memory_order_release);signal();dispatcher.join();}
    static std::uint64_t nowNs() noexcept {return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
    void captureFailure(){
        if(failure==Failure::None || failureLatched.load(std::memory_order_relaxed))return;
        const auto read=consumed.load(std::memory_order_relaxed),write=written.load(std::memory_order_acquire);
        failureClock=clock;failureQueued=write-read;failureDue=read!=write?jobs[read%capacity].due:0;latchedFailure=failure;
        if(const auto stamp=flightStamp.load(std::memory_order_acquire))failureRoundTripNs=nowNs()-stamp;
        failureLatched.store(true,std::memory_order_release);
    }
    bool canPair(const Storage::Job &first,const Storage::Job &second) const noexcept{
        const auto &a=first.wire;
        const auto &b=second.wire;
        if(!first.replay || !second.replay || a.frames!=256 || b.frames!=256 ||
           a.eventCount || b.eventCount || a.touchGuard || b.touchGuard ||
           a.tempoIncrement || b.tempoIncrement || a.bpm!=b.bpm ||
           first.loopOffset!=second.loopOffset || a.projectFrame+256!=b.projectFrame ||
           worker::transportSampleAt(a.transportSample,256)!=b.transportSample ||
           a.numerator!=b.numerator ||
           a.denominator!=b.denominator || a.playing!=b.playing || a.looping!=b.looping ||
           a.loopBegin!=b.loopBegin || a.loopEnd!=b.loopEnd ||
           a.clockFrame!=b.clockFrame || a.clockFrames!=b.clockFrames ||
           a.clockStamp!=b.clockStamp || a.clockRate!=b.clockRate)
            return false;
        const auto equalInput=[](const auto &x,const auto &y){
            return !std::memcmp(x.data(),y.data(),x.size()*sizeof(float));
        };
        const auto inputCount=client.inputBusInfo().size();
        if(inputCount && !equalInput(a.input,b.input))return false;
        for(std::size_t i=1;i<inputCount;++i)
            if(!equalInput(a.auxiliaryInputs[i-1],b.auxiliaryInputs[i-1]))return false;
        return true;
    }
    void dispatch() noexcept {
        RealtimeScheduling scheduling;std::uint64_t next=0;
        for(;;){
            if(finishing.load(std::memory_order_acquire))return;
            const auto end=written.load(std::memory_order_acquire);
            if(next==end){
                // Acquire a queued notification before clearing it. Then either
                // reload the queue or wait for a producer to publish a new job.
                if(!wake.exchange(0,std::memory_order_acquire))wake.wait(0,std::memory_order_acquire);
                continue;
            }
            auto &job=jobs[next%capacity];
            unsigned processed=1;
            auto restartAfterReply=worker::RestartNotification::None;
            if(restartWorkerIdle.load(std::memory_order_relaxed) || client.restartPending()){
                // The worker already closed this instance's processing gate.
                // Publish the missing interval locally so the audio clock
                // still advances and earlier valid replies remain readable.
                job.validFrames=0;
            }else{
                const auto begin=nowNs();maxQueueNs.store(std::max(maxQueueNs.load(std::memory_order_relaxed),begin-job.enqueued),std::memory_order_relaxed);
                flightStamp.store(begin,std::memory_order_release);
                auto &following=jobs[(next+1)%capacity];
                const bool pair=end-next>=2 && canPair(job,following);
                if(!client.submit(job.wire,pair?&following.wire:nullptr)){
                    workerFailed.store(true,std::memory_order_release);return;
                }
                std::uint32_t voices=0;
                const auto outputCount=client.outputBusInfo().size();
                const auto outputs=std::span(job.output).subspan(1,outputCount);
                PluginWorkerAudioClient::ReplaySuccessor successor;
                if(pair){
                    successor.stereo=following.output[0].data();
                    successor.outputBuses=std::span(following.output).subspan(1,outputCount);
                }
                for(;;){
                    if(finishing.load(std::memory_order_acquire))return;
                    const auto status=client.wait(job.output[0].data(),voices,5,&restartAfterReply,outputs,
                                                  pair?&successor:nullptr);
                    if(status==PluginWorkerAudioClient::Result::Failed){workerFailed.store(true,std::memory_order_release);return;}
                    if(status==PluginWorkerAudioClient::Result::Ready)break;
                }
                maxRoundTripNs.store(std::max(maxRoundTripNs.load(std::memory_order_relaxed),nowNs()-begin),std::memory_order_relaxed);
                flightStamp.store(0,std::memory_order_release);
                job.validFrames=client.renderedFrames();
                if(successor.processed){
                    following.validFrames=successor.frames;
                    following.requestsRestart=restartAfterReply==worker::RestartNotification::Suspend;
                    processed=2;
                }
            }
            // The audio owner must see the restart and its PCM together.
            job.requestsRestart=processed==1 && restartAfterReply==worker::RestartNotification::Suspend;
            if(restartAfterReply==worker::RestartNotification::Suspend){
                const auto &lastReply=jobs[(next+processed-1)%capacity];
                const auto &request=lastReply.wire;
                if(!request.playing || request.transportSample<0 || request.transportSample!=request.projectFrame ||
                   lastReply.validFrames>request.frames || lastReply.loopOffset>=UINT64_MAX-std::uint64_t(request.transportSample)-lastReply.validFrames)
                    restartTransportCut.store(UINT64_MAX,std::memory_order_release);
                else restartTransportCut.store(lastReply.loopOffset+std::uint64_t(request.transportSample)+lastReply.validFrames,
                                               std::memory_order_release);
            }
            next+=processed;completed.store(next,std::memory_order_release);
            // Expose the restart only once the triggering reply can be read.
            if(restartAfterReply==worker::RestartNotification::Suspend)
                restartWorkerIdle.store(true,std::memory_order_release);
            client.publishRestart(restartAfterReply);
            settled.store(next,std::memory_order_release);
#ifdef _WIN32
            // Only preparation and control-thread snapshots wait here.
            // The device callback never waits for completion.
            if(completionWaiting.load(std::memory_order_acquire))WakeByAddressAll(&settled);
#endif
            if(restartAfterReply!=worker::RestartNotification::None)notifyPluginRestartOwner();
        }
    }
    void flushPartial(){
        if(!partial.wire.frames)return;
        if(client.restartPending()){
            // The worker has already suspended this instance. A partial
            // packet can no longer update its DSP or produce audio.
            partial.wire.frames=0;partial.wire.eventCount=0;partial.wire.sysex.clear();
            return;
        }
        const auto write=written.load(std::memory_order_relaxed);
        if(write-consumed.load(std::memory_order_acquire)==capacity){failure=Failure::QueueOverflow;return;}
        auto &job=jobs[write%capacity];auto &w=job.wire;const auto &r=partial.wire;
        w.sysex.size=r.sysex.size;w.sysex.messages=r.sysex.messages;std::copy_n(r.sysex.data.begin(),r.sysex.size,w.sysex.data.begin());
        w.frames=r.frames;w.eventCount=r.eventCount;std::copy_n(r.events.begin(),w.eventCount,w.events.begin());std::copy_n(r.input.begin(),w.frames*2,w.input.begin());
        for(std::size_t input=1;input<client.inputBusInfo().size();++input)std::copy_n(r.auxiliaryInputs[input-1].begin(),w.frames*2,w.auxiliaryInputs[input-1].begin());
        w.bpm=r.bpm;w.beat=r.beat;w.tempoIncrement=r.tempoIncrement;w.loopBegin=r.loopBegin;w.loopEnd=r.loopEnd;w.projectFrame=r.projectFrame;w.transportSample=r.transportSample;
        w.numerator=r.numerator;w.denominator=r.denominator;w.playing=r.playing;w.looping=r.looping;w.touchGuard=r.touchGuard;
        w.clockFrame=r.clockFrame;w.clockFrames=r.clockFrames;w.clockStamp=r.clockStamp;w.clockRate=r.clockRate;job.due=partial.due;job.enqueued=nowNs();
        job.replay=partial.replay;
        job.loopOffset=partial.loopOffset;
        partial.wire.frames=0;partial.wire.eventCount=0;partial.wire.sysex.clear();written.store(write+1,std::memory_order_release);signal();
    }
    void assemble(const worker::Wire &r,bool replay,std::uint64_t loopOffset){
        unsigned cursor=0;
        while(cursor<r.frames && failure==Failure::None){
            auto &w=partial.wire;const double bpm=r.bpm+r.tempoIncrement*cursor;
            const double beat=r.beat+(r.bpm*cursor+.5*r.tempoIncrement*cursor*cursor)/(60*r.rate);
            const auto frame=r.projectFrame+cursor;
            const auto sample=worker::transportSampleAt(r.transportSample,cursor);
            const double expectedBeat=w.beat+(w.bpm*w.frames+.5*w.tempoIncrement*w.frames*w.frames)/(60*r.rate);
            const bool compatible=w.frames && std::abs(w.bpm+w.tempoIncrement*w.frames-bpm)<1e-9 && std::abs(expectedBeat-beat)<1e-8 && std::abs(w.tempoIncrement-r.tempoIncrement)<1e-12 && w.projectFrame+w.frames==frame && worker::transportSampleAt(w.transportSample,w.frames)==sample && w.numerator==r.numerator && w.denominator==r.denominator && w.playing==r.playing && w.looping==r.looping && w.loopBegin==r.loopBegin && w.loopEnd==r.loopEnd && w.touchGuard==r.touchGuard;
            if(w.frames && (!compatible || loopOffset!=partial.loopOffset)){flushPartial();if(failure!=Failure::None)return;}
            if(!w.frames){w.bpm=bpm;w.beat=beat;w.tempoIncrement=r.tempoIncrement;w.projectFrame=frame;w.transportSample=sample;w.rate=r.rate;w.numerator=r.numerator;w.denominator=r.denominator;w.playing=r.playing;w.looping=r.looping;w.touchGuard=r.touchGuard;w.loopBegin=r.loopBegin;w.loopEnd=r.loopEnd;w.eventCount=0;w.sysex.clear();partial.due=clock+cursor+latency;}
            partial.loopOffset=loopOffset;
            partial.replay=replay && (!w.frames || partial.replay);
            w.clockFrame=r.clockFrame;w.clockFrames=r.clockFrames;w.clockStamp=r.clockStamp;w.clockRate=r.clockRate;
            unsigned take=std::min(256-w.frames,r.frames-cursor),events=0,sysExBytes=0,sysExMessages=0;
            for(unsigned i=0;i<r.eventCount;++i)if(r.events[i].offset>=cursor && r.events[i].offset<cursor+take){++events;if(r.events[i].type==13){sysExBytes+=unsigned(worker::sysExView(r,r.events[i]).bytes.size());++sysExMessages;}}
            if(w.eventCount+events>w.events.size() || sysExBytes>w.sysex.data.size()-w.sysex.size || sysExMessages>maxMidiSysExBatchMessages-w.sysex.messages){flushPartial();continue;}
            std::copy_n(r.input.begin()+cursor*2,take*2,w.input.begin()+w.frames*2);
            for(std::size_t input=1;input<client.inputBusInfo().size();++input)std::copy_n(r.auxiliaryInputs[input-1].begin()+cursor*2,take*2,w.auxiliaryInputs[input-1].begin()+w.frames*2);
            for(unsigned i=0;i<r.eventCount;++i)if(r.events[i].offset>=cursor && r.events[i].offset<cursor+take){auto event=r.events[i];event.offset=event.offset-cursor+w.frames;if(event.type==13)worker::appendSysEx(w,worker::sysExView(r,event),event.offset);else w.events[w.eventCount++]=event;}
            w.frames+=take;cursor+=take;if(w.frames==256)flushPartial();
        }
    }
    // Jobs and requests are at most 256 frames, shorter than the ring.
    // Split once at wrap so each bus moves in contiguous stereo spans.
    void discardPreviousOutput(float *out,unsigned offset,unsigned count) const noexcept {
        const auto start=clock+offset;
        if(start<discardOutputBefore)
            std::fill_n(out+offset*2,2*std::min<std::uint64_t>(count,discardOutputBefore-start),0.f);
    }
    template<class Visit>
    void ringSpans(std::uint64_t frame,unsigned frames,Visit &&visit) const {
        if(!frames)return;
        const auto slot=unsigned(frame%ringFrames);
        const auto head=std::min(frames,ringFrames-slot);
        visit(slot,0u,head);
        if(head<frames)visit(0u,head,frames-head);
    }
    void pump(){
        if(workerFailed.load(std::memory_order_acquire)){failure=Failure::WorkerFailure;return;}
        auto read=consumed.load(std::memory_order_relaxed);
        const auto end=completed.load(std::memory_order_acquire);
        while(read!=end){
            auto &job=jobs[read%capacity];
            if(job.requestsRestart)restartReplySeen.store(true,std::memory_order_release);
            if(clock>job.due){
                if(!restarting()){failure=Failure::DeadlineMiss;return;}
                if(clock>=job.due+job.wire.frames){
                    ++read;consumed.store(read,std::memory_order_release);
                    continue;
                }
            }
            const auto skipped=unsigned(clock>job.due?clock-job.due:0);
            ringSpans(job.due+skipped,job.wire.frames-skipped,[&](unsigned slot,unsigned offset,unsigned count){
                offset+=skipped;
                const auto valid=offset<job.validFrames?std::min(count,job.validFrames-offset):0u;
                for(std::size_t page=0;page<=client.outputBusInfo().size();++page){
                    auto *destination=ring[page].data()+slot*2;
                    std::copy_n(job.output[page].data()+offset*2,valid*2,destination);
                    std::fill_n(destination+valid*2,(count-valid)*2,0.f);
                }
                std::fill_n(ready.data()+slot,valid,1);
                std::fill_n(ready.data()+slot+valid,count-valid,2);
            });
            ++read;consumed.store(read,std::memory_order_release);
        }
    }
};
PluginRenderPipeline::PluginRenderPipeline(PluginWorkerAudioClient &client,std::uint32_t latency,
                                           PluginRenderStandby *standby){
    const auto start=std::chrono::steady_clock::now();
    usedStandby_=standby && standby->storage_;
    impl_=std::make_unique<Impl>(client,latency,usedStandby_?std::move(standby->storage_):nullptr);
    setupMs_=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
}
PluginRenderPipeline::~PluginRenderPipeline()=default;
PluginRenderPipeline::Failure PluginRenderPipeline::failureReason() const{return impl_->failure;}
std::uint32_t PluginRenderPipeline::latencyFrames() const{return impl_->latency;}
std::uint64_t PluginRenderPipeline::completedJobs() const{return impl_->settled.load(std::memory_order_acquire);}
IsolatedDiagnostics PluginRenderPipeline::diagnostics() const {
    const auto &p=*impl_;IsolatedDiagnostics result;result.bridgeFrames=p.latency;
    const auto read=p.consumed.load(std::memory_order_acquire);result.completed=p.completed.load(std::memory_order_acquire);result.submitted=p.written.load(std::memory_order_acquire);result.pending=result.submitted-read;
    result.maxRoundTripNs=p.maxRoundTripNs.load(std::memory_order_relaxed);result.maxQueueNs=p.maxQueueNs.load(std::memory_order_relaxed);
    if(p.failureLatched.load(std::memory_order_acquire)){result.failureLatched=true;result.failureClock=p.failureClock;result.failureDue=p.failureDue;result.failureQueued=p.failureQueued;result.failureRoundTripNs=p.failureRoundTripNs;result.failure=static_cast<std::uint32_t>(p.latchedFailure);}
    return result;
}
std::uint32_t PluginRenderPipeline::latencyForDevice(std::uint32_t requested,std::uint32_t native,double nativeRate,double rate){
    if(!requested || !native || !std::isfinite(nativeRate) || !std::isfinite(rate) || nativeRate<8000 || nativeRate>384000 || rate<8000 || rate>384000)throw std::invalid_argument("Invalid bridge device timing");
    // Two device service periods plus one packet assembly quantum. Do not confuse
    // native-rate frames with engine-rate frames or silently cap an unsupported budget.
    const double period=std::max(double(requested),std::ceil(native*rate/nativeRate));
    const double frames=std::max(512.,std::ceil((2*period+256)/256)*256);
    if(frames>32768)throw std::invalid_argument("Bridge device timing exceeds supported budget");
    return static_cast<std::uint32_t>(frames);
}
static auto drainDeadline(std::uint32_t timeoutMs){
    if(timeoutMs<10 || timeoutMs>60000)throw std::runtime_error("Invalid pipeline drain timeout");
    return std::chrono::steady_clock::now()+std::chrono::milliseconds(timeoutMs);
}
PluginRenderPipeline::DrainStatus PluginRenderPipeline::advanceDrain(DrainMode mode,std::chrono::steady_clock::time_point deadline){
    auto &p=*impl_;
    if(std::this_thread::get_id()!=p.owner)throw std::runtime_error("Pipeline drain requires owner thread");
    struct Capture {Impl &p;~Capture(){p.captureFailure();}} capture{p};
    p.lastFrames=0;if(p.failure!=Failure::None)return DrainStatus::Failed;
    std::optional<Impl::CompletionWait> waiting;
    if(mode!=DrainMode::PollSnapshot)waiting.emplace(p);
    // The suspended producer cannot refill the partial packet between polls.
    p.flushPartial();if(p.failure!=Failure::None)return DrainStatus::Failed;
    const auto end=p.written.load(std::memory_order_acquire);
    for(auto observed=p.settled.load(std::memory_order_acquire);observed!=end;
        observed=p.settled.load(std::memory_order_acquire)){
        if(p.workerFailed.load(std::memory_order_acquire)){p.failure=Failure::WorkerFailure;return DrainStatus::Failed;}
        if(std::chrono::steady_clock::now()>=deadline){p.failure=Failure::DrainTimeout;return DrainStatus::Failed;}
        if(!waiting)return DrainStatus::Pending;
        waiting->waitBriefly(observed);
    }
    if(mode!=DrainMode::Reset)p.pump();
    return p.failure==Failure::None?DrainStatus::Ready:DrainStatus::Failed;
}
bool PluginRenderPipeline::waitForRestartSnapshot(std::uint32_t timeoutMs){
    auto &p=*impl_;
    if(std::this_thread::get_id()!=p.owner)throw std::runtime_error("Pipeline snapshot requires owner thread");
    if(timeoutMs<10 || timeoutMs>60000)throw std::runtime_error("Invalid pipeline snapshot timeout");
    const auto target=p.written.load(std::memory_order_acquire);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeoutMs);
    Impl::CompletionWait waiting(p);
    for(auto observed=p.settled.load(std::memory_order_acquire);
        observed!=target && !p.restartWorkerIdle.load(std::memory_order_acquire);
        observed=p.settled.load(std::memory_order_acquire)){
        if(p.workerFailed.load(std::memory_order_acquire) || std::chrono::steady_clock::now()>=deadline)
            return false;
        waiting.waitBriefly(observed);
    }
    return !p.workerFailed.load(std::memory_order_acquire);
}
bool PluginRenderPipeline::drainForSnapshot(std::uint32_t timeoutMs){
    return advanceDrain(DrainMode::Snapshot,drainDeadline(timeoutMs))==DrainStatus::Ready;
}
PluginRenderPipeline::DrainStatus PluginRenderPipeline::pollSnapshotDrain(std::chrono::steady_clock::time_point deadline){
    return advanceDrain(DrainMode::PollSnapshot,deadline);
}
bool PluginRenderPipeline::drainAndReset(std::uint32_t timeoutMs){
    auto &p=*impl_;
    if(advanceDrain(DrainMode::Reset,drainDeadline(timeoutMs))!=DrainStatus::Ready)return false;
    p.consumed.store(p.completed.load(std::memory_order_acquire),std::memory_order_release);
    try{p.client.stopRemoteProcessing();}catch(...){p.failure=Failure::WorkerFailure;p.captureFailure();throw;}
    p.clock=p.discardOutputBefore=0;p.restartAudioExhausted=false;p.restartReplySeen.store(false,std::memory_order_release);
    p.restartTransportCut.store(UINT64_MAX,std::memory_order_release);
    p.restartWorkerIdle.store(false,std::memory_order_release);
    std::fill(p.ready.begin(),p.ready.end(),0);for(auto &page:p.ring)std::fill(page.begin(),page.end(),0);for(auto &page:p.last)page.fill(0);
    return true;
}
void PluginRenderPipeline::discardStoppedOutput() noexcept {
    auto &p=*impl_;
    // An insert can still hold samples from the last transport position
    // inside its own lookahead, after the bridge queue has been discarded.
    // Cut only the declared delay. Do not flush the live DSP on a loop wrap.
    p.discardOutputBefore=p.clock+p.latency;
    if(!p.client.inputBusInfo().empty())p.discardOutputBefore+=p.client.latencyFrames();
    p.lastFrames=0;
}
bool PluginRenderPipeline::process(const worker::Wire &request,float *stereo,std::uint64_t loopOffset){
    return processImpl(request,stereo,0,{},false,loopOffset);
}
bool PluginRenderPipeline::processPreparing(const worker::Wire &request,float *stereo,std::stop_token cancel,
                                            std::uint32_t timeoutMs,bool replayAhead,std::uint64_t loopOffset){
    if(timeoutMs<10 || timeoutMs>60000)throw std::invalid_argument("Invalid pipeline preparation timeout");
    return processImpl(request,stereo,timeoutMs,cancel,replayAhead,loopOffset);
}
bool PluginRenderPipeline::finishPreparingReplay(std::stop_token cancel){
    auto &p=*impl_;
    struct Capture {Impl &p;~Capture(){p.captureFailure();}} capture{p};
    if(p.failure!=Failure::None || !p.waitForPreparation(5000,cancel))return false;
    p.pump();
    if(p.failure==Failure::None && p.restarting())p.failure=Failure::PreparationSuspended;
    return p.failure==Failure::None;
}
bool PluginRenderPipeline::processImpl(const worker::Wire &request,float *stereo,std::uint32_t preparationTimeout,
                                      std::stop_token cancel,bool replayAhead,std::uint64_t loopOffset){
    auto &p=*impl_;p.lastFrames=p.lastRenderPrefix=0;
    struct Capture {Impl &p;~Capture(){p.captureFailure();}} capture{p};
    if(!stereo || request.frames<1 || request.frames>256 || request.eventCount>request.events.size() || !worker::validSysExPayload(request)){p.failure=Failure::InvalidBlock;return false;}
    std::fill_n(stereo,request.frames*2,0.f);if(p.failure!=Failure::None)return false;
    if(!std::isfinite(request.rate) || request.rate<8000 || request.rate>384000 || request.projectFrame<0 || request.projectFrame>INT64_MAX-request.frames || request.transportSample>INT64_MAX-request.frames){p.failure=Failure::InvalidBlock;return false;}
    if(preparationTimeout && cancel.stop_requested()){p.failure=Failure::PreparationCancelled;return false;}
    p.pump();if(p.failure!=Failure::None)return false;
    for(unsigned i=0;i<request.eventCount;++i)if(request.events[i].offset>=request.frames || (i && request.events[i].offset<request.events[i-1].offset)){p.failure=Failure::InvalidBlock;return false;}
    if(replayAhead && p.written.load(std::memory_order_relaxed)-p.consumed.load(std::memory_order_relaxed)>=Impl::capacity-2){
        if(!p.waitForPreparation(preparationTimeout,cancel))return false;
        p.pump();
        if(p.failure!=Failure::None)return false;
    }
    // Keep reading replies already due on this timeline without submitting
    // more work for a receiver that has closed its processing gate.
    if(!p.restarting())p.assemble(request,replayAhead,loopOffset);
    if(p.failure!=Failure::None)return false;
    // Replay may queue ahead inside the existing bridge latency. Wait only for
    // the jobs whose output would be consumed in this block.
    if(preparationTimeout && !p.waitForPreparation(preparationTimeout,cancel,
                                                   replayAhead?std::optional(p.clock+request.frames):std::nullopt))return false;
    p.pump();if(p.failure!=Failure::None)return false;
    // Validate the entire output interval before publishing any of it.
    const bool restarting=p.restarting();
    if(restarting){p.pump();if(p.failure!=Failure::None)return false;}
    const auto warmup=p.clock<p.latency?unsigned(std::min<std::uint64_t>(p.latency-p.clock,request.frames)):0u;
    p.ringSpans(p.clock+warmup,request.frames-warmup,[&](unsigned slot,unsigned,unsigned count){
        const auto *first=p.ready.data()+slot;
        if(!restarting && std::find(first,first+count,0)!=first+count)
            p.failure=Failure::DeadlineMiss;
    });
    if(p.failure!=Failure::None)return false;
    p.lastRenderPrefix=p.restartAudioExhausted?0u:request.frames;
    if(!p.restartAudioExhausted)p.ringSpans(p.clock+warmup,request.frames-warmup,[&](unsigned slot,unsigned offset,unsigned count){
        const auto *first=p.ready.data()+slot;
        const auto *missing=std::find_if(first,first+count,[restarting](unsigned char state){return restarting?state!=1:state==2;});
        if(missing!=first+count)
            p.lastRenderPrefix=std::min(p.lastRenderPrefix,warmup+offset+unsigned(missing-first));
    });
    if(p.lastRenderPrefix<request.frames)p.restartAudioExhausted=true;
    p.ringSpans(p.clock,request.frames,[&](unsigned slot,unsigned offset,unsigned count){
        auto copyPage=[&](std::size_t page,float *output){
            auto *first=p.ring[page].data()+slot*2;
            std::copy_n(first,count*2,output+offset*2);
            p.discardPreviousOutput(output,offset,count);
            if(p.restartAudioExhausted || restarting)
                for(unsigned i=0;i<count;++i)if(offset+i>=p.lastRenderPrefix || p.ready[slot+i]!=1){
                    output[2*(offset+i)]=0.f;output[2*(offset+i)+1]=0.f;
                }
            std::fill_n(first,count*2,0.f);
        };
        copyPage(0,stereo);
        for(std::size_t output=0;output<p.client.outputBusInfo().size();++output)
            copyPage(output+1,p.last[output].data());
        std::fill_n(p.ready.data()+slot,count,0);
    });
    p.clock+=request.frames;p.lastFrames=request.frames;return true;
}
unsigned PluginRenderPipeline::takeRestartAudio(float *stereo,unsigned frames) noexcept {
    auto &p=*impl_;
    p.lastFrames=0;
    if(p.restartAudioExhausted || !stereo || !frames || frames>256)return 0;
    p.pump();
    if(p.failure!=Failure::None)return 0;
    // Startup padding precedes the first reply on the output timeline.
    // Only a missing reply after that padding can end the drain.
    const auto buses=p.client.outputBusInfo().size();
    const auto warmup=p.clock<p.latency?unsigned(std::min<std::uint64_t>(p.latency-p.clock,frames)):0u;
    if(warmup){
        std::fill_n(stereo,2*warmup,0.f);
        for(std::size_t bus=0;bus<buses;++bus)std::fill_n(p.last[bus].data(),2*warmup,0.f);
        p.lastFrames=warmup;
    }
    p.ringSpans(p.clock+warmup,frames-warmup,[&](unsigned slot,unsigned offset,unsigned count){
        offset+=warmup;
        if(p.lastFrames!=offset)return;
        auto *first=p.ready.data()+slot;
        const auto *missing=std::find_if(first,first+count,[](unsigned char state){return state!=1;});
        const auto valid=unsigned(missing-first);
        if(!valid)return;
        auto consume=[&](std::size_t page,float *destination){
            auto *samples=p.ring[page].data()+2*slot;
            std::copy_n(samples,2*valid,destination+2*offset);
            p.discardPreviousOutput(destination,offset,valid);
            std::fill_n(samples,2*valid,0.f);
        };
        consume(0,stereo);
        for(std::size_t bus=0;bus<buses;++bus)consume(bus+1,p.last[bus].data());
        std::fill_n(first,valid,0);
        p.lastFrames+=valid;
    });
    p.clock+=p.lastFrames;
    if(p.lastFrames<frames)p.restartAudioExhausted=true;
    return p.lastFrames;
}
bool PluginRenderPipeline::processingSuspendedForRestart() const noexcept {
    return impl_->restarting();
}
std::optional<std::uint64_t> PluginRenderPipeline::restartTransportCut() const noexcept {
    const auto cut=impl_->restartTransportCut.load(std::memory_order_acquire);
    return cut==UINT64_MAX?std::nullopt:std::optional{cut};
}
unsigned PluginRenderPipeline::lastRenderPrefix() const noexcept {
    return impl_->lastRenderPrefix;
}
bool PluginRenderPipeline::copyOutputBus(std::size_t bus,float *stereo,int frames) const{
    const auto &p=*impl_;if(!stereo || p.failure!=Failure::None || bus>=p.client.outputBusInfo().size() || frames<1 || unsigned(frames)>p.lastFrames)return false;
    std::copy_n(p.last[bus].begin(),frames*2,stereo);return true;
}
void probePluginRenderPipeline(const std::filesystem::path &exe,const std::filesystem::path &plugin,const std::filesystem::path &hangPlugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    {
        auto launch=std::async(std::launch::async,[&]{
            return std::make_unique<PluginWorkerAudioClient::Standby>(exe,true);
        });
        PluginWorkerAudioClient reference(exe,plugin);
        auto processStandby=launch.get();
        PluginWorkerAudioClient prepared(exe,plugin,48000,0,5000,{},processStandby.get());
        check(!processStandby->available() && prepared.startupTiming().launchMs==0,
              "Background standby was not adopted by the control owner");
        PluginRenderStandby standby;
        PluginRenderPipeline bridge(prepared,PluginRenderPipeline::bridgeLatencyFrames,&standby);
        check(bridge.usedStandby(),"Prepared audio queue was not transferred");
        auto w=std::make_unique<worker::Wire>();w->bpm=123;w->tempoIncrement=0;w->looping=0;
        std::array<float,512> expected{},actual{},bus{};std::vector<float> history;std::uint64_t frame=0;
        const unsigned sizes[]{17,111,64,256,32,193};
        for(unsigned block=0;block<64;++block){
            w->frames=sizes[block%6];w->projectFrame=frame;w->beat=frame*123./(60*48000);w->eventCount=0;
            if(block==0)w->events[w->eventCount++]={99,1,3,440,.8};
            if(block==20)w->events[w->eventCount++]={99,2,5,0,0};
            if(block==24)w->events[w->eventCount++]={100,1,2,431,.7};
            if(block==37)w->events[w->eventCount++]={100,3,5,442,0};
            check(reference.submit(*w),"Preparation reference submit failed");std::uint32_t voices=0;
            for(;;){const auto result=reference.wait(expected.data(),voices,5);check(result!=PluginWorkerAudioClient::Result::Failed,"Preparation reference failed");if(result==PluginWorkerAudioClient::Result::Ready)break;}
            history.insert(history.end(),expected.begin(),expected.begin()+w->frames*2);
            if(block==36){
                check(frame%256!=0,"Preparation handoff missed partial packet");
                check(bridge.finishPreparingReplay({}),"Preparation handoff drain failed");
            }
            check(block<36?bridge.processPreparing(*w,actual.data(),{},5000,true):bridge.process(*w,actual.data()),
                  "Preparation/realtime bridge handoff failed");
            check(bridge.copyOutputBus(0,bus.data(),w->frames),"Preparation handoff bus missing");
            for(unsigned i=0;i<w->frames*2;++i){const auto sample=frame*2+i;const float target=sample<1024?0:history[sample-1024];
                check(std::abs(actual[i]-target)<1e-6 && std::abs(bus[i]-actual[i])<1e-7,"Preparation lost DSP phase, pending packet or latency ring");}
            // Test harness only: the realtime method above still never waits.
            const auto submitted=bridge.diagnostics().submitted;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(block>=36 && bridge.completedJobs()<submitted){check(std::chrono::steady_clock::now()<deadline,"Preparation continuation dispatcher timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            frame+=w->frames;
        }
        check(bridge.drainAndReset(),"Preparation handoff final drain failed");
    }
    {
        PluginWorkerAudioClient serial(exe,plugin),paired(exe,plugin);
        auto first=std::make_unique<worker::RenderRequest>();
        auto next=std::make_unique<worker::RenderRequest>();
        first->frames=next->frames=256;
        first->playing=next->playing=1;
        first->eventCount=1;
        first->events[0]={33,1,17,431,.8};
        std::array<float,512> expected{},actual{},expectedNext{},actualNext{};
        using Block=std::array<float,512>;
        std::vector<Block> expectedBuses(serial.outputBusInfo().size()),expectedNextBuses(expectedBuses.size());
        std::vector<Block> actualBuses(expectedBuses.size()),actualNextBuses(expectedBuses.size());
        auto receive=[&](PluginWorkerAudioClient &client,Block &pcm,std::span<Block> buses,
                         PluginWorkerAudioClient::ReplaySuccessor *successor=nullptr){
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            std::uint32_t voices=0;
            for(;;){
                const auto status=client.wait(pcm.data(),voices,5,nullptr,buses,successor);
                if(status==PluginWorkerAudioClient::Result::Ready)break;
                check(status==PluginWorkerAudioClient::Result::Pending && std::chrono::steady_clock::now()<deadline,
                      "Paired replay response failed");
            }
            check(client.renderedFrames()==256,"Paired replay response lost frames");
        };
        check(serial.submit(*first) && paired.submit(*first),"Paired replay note-on submit failed");
        receive(serial,expected,expectedBuses);
        receive(paired,actual,actualBuses);
        first->eventCount=0;
        first->projectFrame=256;
        first->beat=256./24000;
        next->projectFrame=512;
        next->beat=512./24000;
        check(serial.submit(*first),"Serial replay first submit failed");
        receive(serial,expected,expectedBuses);
        check(serial.submit(*next),"Serial replay successor submit failed");
        receive(serial,expectedNext,expectedNextBuses);
        check(paired.submit(*first,next.get()),"Paired replay submit failed");
        PluginWorkerAudioClient::ReplaySuccessor successor{actualNext.data(),actualNextBuses};
        receive(paired,actual,actualBuses,&successor);
        check(successor.processed && successor.frames==256,"Event-free pair did not complete both blocks");
        check(expected!=expectedNext && expected==actual && expectedNext==actualNext &&
              expectedBuses==actualBuses && expectedNextBuses==actualNextBuses,
              "Paired replay reordered or altered stereo or auxiliary PCM");
    }
    {
        PluginWorkerAudioClient stopped(exe,plugin);PluginRenderPipeline bridge(stopped);auto w=std::make_unique<worker::Wire>();w->frames=17;w->eventCount=0;
        std::stop_source cancel;cancel.request_stop();std::array<float,512> out;out.fill(1);
        check(!bridge.processPreparing(*w,out.data(),cancel.get_token()) && bridge.failureReason()==PluginRenderPipeline::Failure::PreparationCancelled && !bridge.completedJobs(),"Cancelled bridge preparation reached DSP");
        for(unsigned i=0;i<34;++i)check(out[i]==0,"Cancelled bridge preparation leaked audio");
    }
    for(bool cancellation:{false,true}){
        PluginWorkerAudioClient hanging(exe,hangPlugin);PluginRenderPipeline bridge(hanging);auto w=std::make_unique<worker::Wire>();w->frames=256;w->eventCount=0;
        std::stop_source cancel;std::thread canceller;
        if(cancellation)canceller=std::thread([&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(!bridge.diagnostics().submitted && std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(1));cancel.request_stop();});
        std::array<float,512> out;out.fill(1);const auto ok=bridge.processPreparing(*w,out.data(),cancel.get_token(),cancellation?5000:20);
        if(canceller.joinable())canceller.join();
        check(!ok && bridge.failureReason()==(cancellation?PluginRenderPipeline::Failure::PreparationCancelled:PluginRenderPipeline::Failure::PreparationTimeout),"Pending bridge preparation did not cancel/time out");
        check(!bridge.process(*w,out.data()),"Failed preparation resumed realtime processing");for(float f:out)check(f==0,"Failed preparation left stale audio");
    }
    {
        PluginWorkerAudioClient hanging(exe,hangPlugin);
        PluginRenderPipeline bridge(hanging);
        auto w=std::make_unique<worker::Wire>();w->frames=256;
        std::array<float,512> audio{};
        check(bridge.processPreparing(*w,audio.data(),{},5000,true),"Replay-ahead did not queue the last request");
        std::stop_source cancel;
        std::jthread canceller([&]{std::this_thread::sleep_for(std::chrono::milliseconds(20));cancel.request_stop();});
        check(!bridge.finishPreparingReplay(cancel.get_token()),"Cancelled handoff accepted queued audio");
        const auto diagnostic=bridge.diagnostics();
        check(bridge.failureReason()==PluginRenderPipeline::Failure::PreparationCancelled && diagnostic.failureLatched &&
              diagnostic.submitted==1 && diagnostic.completed==0 && diagnostic.failureQueued==1,
              "Handoff failure did not retain the pending request or its cancellation reason");
    }
    PluginWorkerAudioClient direct(exe,plugin),remote(exe,plugin);PluginRenderPipeline pipeline(remote);
    auto request=std::make_unique<worker::Wire>();request->tempoIncrement=0;request->looping=0;
    std::array<float,512> reference{},actual{},bus{};std::vector<float> expected,output;std::uint32_t voices=0;std::uint64_t frame=0;
    const unsigned sizes[]{17,111,64,256,32,193};
    for(unsigned block=0;block<60;++block){
        request->frames=sizes[block%6];request->projectFrame=frame;request->beat=frame*123./(60*48000);request->eventCount=block==0 || block==20?1:0;
        if(block==0)request->events[0]={7,1,3,440,.8};if(block==20)request->events[0]={7,2,5,0,0};
        check(direct.submit(*request),"Pipeline reference submit failed");const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(direct.poll(reference.data(),voices)==PluginWorkerAudioClient::Result::Pending){check(std::chrono::steady_clock::now()<deadline,"Pipeline reference timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        // Simulate spaced callbacks. No sleep/wait exists in pipeline.process.
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        check(pipeline.process(*request,actual.data()),"Pipeline deadline/processing failure");check(pipeline.copyOutputBus(0,bus.data(),request->frames),"Pipeline bus missing");
        for(unsigned i=0;i<request->frames*2;++i)check(std::abs(bus[i]-actual[i])<1e-7,"Pipeline bus timeline differs");
        expected.insert(expected.end(),reference.begin(),reference.begin()+request->frames*2);output.insert(output.end(),actual.begin(),actual.begin()+request->frames*2);frame+=request->frames;
    }
    double peak=0;for(std::size_t i=0;i<output.size();++i){const float wanted=i<1024?0:expected[i-1024];check(std::abs(output[i]-wanted)<1e-6,"Pipeline fixed latency audio mismatch");peak=std::max(peak,std::abs(double(output[i])));}check(peak>1e-5,"Pipeline silent");
    check(pipeline.drainAndReset(),"Pipeline drain failed");check(!pipeline.copyOutputBus(0,bus.data(),1),"Pipeline drain retained bus cache");
    request->frames=17;request->eventCount=1;request->events[0]={66,1,0,440,.8};check(pipeline.process(*request,actual.data()),"Pipeline resume failed");
    request->events[0]={66,2,0,0,0};check(pipeline.process(*request,actual.data()),"Pipeline queued note off failed");
    bool wrongThread=false;std::thread wrong([&]{try{pipeline.drainAndReset();}catch(const std::exception &){wrongThread=true;}});wrong.join();check(wrongThread,"Pipeline wrong-thread drain accepted");
    check(pipeline.drainAndReset(),"Pipeline queued drain failed");const auto snapshot=remote.saveProjectState();check(!snapshot.empty(),"Pipeline drained state capture failed");
    request->eventCount=0;check(remote.submit(*request),"Pipeline drained client not idle");const auto drainDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    for(;;){const auto status=remote.poll(actual.data(),voices);check(status!=PluginWorkerAudioClient::Result::Failed,"Pipeline drained client failed");if(status==PluginWorkerAudioClient::Result::Ready)break;check(std::chrono::steady_clock::now()<drainDeadline,"Pipeline drained client timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    check(voices==0,"Pipeline drain discarded queued note off");check(pipeline.drainAndReset(),"Pipeline second reset failed");
    // No callback spacing: bounded underflow must mute the whole block and latch failure.
    PluginWorkerAudioClient starved(exe,hangPlugin);PluginRenderPipeline rushed(starved);request->frames=256;request->eventCount=0;bool failed=false;
    for(unsigned i=0;i<100 && !failed;++i){actual.fill(1);failed=!rushed.process(*request,actual.data());}
    check(failed && rushed.failureReason()==PluginRenderPipeline::Failure::DeadlineMiss,"Pipeline missed deadline not detected");for(float sample:actual)check(sample==0,"Pipeline underrun not silent");check(!rushed.copyOutputBus(0,bus.data(),256),"Pipeline underrun stale bus");
    const auto diagnostics=rushed.diagnostics();check(diagnostics.failureLatched && diagnostics.failure==static_cast<unsigned>(PluginRenderPipeline::Failure::DeadlineMiss) && diagnostics.failureClock>=512 && diagnostics.failureQueued>0,"Pipeline deadline did not retain its diagnostic snapshot");
    {
        // Both jobs must complete while no device callback runs. The former
        // callback-driven pump could only submit one, so a burst built a backlog.
        PluginWorkerAudioClient burstClient(exe,plugin);PluginRenderPipeline burst(burstClient);
        request->frames=256;double burstPeak=0;
        for(unsigned pair=0;pair<20;++pair){
            for(unsigned part=0;part<2;++part){const unsigned block=pair*2+part;request->projectFrame=block*256;request->beat=block*256*123./(60*48000);request->eventCount=block==0?1:0;if(!block)request->events[0]={123,1,0,431,.7};
                check(burst.process(*request,actual.data()),"Back-to-back bridge callbacks failed");for(auto sample:actual)burstPeak=std::max(burstPeak,std::abs(double(sample)));}
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(burst.completedJobs()<(pair+1)*2){check(std::chrono::steady_clock::now()<deadline,"Bridge cannot dispatch two queued packets without another device callback");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        }
        check(burstPeak>1e-5 && burst.latencyFrames()==512,"Burst bridge silent or concealed extra latency");check(burst.drainAndReset(),"Burst dispatcher failed to quiesce for control");
    }
    {
        PluginWorkerAudioClient hanging(exe,hangPlugin);PluginRenderPipeline blocked(hanging);request->frames=17;
        check(blocked.process(*request,actual.data()),"Pipeline hang drain submission failed");
        check(!blocked.drainAndReset(20) && blocked.failureReason()==PluginRenderPipeline::Failure::DrainTimeout,"Pipeline hang drain not bounded");
        check(!blocked.process(*request,actual.data()),"Pipeline timed-out drain resumed");for(unsigned i=0;i<request->frames*2;++i)check(actual[i]==0,"Pipeline failed drain not silent");
    }
    std::cout<<"Worker pipeline PASS: variable blocks, 512-frame delay, independent bus, bounded silent underrun, queued drain/state/stop; requestBytes="
             <<sizeof(worker::RenderRequest)<<" wireBytes="<<sizeof(worker::Wire)<<'\n';
}
}
