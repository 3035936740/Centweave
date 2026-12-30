// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define MINIAUDIO_IMPLEMENTATION
#include "platform/MiniaudioBackend.h"
#include "engine/AudioEngine.h"
#include "engine/IntervalMonitor.h"
#include "engine/AudioRecorder.h"
#include "engine/AudioInputBridge.h"
#include "plugins/PluginRenderPipeline.h"
#include <cmath>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <future>
#include <semaphore>
#include <thread>
#include <algorithm>
#include <string_view>
#include "platform/MiniaudioConfig.h"
#include "plugins/PluginLocalContext.h"
#ifdef _WIN64
#include "plugins/DirectPluginThread.h"
#endif
#include "engine/ScopedDspDenormals.h"
#include "platform/RealtimeScheduling.h"
#ifdef CW_WASAPI_PADDING_PROBE
#include <audioclient.h>
#include <array>
#endif
#include <stdexcept>
namespace cw {
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
namespace {
// Wall time until both branches finish. Overlapping DSP and delivery use
// the same device period, including a wait for the preceding block.
struct MixBudget {
    std::uint64_t start;
    unsigned frames;
    constexpr std::uint64_t elapsed(std::uint64_t a,std::uint64_t b) const noexcept {
        return (std::max)(a,b)-start;
    }
    constexpr bool exceeded(std::uint64_t elapsedNs,unsigned rate) const noexcept {
        return elapsedNs>1000000000ull*frames/rate;
    }
};
// At 48 kHz, 2 ms of carry-over and 4 ms of DSP exceed 256 frames even
// when PCM was delivered at 3 ms. Either branch can finish last.
constexpr MixBudget testPeriod{1000000,256};
static_assert(testPeriod.exceeded(testPeriod.elapsed(4000000,7000000),48000));
static_assert(testPeriod.elapsed(7000000,4000000)==6000000);
static_assert(!testPeriod.exceeded(testPeriod.elapsed(4000000,6000000),48000));

// MMCSS registration lasts until the endpoint actually stops. Remember
// whether the device thread can also run at the mixer's base priority,
// including when the first graph did not need a mixer.
enum class WasapiThreadMode { FixedProAudio, ProAudio, ParallelMix };
constexpr WasapiThreadMode threadModeFor(bool canPair,bool useMixWorker) noexcept {
    if(!canPair)return WasapiThreadMode::FixedProAudio;
    return useMixWorker?WasapiThreadMode::ParallelMix:WasapiThreadMode::ProAudio;
}
constexpr bool canKeepThreadMode(WasapiThreadMode mode,bool useMixWorker) noexcept {
    return mode==threadModeFor(mode!=WasapiThreadMode::FixedProAudio,useMixWorker);
}
static_assert(canKeepThreadMode(threadModeFor(true,true),true));
static_assert(canKeepThreadMode(threadModeFor(true,false),false));
static_assert(!canKeepThreadMode(threadModeFor(true,false),true));
static_assert(!canKeepThreadMode(threadModeFor(true,true),false));
static_assert(canKeepThreadMode(threadModeFor(false,false),true));
static_assert(canKeepThreadMode(threadModeFor(false,true),false));
}
#endif
struct MiniaudioBackend::Impl {
#ifdef _WIN64
    DirectPluginThread *endpointOwner=nullptr;
#endif
    OutputAudioTap outputTap;
    ma_context context{};
    ma_device device{};
    bool initialized = false, contextInitialized = false;
    ~Impl() {
#ifdef CW_WASAPI_PADDING_PROBE
        for(auto *clock:probeClocks)if(clock)clock->Release();
#endif
        if (initialized)
            ma_device_uninit(&device);
#if defined(MA_HAS_WASAPI)
        if(quietEvent)CloseHandle(quietEvent);
#endif
        if (contextInitialized)
            ma_context_uninit(&context);
    }
    AudioEngine *engine=nullptr;
    std::unique_ptr<AudioInputBridge> input;
    std::optional<LatencyDeviceKey> latencyKey;
    std::atomic<bool> stopRequested{false},stopAcknowledged{true};
    CallbackTiming timing;bool timingEnabled=false;std::uint64_t previousStart=0;
    std::atomic<unsigned> callbackLoadHundredths{0};
    AudioDeviceEvents deviceEvents;
#ifdef _WIN32
    CapturePacketContinuity captureContinuity;
    static void capturePacket(void *context,ma_uint32 frames,ma_uint32 flags,ma_uint64 position,ma_uint64 qpc) noexcept {
        auto &self=*static_cast<Impl *>(context);
        const bool discontinuity=(flags&MA_AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)!=0;
        const bool timestampError=(flags&MA_AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)!=0;
        const auto packet=self.captureContinuity.observe(frames,discontinuity,
            timestampError?std::nullopt:std::optional<std::uint64_t>(position));
        if(packet.disrupted)self.deviceEvents.recordCaptureDiscontinuity(packet.gapFrames);
#ifdef CW_WASAPI_PADDING_PROBE
        if(frames && self.device.wasapi.cwCapturePacketClock){
            auto &trace=self.captureTrace;
            const auto index=trace.packets++;
            if(index<trace.first.size())trace.first[index]={position,qpc,frames,flags,packet.disrupted,packet.gapFrames};
            trace.discontinuityFlags+=discontinuity;
            trace.timestampErrors+=timestampError;
            trace.unflaggedDiscontinuities+=packet.disrupted && !discontinuity;
        }
        if(frames && qpc && !timestampError && !discontinuity){
            self.packetClockSequence.fetch_add(1);
            self.packetClockPosition.store(position);
            self.packetClockQpc.store(qpc);
            self.packetClockSequence.fetch_add(1);
        }
#else
        (void)qpc;
#endif
    }
#endif
#ifdef CW_WASAPI_PADDING_PROBE
    WasapiCapturePacketTrace captureTrace;
    std::array<IAudioClock *,2> probeClocks{};
    std::array<std::uint64_t,2> probeClockFrequencies{};
    std::atomic<std::uint64_t> packetClockSequence{0},packetClockPosition{0},packetClockQpc{0};
    std::optional<WasapiClockSample> packetClockSample() const noexcept {
        // Probe only. Sequential consistency keeps the frame and timestamp
        // paired across the audio and control owners.
        const auto sequence=packetClockSequence.load();
        if(!sequence || (sequence&1))return {};
        const WasapiClockSample sample{packetClockPosition.load(),packetClockQpc.load()};
        if(packetClockSequence.load()!=sequence || !sample.qpc100ns)return {};
        return sample;
    } // Control owner, before device teardown.
    std::atomic<bool> paddingEnabled{false};
    std::atomic<unsigned> callbackMmcss{0}; // Awaiting callback, unregistered, registered.
    std::atomic<std::uint64_t> paddingSamples{0},emptyPadding{0},belowPeriodPadding{0},paddingFailures{0},maxPaddingQueryNs{0};
    std::atomic<std::uint32_t> minPadding{UINT32_MAX};
    void sampleRenderPadding() noexcept {
        // Probe-only: this extra COM call is deliberately outside the software
        // DSP timer, but its overhead can still affect subsequent scheduling.
        const auto start=now();
        ma_uint32 queued=0;
        const auto client=static_cast<ma_IAudioClient *>(device.wasapi.pAudioClientPlayback);
        const bool valid=client && device.playback.shareMode==ma_share_mode_shared &&
            SUCCEEDED(ma_IAudioClient_GetCurrentPadding(client,&queued));
        const auto elapsed=now()-start;
        maxPaddingQueryNs.store((std::max)(maxPaddingQueryNs.load(std::memory_order_relaxed),elapsed),std::memory_order_relaxed);
        if(!valid){paddingFailures.fetch_add(1,std::memory_order_relaxed);return;}
        minPadding.store((std::min)(minPadding.load(std::memory_order_relaxed),std::uint32_t(queued)),std::memory_order_relaxed);
        if(!queued)emptyPadding.fetch_add(1,std::memory_order_relaxed);
        if(queued<device.playback.internalPeriodSizeInFrames)belowPeriodPadding.fetch_add(1,std::memory_order_relaxed);
        paddingSamples.fetch_add(1,std::memory_order_release);
    }
#endif
    static void notification(const ma_device_notification *notice) noexcept {
        if(!notice || !notice->pDevice || !notice->pDevice->pUserData)return;
        auto &self=*static_cast<Impl *>(notice->pDevice->pUserData);
        AudioDeviceEvent event;
        switch(notice->type){
        case ma_device_notification_type_started:event=AudioDeviceEvent::Started;break;
        case ma_device_notification_type_stopped:event=AudioDeviceEvent::Stopped;break;
        case ma_device_notification_type_rerouted:event=AudioDeviceEvent::Rerouted;break;
        case ma_device_notification_type_interruption_began:event=AudioDeviceEvent::InterruptionBegan;break;
        case ma_device_notification_type_interruption_ended:event=AudioDeviceEvent::InterruptionEnded;break;
        case ma_device_notification_type_unlocked:event=AudioDeviceEvent::Unlocked;break;
        default:return;
        }
#ifdef CW_WIN64_PLUGIN_CONTEXT
        if(event==AudioDeviceEvent::Started)PluginLocalContext::deviceStarted(!self.input);
        if(event==AudioDeviceEvent::Stopped)PluginLocalContext::deviceStopped();
#endif
        self.deviceEvents.record(event,self.stopRequested.load(std::memory_order_acquire));
    }
    AudioCallbackObserver *observer=nullptr;
    bool allowEarlyPcm=true;
    unsigned requestedBuffer=256;
    DevicePreviewClock previewClock;
    std::atomic<bool> clickOnly{false};
    // Claim the block and check Hold in one operation. A pause that wins
    // this race cannot leave a callback about to advance the playhead.
    static constexpr unsigned held=1,rendering=2;
    std::atomic<unsigned> playbackGate{0};
    std::counting_semaphore<> heldBlockDone{0};
    bool beginBlock() noexcept {
        unsigned open=0;
        return playbackGate.compare_exchange_strong(open,rendering,std::memory_order_acq_rel);
    }
    void endBlock() noexcept {
        if(playbackGate.fetch_and(~rendering,std::memory_order_acq_rel)&held)
            heldBlockDone.release();
    }
    std::atomic<std::uint32_t> playbackLeadInFrames{0};
    std::atomic<unsigned> requestedClick{0};
    ClickPulse previewClick;
    IntervalMonitor intervals;
    bool clickInProgress=false;
    std::uint64_t previewStallNs=50000000;
    static std::uint64_t now() noexcept {return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
    void recordWork(std::uint64_t elapsed,unsigned frames) noexcept {
        const double load=double(elapsed)*device.sampleRate/(100000.*frames);
        callbackLoadHundredths.store(unsigned((std::min)(load,99900.)),std::memory_order_relaxed);
    }
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
    // The device requests exactly its current block. Only that PCM may be
    // handed back early, never future audio. The renderer retains the graph
    // gate until delayed inputs and meters have finished. No queued MIDI,
    // extra frames, dropped calls or duplicated DSP on a slow callback.
    struct MixWorker {
        Impl &owner;
        enum class Job { Idle, Render, Quit };
        alignas(64) std::atomic<Job> job{Job::Idle};
        std::atomic<bool> initialized{false},ready{false};
        unsigned frames=0;
        std::uint64_t start=0;
        PreviewClockBlock preview;
        MixBudget budget{};
        unsigned deadlineThreads=0;
        std::atomic<unsigned> appliedLimit{0};
        std::atomic<std::uint64_t> firstEnd{0};
        bool releasedEarly=false;
        alignas(64) std::array<float,8192*2> pcm{};
        std::atomic<std::uint64_t> blocks{0},early{0},fullOver{0},maximum{0};
        std::thread thread;
        explicit MixWorker(Impl &backend):owner(backend),thread([this]{run();}){}
        ~MixWorker(){
            drain();
            job.store(Job::Quit,std::memory_order_release);
            job.notify_one();
            thread.join();
        }
        void finishBranch(std::uint64_t end) noexcept {
            // One call per branch. The second finisher publishes the load
            // without making either thread wait. drain() precedes reuse.
            const auto other=firstEnd.exchange(end,std::memory_order_acq_rel);
            if(!other)return;
            const auto work=budget.elapsed(end,other);
            owner.recordWork(work,budget.frames);
            if(owner.timingEnabled){
                if(releasedEarly)early.fetch_add(1,std::memory_order_relaxed);
                if(budget.exceeded(work,owner.device.sampleRate))fullOver.fetch_add(1,std::memory_order_relaxed);
                maximum.store((std::max)(work,maximum.load(std::memory_order_relaxed)),std::memory_order_relaxed);
                blocks.fetch_add(1,std::memory_order_release);
            }
        }
        void run() noexcept {
            MixThreadScheduling priority(true);
            ScopedDspDenormals denormals;
            PluginLocalContext::deviceStarted(true);
            initialized.store(true,std::memory_order_release);
            for(;;){
                job.wait(Job::Idle,std::memory_order_acquire);
                if(job.load(std::memory_order_acquire)==Job::Quit)break;
                // An engine observer may read the cursor, meters or voices
                // in leave(). Signal it only after processInputAt returns.
                const bool paired=priority.shortPeriod(deadlineThreads>=2);
                if(owner.timingEnabled)
                    appliedLimit.store(paired?deadlineThreads:0,std::memory_order_relaxed);
                owner.engine->processInputAt(nullptr,0,pcm.data(),frames,start,preview,
                                             owner.allowEarlyPcm?&ready:nullptr,paired && deadlineThreads==4);
                releasedEarly=ready.load(std::memory_order_relaxed);
                finishBranch(Impl::now());
                owner.endBlock();
                if(!releasedEarly){
                    ready.store(true,std::memory_order_release);
                    ready.notify_one();
                }
                job.store(Job::Idle,std::memory_order_release);
                job.notify_one();
            }
            PluginLocalContext::deviceStopped();
        }
        void drain() noexcept {job.wait(Job::Render,std::memory_order_acquire);}
        void render(float *output,unsigned count,std::uint64_t time,PreviewClockBlock clock,MixBudget period) noexcept {
            // The preceding call has drained. Only the render owner writes
            // pcm, which stays immutable after release until the next call.
            frames=count;
            start=time;
            preview=clock;
            budget=period;
            // Both sides of the handoff can otherwise wait behind a
            // runnable plugin even when the PCM is already complete.
            const bool eligible=owner.deadlineLimit &&
                owner.threadMode.load(std::memory_order_relaxed)==WasapiThreadMode::ParallelMix;
            deadlineThreads=owner.deviceDeadline.apply(eligible)?owner.deadlineLimit:0;
            firstEnd.store(0,std::memory_order_relaxed);
            ready.store(false,std::memory_order_relaxed);
            job.store(Job::Render,std::memory_order_release);
            job.notify_one();
            ready.wait(false,std::memory_order_acquire);
            std::copy_n(pcm.data(),2*count,output);
        }
    };
    std::unique_ptr<MixWorker> mixWorker;
    bool useMixWorker=false;
    unsigned deadlineLimit=0;
    PlaybackDeadline deviceDeadline; // WASAPI thread only, including stop.
    std::atomic<WasapiThreadMode> threadMode{WasapiThreadMode::FixedProAudio};
    std::atomic<bool> prefillPending{false};

    // Run on miniaudio's device thread, while the endpoint is stopped. The
    // first FAMISYNTH-II process call can exceed a small buffer deadline.
    // Queue the actual opening audio through miniaudio's normal converter:
    // even a single discarded warm-up sample changes this synth's state.
    static ma_result startWithOpeningAudio(ma_device *device) noexcept {
        auto &self=*static_cast<Impl *>(device->pUserData);
        const bool prefill=self.prefillPending.exchange(false) && !self.clickOnly.load() &&
            !(self.playbackGate.load()&held) && !self.playbackLeadInFrames.load() && !self.stopRequested.load();

        // Use the same endpoint guard as ma_device_start__wasapi. A reroute
        // must not replace the render client between GetBuffer and Start.
        auto &endpoint=device->wasapi;
        ma_mutex_lock(&endpoint.rerouteLock);
        // A dedicated mixer already runs at THREAD_PRIORITY_HIGHEST. Joining
        // a different scheduling class just to wait for its PCM can delay
        // the device's wake even after the block is ready. Preserve Pro Audio
        // for ordinary playback or if the base priority wasn't established.
        const bool canPair=device->playback.shareMode==ma_share_mode_shared &&
            GetThreadPriority(GetCurrentThread())==THREAD_PRIORITY_HIGHEST;
        const auto mode=threadModeFor(canPair,self.useMixWorker);
        endpoint.usage=mode==WasapiThreadMode::ParallelMix?ma_wasapi_usage_default:ma_wasapi_usage_pro_audio;
        self.threadMode.store(mode,std::memory_order_relaxed);
        auto *client=static_cast<ma_IAudioRenderClient *>(endpoint.pRenderClient);
        const auto frames=endpoint.periodSizeInFramesPlayback;
        BYTE *data=nullptr;
        ma_result result=MA_SUCCESS;
        const bool acquired=prefill && client && frames && !endpoint.pMappedBufferPlayback &&
            device->type==ma_device_type_playback && device->playback.shareMode==ma_share_mode_shared &&
            ma_IAudioRenderClient_GetBuffer(client,frames,&data)==S_OK;
        if(acquired){
            PluginLocalContext::deviceStarted();
            try {result=ma_device_handle_backend_data_callback(device,data,nullptr,frames);}
            catch(...) {result=MA_ERROR;}
            const auto hr=ma_IAudioRenderClient_ReleaseBuffer(client,frames,
                result==MA_SUCCESS?0:MA_AUDCLNT_BUFFERFLAGS_SILENT);
            if(FAILED(hr))result=ma_result_from_HRESULT(hr);
        }
        // If no buffer was available the engine hasn't advanced. Once audio
        // was consumed, never silently retry playback past the first notes.
        if(result==MA_SUCCESS)result=ma_device_start__wasapi_nolock(device);
        if(result!=MA_SUCCESS)self.deviceDeadline.apply(false);
        if(acquired && result!=MA_SUCCESS){
            ma_IAudioClient_Reset(static_cast<ma_IAudioClient *>(endpoint.pAudioClientPlayback));
            PluginLocalContext::deviceStopped();
        }
        ma_mutex_unlock(&endpoint.rerouteLock);
        return result;
    }
#endif
    void drainMix() noexcept {
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
        if(useMixWorker)mixWorker->drain();
#endif
    }
    void acknowledgeStop() {
        if(stopAcknowledged.load(std::memory_order_relaxed))return;
        drainMix();
        if(!clickOnly.load(std::memory_order_acquire))engine->stopProcessing();
        stopAcknowledged.store(true,std::memory_order_release);
    }
#if defined(MA_HAS_WASAPI)
    // Only the control thread owns the future. The worker releases the
    // engine after all callbacks, before WASAPI drains its queued samples.
    std::future<ma_result> transportStop;
    // Short stop/restart pairs can reuse an already clocked shared endpoint.
    // Quiet is a handoff: the callback must touch neither the graph nor the
    // observer, timing buffers or taps until the control owner publishes Live.
    enum class Transport { Live, RequestQuiet, Quiet, Closing };
    std::atomic<Transport> transport{Transport::Live};
    HANDLE quietEvent=nullptr;
    std::chrono::steady_clock::time_point quietSince{};
    void enterQuiet(){
#ifdef CW_WIN64_PLUGIN_CONTEXT
        deviceDeadline.apply(false);
#endif
        acknowledgeStop();
        previousStart=0;
        callbackLoadHundredths.store(0,std::memory_order_relaxed);
        transport.store(Transport::Quiet,std::memory_order_release);
        SetEvent(quietEvent);
    }
    std::atomic<bool> workerReleased{false};
    void releaseWorker() noexcept {
        workerReleased.store(true,std::memory_order_release);
        workerReleased.notify_one();
    }
    // On the synchronous WASAPI backend the stop hook follows the final
    // data callback on the *same* worker. Do not wait for an extra callback
    // full of silence before requesting stop. Let miniaudio drain and reset
    // the actual endpoint as usual, including the end of very short notes.
    static ma_result stopOnWorker(ma_device *device) {
        auto &self=*static_cast<Impl *>(device->pUserData);
        // Endpoint loss can race a resume before miniaudio reports Stopped.
        // Quiet already drained the graph. Either keep it with the control
        // owner, or acquire the fully configured replacement published by Live.
        auto state=Transport::Quiet;
        const bool parked=self.transport.compare_exchange_strong(state,Transport::Closing,
            std::memory_order_acq_rel) || state==Transport::Closing;
#ifdef CW_WIN64_PLUGIN_CONTEXT
        self.deviceDeadline.apply(false);
#endif
        if(!parked)self.drainMix();
        if(self.stopRequested.load(std::memory_order_acquire)){
            if(!parked)self.acknowledgeStop();
            self.releaseWorker();
        }
        return ma_device_stop__wasapi(device);
    }
#endif
    static void callback(ma_device *device,void *output,const void *input,ma_uint32 frames){
        auto &self=*static_cast<Impl *>(device->pUserData);
#if defined(MA_HAS_WASAPI)
        const auto state=self.transport.load(std::memory_order_acquire);
        if(state!=Transport::Live){
            std::fill_n(static_cast<float *>(output),std::size_t(frames)*2,0.f);
            if(state==Transport::RequestQuiet)self.enterQuiet();
            return;
        }
#endif
#ifdef CW_WASAPI_PADDING_PROBE
        if(!self.callbackMmcss.load(std::memory_order_relaxed))
            self.callbackMmcss.store(device->wasapi.hAvrtHandle?2u:1u,std::memory_order_relaxed);
#endif
        const auto start=now();
        // Any work spilling into this period counts against this callback.
        // Even a PCM-only observer starts its next block after the prior DSP.
        self.drainMix();
        const bool clickOnly=self.clickOnly.load(std::memory_order_acquire);
        bool processed=false,workerOwnsBlock=false;
        if(self.observer)self.observer->enter();
        if(self.stopRequested.load(std::memory_order_acquire)){
            self.acknowledgeStop();
            std::fill_n(static_cast<float *>(output),std::size_t(frames)*2,0.f);
        } else if (!self.beginBlock()) {
            std::fill_n(static_cast<float *>(output),std::size_t(frames)*2,0.f);
        }else{
            auto remaining = self.playbackLeadInFrames.load(std::memory_order_acquire);
            auto silence = std::min<std::uint32_t>(frames, remaining);
            if (silence && !self.playbackLeadInFrames.compare_exchange_strong(remaining, remaining - silence,
                    std::memory_order_acq_rel)) silence = frames;
            auto *samples = static_cast<float *>(output);
            if (silence) std::fill_n(samples, std::size_t(silence) * 2, 0.f);
            if (const auto count = frames - silence; count) {
                processed=true;
                samples += std::size_t(silence) * 2;
                const auto *capture = input ? static_cast<const float *>(input) +
                    std::size_t(silence) * device->capture.channels : nullptr;
                const auto measured=now();
                const auto preview=self.previewClock.next(measured,count,device->sampleRate,self.previewStallNs);
                if(self.observer)self.observer->previewClock(preview,measured);
                if(clickOnly)std::fill_n(samples,std::size_t(count)*2,0.f);
                else if(self.input)self.input->process(capture,samples,
                    count,self.deviceEvents.streamDisrupted(),measured,preview);
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
                // Thread activation (including the plugin calling context)
                // may outlast the first device request. Until it is ready,
                // render inline exactly as on an endpoint without a worker.
                else if(self.useMixWorker && self.mixWorker->initialized.load(std::memory_order_acquire) &&
                        count>=64 && count<=self.mixWorker->pcm.size()/2){
                    workerOwnsBlock=true;
                    self.mixWorker->render(samples,count,measured,preview,{start,frames});
                }
#endif
                else self.engine->processInputAt(nullptr,0,samples,count,measured,preview);
                if(const auto request=self.requestedClick.exchange(0,std::memory_order_relaxed)) {
                    self.previewClick.prepare(device->sampleRate);
                    self.previewClick.trigger(request==2);
                    self.clickInProgress=true;
                }
                if(self.clickInProgress) {
                    for(ma_uint32 i=0;i<count && self.previewClick.active();++i) {
                        const auto click=self.previewClick.sample();
                        samples[2*i]=std::clamp(samples[2*i]+click,-1.f,1.f);
                        samples[2*i+1]=std::clamp(samples[2*i+1]+click,-1.f,1.f);
                    }
                    self.clickInProgress=self.previewClick.active();
                }
            }
            if(!workerOwnsBlock)self.endBlock();
        }
        // Independent of the mixer analyzer's selected insert. Tap the final stereo callback.
        const auto tap = self.outputTap.source();
        if (tap.bus == 0) self.outputTap.write(tap, static_cast<const float *>(output), frames);
        self.intervals.mix(static_cast<float *>(output),frames,device->sampleRate);
        if(self.observer)self.observer->leave(static_cast<float *>(output),frames);
        const auto delivered=now();
        if(processed){
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
            if(workerOwnsBlock)self.mixWorker->finishBranch(delivered);
            else
#endif
                self.recordWork(delivered-start,frames);
        }
        if(self.timingEnabled){self.timing.record(frames,device->sampleRate,delivered-start,self.previousStart && start>=self.previousStart?start-self.previousStart:0);self.previousStart=start;}
#ifdef CW_WASAPI_PADDING_PROBE
        if(self.paddingEnabled.load(std::memory_order_acquire) && !self.stopRequested.load(std::memory_order_relaxed))
            self.sampleRenderPadding();
#endif
#if defined(MA_HAS_WASAPI)
        if(self.transport.load(std::memory_order_acquire)==Transport::RequestQuiet)self.enterQuiet();
#endif
    }
};
static void initDeviceContext(ma_context &context) {
#ifdef _WIN32
    constexpr ma_backend backends[] = {ma_backend_wasapi};
#elif defined(__APPLE__)
    constexpr ma_backend backends[] = {ma_backend_coreaudio};
#else
    constexpr ma_backend backends[] = {ma_backend_pulseaudio, ma_backend_alsa, ma_backend_jack};
#endif
    if(ma_context_init(backends,sizeof(backends)/sizeof(backends[0]),nullptr,&context)!=MA_SUCCESS)
        throw std::runtime_error("Audio device unavailable; WAV export remains available");
}
static std::string endpointKey(ma_backend backend,const ma_device_id &id) {
    switch(backend){
    case ma_backend_coreaudio:return id.coreaudio;
    case ma_backend_pulseaudio:return std::string("pulse:")+id.pulse;
    case ma_backend_alsa:return std::string("alsa:")+id.alsa;
    case ma_backend_jack:return "jack:"+std::to_string(id.jack);
    case ma_backend_wasapi:break;
    default:return {};
    }
    std::string key;
    for (auto value : id.wasapi) {
        if (!value)
            break;
        char part[5];
        std::snprintf(part, sizeof(part), "%04x", unsigned(value));
        key += part;
    }
    return key;
}
static std::vector<AudioOutputDevice> enumerate(bool capture) {
    ma_context context{};
    initDeviceContext(context);
    struct Cleanup {
        ma_context *context;
        ~Cleanup() {
            ma_context_uninit(context);
        }
    } cleanup{&context};
    ma_device_info *infos = nullptr;
    ma_uint32 count = 0;
    auto resultCode = capture ? ma_context_get_devices(&context, nullptr, nullptr, &infos, &count)
                              : ma_context_get_devices(&context, &infos, &count, nullptr, nullptr);
    if (resultCode != MA_SUCCESS)
        throw std::runtime_error("Audio device enumeration failed");
    std::vector<AudioOutputDevice> result;
    for (ma_uint32 i = 0; i < count; ++i)
        result.push_back({endpointKey(context.backend,infos[i].id), infos[i].name, infos[i].isDefault != 0});
    return result;
}
std::vector<AudioOutputDevice> MiniaudioBackend::outputs() {
    return enumerate(false);
}
std::vector<AudioOutputDevice> MiniaudioBackend::inputs() {
    return enumerate(true);
}
MiniaudioBackend::MiniaudioBackend(AudioEngine &e, const AudioDeviceSettings &settings,const std::optional<AudioInputSettings> &input)
    : impl_(std::make_unique<Impl>()) {
    if (settings.sampleRate < 8000 || settings.sampleRate > 384000 || settings.bufferFrames < 32 ||
        settings.bufferFrames > 8192)
        throw std::runtime_error("Invalid audio device settings");
    impl_->engine = &e;
    impl_->requestedBuffer=settings.bufferFrames;
    initDeviceContext(impl_->context);
    impl_->contextInitialized = true;
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
    if(!input && impl_->context.callbacks.onDeviceStart==ma_device_start__wasapi)
        impl_->context.callbacks.onDeviceStart=Impl::startWithOpeningAudio;
#endif
#if defined(MA_HAS_WASAPI)
    if(!input && impl_->context.callbacks.onDeviceStop==ma_device_stop__wasapi &&
       !ma_context_is_backend_asynchronous(&impl_->context)){
        impl_->context.callbacks.onDeviceStop=Impl::stopOnWorker;
        impl_->quietEvent=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    }
#endif
    if(input && (input->channels<1 || input->channels>2))throw std::runtime_error("Invalid audio input format");
    auto config = ma_device_config_init(input?ma_device_type_duplex:ma_device_type_playback);
    ma_device_id selectedInput{};
    if(input){
        config.capture.format=ma_format_f32;config.capture.channels=input->channels;
        if(!input->inputId.empty()){
            ma_device_info *infos=nullptr;ma_uint32 count=0;
            if(ma_context_get_devices(&impl_->context,nullptr,nullptr,&infos,&count)!=MA_SUCCESS)throw std::runtime_error("Audio device enumeration failed");
            bool found=false;
            for(ma_uint32 i=0;i<count;++i)if(endpointKey(impl_->context.backend,infos[i].id)==input->inputId){selectedInput=infos[i].id;found=true;break;}
            if(!found)throw std::runtime_error("Selected input unavailable");
            config.capture.pDeviceID=&selectedInput;
        }
    }
    ma_device_id selected{};
    if (!settings.outputId.empty()) {
        ma_device_info *infos = nullptr;
        ma_uint32 count = 0;
        if (ma_context_get_devices(&impl_->context, &infos, &count, nullptr, nullptr) != MA_SUCCESS)
            throw std::runtime_error("Audio device enumeration failed");
        bool found = false;
        for (ma_uint32 i = 0; i < count; ++i)
            if (endpointKey(impl_->context.backend,infos[i].id) == settings.outputId) {
                selected = infos[i].id;
                found = true;
                break;
            }
        if (!found)
            throw std::runtime_error(
                "Selected output unavailable. Choose the system default in Audio settings.");
        config.playback.pDeviceID = &selected;
    }
    // Resolve the current default to a concrete endpoint for calibration identity.
    // A playback-only WASAPI stream needs one concrete endpoint, not a
    // list of every recording and playback device. Retain the enumerator
    // fallback and the paired input/output selection for recording.
#if defined(MA_HAS_WASAPI)
    if(settings.outputId.empty() && !input && impl_->context.backend==ma_backend_wasapi){
        auto *context=&impl_->context;
        auto *id=ma_context_get_default_device_id__wasapi(context,ma_device_type_playback);
        if(id){
            const std::wstring_view endpoint(id);
            if(!endpoint.empty() && endpoint.size()<std::size(selected.wasapi)){
                std::copy(endpoint.begin(),endpoint.end(),selected.wasapi);
                config.playback.pDeviceID=&selected;
            }
            ma_CoTaskMemFree(context,id);
        }
    }
#endif
    if(!config.playback.pDeviceID || (input && input->inputId.empty())){
        ma_device_info *outs=nullptr,*ins=nullptr;ma_uint32 outCount=0,inCount=0;
        if(ma_context_get_devices(&impl_->context,&outs,&outCount,&ins,&inCount)!=MA_SUCCESS)throw std::runtime_error("Audio device enumeration failed");
        if(settings.outputId.empty())for(ma_uint32 n=0;n<outCount;++n)if(outs[n].isDefault){selected=outs[n].id;config.playback.pDeviceID=&selected;break;}
        if(input && input->inputId.empty())for(ma_uint32 n=0;n<inCount;++n)if(ins[n].isDefault){selectedInput=ins[n].id;config.capture.pDeviceID=&selectedInput;break;}
    }
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = settings.sampleRate;
    config.periodSizeInFrames = settings.bufferFrames;
#ifdef _WIN32
    // Default for input and playback without a dedicated mix thread.
    config.wasapi.usage = ma_wasapi_usage_pro_audio;
#endif
    config.dataCallback = Impl::callback;
    config.notificationCallback = Impl::notification;
    config.pUserData = impl_.get();
    if (ma_device_init(&impl_->context, &config, &impl_->device) != MA_SUCCESS)
        throw std::runtime_error("Audio device unavailable; WAV export remains available");
    impl_->initialized = true;
    // Permit the endpoint's opening fill and short bursts. A forward jump
    // beyond four service windows (at least 50 ms) remains visible as a stall.
    impl_->previewStallNs=std::uint64_t((std::max)(50000000.,4.*playbackServiceFrames()*1e9/sampleRate()));
    if(input){
        impl_->input=std::make_unique<AudioInputBridge>(e,impl_->device.sampleRate,input->channels);
        // Pin the configuration to the stream that was opened. A rerouted
        // or interrupted stream cannot advertise a calibration key.
        impl_->latencyKey=LatencyDeviceKey{inputEndpoint(),outputEndpoint(),inputName(),name(),
            impl_->device.sampleRate,input->channels,impl_->requestedBuffer,period(),
            nativeInputSampleRate(),nativeSampleRate()};
        if(impl_->latencyKey->input.empty() || impl_->latencyKey->output.empty())
            impl_->latencyKey.reset();
#ifdef _WIN32
        impl_->device.wasapi.cwOnCapturePacket=Impl::capturePacket;
#endif
    }
}
void MiniaudioBackend::enableTiming(bool value){if(running())throw std::runtime_error("Stop audio before configuring timing");impl_->timingEnabled=value;impl_->previousStart=0;}
CallbackTiming::Snapshot MiniaudioBackend::callbackTiming() const noexcept {return impl_->timing.snapshot();}
MiniaudioBackend::MixTiming MiniaudioBackend::mixTiming() const noexcept {
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
    if(const auto &w=impl_->mixWorker)
        return {w->blocks.load(),w->early.load(),w->fullOver.load(),w->maximum.load(),
                impl_->threadMode.load(std::memory_order_relaxed)==WasapiThreadMode::ParallelMix,
                w->appliedLimit.load(std::memory_order_relaxed)};
#endif
    return {};
}
AudioDeviceEvents::Snapshot MiniaudioBackend::deviceEvents() const noexcept {return impl_->deviceEvents.snapshot();}
#ifdef CW_WASAPI_PADDING_PROBE
std::array<unsigned,2> MiniaudioBackend::nativeDuplexChannels() const noexcept {
    return {impl_->input?impl_->device.capture.internalChannels:0u,impl_->device.playback.internalChannels};
}
bool MiniaudioBackend::prepareDuplexClockProbe() {
    auto &p=*impl_;
    if(running() || !p.input || p.probeClocks[0] || p.probeClocks[1])return false;
    const std::array clients{static_cast<IAudioClient *>(p.device.wasapi.pAudioClientCapture),
                             static_cast<IAudioClient *>(p.device.wasapi.pAudioClientPlayback)};
    for(std::size_t i=0;i<clients.size();++i){
        UINT64 frequency=0;
        if(!clients[i] || FAILED(clients[i]->GetService(IID_PPV_ARGS(&p.probeClocks[i]))) ||
           FAILED(p.probeClocks[i]->GetFrequency(&frequency)) || !frequency)break;
        p.probeClockFrequencies[i]=frequency;
    }
    if(p.probeClockFrequencies[0] && p.probeClockFrequencies[1]){
        p.device.wasapi.cwCapturePacketClock=MA_TRUE;
        return true;
    }
    p.probeClockFrequencies={};
    for(auto &clock:p.probeClocks){
        if(clock)clock->Release();
        clock=nullptr;
    }
    return false;
}
std::array<std::uint64_t,2> MiniaudioBackend::duplexClockFrequencies() const noexcept {
    return impl_->probeClockFrequencies;
}
WasapiDuplexClockSamples MiniaudioBackend::sampleDuplexClocks() const noexcept {
    const auto position=[](IAudioClock *clock)->std::optional<WasapiClockSample>{
        UINT64 frames=0,qpc=0;
        if(!clock || clock->GetPosition(&frames,&qpc)!=S_OK || !qpc)return {};
        return WasapiClockSample{frames,qpc};
    };
    return {position(impl_->probeClocks[0]),position(impl_->probeClocks[1]),impl_->packetClockSample()};
}
WasapiCapturePacketTrace MiniaudioBackend::capturePacketTrace() const noexcept {
    return impl_->captureTrace;
}
void MiniaudioBackend::observeRenderPadding(bool enabled) noexcept {
    impl_->paddingEnabled.store(enabled,std::memory_order_release);
}
bool MiniaudioBackend::injectEndpointProbeEvent(bool input,WasapiEndpointProbeEvent event) const noexcept {
    auto &device=impl_->device;
    auto &client=device.wasapi.notificationClient;
    if(!impl_->input || !device.wasapi.pDeviceEnumerator ||
       device.wasapi.allowCaptureAutoStreamRouting || device.wasapi.allowPlaybackAutoStreamRouting)return false;
    const auto *id=input?device.capture.id.wasapi:device.playback.id.wasapi;
    switch(event){
    case WasapiEndpointProbeEvent::UnrelatedRemoval:
        return ma_IMMNotificationClient_OnDeviceRemoved(&client,L"Centweave unbound endpoint")==S_OK;
    case WasapiEndpointProbeEvent::Active:
        return ma_IMMNotificationClient_OnDeviceStateChanged(&client,id,MA_MM_DEVICE_STATE_ACTIVE)==S_OK;
    case WasapiEndpointProbeEvent::Disabled:
        return ma_IMMNotificationClient_OnDeviceStateChanged(&client,id,MA_MM_DEVICE_STATE_DISABLED)==S_OK;
    case WasapiEndpointProbeEvent::Unplugged:
        return ma_IMMNotificationClient_OnDeviceStateChanged(&client,id,MA_MM_DEVICE_STATE_UNPLUGGED)==S_OK;
    case WasapiEndpointProbeEvent::Removed:
        return ma_IMMNotificationClient_OnDeviceRemoved(&client,id)==S_OK;
    }
    return false;
}
std::optional<bool> MiniaudioBackend::wasapiCallbackMmcss() const noexcept {
    const auto state=impl_->callbackMmcss.load(std::memory_order_relaxed);
    if(!state)return std::nullopt;
    return state==2;
}
WasapiRenderPaddingSnapshot MiniaudioBackend::renderPadding() const noexcept {
    const auto &p=*impl_;
    const auto count=p.paddingSamples.load(std::memory_order_acquire);
    return {count,p.emptyPadding.load(std::memory_order_relaxed),p.belowPeriodPadding.load(std::memory_order_relaxed),
        p.paddingFailures.load(std::memory_order_relaxed),p.maxPaddingQueryNs.load(std::memory_order_relaxed),
        count?p.minPadding.load(std::memory_order_relaxed):0};
}
#endif
void MiniaudioBackend::attachObserver(AudioCallbackObserver *observer,ObserverScope scope){
    if(running())throw std::runtime_error("Stop audio before attaching observer");
    impl_->observer=observer;
    impl_->allowEarlyPcm=!observer || scope==ObserverScope::PcmOnly;
}
bool MiniaudioBackend::duplex() const {return bool(impl_->input);}
AudioInputBridge *MiniaudioBackend::inputBridge() const {return impl_->input.get();}
std::string MiniaudioBackend::inputName() const {return impl_->input?impl_->device.capture.name:"";}
void MiniaudioBackend::attachRecorder(AudioRecorder *recorder,const RecordingWindow &window,const RecordingPostroll &postroll){
    if(ma_device_is_started(&impl_->device))throw std::runtime_error("Stop audio before attaching recording");
    if(!impl_->input)throw std::runtime_error("Audio input is not enabled");
    impl_->input->attachRecorder(recorder,window,postroll);
}
std::string MiniaudioBackend::inputEndpoint() const {return impl_->input?endpointKey(impl_->context.backend,impl_->device.capture.id):"";}
std::string MiniaudioBackend::outputEndpoint() const {return endpointKey(impl_->context.backend,impl_->device.playback.id);}
bool MiniaudioBackend::systemDefaultOutputChanged() const {
#ifdef _WIN64
    if(auto *owner=impl_->endpointOwner;owner && owner!=DirectPluginThread::current())
        return owner->invoke([this]{return systemDefaultOutputChanged();});
#endif
#ifdef _WIN32
    if(impl_->context.backend!=ma_backend_wasapi)return false;
    auto *enumerator=static_cast<ma_IMMDeviceEnumerator *>(impl_->device.wasapi.pDeviceEnumerator);
    if(!enumerator)return false;
    auto *context=&impl_->context;
    auto *current=ma_context_get_default_device_id_from_IMMDeviceEnumerator__wasapi(context,enumerator,ma_device_type_playback);
    if(!current)return false;
    const bool changed=std::wstring_view(current)!=impl_->device.playback.id.wasapi;
    ma_CoTaskMemFree(context,current);
    return changed;
#else
    return false;
#endif
}
unsigned MiniaudioBackend::nativeInputSampleRate() const {return impl_->input?impl_->device.capture.internalSampleRate:0;}
std::optional<LatencyDeviceKey> MiniaudioBackend::recordingLatencyKey() const {
    if(impl_->deviceEvents.streamDisrupted())return {};
    return impl_->latencyKey;
}
void MiniaudioBackend::attachCalibration(LatencyCalibration *probe){
    if(ma_device_is_started(&impl_->device) || !impl_->input)throw std::runtime_error("Stop duplex audio before attaching calibration");
    impl_->input->attachCalibration(probe);
}
#ifdef _WIN64
std::future<std::unique_ptr<MiniaudioBackend>> MiniaudioBackend::preparePreview(
        DirectPluginThread &owner,AudioEngine &engine,AudioDeviceSettings settings) {
    owner.start();
    return owner.submit([&owner,&engine,settings=std::move(settings)] {
        auto device=std::make_unique<MiniaudioBackend>(engine,settings);
        device->impl_->endpointOwner=&owner;
        return device;
    });
}
#endif
MiniaudioBackend::~MiniaudioBackend() {
    if(impl_->initialized)stop();
#ifdef _WIN64
    // Device/context teardown includes COM releases on the creating apartment.
    if(auto *owner=impl_->endpointOwner;owner && owner!=DirectPluginThread::current())
        owner->invoke([this]{impl_.reset();});
#endif
}
unsigned MiniaudioBackend::nativeSampleRate() const {
    return impl_->device.playback.internalSampleRate;
}
std::string MiniaudioBackend::name() const {
    return impl_->device.playback.name;
}
void MiniaudioBackend::start() {
    startPlayback(false);
}
void MiniaudioBackend::startTransport() {
    startPlayback(false,true);
}
void MiniaudioBackend::setPlaybackLeadIn(std::uint32_t frames) noexcept {
    impl_->playbackLeadInFrames.store(frames, std::memory_order_release);
}

std::uint32_t MiniaudioBackend::playbackLeadIn() const noexcept {
    return impl_->playbackLeadInFrames.load(std::memory_order_acquire);
}

void MiniaudioBackend::holdPlayback(bool held) noexcept {
    auto &gate=impl_->playbackGate;
    if(!held){
        gate.fetch_and(~Impl::held,std::memory_order_release);
        return;
    }
    if(!(gate.fetch_or(Impl::held,std::memory_order_acq_rel)&Impl::rendering))return;
    // Only wait for a block already in progress. The callback never waits
    // for the UI. A broken plugin must not keep the Pause button blocked.
    const auto until=std::chrono::steady_clock::now()+std::chrono::milliseconds(12);
    while(gate.load(std::memory_order_acquire)&Impl::rendering)
        if(!impl_->heldBlockDone.try_acquire_until(until))break;
}
void MiniaudioBackend::previewMetronomeClick(bool accent) {
    impl_->requestedClick.store(accent?2u:1u,std::memory_order_relaxed);
    if(running())return;
    try {startPlayback(true);}
    catch(...) {
        impl_->requestedClick.store(0,std::memory_order_relaxed);
        throw;
    }
}
void MiniaudioBackend::stopPreviewOnly() {
    if(running() && impl_->clickOnly.load(std::memory_order_acquire))stop();
}
void MiniaudioBackend::previewInterval(double root,double target) {
    const double limit=.49*sampleRate();
    if(!(root>0. && root<limit && target>0. && target<limit))
        throw std::invalid_argument("Outside the audition frequency range.");
    if(!running())startPlayback(true);
    impl_->intervals.play(root,target);
}
void MiniaudioBackend::releaseInterval() noexcept {impl_->intervals.release();}
void MiniaudioBackend::startPlayback(bool clickOnly,[[maybe_unused]] bool transport) {
    bool resume=false;
#if defined(MA_HAS_WASAPI)
    if(impl_->transportStop.valid() && !stop())
        throw std::runtime_error("Audio stop failed; check device connection.");
    const auto state=impl_->transport.load(std::memory_order_acquire);
    if(state==Impl::Transport::Quiet || state==Impl::Transport::Closing){
        resume=state==Impl::Transport::Quiet && !clickOnly && ma_device_is_started(&impl_->device) &&
               !impl_->deviceEvents.streamDisrupted();
#ifdef CW_WIN64_PLUGIN_CONTEXT
        if(transport && impl_->engine->needsPlaybackPrefill())resume=false;
#endif
        if(!resume && !stop())throw std::runtime_error("Audio stop failed; check device connection.");
    }
#endif
    impl_->clickOnly.store(clickOnly,std::memory_order_release);
    bool starting=!ma_device_is_started(&impl_->device);
    if(starting || resume){
        impl_->intervals.resetForStart();
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
        bool useMixWorker=!clickOnly && !impl_->input && impl_->context.callbacks.onDeviceStop==Impl::stopOnWorker &&
                          impl_->engine->hasCompensatedDeviceWork();
        if(useMixWorker && !impl_->mixWorker){
            try{impl_->mixWorker=std::make_unique<Impl::MixWorker>(*impl_);}
            catch(const std::system_error &){useMixWorker=false;}
            catch(const std::bad_alloc &){useMixWorker=false;}
        }
        // Quiet already drained the old graph. Only restart if the prepared
        // graph actually changes the WASAPI registration. In particular, a
        // failed worker allocation may still leave an ordinary graph.
        if(resume && !starting && !canKeepThreadMode(impl_->threadMode.load(std::memory_order_relaxed),useMixWorker)){
            if(!stop())throw std::runtime_error("Audio stop failed; check device connection.");
            resume=false;
            starting=true;
        }
        if(!useMixWorker && impl_->useMixWorker)
            impl_->mixWorker->appliedLimit.store(0,std::memory_order_relaxed);
        impl_->useMixWorker=useMixWorker;
        impl_->deadlineLimit=impl_->useMixWorker?
            PlaybackDeadline::forEndpoint(impl_->requestedBuffer,impl_->device.sampleRate):0;
        impl_->prefillPending.store(transport && impl_->context.callbacks.onDeviceStart==Impl::startWithOpeningAudio &&
                                    impl_->engine->needsPlaybackPrefill());
#endif
        impl_->clickInProgress=false;
        impl_->callbackLoadHundredths.store(0,std::memory_order_relaxed);
#ifdef _WIN32
        impl_->captureContinuity.reset();
#endif
        impl_->previewClock.reset();
#ifdef CW_WASAPI_PADDING_PROBE
        impl_->callbackMmcss.store(0,std::memory_order_relaxed);
        impl_->packetClockSequence.store(0);
        impl_->captureTrace.packets=impl_->captureTrace.discontinuityFlags=0;
        impl_->captureTrace.timestampErrors=impl_->captureTrace.unflaggedDiscontinuities=0;
#endif
    }
    impl_->stopRequested.store(false,std::memory_order_release);
    impl_->stopAcknowledged.store(false,std::memory_order_release);
#if defined(MA_HAS_WASAPI)
    if(resume && !starting){
        auto expected=Impl::Transport::Quiet;
        if(!impl_->transport.compare_exchange_strong(expected,Impl::Transport::Live,std::memory_order_acq_rel)){
            // The endpoint closed before it could take back the graph.
            impl_->stopAcknowledged.store(true,std::memory_order_release);
            throw std::runtime_error("Audio device stopped during resume; check device connection.");
        }
        return;
    }
    if(starting)impl_->transport.store(Impl::Transport::Live,std::memory_order_release);
#endif
    if(starting)impl_->deviceEvents.expectStart();
    if (ma_device_start(&impl_->device) != MA_SUCCESS){
        if(starting)impl_->deviceEvents.cancelExpectedStart();
        throw std::runtime_error("Audio device start failed");
    }
}
bool MiniaudioBackend::running() const {
#if defined(MA_HAS_WASAPI)
    const auto state=impl_->transport.load(std::memory_order_acquire);
    if(state==Impl::Transport::Quiet || state==Impl::Transport::Closing)return false;
#endif
    return ma_device_is_started(&impl_->device)!=0;
}
double MiniaudioBackend::callbackLoadPercent() const noexcept {
    return impl_->callbackLoadHundredths.load(std::memory_order_relaxed)/100.;
}
bool MiniaudioBackend::stopForTransport() {
#if defined(MA_HAS_WASAPI)
    auto &s=*impl_;
    const auto state=s.transport.load(std::memory_order_acquire);
    if(state==Impl::Transport::Quiet || state==Impl::Transport::Closing)return true;
    if(s.transportStop.valid())return stop();
    if(s.context.callbacks.onDeviceStop==Impl::stopOnWorker && ma_device_is_started(&s.device)){
        // Never wait a long device period to quiesce. On a delayed callback
        // or a disconnected endpoint fall back to the normal WASAPI stop hook.
        if(s.quietEvent && !s.input && s.device.type==ma_device_type_playback && !s.clickOnly.load() &&
           s.device.playback.shareMode==ma_share_mode_shared && period() && nativeSampleRate() &&
           period()*1000ull<=nativeSampleRate()*11ull && !s.deviceEvents.streamDisrupted()){
            ResetEvent(s.quietEvent);
            s.transport.store(Impl::Transport::RequestQuiet,std::memory_order_release);
            if(WaitForSingleObject(s.quietEvent,16)==WAIT_OBJECT_0 &&
               s.transport.load(std::memory_order_acquire)==Impl::Transport::Quiet){
                s.quietSince=std::chrono::steady_clock::now();
                return true;
            }
            return stop();
        }
        s.workerReleased.store(false,std::memory_order_relaxed);
        s.stopRequested.store(true,std::memory_order_release);
        try {
            s.transportStop=std::async(std::launch::async,[&s] {
                const auto result=ma_device_stop(&s.device);
                // A lost endpoint may exit without entering the stop hook.
                s.releaseWorker();
                return result;
            });
        }catch(...){return stop();} // A helper is optional.
        s.workerReleased.wait(false,std::memory_order_acquire);
        if(!s.stopAcknowledged.load(std::memory_order_acquire))return stop();
        return true;
    }
#endif
    return stop();
}
void MiniaudioBackend::releaseIdleTransport(){
#if defined(MA_HAS_WASAPI)
    auto &s=*impl_;
    if(s.transport.load(std::memory_order_acquire)!=Impl::Transport::Quiet || s.transportStop.valid() ||
       std::chrono::steady_clock::now()-s.quietSince<std::chrono::seconds(1))return;
    // Already acknowledged by the device thread. Release the idle stream
    // without making the GUI wait for WASAPI to drain its silence.
    s.stopRequested.store(true,std::memory_order_release);
    try {s.transportStop=std::async(std::launch::async,[&s]{return ma_device_stop(&s.device);});}
    catch(...){stop();}
#endif
}
bool MiniaudioBackend::stop() {
    releaseInterval();
#if defined(MA_HAS_WASAPI)
    if(impl_->transportStop.valid()){
        const auto result=impl_->transportStop.get();
        if(result==MA_SUCCESS)impl_->transport.store(Impl::Transport::Live,std::memory_order_release);
        return result==MA_SUCCESS && impl_->stopAcknowledged.load(std::memory_order_acquire);
    }
    // An endpoint notification may already be stopping the device, before
    // its worker has reached stopOnWorker. Join that stop before giving up
    // the parked state or allowing the next start to reconfigure the worker.
    const auto state=ma_device_get_state(&impl_->device);
    if(state==ma_device_state_stopping || state==ma_device_state_starting){
        if(ma_device_stop(&impl_->device)!=MA_SUCCESS)return false;
    }
    if(ma_device_get_state(&impl_->device)==ma_device_state_stopped)
        impl_->transport.store(Impl::Transport::Live,std::memory_order_release);
#endif
    if(!ma_device_is_started(&impl_->device))return impl_->stopAcknowledged.load(std::memory_order_acquire);
    impl_->stopRequested.store(true,std::memory_order_release);
#if defined(MA_HAS_WASAPI)
    if(impl_->context.callbacks.onDeviceStop!=Impl::stopOnWorker)
#endif
    {
        const auto waitMs=(std::max)(500.,100.+2000.*impl_->device.playback.internalPeriodSizeInFrames/(std::max)(1u,impl_->device.playback.internalSampleRate));
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(static_cast<long long>(waitMs));
        while(!impl_->stopAcknowledged.load(std::memory_order_acquire) && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto result=ma_device_stop(&impl_->device);
#if defined(MA_HAS_WASAPI)
    if(result==MA_SUCCESS)impl_->transport.store(Impl::Transport::Live,std::memory_order_release);
#endif
    return result==MA_SUCCESS && impl_->stopAcknowledged.load(std::memory_order_acquire);
}
OutputAudioTap &MiniaudioBackend::outputTap() noexcept { return impl_->outputTap; }
double MiniaudioBackend::sampleRate() const {
    return impl_->device.sampleRate;
}
unsigned MiniaudioBackend::period() const {
    return impl_->device.playback.internalPeriodSizeInFrames;
}
unsigned MiniaudioBackend::playbackServiceFrames() const {
    const auto nativeRate=nativeSampleRate();
    const auto enginePeriod=nativeRate?unsigned(std::ceil(period()*sampleRate()/nativeRate)):0u;
    const auto serviceFrames=(std::max)(impl_->requestedBuffer,enginePeriod);
#ifdef _WIN32
    if(impl_->device.pContext->backend==ma_backend_wasapi && nativeRate){
        // WASAPI can pull more than one service period while filling its
        // endpoint buffer. Prepare those onsets plus the next service block.
        const auto nativeBuffer=impl_->device.wasapi.actualBufferSizeInFramesPlayback;
        if(nativeBuffer>period()){
            const auto startupFrames=unsigned(std::ceil(nativeBuffer*sampleRate()/nativeRate));
            return startupFrames+serviceFrames;
        }
    }
#endif
    return serviceFrames;
}
unsigned MiniaudioBackend::pluginBridgeFrames() const {
    const auto nativeRate=nativeSampleRate();
    const auto steady=PluginRenderPipeline::latencyForDevice(impl_->requestedBuffer,period(),nativeRate,sampleRate());
    const auto service=(std::max)(std::uint64_t(impl_->requestedBuffer),
                                std::uint64_t(std::ceil(period()*sampleRate()/nativeRate)));
    // The endpoint can consume the opening fill and its first service block
    // before the worker has run. Reserve another service interval for dispatch
    // and the packet quantum for assembly, just as in the steady-state budget.
    constexpr std::uint64_t packetFrames=256;
    const auto opening=std::uint64_t(playbackServiceFrames())+service+packetFrames;
    const auto rounded=((opening+packetFrames-1)/packetFrames)*packetFrames;
    if(rounded>32768)throw std::invalid_argument("Isolated bridge startup exceeds supported budget");
    return (std::max)(steady,unsigned(rounded));
}
struct MiniaudioCapture::Impl {
    ma_context context{};
    ma_device device{};
    bool contextReady = false, deviceReady = false;
    ~Impl() {
        if (deviceReady)
            ma_device_uninit(&device);
        if (contextReady)
            ma_context_uninit(&context);
    }
};
static void captureCallback(ma_device *device, void *, const void *input, ma_uint32 frames) {
    static_cast<AudioRecorder *>(device->pUserData)
        ->push(static_cast<const float *>(input), frames);
}
MiniaudioCapture::MiniaudioCapture(AudioRecorder &recorder, const std::string &id, unsigned rate,
                                   unsigned channels, unsigned buffer)
    : impl_(std::make_unique<Impl>()) {
    if (rate != recorder.sampleRate() || channels != recorder.channels() || buffer < 32 ||
        buffer > 8192)
        throw std::runtime_error("Capture settings do not match recording format");
    initDeviceContext(impl_->context);
    impl_->contextReady = true;
    auto config = ma_device_config_init(ma_device_type_capture);
    ma_device_id selected{};
    if (!id.empty()) {
        ma_device_info *infos = nullptr;
        ma_uint32 count = 0;
        if (ma_context_get_devices(&impl_->context, nullptr, nullptr, &infos, &count) != MA_SUCCESS)
            throw std::runtime_error("Audio device enumeration failed");
        bool found = false;
        for (ma_uint32 i = 0; i < count; ++i)
            if (endpointKey(impl_->context.backend,infos[i].id) == id) {
                selected = infos[i].id;
                found = true;
                break;
            }
        if (!found)
            throw std::runtime_error("Selected input unavailable");
        config.capture.pDeviceID = &selected;
    }
    config.capture.format = ma_format_f32;
    config.capture.channels = channels;
    config.sampleRate = rate;
    config.periodSizeInFrames = buffer;
    config.dataCallback = captureCallback;
    config.pUserData = &recorder;
    if (ma_device_init(&impl_->context, &config, &impl_->device) != MA_SUCCESS)
        throw std::runtime_error("Audio input unavailable; check Windows microphone access");
    impl_->deviceReady = true;
    if (impl_->device.sampleRate != rate)
        throw std::runtime_error("Input sample rate differs from recording format");
}
MiniaudioCapture::~MiniaudioCapture() = default;
void MiniaudioCapture::start() {
    if (ma_device_start(&impl_->device) != MA_SUCCESS)
        throw std::runtime_error("Audio input start failed");
}
void MiniaudioCapture::stop() {
    ma_device_stop(&impl_->device);
}
unsigned MiniaudioCapture::sampleRate() const {
    return impl_->device.sampleRate;
}
} // namespace cw
