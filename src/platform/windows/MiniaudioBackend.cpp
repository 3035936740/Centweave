// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#define MA_NO_FLAC
#define MA_NO_MP3
#define MA_NO_WAV
#define MINIAUDIO_IMPLEMENTATION
#include "platform/windows/MiniaudioBackend.h"
#include "engine/AudioEngine.h"
#include "engine/AudioRecorder.h"
#include "engine/AudioInputBridge.h"
#include "plugins/PluginRenderPipeline.h"
#include <cstdio>
#include <atomic>
#include <chrono>
#include <thread>
#include <algorithm>
#include <miniaudio.h>
#include <stdexcept>
namespace cw {
struct MiniaudioBackend::Impl {
    ma_context context{};
    ma_device device{};
    bool initialized = false, contextInitialized = false;
    ~Impl() {
        if (initialized)
            ma_device_uninit(&device);
        if (contextInitialized)
            ma_context_uninit(&context);
    }
    AudioEngine *engine=nullptr;
    std::unique_ptr<AudioInputBridge> input;
    std::atomic<bool> stopRequested{false},stopAcknowledged{true};
    CallbackTiming timing;bool timingEnabled=false;std::uint64_t previousStart=0;
    AudioCallbackObserver *observer=nullptr;
    unsigned requestedBuffer=256;
    static std::uint64_t now() noexcept {return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
    static void callback(ma_device *device,void *output,const void *input,ma_uint32 frames){
        auto &self=*static_cast<Impl *>(device->pUserData);
        const auto start=self.timingEnabled?now():0;
        if(self.observer)self.observer->enter();
        if(self.stopRequested.load(std::memory_order_acquire)){
            if(!self.stopAcknowledged.load(std::memory_order_relaxed)){
                self.engine->stopProcessing();
                self.stopAcknowledged.store(true,std::memory_order_release);
            }
            std::fill_n(static_cast<float *>(output),std::size_t(frames)*2,0.f);
        }else if(self.input)self.input->process(static_cast<const float *>(input),static_cast<float *>(output),frames);
        else self.engine->process(static_cast<float *>(output),frames);
        if(self.observer)self.observer->leave(static_cast<float *>(output),frames);
        if(self.timingEnabled){self.timing.record(frames,device->sampleRate,now()-start,self.previousStart && start>=self.previousStart?start-self.previousStart:0);self.previousStart=start;}
    }
};
static std::string endpointKey(const ma_device_id &id) {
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
    ma_backend backends[] = {ma_backend_wasapi};
    if (ma_context_init(backends, 1, nullptr, &context) != MA_SUCCESS)
        throw std::runtime_error("WASAPI context failed");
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
        result.push_back({endpointKey(infos[i].id), infos[i].name, infos[i].isDefault != 0});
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
    ma_backend backends[] = {ma_backend_wasapi};
    if (ma_context_init(backends, 1, nullptr, &impl_->context) != MA_SUCCESS)
        throw std::runtime_error("WASAPI context failed");
    impl_->contextInitialized = true;
    if(input && (input->channels<1 || input->channels>2))throw std::runtime_error("Invalid audio input format");
    auto config = ma_device_config_init(input?ma_device_type_duplex:ma_device_type_playback);
    ma_device_id selectedInput{};
    if(input){
        config.capture.format=ma_format_f32;config.capture.channels=input->channels;
        if(!input->inputId.empty()){
            ma_device_info *infos=nullptr;ma_uint32 count=0;
            if(ma_context_get_devices(&impl_->context,nullptr,nullptr,&infos,&count)!=MA_SUCCESS)throw std::runtime_error("Audio device enumeration failed");
            bool found=false;
            for(ma_uint32 i=0;i<count;++i)if(endpointKey(infos[i].id)==input->inputId){selectedInput=infos[i].id;found=true;break;}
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
            if (endpointKey(infos[i].id) == settings.outputId) {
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
    config.dataCallback = Impl::callback;
    config.pUserData = impl_.get();
    if (ma_device_init(&impl_->context, &config, &impl_->device) != MA_SUCCESS)
        throw std::runtime_error("Audio device unavailable; WAV export remains available");
    impl_->initialized = true;
    if(input)impl_->input=std::make_unique<AudioInputBridge>(e,impl_->device.sampleRate,input->channels);
}
void MiniaudioBackend::enableTiming(bool value){if(ma_device_is_started(&impl_->device))throw std::runtime_error("Stop audio before configuring timing");impl_->timingEnabled=value;impl_->previousStart=0;}
CallbackTiming::Snapshot MiniaudioBackend::callbackTiming() const noexcept {return impl_->timing.snapshot();}
void MiniaudioBackend::attachObserver(AudioCallbackObserver *observer){if(ma_device_is_started(&impl_->device))throw std::runtime_error("Stop audio before attaching observer");impl_->observer=observer;}
bool MiniaudioBackend::duplex() const {return bool(impl_->input);}
AudioInputBridge *MiniaudioBackend::inputBridge() const {return impl_->input.get();}
std::string MiniaudioBackend::inputName() const {return impl_->input?impl_->device.capture.name:"";}
void MiniaudioBackend::attachRecorder(AudioRecorder *recorder,const RecordingWindow &window,const RecordingPostroll &postroll){
    if(ma_device_is_started(&impl_->device))throw std::runtime_error("Stop audio before attaching recording");
    if(!impl_->input)throw std::runtime_error("Audio input is not enabled");
    impl_->input->attachRecorder(recorder,window,postroll);
}
std::string MiniaudioBackend::inputEndpoint() const {return impl_->input?endpointKey(impl_->device.capture.id):"";}
std::string MiniaudioBackend::outputEndpoint() const {return endpointKey(impl_->device.playback.id);}
unsigned MiniaudioBackend::nativeInputSampleRate() const {return impl_->input?impl_->device.capture.internalSampleRate:0;}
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
    impl_->stopRequested.store(false,std::memory_order_release);
    impl_->stopAcknowledged.store(false,std::memory_order_release);
    if (ma_device_start(&impl_->device) != MA_SUCCESS)
        throw std::runtime_error("Audio device start failed");
}
bool MiniaudioBackend::running() const {return ma_device_is_started(&impl_->device)!=0;}
bool MiniaudioBackend::stop() {
    if(!ma_device_is_started(&impl_->device))return impl_->stopAcknowledged.load(std::memory_order_acquire);
    impl_->stopRequested.store(true,std::memory_order_release);
    const auto waitMs=(std::max)(500.,100.+2000.*impl_->device.playback.internalPeriodSizeInFrames/(std::max)(1u,impl_->device.playback.internalSampleRate));
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(static_cast<long long>(waitMs));
    while(!impl_->stopAcknowledged.load(std::memory_order_acquire) && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto result=ma_device_stop(&impl_->device);
    return result==MA_SUCCESS && impl_->stopAcknowledged.load(std::memory_order_acquire);
}
double MiniaudioBackend::sampleRate() const {
    return impl_->device.sampleRate;
}
unsigned MiniaudioBackend::period() const {
    return impl_->device.playback.internalPeriodSizeInFrames;
}
unsigned MiniaudioBackend::pluginBridgeFrames() const {
    return PluginRenderPipeline::latencyForDevice(impl_->requestedBuffer,period(),nativeSampleRate(),sampleRate());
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
    ma_backend backends[] = {ma_backend_wasapi};
    if (ma_context_init(backends, 1, nullptr, &impl_->context) != MA_SUCCESS)
        throw std::runtime_error("WASAPI context failed");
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
            if (endpointKey(infos[i].id) == id) {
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
