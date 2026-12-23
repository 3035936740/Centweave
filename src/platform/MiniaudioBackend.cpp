// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define MINIAUDIO_IMPLEMENTATION
#include "platform/MiniaudioBackend.h"
#include "engine/AudioEngine.h"
#include "engine/AudioRecorder.h"
#include "engine/AudioInputBridge.h"
#include "plugins/PluginRenderPipeline.h"
#include <cmath>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <algorithm>
#include <string_view>
#include "platform/MiniaudioConfig.h"
#include "plugins/PluginLocalContext.h"
#ifdef CW_WASAPI_PADDING_PROBE
#include <audioclient.h>
#include <array>
#endif
#include <stdexcept>
namespace cw {
struct MiniaudioBackend::Impl {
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
        if(event==AudioDeviceEvent::Started)PluginLocalContext::deviceStarted();
        if(event==AudioDeviceEvent::Stopped)PluginLocalContext::deviceStopped();
#endif
        self.deviceEvents.record(event,self.stopRequested.load(std::memory_order_acquire));
    }
    AudioCallbackObserver *observer=nullptr;
    unsigned requestedBuffer=256;
    DevicePreviewClock previewClock;
    std::atomic<bool> clickOnly{false};
    std::atomic<bool> playbackHeld{false};
    std::atomic<std::uint32_t> playbackLeadInFrames{0};
    std::atomic<unsigned> requestedClick{0};
    ClickPulse previewClick;
    bool clickInProgress=false;
    std::uint64_t previewStallNs=50000000;
    static std::uint64_t now() noexcept {return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
    std::atomic<bool> prefillPending{false};

    // Run on miniaudio's device thread, while the endpoint is stopped. The
    // first FAMISYNTH-II process call can exceed a small buffer deadline.
    // Queue the actual opening audio through miniaudio's normal converter:
    // even a single discarded warm-up sample changes this synth's state.
    static ma_result startWithOpeningAudio(ma_device *device) noexcept {
        auto &self=*static_cast<Impl *>(device->pUserData);
        if(!self.prefillPending.exchange(false) || self.clickOnly.load() ||
           self.playbackHeld.load() || self.playbackLeadInFrames.load() || self.stopRequested.load())
            return ma_device_start__wasapi(device);

        // Use the same endpoint guard as ma_device_start__wasapi. A reroute
        // must not replace the render client between GetBuffer and Start.
        auto &endpoint=device->wasapi;
        ma_mutex_lock(&endpoint.rerouteLock);
        auto *client=static_cast<ma_IAudioRenderClient *>(endpoint.pRenderClient);
        const auto frames=endpoint.periodSizeInFramesPlayback;
        BYTE *data=nullptr;
        ma_result result=MA_SUCCESS;
        const bool acquired=client && frames && !endpoint.pMappedBufferPlayback &&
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
        if(acquired && result!=MA_SUCCESS){
            ma_IAudioClient_Reset(static_cast<ma_IAudioClient *>(endpoint.pAudioClientPlayback));
            PluginLocalContext::deviceStopped();
        }
        ma_mutex_unlock(&endpoint.rerouteLock);
        return result;
    }
#endif
    void acknowledgeStop() {
        if(stopAcknowledged.load(std::memory_order_relaxed))return;
        if(!clickOnly.load(std::memory_order_acquire))engine->stopProcessing();
        stopAcknowledged.store(true,std::memory_order_release);
    }
#if defined(MA_HAS_WASAPI)
    // Only the control thread owns the future. The worker releases the
    // engine after all callbacks, before WASAPI drains its queued samples.
    std::future<ma_result> transportStop;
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
        if(self.stopRequested.load(std::memory_order_acquire)){
            self.acknowledgeStop();
            self.releaseWorker();
        }
        return ma_device_stop__wasapi(device);
    }
#endif
    static void callback(ma_device *device,void *output,const void *input,ma_uint32 frames){
        auto &self=*static_cast<Impl *>(device->pUserData);
#ifdef CW_WASAPI_PADDING_PROBE
        if(!self.callbackMmcss.load(std::memory_order_relaxed))
            self.callbackMmcss.store(device->wasapi.hAvrtHandle?2u:1u,std::memory_order_relaxed);
#endif
        const auto start=self.timingEnabled?now():0;
        const bool clickOnly=self.clickOnly.load(std::memory_order_acquire);
        if(self.observer)self.observer->enter();
        if(self.stopRequested.load(std::memory_order_acquire)){
            self.acknowledgeStop();
            std::fill_n(static_cast<float *>(output),std::size_t(frames)*2,0.f);
        } else if (self.playbackHeld.load(std::memory_order_acquire)) {
            std::fill_n(static_cast<float *>(output),std::size_t(frames)*2,0.f);
        }else{
            auto remaining = self.playbackLeadInFrames.load(std::memory_order_acquire);
            auto silence = std::min<std::uint32_t>(frames, remaining);
            if (silence && !self.playbackLeadInFrames.compare_exchange_strong(remaining, remaining - silence,
                    std::memory_order_acq_rel)) silence = frames;
            auto *samples = static_cast<float *>(output);
            if (silence) std::fill_n(samples, std::size_t(silence) * 2, 0.f);
            if (const auto count = frames - silence; count) {
                samples += std::size_t(silence) * 2;
                const auto *capture = input ? static_cast<const float *>(input) +
                    std::size_t(silence) * device->capture.channels : nullptr;
                const auto measured=now();
                const auto preview=self.previewClock.next(measured,count,device->sampleRate,self.previewStallNs);
                if(self.observer)self.observer->previewClock(preview,measured);
                if(clickOnly)std::fill_n(samples,std::size_t(count)*2,0.f);
                else if(self.input)self.input->process(capture,samples,
                    count,self.deviceEvents.streamDisrupted(),measured,preview);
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
                const auto work=now()-measured;
                const double load=double(work)*device->sampleRate/(100000.*count);
                self.callbackLoadHundredths.store(unsigned((std::min)(load,99900.)),std::memory_order_relaxed);
            }
        }
        // Independent of the mixer analyzer's selected insert. Tap the final stereo callback.
        const auto tap = self.outputTap.source();
        if (tap.bus == 0) self.outputTap.write(tap, static_cast<const float *>(output), frames);
        if(self.observer)self.observer->leave(static_cast<float *>(output),frames);
        if(self.timingEnabled){self.timing.record(frames,device->sampleRate,now()-start,self.previousStart && start>=self.previousStart?start-self.previousStart:0);self.previousStart=start;}
#ifdef CW_WASAPI_PADDING_PROBE
        if(self.paddingEnabled.load(std::memory_order_acquire) && !self.stopRequested.load(std::memory_order_relaxed))
            self.sampleRenderPadding();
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
       !ma_context_is_backend_asynchronous(&impl_->context))
        impl_->context.callbacks.onDeviceStop=Impl::stopOnWorker;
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
    if(settings.outputId.empty() || (input && input->inputId.empty())){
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
    // Let miniaudio register its own WASAPI worker as Pro Audio at start.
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
void MiniaudioBackend::enableTiming(bool value){if(ma_device_is_started(&impl_->device))throw std::runtime_error("Stop audio before configuring timing");impl_->timingEnabled=value;impl_->previousStart=0;}
CallbackTiming::Snapshot MiniaudioBackend::callbackTiming() const noexcept {return impl_->timing.snapshot();}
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
void MiniaudioBackend::attachObserver(AudioCallbackObserver *observer){if(ma_device_is_started(&impl_->device))throw std::runtime_error("Stop audio before attaching observer");impl_->observer=observer;}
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
MiniaudioBackend::~MiniaudioBackend() {if(impl_->initialized)stop();}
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
    impl_->playbackHeld.store(held, std::memory_order_release);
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
void MiniaudioBackend::stopMetronomePreview() {
    if(running() && impl_->clickOnly.load(std::memory_order_acquire))stop();
}
void MiniaudioBackend::startPlayback(bool clickOnly,[[maybe_unused]] bool transport) {
#if defined(MA_HAS_WASAPI)
    if(impl_->transportStop.valid() && !stop())
        throw std::runtime_error("Audio stop failed; check device connection.");
#endif
    impl_->clickOnly.store(clickOnly,std::memory_order_release);
    const bool starting=!ma_device_is_started(&impl_->device);
    if(starting){
#if defined(CW_WIN64_PLUGIN_CONTEXT) && defined(MA_HAS_WASAPI)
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
    if(starting)impl_->deviceEvents.expectStart();
    if (ma_device_start(&impl_->device) != MA_SUCCESS){
        if(starting)impl_->deviceEvents.cancelExpectedStart();
        throw std::runtime_error("Audio device start failed");
    }
}
bool MiniaudioBackend::running() const {return ma_device_is_started(&impl_->device)!=0;}
double MiniaudioBackend::callbackLoadPercent() const noexcept {
    return impl_->callbackLoadHundredths.load(std::memory_order_relaxed)/100.;
}
bool MiniaudioBackend::stopForTransport() {
#if defined(MA_HAS_WASAPI)
    auto &s=*impl_;
    if(s.context.callbacks.onDeviceStop==Impl::stopOnWorker && ma_device_is_started(&s.device)){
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
bool MiniaudioBackend::stop() {
#if defined(MA_HAS_WASAPI)
    if(impl_->transportStop.valid())
        return impl_->transportStop.get()==MA_SUCCESS && impl_->stopAcknowledged.load(std::memory_order_acquire);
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
