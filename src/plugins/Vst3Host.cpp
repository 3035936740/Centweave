#include "core/Paths.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginEventClock.h"
#include "plugins/NativeEditor.h"
#include "plugins/PluginHost.h"
#include "plugins/Vst3StatePolicy.h"
#include "plugins/Vst3ComponentHandler.h"
#include "plugins/Vst3PlugFrame.h"
#include "plugins/ParameterFeedback.h"
#include "plugins/Vst3ParameterChanges.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
#include <exception>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <pluginterfaces/vst/ivsthostapplication.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
namespace cw {
using namespace Steinberg;
using namespace Steinberg::Vst;
#define CW_UNKNOWN(I)                                                                              \
    std::atomic<uint32> refs{1};                                                                   \
    tresult PLUGIN_API queryInterface(const TUID id, void **out) override {                        \
        if (!out)                                                                                  \
            return kInvalidArgument;                                                               \
        *out = nullptr;                                                                            \
        if (!std::memcmp(id, I##_iid, 16) || !std::memcmp(id, FUnknown_iid, 16)) {                 \
            *out = static_cast<I *>(this);                                                         \
            addRef();                                                                              \
            return kResultOk;                                                                      \
        }                                                                                          \
        return kNoInterface;                                                                       \
    }                                                                                              \
    uint32 PLUGIN_API addRef() override {                                                          \
        return ++refs;                                                                             \
    }                                                                                              \
    uint32 PLUGIN_API release() override {                                                         \
        return --refs;                                                                             \
    }
class HostApplication final : public IHostApplication {
  public:
    CW_UNKNOWN(IHostApplication)
    tresult PLUGIN_API getName(String128 name) override {
        const char16 title[] = u"Centweave";
        std::copy(std::begin(title), std::end(title), name);
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(TUID, TUID, void **out) override {
        if (out)
            *out = nullptr;
        return kNoInterface;
    }
};
class Stream final : public IBStream {
  public:
    CW_UNKNOWN(IBStream)
    std::vector<std::uint8_t> bytes;
    std::size_t position = 0;
    tresult PLUGIN_API read(void *data, int32 count, int32 *actual) override {
        if (count < 0)
            return kInvalidArgument;
        auto n = std::min<std::size_t>(count, bytes.size() - std::min(position, bytes.size()));
        if (n)
            std::memcpy(data, bytes.data() + position, n);
        position += n;
        if (actual)
            *actual = int32(n);
        return n > 0 || count == 0 ? kResultOk : kResultFalse;
    }
    tresult PLUGIN_API write(void *data, int32 count, int32 *actual) override {
        if (count < 0 || position + count > 64 * 1024 * 1024)
            return kInvalidArgument;
        if (position + count > bytes.size())
            bytes.resize(position + count);
        if (count)
            std::memcpy(bytes.data() + position, data, count);
        position += count;
        if (actual)
            *actual = count;
        return kResultOk;
    }
    tresult PLUGIN_API seek(int64 offset, int32 mode, int64 *actual) override {
        auto next = offset + (mode == kIBSeekCur   ? int64(position)
                              : mode == kIBSeekEnd ? int64(bytes.size())
                                                   : 0);
        if (next < 0 || next > 64 * 1024 * 1024)
            return kInvalidArgument;
        position = std::size_t(next);
        if (actual)
            *actual = next;
        return kResultOk;
    }
    tresult PLUGIN_API tell(int64 *actual) override {
        if (!actual)
            return kInvalidArgument;
        *actual = int64(position);
        return kResultOk;
    }
};
class Events final : public IEventList {
  public:
    CW_UNKNOWN(IEventList)
    std::array<Event, 1024> values{};
    int32 count = 0;
    int32 PLUGIN_API getEventCount() override {
        return count;
    }
    tresult PLUGIN_API getEvent(int32 i, Event &event) override {
        if (i < 0 || i >= count)
            return kInvalidArgument;
        event = values[i];
        return kResultOk;
    }
    tresult PLUGIN_API addEvent(Event &event) override {
        if (count == values.size())
            return kResultFalse;
        values[count++] = event;
        return kResultOk;
    }
};
class Vst3Instrument final : public IInstrument {
    int32 processMode_ = kRealtime;
    std::atomic<bool> restart_{false}, stateDirty_{false};
    HMODULE module_ = nullptr;
    IPluginFactory *factory_ = nullptr;
    IComponent *component_ = nullptr;
    IAudioProcessor *processor_ = nullptr;
    IEditController *controller_ = nullptr;
    IPlugView *view_ = nullptr;
    IConnectionPoint *componentConnection_ = nullptr, *controllerConnection_ = nullptr;
    HostApplication host_;
    Vst3ComponentHandler handler_;
    std::vector<ParamID> automatable_;
    PluginEventClock eventClock_;
    std::unique_ptr<std::atomic<bool>[]> gestures_;
    Parameters automationParameters_;
    ParameterFeedback feedback_;
    NativeEditor editor_;
    Vst3PlugFrame frame_;
    bool initialized_ = false, controllerInitialized_ = false, active_ = false, processing_ = false,
         expression_ = false;
    double bpm_ = 120, beat_ = 0, loopBegin_ = 0, loopEnd_ = 0;
    int numerator_ = 4, denominator_ = 4;
    bool playing_ = true, looping_ = false;
    double rate_;
    std::int64_t position_ = 0;
    int nextId_ = 1;
    std::array<const float *,32> inputSources_{};
    struct Voice {
        std::uint64_t id = 0;
        int noteId = 0, key = 0;
    };
    std::array<Voice, 128> voices_{};
    Events events_, outputEvents_;
    Parameters parameters_, outputParameters_;
    struct Change {
        ParamID id;
        ParamValue value;
    };
    std::array<Change, 128> changes_{};
    std::atomic<unsigned> read_{0}, write_{0};
    std::vector<AudioBusBuffers> inputs_, outputs_;
    std::vector<PluginOutputBus> inputInfo_, outputInfo_;
    std::array<std::array<float, 256>, 128> audio_{};
    std::array<float *, 128> pointers_{};
    void buses(BusDirection dir) {
        auto &buffers = dir == kInput ? inputs_ : outputs_;
        int count = component_->getBusCount(kAudio, dir);
        if (count < 0 || count > 32)
            throw std::runtime_error("VST3 exceeds 32 audio buses");
        buffers.resize(count);
        int offset = 0;
        for (auto &b : inputs_)
            offset += b.numChannels;
        for (int i = 0; i < count; ++i) {
            BusInfo info{};
            if (component_->getBusInfo(kAudio, dir, i, info) != kResultOk ||
                info.channelCount < 1 || info.channelCount > 8 || offset + info.channelCount > 128)
                throw std::runtime_error("Unsupported VST3 bus layout");
            {
                auto &metadata=dir==kInput?inputInfo_:outputInfo_;
                const auto end=std::find(std::begin(info.name),std::end(info.name),TChar(0));
                std::wstring wide;for(auto c=std::begin(info.name);c!=end;++c)wide.push_back(wchar_t(*c));
                metadata.push_back({std::uint32_t(i),pathToUtf8(std::filesystem::path(wide)),std::uint32_t(info.channelCount),info.busType==kMain,false});
            }
            auto &b = buffers[i];
            b.numChannels = info.channelCount;
            b.channelBuffers32 = pointers_.data() + offset;
            for (int c = 0; c < info.channelCount; ++c)
                pointers_[offset + c] = audio_[offset + c].data();
            offset += info.channelCount;
            if(component_->activateBus(kAudio,dir,i,true)!=kResultOk)
                throw std::runtime_error("VST3 audio bus activation failed");
        }
    }
    void scanNoteExpression() {
        expression_=false;
        if (controller_) {
            INoteExpressionController *expression = nullptr;
            if (controller_->queryInterface(INoteExpressionController_iid,
                                            reinterpret_cast<void **>(&expression)) ==
                    kResultOk &&
                expression) {
                int count = expression->getNoteExpressionCount(0, 0);
                for (int i = 0; i < count; ++i) {
                    NoteExpressionTypeInfo info{};
                    if (expression->getNoteExpressionInfo(0, 0, i, info) == kResultOk &&
                        info.typeId == kTuningTypeID)
                        expression_ = true;
                }
                expression->release();
            }
        }
    }
    void scanParameters() {
        automatable_.clear();
        gestures_.reset();
        if (!controller_) return;
        std::vector<std::uint32_t> feedbackIds;
        for(int32 index=0;index<controller_->getParameterCount();++index){
            ParameterInfo info{};
            if(controller_->getParameterInfo(index,info)==kResultOk){
                feedbackIds.push_back(info.id);
                if((info.flags&ParameterInfo::kCanAutomate) && !(info.flags&ParameterInfo::kIsReadOnly))automatable_.push_back(info.id);
            }
        }
        feedback_.prepare(feedbackIds);
        gestures_=std::make_unique<std::atomic<bool>[]>(automatable_.size());
        for(std::size_t i=0;i<automatable_.size();++i)gestures_[i].store(false,std::memory_order_relaxed);
    }
    void cleanup() {
        if (componentConnection_ && controllerConnection_) {
            componentConnection_->disconnect(controllerConnection_);
            controllerConnection_->disconnect(componentConnection_);
        }
        if (componentConnection_)
            componentConnection_->release();
        if (controllerConnection_)
            controllerConnection_->release();
        componentConnection_ = controllerConnection_ = nullptr;
        if (view_) {
            frame_.unbindUserResize();
            view_->setFrame(nullptr);
            frame_.view=nullptr;
            view_->removed();
            view_->release();
            view_ = nullptr;
        }
        if (processor_ && processing_)
            processor_->setProcessing(false);
        if (component_ && active_)
            component_->setActive(false);
        if (controller_) {
            controller_->setComponentHandler(nullptr);
            if (controllerInitialized_)
                controller_->terminate();
            controller_->release();
            controller_ = nullptr;
        }
        if (component_ && initialized_)
            component_->terminate();
        if (processor_)
            processor_->release();
        if (component_)
            component_->release();
        if (factory_)
            factory_->release();
        if (module_) {
            if (auto exit = reinterpret_cast<bool (*)()>(GetProcAddress(module_, "ExitDll")))
                exit();
            FreeLibrary(module_);
        }
        module_ = nullptr;
    }

  public:
    Vst3Instrument(std::filesystem::path path, double sr, int index) : rate_(sr) {
        try {
            if (std::filesystem::is_directory(path)) {
                auto directory = path / L"Contents" / L"x86_64-win";
                std::filesystem::path binary;
                for (auto &entry : std::filesystem::directory_iterator(directory))
                    if (entry.path().extension() == L".vst3") {
                        binary = entry.path();
                        break;
                    }
                if (binary.empty())
                    throw std::runtime_error("VST3 x64 bundle binary missing");
                path = binary;
            }
            module_ = LoadLibraryW(path.c_str());
            if (!module_)
                throw std::runtime_error("Cannot load x64 VST3 module");
            if (auto init = reinterpret_cast<bool (*)()>(GetProcAddress(module_, "InitDll"));
                init && !init())
                throw std::runtime_error("VST3 InitDll failed");
            auto getFactory = reinterpret_cast<IPluginFactory *(PLUGIN_API *)()>(
                GetProcAddress(module_, "GetPluginFactory"));
            if (!getFactory || (factory_ = getFactory()) == nullptr)
                throw std::runtime_error("VST3 factory unavailable");
            PClassInfo info{};
            bool found = false;
            for (int i = 0; i < factory_->countClasses(); ++i) {
                PClassInfo candidate{};
                factory_->getClassInfo(i, &candidate);
                if (std::strcmp(candidate.category, "Audio Module Class") == 0) {
                    if (index-- == 0) {
                        info = candidate;
                        found = true;
                        break;
                    }
                }
            }
            if (!found)
                throw std::runtime_error("VST3 audio class unavailable");
            if (factory_->createInstance(info.cid, IComponent_iid,
                                         reinterpret_cast<void **>(&component_)) != kResultOk ||
                !component_)
                throw std::runtime_error("VST3 component creation failed");
            if (component_->initialize(&host_) != kResultOk)
                throw std::runtime_error("VST3 initialization failed");
            initialized_ = true;
            if (component_->queryInterface(IAudioProcessor_iid,
                                           reinterpret_cast<void **>(&processor_)) != kResultOk ||
                !processor_)
                throw std::runtime_error("VST3 processor unavailable");
            if (component_->queryInterface(IEditController_iid,
                                           reinterpret_cast<void **>(&controller_)) != kResultOk) {
                TUID cid{};
                if (component_->getControllerClassId(cid) == kResultOk &&
                    factory_->createInstance(cid, IEditController_iid,
                                             reinterpret_cast<void **>(&controller_)) ==
                        kResultOk &&
                    controller_) {
                    if (controller_->initialize(&host_) != kResultOk)
                        throw std::runtime_error("VST3 controller initialization failed");
                    controllerInitialized_ = true;
                }
            }
            if (controller_) {
                component_->queryInterface(IConnectionPoint_iid,
                                           reinterpret_cast<void **>(&componentConnection_));
                controller_->queryInterface(IConnectionPoint_iid,
                                            reinterpret_cast<void **>(&controllerConnection_));
                if (componentConnection_ && controllerConnection_) {
                    componentConnection_->connect(controllerConnection_);
                    controllerConnection_->connect(componentConnection_);
                }
                Stream initial;
                if (component_->getState(&initial) == kResultOk) {
                    initial.position = 0;
                    checkVst3ComponentStateSync(controller_->setComponentState(&initial));
                }
            }
            handler_.context = this;
            handler_.eventProjectFrame=[](void *owner,std::uint64_t stamp){return static_cast<Vst3Instrument *>(owner)->eventClock_.frameAt(stamp);};
            handler_.gestureChanged=[](void *owner,ParamID id,bool active){
                auto &self=*static_cast<Vst3Instrument *>(owner);
                for(std::size_t i=0;i<self.automatable_.size();++i)if(self.automatable_[i]==id && self.gestures_)self.gestures_[i].store(active,std::memory_order_relaxed);
            };
            handler_.parameterEdit = [](void *owner,ParamID id,ParamValue value) -> tresult {return static_cast<Vst3Instrument *>(owner)->applyParameter(id,value) ? kResultOk : kResultFalse;};
            handler_.parameterKnown=[](void *owner,ParamID requested){
                auto *controller=static_cast<Vst3Instrument *>(owner)->controller_;
                if(!controller)return false;
                for(int32 index=0;index<controller->getParameterCount();++index){
                    ParameterInfo info{};
                    if(controller->getParameterInfo(index,info)==kResultOk && info.id==requested && !(info.flags&ParameterInfo::kIsReadOnly))return true;
                }
                return false;
            };
            handler_.restart = [](void *owner,int32 flags) {return static_cast<Vst3Instrument *>(owner)->requestRestart(flags);};
            if (controller_) {
                controller_->setComponentHandler(&handler_);
                scanParameters();
            }
            scanNoteExpression();
            buses(kInput);
            buses(kOutput);
            if (outputs_.empty())
                throw std::runtime_error("VST3 has no audio output");
            for (int dir = 0; dir < 2; ++dir)
                for (int i = 0; i < component_->getBusCount(kEvent, BusDirection(dir)); ++i)
                    component_->activateBus(kEvent, BusDirection(dir), i, true);
            ProcessSetup setup{};
            setup.processMode = kRealtime;
            setup.symbolicSampleSize = kSample32;
            setup.maxSamplesPerBlock = 256;
            setup.sampleRate = sr;
            if (processor_->setupProcessing(setup) != kResultOk ||
                component_->setActive(true) != kResultOk)
                throw std::runtime_error("VST3 audio activation failed");
            active_ = true;
            const auto processingResult=processor_->setProcessing(true);
            if (processingResult != kResultOk)
                throw std::runtime_error("VST3 processing activation failed (result="+std::to_string(processingResult)+")");
            processing_ = true;
        } catch (...) {
            cleanup();
            throw;
        }
    }
    ~Vst3Instrument() override {
        cleanup();
    }
    bool noteOn(std::uint64_t id, double hz, double velocity) override {
        if (!id || !std::isfinite(hz) || hz <= 0 || hz >= rate_ / 2)
            return false;
        auto it = std::find_if(voices_.begin(), voices_.end(), [](auto &v) { return !v.id; });
        if (it == voices_.end())
            return false;
        double midi = 69 + 12 * std::log2(hz / 440);
        int key = int(std::round(midi));
        if (key < 0 || key > 127)
            return false;
        *it = {id, nextId_++, key};
        Event e{};
        e.type = Event::kNoteOnEvent;
        e.flags = Event::kIsLive;
        e.noteOn.channel = 0;
        e.noteOn.pitch = int16(key);
        e.noteOn.tuning = float((midi - key) * 100);
        e.noteOn.velocity = float(velocity);
        e.noteOn.noteId = it->noteId;
        return events_.addEvent(e) == kResultOk;
    }
    void noteOff(std::uint64_t id) override {
        for (auto &v : voices_)
            if (v.id == id) {
                Event e{};
                e.type = Event::kNoteOffEvent;
                e.noteOff.channel = 0;
                e.noteOff.pitch = int16(v.key);
                e.noteOff.noteId = v.noteId;
                events_.addEvent(e);
                v = {};
            }
    }
    bool isNoteHeld(std::uint64_t id) const override{return id && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;});}
    bool supportsLivePitch() const override{return expression_;}
    void setPitch(std::uint64_t id, double hz) override {
        if (!expression_ || hz <= 0 || !std::isfinite(hz))
            return;
        for (auto &v : voices_)
            if (v.id == id) {
                Event e{};
                e.type = Event::kNoteExpressionValueEvent;
                e.noteExpressionValue.typeId = kTuningTypeID;
                e.noteExpressionValue.noteId = v.noteId;
                e.noteExpressionValue.value =
                    std::clamp(.5 + (69 + 12 * std::log2(hz / 440) - v.key) / 240, 0., 1.);
                events_.addEvent(e);
            }
    }
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override {
        for (const auto &voice : voices_) if (voice.id && voice.id<=throughId) noteOff(voice.id);
    }
    void silence() override {
        renderedOutputFrames_=0;
        events_.count = 0;
        for (auto &v : voices_)
            if (v.id)
                noteOff(v.id);
        position_ = 0;
    }
    void stopProcessing() override {
        if(!processing_)return;
        if(processor_->setProcessing(false)!=kResultOk){processingError_.store(true);return;}
        processing_=false;
    }
    void setOfflineRender(bool offline) override {
        const int32 mode = offline ? kOffline : kRealtime;
        if (mode == processMode_) return;
        if (processing_) {
            if (processor_->setProcessing(false) != kResultOk)
                throw std::runtime_error("VST3 refused to stop processing for render mode change");
            processing_ = false;
        }
        if (active_) {
            if (component_->setActive(false) != kResultOk)
                throw std::runtime_error("VST3 refused deactivation for render mode change");
            active_ = false;
        }
        ProcessSetup setup{};
        setup.processMode = mode;
        setup.symbolicSampleSize = kSample32;
        setup.maxSamplesPerBlock = 256;
        setup.sampleRate = rate_;
        if (processor_->setupProcessing(setup) != kResultOk)
            throw std::runtime_error("VST3 plugin rejected render mode");
        processMode_ = mode;
        if (component_->setActive(true) != kResultOk)
            throw std::runtime_error("VST3 render mode activation failed");
        active_ = true;
        if (processor_->setProcessing(true) != kResultOk)
            throw std::runtime_error("VST3 render mode processing activation failed");
        processing_ = true;
        if (takeRestartRequest())
            throw std::runtime_error("VST3 render mode requested further restart; export unavailable");
    }
    std::atomic<bool> processingError_{false};
    bool takeProcessingError() override {return processingError_.exchange(false);}
    void publishUiEventClock(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t stamp) override {eventClock_.publish(frame,frames,rate,stamp);}
    std::int64_t uiEventFrameAt(std::uint64_t stamp) const override {return eventClock_.frameAt(stamp);}
    bool parameterGestureActive(std::uint32_t id) const override {
        for(std::size_t i=0;i<automatable_.size();++i)if(automatable_[i]==id)return gestures_[i].load(std::memory_order_relaxed);
        return false;
    }
    bool popPluginEdit(PluginEditEvent &event) override {return handler_.popEdit(event);}
    bool takePluginEditOverflow() override {return handler_.takeEditOverflow();}
    bool takeStateDirty() override {const bool own=stateDirty_.exchange(false);return handler_.takeDirty() || own;}
    bool syncParameterFeedback() {
        return feedback_.drain([&](std::uint32_t id,double value){return controller_ && controller_->setParamNormalized(id,value)==kResultOk;});
    }
    void mainThreadTick() override {
        syncParameterFeedback();
        if(handler_.takeEditorRequest() && processMode_!=kOffline) showEditor();
    }
    bool takeRestartRequest() override {return restart_.exchange(false);}
    tresult requestRestart(int32 flags) {
        if (flags & (kReloadComponent | kIoChanged | kLatencyChanged)) {
            restart_.store(true);
            return kResultOk;
        }
        return kResultFalse;
    }
    std::optional<std::uint32_t> tailFrames() const override {
        const auto frames=processor_->getTailSamples();
        return frames==kInfiniteTail ? 0xffffffffu : frames;
    }
    std::uint32_t latencyFrames() const override {
        return processor_->getLatencySamples();
    }
    std::size_t logicalVoices() const override {
        return std::count_if(voices_.begin(), voices_.end(), [](auto &v) { return v.id != 0; });
    }
    const char *pitchSupport() const override {
        return expression_
                   ? "VST3 per-note tuning expression (plugin response requires verification)"
                   : "VST3 initial note tuning only; plugin accuracy unverified, glide unsupported";
    }
    void setTransport(double bpm, double beat, int n, int d, bool playing, bool loop, double a,
                      double b) override {
        bpm_ = bpm;
        beat_ = beat;
        numerator_ = n;
        denominator_ = d;
        playing_ = playing;
        looping_ = loop;
        loopBegin_ = a;
        loopEnd_ = b;
    }
    void setAudioInput(const float *input) override {setAudioInputBus(0,input);}
    std::size_t inputBusCount() const override {return inputs_.size();}
    std::vector<PluginInputBus> inputBusInfo() const override {return inputInfo_;}
    bool setAudioInputBus(std::size_t bus,const float *input) override {
        if(bus>=inputs_.size())return false;
        inputSources_[bus]=input;return true;
    }
    int renderedOutputFrames_=0;
    std::size_t outputBusCount() const override {return outputs_.size();}
    std::vector<PluginOutputBus> outputBusInfo() const override {return outputInfo_;}
    bool copyOutputBus(std::size_t index,float *out,int frames) const override {
        if(!out || index>=outputs_.size() || frames<1 || frames>renderedOutputFrames_)return false;
        const auto &bus=outputs_[index];
        if(bus.numChannels<1)return false;
        for(int i=0;i<frames;++i){out[2*i]=bus.channelBuffers32[0][i];out[2*i+1]=bus.channelBuffers32[bus.numChannels>1?1:0][i];}
        return true;
    }
    void render(float *out, int frames) override {
        renderedOutputFrames_=0;
        std::fill_n(out, frames * 2, 0.f);
        if (frames < 1 || frames > 256)
            return;
        if (!active_) {
            inputSources_.fill(nullptr);
            processingError_.store(true);
            return;
        }
        if(!processing_){
            if(processor_->setProcessing(true)!=kResultOk){
                inputSources_.fill(nullptr);processingError_.store(true);return;
            }
            processing_=true;
        }
        for (auto &channel : audio_)
            std::fill_n(channel.data(), frames, 0.f);
        for(std::size_t bus=0;bus<inputs_.size();++bus)if(const auto *source=inputSources_[bus])
            for(std::uint32_t ch=0;ch<std::uint32_t(inputs_[bus].numChannels);++ch)
                for(int i=0;i<frames;++i)
                    inputs_[bus].channelBuffers32[ch][i]=inputs_[bus].numChannels==1 ? .5f*(source[2*i]+source[2*i+1]) : source[2*i+std::min(ch,1u)];
        parameters_.count = 0;parameters_.maximumOffset=frames-1;
        auto read = read_.load(std::memory_order_relaxed),
             write = write_.load(std::memory_order_acquire);
        while (read != write) {
            auto change = changes_[read];
            int32 index = 0;
            if (auto *queue = parameters_.addParameterData(change.id, index))
                queue->addPoint(0, change.value, index);
            read = (read + 1) % 128;
        }
        read_.store(read, std::memory_order_release);
        for(int32 i=0;i<automationParameters_.count;++i){
            int32 index=0;const auto &change=automationParameters_.values[i];
            if(auto *queue=parameters_.addParameterData(change.id,index)){
                for(int32 point=0;point<change.pointCount;++point)
                    if(queue->addPoint(change.points[point].offset,change.points[point].value,index)!=kResultOk)processingError_.store(true);
            }
            else processingError_.store(true);
        }
        automationParameters_.count=0;
        outputParameters_.count = 0;outputParameters_.maximumOffset=frames-1;
        outputEvents_.count = 0;
        ProcessContext context{};
        context.state = (playing_ ? ProcessContext::kPlaying : 0) | ProcessContext::kTempoValid |
                        ProcessContext::kTimeSigValid | ProcessContext::kProjectTimeMusicValid |
                        ProcessContext::kCycleValid | (looping_ ? ProcessContext::kCycleActive : 0);
        context.sampleRate = rate_;
        context.projectTimeSamples = std::int64_t(beat_ * 60 / bpm_ * rate_);
        context.projectTimeMusic = beat_;
        context.tempo = bpm_;
        context.timeSigNumerator = numerator_;
        context.timeSigDenominator = denominator_;
        context.cycleStartMusic = loopBegin_;
        context.cycleEndMusic = loopEnd_;
        ProcessData data;
        data.processMode = processMode_;
        data.symbolicSampleSize = kSample32;
        data.numSamples = frames;
        data.numInputs = int(inputs_.size());
        data.numOutputs = int(outputs_.size());
        data.inputs = inputs_.data();
        data.outputs = outputs_.data();
        data.inputEvents = &events_;
        data.outputEvents = &outputEvents_;
        data.inputParameterChanges = &parameters_;
        data.outputParameterChanges = &outputParameters_;
        data.processContext = &context;
        for (auto &b : outputs_)
            b.silenceFlags = 0;
        if (processor_->process(data) == kResultOk) {
            renderedOutputFrames_=frames;
            for(int32 i=0;i<parameters_.count;++i)if(parameters_.values[i].pointCount)feedback_.publish(parameters_.values[i].id,parameters_.values[i].value);
            for(int32 i=0;i<outputParameters_.count;++i)
                if(outputParameters_.values[i].pointCount && feedback_.publish(outputParameters_.values[i].id,outputParameters_.values[i].value))stateDirty_.store(true);
            for (auto &b : outputs_)
                for (int i = 0; i < frames; ++i) {
                    out[2 * i] += b.channelBuffers32[0][i];
                    out[2 * i + 1] += b.channelBuffers32[b.numChannels > 1 ? 1 : 0][i];
                }
        } else processingError_.store(true);
        events_.count = 0;
        position_ += frames;
        inputSources_.fill(nullptr);
    }
    std::vector<PluginParameter> parameters() override {
        std::vector<PluginParameter> list;
        if (!controller_)
            return list;
        for (int i = 0; i < std::min(controller_->getParameterCount(), 512); ++i) {
            ParameterInfo info{};
            if (controller_->getParameterInfo(i, info) == kResultOk) {
                std::string name;
                for (auto c : info.title) {
                    if (!c)
                        break;
                    name += c < 128 ? char(c) : '?';
                }
                list.push_back({info.id, name, controller_->getParamNormalized(info.id)});
            }
        }
        return list;
    }
    bool applyParameter(std::uint32_t id, double value) {
        if (!controller_ || !std::isfinite(value) || value < 0 || value > 1) return false;
        bool writable=false;
        for(int32 i=0;i<controller_->getParameterCount();++i) {
            ParameterInfo info{};
            if(controller_->getParameterInfo(i,info)==kResultOk && info.id==id) {
                writable=!(info.flags & ParameterInfo::kIsReadOnly);break;
            }
        }
        if(!writable) return false;
        auto write = write_.load(), next = (write + 1) % 128;
        if (next == read_.load(std::memory_order_acquire)) return false;
        if(controller_->setParamNormalized(id,value)!=kResultOk) return false;
        changes_[write] = {id, value};
        write_.store(next, std::memory_order_release);
        stateDirty_.store(true);
        return true;
    }
    bool supportsParameterAutomation(std::uint32_t id) const override {return std::find(automatable_.begin(),automatable_.end(),id)!=automatable_.end();}
    bool setAutomationParameter(std::uint32_t id,double value) override {
        if(!supportsParameterAutomation(id) || !std::isfinite(value) || value<0 || value>1)return false;
        int32 index=0;auto *queue=automationParameters_.addParameterData(id,index);
        return queue && queue->addPoint(0,value,index)==kResultOk;
    }
    void setParameter(std::uint32_t id, double value) override {applyParameter(id,value);}
    // Audio processing must be suspended by the caller before capturing state.
    void flushBeforeSave() {
        const auto read=read_.load(std::memory_order_relaxed),write=write_.load(std::memory_order_acquire);
        if (read==write) return;
        auto changesStorage=std::make_unique<Parameters>(),outputStorage=std::make_unique<Parameters>();
        auto &changes=*changesStorage;auto &outputChanges=*outputStorage;
        changes.maximumOffset=0;outputChanges.maximumOffset=0;
        Events emptyEvents,outputEvents;
        for(auto cursor=read;cursor!=write;cursor=(cursor+1)%128) {
            int32 index=0;
            auto *queue=changes.addParameterData(changes_[cursor].id,index);
            if (!queue || queue->addPoint(0,changes_[cursor].value,index)!=kResultOk)
                throw std::runtime_error("VST3 pending parameter batch unavailable");
        }
        ProcessContext context{};
        context.sampleRate=rate_;context.tempo=bpm_;context.projectTimeMusic=beat_;
        context.projectTimeSamples=position_;
        context.state=ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
        ProcessData data;
        data.processMode=processMode_;data.symbolicSampleSize=kSample32;data.numSamples=0;
        data.numInputs=int(inputs_.size());data.numOutputs=int(outputs_.size());
        data.inputs=inputs_.data();data.outputs=outputs_.data();
        data.inputEvents=&emptyEvents;data.outputEvents=&outputEvents;
        data.inputParameterChanges=&changes;data.outputParameterChanges=&outputChanges;data.processContext=&context;
        tresult result=kResultFalse;std::exception_ptr error;
        std::thread worker([&] {try {result=processor_->process(data);}catch (...) {error=std::current_exception();}});
        worker.join();
        if(error) std::rethrow_exception(error);
        if(result!=kResultOk) throw std::runtime_error("VST3 rejected pending parameter flush before save");
        if(restart_.load()) throw std::runtime_error("VST3 parameter flush requested restart; rebuild before saving");
        for(int32 i=0;i<changes.count;++i)if(changes.values[i].pointCount)feedback_.publish(changes.values[i].id,changes.values[i].value);
        for(int32 i=0;i<outputChanges.count;++i)
            if(outputChanges.values[i].pointCount && feedback_.publish(outputChanges.values[i].id,outputChanges.values[i].value))stateDirty_.store(true);
        read_.store(write,std::memory_order_release);
    }
    std::vector<std::uint8_t> saveState() override {
        flushBeforeSave();
        if(!syncParameterFeedback())throw std::runtime_error("VST3 controller rejected parameter feedback; state not saved");
        Stream component, controller;
        if (component_->getState(&component) != kResultOk)
            throw std::runtime_error("VST3 component state save failed");
        if (controller_) {
            auto result = controller_->getState(&controller);
            checkVst3ControllerSave(result, !controller.bytes.empty());
        }
        std::vector<std::uint8_t> bytes;
        auto size = std::uint32_t(component.bytes.size());
        for (int i = 0; i < 4; ++i)
            bytes.push_back((size >> (i * 8)) & 255);
        bytes.insert(bytes.end(), component.bytes.begin(), component.bytes.end());
        bytes.insert(bytes.end(), controller.bytes.begin(), controller.bytes.end());
        return bytes;
    }
    void loadState(const std::vector<std::uint8_t> &bytes) override {
        if (bytes.size() < 4)
            throw std::runtime_error("Invalid VST3 state");
        std::uint32_t count = 0;
        for (int i = 0; i < 4; ++i)
            count |= std::uint32_t(bytes[i]) << (i * 8);
        if (count > bytes.size() - 4)
            throw std::runtime_error("Invalid VST3 component state");
        // Owner control path: no concurrent audio callback may use this instance.
        if (processing_) {
            if (processor_->setProcessing(false) != kResultOk)
                throw std::runtime_error("VST3 refused stop for state restore");
            processing_ = false;
        }
        if (active_) {
            if (component_->setActive(false) != kResultOk)
                throw std::runtime_error("VST3 refused deactivation for state restore");
            active_ = false;
        }
        events_.count=0;
        automationParameters_.count=0;
        voices_={};
        read_.store(write_.load(std::memory_order_acquire),std::memory_order_release);
        inputSources_.fill(nullptr);
        feedback_.clear();
        Stream component;
        component.bytes.assign(bytes.begin() + 4, bytes.begin() + 4 + count);
        if (component_->setState(&component) != kResultOk)
            throw std::runtime_error("VST3 state restore failed");
        if (controller_) {
            component.position = 0;
            checkVst3ComponentStateSync(controller_->setComponentState(&component));
            if (count < bytes.size() - 4) {
                Stream controller;
                controller.bytes.assign(bytes.begin() + 4 + count, bytes.end());
                if (controller_->setState(&controller) != kResultOk)
                    throw std::runtime_error("VST3 controller state restore failed");
            }
        }
        scanParameters();
        scanNoteExpression();
        inputSources_.fill(nullptr);
        inputs_.clear();outputs_.clear();inputInfo_.clear();outputInfo_.clear();
        buses(kInput);buses(kOutput);
        if (outputs_.empty())throw std::runtime_error("VST3 restored state has no output");
        for(int dir=0;dir<2;++dir)
            for(int i=0;i<component_->getBusCount(kEvent,BusDirection(dir));++i)
                component_->activateBus(kEvent,BusDirection(dir),i,true);
        ProcessSetup setup{};setup.processMode=processMode_;setup.symbolicSampleSize=kSample32;
        setup.maxSamplesPerBlock=256;setup.sampleRate=rate_;
        if(processor_->setupProcessing(setup)!=kResultOk || component_->setActive(true)!=kResultOk)
            throw std::runtime_error("VST3 restored state activation failed");
        active_=true;
        if(processor_->setProcessing(true)!=kResultOk)
            throw std::runtime_error("VST3 restored state processing failed");
        processing_=true;
    }
    void hideEditor() override{editor_.hide();}
    bool showEditor() override {
        if(processMode_==kOffline)return false;
        if (!controller_)
            return false;
        if (view_) {
            editor_.show();
            return true;
        }
        view_ = controller_->createView("editor");
        if (!view_)
            return false;
        if (view_->isPlatformTypeSupported(kPlatformTypeHWND) != kResultOk) {
            view_->release();
            view_ = nullptr;
            return false;
        }
        ViewRect rect{};
        if(view_->getSize(&rect)!=kResultOk || rect.right<=rect.left || rect.bottom<=rect.top) {
            view_->release();view_=nullptr;return false;
        }
        auto window = editor_.create(rect.right - rect.left,
                                     rect.bottom - rect.top);
        frame_.view=view_;frame_.editor=&editor_;
        if(!window || view_->setFrame(&frame_)!=kResultOk) {
            frame_.view=nullptr;view_->release();view_=nullptr;return false;
        }
        if (view_->attached(window, kPlatformTypeHWND) != kResultOk) {
            view_->setFrame(nullptr);frame_.view=nullptr;
            view_->release();
            view_ = nullptr;
            return false;
        }
        frame_.bindUserResize();
        return true;
    }
};
std::unique_ptr<IInstrument> makeVst3(const std::filesystem::path &path, double sr, int index) {
    return std::make_unique<Vst3Instrument>(path, sr, index);
}
} // namespace cw
