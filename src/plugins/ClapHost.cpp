// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "plugins/NativeEditor.h"
#include "plugins/PluginHost.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <clap/clap.h>
#include <cmath>
#include <cstring>
#include <thread>
#include <chrono>
#include <exception>
namespace cw {
class ClapInstrument final : public IInstrument {
    DWORD mainThread_ = GetCurrentThreadId();
    inline static thread_local const ClapInstrument *audioThreadOwner_ = nullptr;
    struct AudioThreadScope {
        const ClapInstrument *previous;
        explicit AudioThreadScope(const ClapInstrument *owner) : previous(audioThreadOwner_) {audioThreadOwner_ = owner;}
        ~AudioThreadScope() {audioThreadOwner_ = previous;}
    };
    bool offlineRender_=false;
    std::atomic<std::uint64_t> guiResize_{0};std::atomic<unsigned> guiVisibility_{0};std::atomic<bool> guiHints_{false},guiDestroyed_{false};
    HMODULE module_ = nullptr;
    const clap_plugin_entry_t *entry_ = nullptr;
    const clap_plugin_t *plugin_ = nullptr;
    clap_host_t host_{};
    const clap_plugin_params_t *params_ = nullptr;
    std::vector<clap_param_info_t> automatable_;
    struct OutputParameter {clap_param_info_t info;bool editing=false;};
    std::vector<OutputParameter> outputParameters_;
    PluginEditEvents edits_;
    bool acceptingOutput_=false;
    unsigned outputFrames_=0;
    std::uint64_t outputStartNs_=0;
    struct OutputScope {
        ClapInstrument &owner;
        OutputScope(ClapInstrument &self,unsigned frames):owner(self){
            owner.acceptingOutput_=true;owner.outputFrames_=frames;
            owner.outputStartNs_=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }
        ~OutputScope(){owner.acceptingOutput_=false;}
    };
    bool acceptOutput(const clap_event_header_t *header){
        if(audioThreadOwner_!=this || !acceptingOutput_ || !header || header->size<sizeof(clap_event_header_t) || header->space_id!=CLAP_CORE_EVENT_SPACE_ID || (outputFrames_ ? header->time>=outputFrames_ : header->time!=0))return false;
        clap_id id=CLAP_INVALID_ID;double value=0;PluginEditKind kind=PluginEditKind::Value;
        if(header->type==CLAP_EVENT_PARAM_VALUE){
            if(header->size<sizeof(clap_event_param_value_t))return false;
            const auto &event=*reinterpret_cast<const clap_event_param_value_t *>(header);
            if(!std::isfinite(event.value) || event.note_id!=-1 || event.port_index!=-1 || event.channel!=-1 || event.key!=-1)return false;
            id=event.param_id;value=event.value;
        }else if(header->type==CLAP_EVENT_PARAM_GESTURE_BEGIN || header->type==CLAP_EVENT_PARAM_GESTURE_END){
            if(header->size<sizeof(clap_event_param_gesture_t))return false;
            id=reinterpret_cast<const clap_event_param_gesture_t *>(header)->param_id;
            kind=header->type==CLAP_EVENT_PARAM_GESTURE_BEGIN ? PluginEditKind::Begin : PluginEditKind::End;
        }else return false;
        auto found=std::lower_bound(outputParameters_.begin(),outputParameters_.end(),id,[](const auto &p,clap_id target){return p.info.id<target;});
        if(found==outputParameters_.end() || found->info.id!=id)return false;
        if(kind==PluginEditKind::Value){
            if(value<found->info.min_value || value>found->info.max_value)return false;
            value=(value-found->info.min_value)/(found->info.max_value-found->info.min_value);stateDirty_.store(true);
        }else{
            if(found->info.flags&CLAP_PARAM_IS_READONLY)return false;
            const bool begin=kind==PluginEditKind::Begin;
            if(found->editing==begin)return false;
            found->editing=begin;
        }
        if(!(header->flags&CLAP_EVENT_DONT_RECORD))edits_.push({kind,id,value,outputStartNs_+std::uint64_t(double(header->time)/rate_*1e9),0,header->time,steady_+header->time,projectFrame_<0?-1:projectFrame_+header->time});
        return true;
    }
    std::array<clap_event_param_value_t,128> automationValues_{};
    unsigned automationCount_=0;
    const clap_plugin_state_t *state_ = nullptr;
    const clap_plugin_gui_t *gui_ = nullptr;
    std::atomic<bool> callback_{false}, restart_{false}, flushRequested_{false}, stateDirty_{false}, tailChanged_{false};
    bool stateResetPending_ = false;
    bool initialized_ = false, activated_ = false, processing_ = false, guiCreated_ = false,
         nativeNotes_ = false, midiNotes_ = false, mpeNotes_ = false, mpeZoneConfigured_ = false;
    double rate_ = 48000;
    std::int64_t steady_ = 0, projectFrame_ = -1;
    void setEventProjectFrame(std::int64_t frame) override {projectFrame_=frame;}
    int nextId_ = 1;
    std::array<const float *,32> inputSources_{};
    struct Voice {
        std::uint64_t id = 0;
        int noteId = 0, key = 0, channel = 0;
    };
    std::array<Voice, 128> voices_{};
    union Event {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_note_expression_t expression;
        clap_event_param_value_t param;
        clap_event_midi_t midi;
    };
    std::array<Event, 1024> events_{};
    std::uint32_t eventCount_ = 0;
    struct ParamChange {
        clap_id id;
        double value;
        bool requiresProcess = false;
    };
    std::array<ParamChange, 128> parameterQueue_{};
    std::atomic<unsigned> paramRead_{0}, paramWrite_{0};
    std::vector<clap_audio_buffer_t> inputs_, outputs_;
    std::vector<PluginOutputBus> inputInfo_, outputInfo_;
    std::array<std::array<float, 256>, 128> audio_{};
    std::array<float *, 128> pointers_{};
    NativeEditor editor_;
    clap_input_events_t inEvents_{};
    clap_output_events_t outEvents_{};
    bool add(Event e) {
        if (eventCount_ == events_.size())
            return false;
        events_[eventCount_++] = e;
        return true;
    }
    void clear() {
        eventCount_ = 0;
    }
    std::int16_t notePort_=0;
    void midiEvent(int status,int a,int b) {
        Event e{};e.midi.header={sizeof(clap_event_midi_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI,0};
        e.midi.port_index=static_cast<std::uint16_t>(notePort_);e.midi.data[0]=std::uint8_t(status);e.midi.data[1]=std::uint8_t(a);e.midi.data[2]=std::uint8_t(b);
        if(!add(e))processingError_.store(true);
    }
    void configureMpeChannel(int channel) {
        // Lower zone: channel 1 is manager, channels 2..16 are members (zero based here).
        if(!mpeZoneConfigured_){
            midiEvent(0xb0,101,0);midiEvent(0xb0,100,6);midiEvent(0xb0,6,15);
            midiEvent(0xb0,101,127);midiEvent(0xb0,100,127);
            mpeZoneConfigured_=true;
        }
        midiEvent(0xb0|channel,101,0);midiEvent(0xb0|channel,100,0);
        midiEvent(0xb0|channel,6,48);midiEvent(0xb0|channel,38,0);
        midiEvent(0xb0|channel,101,127);midiEvent(0xb0|channel,100,127);
        // Member channels are reused: expressions must not leak from the old note.
        midiEvent(0xd0|channel,0,0);
        midiEvent(0xb0|channel,74,64);
    }
    void noteEvent(const Voice &v, double velocity, bool on) {
        Event e{};
        if (!nativeNotes_ && (midiNotes_ || mpeNotes_)) {
            e.midi.header = {sizeof(clap_event_midi_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
            e.midi.port_index = static_cast<std::uint16_t>(notePort_);
            e.midi.data[0] = std::uint8_t((on ? 0x90 : 0x80) | v.channel);
            e.midi.data[1] = std::uint8_t(v.key);
            e.midi.data[2] = on ? std::uint8_t(std::clamp(std::lround(velocity * 127), 1l, 127l)) : 0;
            if(!add(e))processingError_.store(true);return;
        }
        e.note.header = {sizeof(clap_event_note_t), 0, CLAP_CORE_EVENT_SPACE_ID,
                         std::uint16_t(on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
        e.note.note_id = v.noteId;
        e.note.port_index = notePort_;
        e.note.channel = 0;
        e.note.key = std::int16_t(v.key);
        e.note.velocity = velocity;
        if(!add(e))processingError_.store(true);
    }
    void pitchEvent(const Voice &v, double hz) {
        if (!nativeNotes_) {
            if(mpeNotes_){
                const double offset=69+12*std::log2(hz/440)-v.key;
                if(offset < -48 || offset > 48){processingError_.store(true);return;}
                const int bend=std::clamp(int(std::lround(8192+offset*8192/48)),0,16383);
                midiEvent(0xe0|v.channel,bend&127,bend>>7);
            }
            return;
        }
        Event e{};
        e.expression.header = {sizeof(clap_event_note_expression_t), 0, CLAP_CORE_EVENT_SPACE_ID,
                               CLAP_EVENT_NOTE_EXPRESSION, 0};
        e.expression.expression_id = CLAP_NOTE_EXPRESSION_TUNING;
        e.expression.note_id = v.noteId;
        e.expression.port_index = notePort_;
        e.expression.channel = 0;
        e.expression.key = std::int16_t(v.key);
        e.expression.value = 69 + 12 * std::log2(hz / 440) - v.key;
        if(!add(e))processingError_.store(true);
    }
    void scanParameters() {
        outputParameters_.clear();
        automatable_.clear();
        if(params_)for(std::uint32_t i=0;i<params_->count(plugin_);++i){
            clap_param_info_t info{};
            if(params_->get_info(plugin_,i,&info) && info.id!=CLAP_INVALID_ID && std::isfinite(info.min_value) && std::isfinite(info.max_value) && info.max_value>info.min_value && std::isfinite(info.max_value-info.min_value)){
                outputParameters_.push_back({info,false});
                if((info.flags&CLAP_PARAM_IS_AUTOMATABLE) && !(info.flags&CLAP_PARAM_IS_READONLY))automatable_.push_back(info);
            }
        }
        std::sort(outputParameters_.begin(),outputParameters_.end(),[](const auto &a,const auto &b){return a.info.id<b.info.id;});
        if(std::adjacent_find(outputParameters_.begin(),outputParameters_.end(),[](const auto &a,const auto &b){return a.info.id==b.info.id;})!=outputParameters_.end())throw std::runtime_error("CLAP duplicate parameter ID");
    }
    void scanNotePorts() {
        nativeNotes_=midiNotes_=mpeNotes_=false;
        mpeZoneConfigured_=false;
        notePort_=0;
        auto *ports = static_cast<const clap_plugin_note_ports_t *>(
            plugin_->get_extension(plugin_, CLAP_EXT_NOTE_PORTS));
        if (ports) {
            const auto count=ports->count(plugin_,true);
            if(count>32768)throw std::runtime_error("CLAP exceeds note port index range");
            int best=0;
            for(std::uint32_t index=0;index<count;++index){
                clap_note_port_info_t info{};
                if(!ports->get(plugin_,index,true,&info))throw std::runtime_error("CLAP note port query failed");
                const int rank=(info.supported_dialects&CLAP_NOTE_DIALECT_CLAP)?3:(info.supported_dialects&CLAP_NOTE_DIALECT_MIDI_MPE)?2:(info.supported_dialects&CLAP_NOTE_DIALECT_MIDI)?1:0;
                if(rank<=best)continue;
                best=rank;notePort_=static_cast<std::int16_t>(index);
                nativeNotes_=rank==3;mpeNotes_=rank==2;midiNotes_=rank==1;
            }
        }
    }
    void audioPorts(bool input) {
        auto *ext = static_cast<const clap_plugin_audio_ports_t *>(
            plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
        if (!ext)
            return;
        auto &buffers = input ? inputs_ : outputs_;
        auto count = ext->count(plugin_, input);
        if (count > 32)
            throw std::runtime_error("CLAP exceeds 32 audio buses");
        buffers.resize(count);
        std::size_t offset = 0;
        for (auto &buffer : inputs_)
            offset += buffer.channel_count;
        for (std::uint32_t i = 0; i < count; ++i) {
            clap_audio_port_info_t info{};
            if (!ext->get(plugin_, i, input, &info) || info.channel_count < 1 || info.channel_count > 8 ||
                offset + info.channel_count > 128)
                throw std::runtime_error("Unsupported CLAP bus layout");
            {
                auto &metadata=input?inputInfo_:outputInfo_;
                if(i!=0 && (info.flags&CLAP_AUDIO_PORT_IS_MAIN))
                    throw std::runtime_error("CLAP main audio port must be at index zero");
                if(info.id==CLAP_INVALID_ID || std::any_of(metadata.begin(),metadata.end(),[&](const auto &bus){return bus.id==info.id;}))throw std::runtime_error("CLAP invalid or duplicate audio port ID");
                const auto end=std::find(std::begin(info.name),std::end(info.name),'\0');
                metadata.push_back({info.id,std::string(std::begin(info.name),end),info.channel_count,bool(info.flags&CLAP_AUDIO_PORT_IS_MAIN),true});
            }
            auto &buffer = buffers[i];
            buffer.channel_count = info.channel_count;
            buffer.data32 = pointers_.data() + offset;
            for (std::uint32_t ch = 0; ch < info.channel_count; ++ch)
                pointers_[offset + ch] = audio_[offset + ch].data();
            offset += info.channel_count;
        }
    }
    void cleanup() {
        if (plugin_) {
            if (guiCreated_ && gui_)
                gui_->destroy(plugin_);
            if (processing_) {
                AudioThreadScope scope(this);
                plugin_->stop_processing(plugin_);
            }
            if (activated_)
                plugin_->deactivate(plugin_);
            plugin_->destroy(plugin_);
            plugin_ = nullptr;
        }
        if (initialized_ && entry_)
            entry_->deinit();
        if (module_)
            FreeLibrary(module_);
        module_ = nullptr;
    }

  public:
    ClapInstrument(const std::filesystem::path &path, double sr, int index) : rate_(sr) {
        try {
            module_ = LoadLibraryW(path.c_str());
            if (!module_)
                throw std::runtime_error("Cannot load x64 CLAP module");
            entry_ = static_cast<const clap_plugin_entry_t *>(
                reinterpret_cast<void *>(GetProcAddress(module_, "clap_entry")));
            if (!entry_ || !clap_version_is_compatible(entry_->clap_version) ||
                !entry_->init(pathToUtf8(path).c_str()))
                throw std::runtime_error("CLAP entry initialization failed");
            initialized_ = true;
            auto *factory = static_cast<const clap_plugin_factory_t *>(
                entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
            if (!factory || index < 0 || std::uint32_t(index) >= factory->get_plugin_count(factory))
                throw std::runtime_error("CLAP descriptor unavailable");
            auto *desc = factory->get_plugin_descriptor(factory, index);
            host_.clap_version = CLAP_VERSION;
            host_.host_data = this;
            host_.name = "Centweave";
            host_.vendor = "BingAlpha";
            host_.url = "https://github.com";
            host_.version = "0.4.0";
            host_.get_extension = [](const clap_host_t *, const char *id) -> const void * {
                static const clap_host_tail_t tail{[](const clap_host_t *h) {
                    static_cast<ClapInstrument *>(h->host_data)->tailChanged_.store(true,std::memory_order_relaxed);
                }};
                if(std::strcmp(id,CLAP_EXT_TAIL)==0)return &tail;
                static const clap_host_latency_t latency{[](const clap_host_t *h) {
                    auto *self = static_cast<ClapInstrument *>(h->host_data);
                    if (self->activated_) self->restart_.store(true);
                }};
                static const clap_host_thread_check_t threads{
                    [](const clap_host_t *h) {return GetCurrentThreadId() == static_cast<ClapInstrument *>(h->host_data)->mainThread_;},
                    [](const clap_host_t *h) {return audioThreadOwner_ == static_cast<ClapInstrument *>(h->host_data);}
                };
                static const clap_host_params_t hostParams{
                    [](const clap_host_t *h, clap_param_rescan_flags) {static_cast<ClapInstrument *>(h->host_data)->restart_.store(true);},
                    [](const clap_host_t *h, clap_id, clap_param_clear_flags) {static_cast<ClapInstrument *>(h->host_data)->restart_.store(true);},
                    [](const clap_host_t *h) {static_cast<ClapInstrument *>(h->host_data)->flushRequested_.store(true);}
                };
                static const clap_host_audio_ports_t hostAudioPorts{
                    [](const clap_host_t *, std::uint32_t flag) {
                        constexpr std::uint32_t supported=CLAP_AUDIO_PORTS_RESCAN_NAMES|CLAP_AUDIO_PORTS_RESCAN_FLAGS|CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT|CLAP_AUDIO_PORTS_RESCAN_PORT_TYPE|CLAP_AUDIO_PORTS_RESCAN_IN_PLACE_PAIR|CLAP_AUDIO_PORTS_RESCAN_LIST;
                        return flag!=0 && (flag & ~supported)==0;
                    },
                    [](const clap_host_t *h, std::uint32_t flags) {
                        // Never resize buffers in a plugin callback. Re-query only after deactivation.
                        if(flags)static_cast<ClapInstrument *>(h->host_data)->restart_.store(true);
                    }
                };
                if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &hostAudioPorts;
                static const clap_host_note_ports_t hostNotePorts{
                    [](const clap_host_t *) -> std::uint32_t {return CLAP_NOTE_DIALECT_CLAP|CLAP_NOTE_DIALECT_MIDI|CLAP_NOTE_DIALECT_MIDI_MPE;},
                    [](const clap_host_t *h,std::uint32_t flags){
                        auto &self=*static_cast<ClapInstrument *>(h->host_data);
                        // During init the constructor scans after init returns. Never mutate
                        // the audio-owned mapping while active, even for a malformed rescan.
                        if(self.activated_ && (flags&CLAP_NOTE_PORTS_RESCAN_ALL))self.restart_.store(true);
                        // Names are not used in the current single-port instrument interface.
                    }
                };
                if(std::strcmp(id,CLAP_EXT_NOTE_PORTS)==0)return &hostNotePorts;
                static const clap_host_gui_t hostGui{
                    [](const clap_host_t *h){static_cast<ClapInstrument *>(h->host_data)->guiHints_.store(true);},
                    [](const clap_host_t *h,std::uint32_t width,std::uint32_t height){
                        auto &self=*static_cast<ClapInstrument *>(h->host_data);if(!width || !height || width>16384 || height>16384)return false;
                        if(GetCurrentThreadId()==self.mainThread_)return self.guiCreated_ && self.editor_.resizeClient(width,height);
                        self.guiResize_.store((std::uint64_t(width)<<32)|height);return true;
                    },
                    [](const clap_host_t *h){static_cast<ClapInstrument *>(h->host_data)->guiVisibility_.store(1);return true;},
                    [](const clap_host_t *h){static_cast<ClapInstrument *>(h->host_data)->guiVisibility_.store(2);return true;},
                    [](const clap_host_t *h,bool destroyed){auto &self=*static_cast<ClapInstrument *>(h->host_data);if(destroyed)self.guiDestroyed_.store(true);self.guiVisibility_.store(2);}
                };
                if(std::strcmp(id,CLAP_EXT_GUI)==0)return &hostGui;
                static const clap_host_state_t hostState{[](const clap_host_t *h) {
                    static_cast<ClapInstrument *>(h->host_data)->stateDirty_.store(true);
                }};
                if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &hostState;
                if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &hostParams;
                if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &threads;
                return std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &latency : nullptr;
            };
            host_.request_restart = [](const clap_host_t *h) {
                static_cast<ClapInstrument *>(h->host_data)->restart_.store(true);
            };
            host_.request_process = [](const clap_host_t *) {};
            host_.request_callback = [](const clap_host_t *h) {
                static_cast<ClapInstrument *>(h->host_data)->callback_ = true;
            };
            plugin_ = factory->create_plugin(factory, &host_, desc->id);
            if (!plugin_ || !plugin_->init(plugin_))
                throw std::runtime_error("CLAP plugin initialization failed");
            params_ = static_cast<const clap_plugin_params_t *>(
                plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
            scanParameters();
            state_ = static_cast<const clap_plugin_state_t *>(
                plugin_->get_extension(plugin_, CLAP_EXT_STATE));
            gui_ = static_cast<const clap_plugin_gui_t *>(
                plugin_->get_extension(plugin_, CLAP_EXT_GUI));
            scanNotePorts();
            audioPorts(true);
            audioPorts(false);
            if (outputs_.empty())
                throw std::runtime_error("CLAP has no audio output");
            if (!plugin_->activate(plugin_, sr, 1, 256))
                throw std::runtime_error("CLAP activation failed");
            activated_ = true;
            inEvents_.ctx = this;
            inEvents_.size = [](const clap_input_events_t *q) {
                return static_cast<const ClapInstrument *>(q->ctx)->eventCount_;
            };
            inEvents_.get = [](const clap_input_events_t *q,
                               std::uint32_t i) -> const clap_event_header_t * {
                auto *self = static_cast<const ClapInstrument *>(q->ctx);
                return i < self->eventCount_ ? &self->events_[i].header : nullptr;
            };
            outEvents_.ctx = this;
            outEvents_.try_push = [](const clap_output_events_t *out, const clap_event_header_t *header) {
                return static_cast<ClapInstrument *>(out->ctx)->acceptOutput(header);
            };
        } catch (...) {
            cleanup();
            throw;
        }
    }
    ~ClapInstrument() override {
        cleanup();
    }
    void stopProcessing() override {
        if(processing_){
            AudioThreadScope scope(this);
            plugin_->stop_processing(plugin_);
            processing_=false;
        }
    }
    void setOfflineRender(bool offline) override {
        auto *render = static_cast<const clap_plugin_render_t *>(plugin_->get_extension(plugin_, CLAP_EXT_RENDER));
        if (!render) {offlineRender_=offline;return;}
        if (offline && render->has_hard_realtime_requirement(plugin_))
            throw std::runtime_error("CLAP plugin requires realtime processing; offline export unavailable");
        if (!render->set(plugin_, offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME))
            throw std::runtime_error("CLAP plugin rejected render mode");
        if (takeRestartRequest())
            throw std::runtime_error("CLAP render mode requested restart; offline reactivation unsupported");
        offlineRender_=offline;
    }
    std::atomic<bool> processingError_{false};
    bool takeProcessingError() override {return processingError_.exchange(false);}
    bool takeStateDirty() override {return stateDirty_.exchange(false);}
    bool takeRestartRequest() override {return restart_.exchange(false);}
    bool noteOn(std::uint64_t id, double hz, double velocity) override {
        if ((!nativeNotes_ && !midiNotes_ && !mpeNotes_) || !id || !std::isfinite(velocity) || velocity < 0 || velocity > 1 || !std::isfinite(hz) || hz <= 0 || hz >= rate_ / 2 ||
            eventCount_ > events_.size()-(mpeNotes_ && !nativeNotes_ ? 14u : 4u))
            return false;
        auto it = std::find_if(voices_.begin(), voices_.end(), [](auto &v) { return !v.id; });
        if (it == voices_.end())
            return false;
        const double roundedKey = std::round(69 + 12 * std::log2(hz / 440));
        if (!std::isfinite(roundedKey) || roundedKey < 0 || roundedKey > 127)
            return false;
        const int key = int(roundedKey);
        if (key < 0 || key > 127)
            return false;
        if (!nativeNotes_ && !mpeNotes_) {
            if (velocity <= 0 || std::abs(69 + 12 * std::log2(hz / 440) - key) > 1e-7) return false;
            if (std::any_of(voices_.begin(), voices_.end(), [&](const auto &v){return v.id && v.key == key;})) return false;
        }
        if(std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;}))return false;
        int channel=0;
        if(!nativeNotes_ && mpeNotes_){
            if(velocity<=0)return false;
            for(channel=1;channel<=15;++channel)
                if(std::none_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id && v.channel==channel;}))break;
            if(channel>15)return false;
        }
        *it = {id, nextId_++, key, channel};
        if(!nativeNotes_ && mpeNotes_){configureMpeChannel(channel);pitchEvent(*it,hz);}
        noteEvent(*it, velocity, true);
        if(nativeNotes_)pitchEvent(*it, hz);
        return true;
    }
    void noteOff(std::uint64_t id) override {
        for (auto &v : voices_)
            if (v.id == id) {
                noteEvent(v, 0, false);
                v = {};
            }
    }
    void setPitch(std::uint64_t id, double hz) override {
        if (hz <= 0 || !std::isfinite(hz))
            return;
        for (auto &v : voices_)
            if (v.id == id)
                pitchEvent(v, hz);
    }
    bool supportsPressure() const override{return nativeNotes_ || mpeNotes_;}
    bool isNoteHeld(std::uint64_t id) const override{return id && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;});}
    bool supportsLivePitch() const override{return nativeNotes_ || mpeNotes_;}
    bool supportsBrightness() const override{return nativeNotes_ || mpeNotes_;}
    bool setPressure(std::uint64_t id,double value) override {
        if(!id || !std::isfinite(value) || value<0 || value>1)return false;
        for(const auto &voice:voices_)if(voice.id==id){
            Event event{};
            if(nativeNotes_){
                event.expression.header={sizeof(clap_event_note_expression_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_NOTE_EXPRESSION,0};
                event.expression.expression_id=CLAP_NOTE_EXPRESSION_PRESSURE;
                event.expression.note_id=voice.noteId;event.expression.port_index=notePort_;
                event.expression.channel=0;event.expression.key=std::int16_t(voice.key);event.expression.value=value;
            }else if(mpeNotes_){
                event.midi.header={sizeof(clap_event_midi_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI,0};
                event.midi.port_index=std::uint16_t(notePort_);event.midi.data[0]=std::uint8_t(0xd0|voice.channel);
                event.midi.data[1]=std::uint8_t(std::lround(value*127));
            }else return false;
            if(add(event))return true;
            processingError_.store(true);return false;
        }
        return false;
    }
    bool setBrightness(std::uint64_t id,double value) override {
        if(!id || !std::isfinite(value) || value<0 || value>1)return false;
        for(const auto &voice:voices_)if(voice.id==id){
            Event event{};
            if(nativeNotes_){
                event.expression.header={sizeof(clap_event_note_expression_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_NOTE_EXPRESSION,0};
                event.expression.expression_id=CLAP_NOTE_EXPRESSION_BRIGHTNESS;
                event.expression.note_id=voice.noteId;event.expression.port_index=notePort_;
                event.expression.channel=0;event.expression.key=std::int16_t(voice.key);event.expression.value=value;
            }else if(mpeNotes_){
                event.midi.header={sizeof(clap_event_midi_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI,0};
                event.midi.port_index=std::uint16_t(notePort_);event.midi.data[0]=std::uint8_t(0xb0|voice.channel);
                event.midi.data[1]=74;event.midi.data[2]=std::uint8_t(std::lround(value*127));
            }else return false;
            if(add(event))return true;
            processingError_.store(true);return false;
        }
        return false;
    }
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override {
        for (const auto &voice : voices_) if (voice.id && voice.id<=throughId) noteOff(voice.id);
    }
    void silence() override {
        renderedOutputFrames_=0;
        clear();
        voices_ = {};
        mpeZoneConfigured_=false;
        if (plugin_ && activated_) {
            AudioThreadScope scope(this);
            plugin_->reset(plugin_);
        }
    }
    bool takeTailChange() override {return tailChanged_.exchange(false,std::memory_order_relaxed);}
    std::optional<std::uint32_t> tailFrames() const override {
        auto *tail=static_cast<const clap_plugin_tail_t *>(plugin_->get_extension(plugin_,CLAP_EXT_TAIL));
        if(!tail)return std::nullopt;
        const auto frames=tail->get(plugin_);
        return frames>=0x7fffffffu ? 0xffffffffu : frames;
    }
    std::uint32_t latencyFrames() const override {
        auto *latency = static_cast<const clap_plugin_latency_t *>(
            plugin_->get_extension(plugin_, CLAP_EXT_LATENCY));
        return latency ? latency->get(plugin_) : 0;
    }
    std::size_t logicalVoices() const override {
        return std::count_if(voices_.begin(), voices_.end(), [](auto &v) { return v.id != 0; });
    }
    const char *pitchSupport() const override {
        return nativeNotes_ ? "CLAP per-note expression (plugin response requires verification)"
                            : mpeNotes_ ? "CLAP MPE: 15 members, +/-48 semitone bend (plugin response requires verification)"
                            : midiNotes_ ? "CLAP MIDI: 12-EDO only, no per-note tuning or same-key overlap"
                                         : "CLAP note dialect unsupported";
    }
    clap_event_transport_t transport_{};
    void setTransport(double bpm, double beat, int n, int d, bool playing, bool loop, double a,
                      double b) override {
        transport_ = {};
        transport_.header = {sizeof(transport_), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT,
                             0};
        transport_.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE |
                           CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
                           (playing ? CLAP_TRANSPORT_IS_PLAYING : 0) |
                           (loop ? CLAP_TRANSPORT_IS_LOOP_ACTIVE : 0);
        transport_.tempo = bpm;
        transport_.song_pos_beats = clap_beattime(beat * CLAP_BEATTIME_FACTOR);
        transport_.tsig_num = std::uint16_t(n);
        transport_.tsig_denom = std::uint16_t(d);
        transport_.loop_start_beats = clap_beattime(a * CLAP_BEATTIME_FACTOR);
        transport_.loop_end_beats = clap_beattime(b * CLAP_BEATTIME_FACTOR);
    }
    void setTempoIncrement(double increment) override {
        transport_.tempo_inc=std::isfinite(increment)?increment:0;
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
        if(bus.channel_count<1)return false;
        for(int i=0;i<frames;++i){out[2*i]=bus.data32[0][i];out[2*i+1]=bus.data32[bus.channel_count>1?1:0][i];}
        return true;
    }
    void render(float *out, int frames) override {
        renderedOutputFrames_=0;
        std::fill_n(out, frames * 2, 0.f);
        if (frames < 1 || frames > 256)
            return;
        if (!activated_) {
            inputSources_.fill(nullptr);
            processingError_.store(true);
            return;
        }
        AudioThreadScope scope(this);
        if(stateResetPending_){plugin_->reset(plugin_);stateResetPending_=false;}
        if (!processing_) {
            processing_ = plugin_->start_processing(plugin_);
            if (!processing_) {
                processingError_.store(true);
                return;
            }
        }
        if (params_ && params_->flush && flushRequested_.exchange(false)) {
            // Activated plugins must flush on the audio thread, never concurrently with process.
            const clap_input_events_t empty{nullptr,
                [](const clap_input_events_t *) -> std::uint32_t {return 0;},
                [](const clap_input_events_t *, std::uint32_t) -> const clap_event_header_t * {return nullptr;}};
            OutputScope outputs(*this,0);params_->flush(plugin_, &empty, &outEvents_);
        }
        for (auto &channel : audio_)
            std::fill_n(channel.data(), frames, 0.f);
        for(std::size_t bus=0;bus<inputs_.size();++bus)if(const auto *source=inputSources_[bus])
            for(std::uint32_t ch=0;ch<std::uint32_t(inputs_[bus].channel_count);++ch)
                for(int i=0;i<frames;++i)
                    inputs_[bus].data32[ch][i]=inputs_[bus].channel_count==1 ? .5f*(source[2*i]+source[2*i+1]) : source[2*i+std::min(ch,1u)];
        auto read = paramRead_.load(std::memory_order_relaxed),
             write = paramWrite_.load(std::memory_order_acquire);
        while (read != write) {
            auto p = parameterQueue_[read];
            Event e{};
            e.param.header = {sizeof(clap_event_param_value_t), 0, CLAP_CORE_EVENT_SPACE_ID,
                              CLAP_EVENT_PARAM_VALUE, 0};
            e.param.param_id = p.id;
            e.param.note_id = -1;
            e.param.port_index = -1;
            e.param.channel = -1;
            e.param.key = -1;
            e.param.value = p.value;
            add(e);
            read = (read + 1) % 128;
        }
        paramRead_.store(read, std::memory_order_release);
        for(unsigned i=0;i<automationCount_;++i){Event e{};e.param=automationValues_[i];if(!add(e))processingError_.store(true);}
        automationCount_=0;
        clap_process_t process{};
        process.steady_time = steady_;
        process.transport = &transport_;
        process.frames_count = frames;
        process.audio_inputs = inputs_.data();
        process.audio_inputs_count = std::uint32_t(inputs_.size());
        process.audio_outputs = outputs_.data();
        process.audio_outputs_count = std::uint32_t(outputs_.size());
        process.in_events = &inEvents_;
        process.out_events = &outEvents_;
        OutputScope outputs(*this,unsigned(frames));
        if (plugin_->process(plugin_, &process) != CLAP_PROCESS_ERROR) {
            renderedOutputFrames_=frames;
            for (auto &buffer : outputs_)
                for (int i = 0; i < frames; ++i) {
                    out[2 * i] += buffer.data32[0][i];
                    out[2 * i + 1] += buffer.data32[buffer.channel_count > 1 ? 1 : 0][i];
                }
        } else processingError_.store(true);
        steady_ += frames;
        clear();
        inputSources_.fill(nullptr);
    }
    bool parameterGestureActive(std::uint32_t id) const override {
        const auto found=std::lower_bound(outputParameters_.begin(),outputParameters_.end(),id,[](const auto &p,clap_id target){return p.info.id<target;});
        return found!=outputParameters_.end() && found->info.id==id && found->editing;
    }
    bool popPluginEdit(PluginEditEvent &event) override {return edits_.pop(event);}
    bool takePluginEditOverflow() override {return edits_.takeOverflow();}
    void mainThreadTick() override {
        if(guiDestroyed_.exchange(false) && guiCreated_){gui_->destroy(plugin_);guiCreated_=false;editor_.hide();}
        if(guiHints_.exchange(false) && guiCreated_)editor_.setUserResizable(gui_->can_resize && gui_->can_resize(plugin_));
        if(const auto size=guiResize_.exchange(0);size && guiCreated_){
            if(!editor_.resizeClient(int(size>>32),int(size&UINT32_MAX))){int width=0,height=0;if(editor_.clientSize(width,height) && gui_->set_size)gui_->set_size(plugin_,width,height);}
        }
        const auto visibility=guiVisibility_.exchange(0);if(visibility==1)showEditor();else if(visibility==2)hideEditor();
        if (callback_.exchange(false))
            plugin_->on_main_thread(plugin_);
    }
    std::vector<PluginParameter> parameters() override {
        std::vector<PluginParameter> list;
        if (!params_)
            return list;
        auto count = std::min(params_->count(plugin_), 512u);
        for (std::uint32_t i = 0; i < count; ++i) {
            clap_param_info_t info{};
            double value = 0;
            if (params_->get_info(plugin_, i, &info) &&
                params_->get_value(plugin_, info.id, &value) && info.max_value > info.min_value)
                list.push_back({info.id, info.name,
                                (value - info.min_value) / (info.max_value - info.min_value)});
        }
        return list;
    }
    bool supportsParameterAutomation(std::uint32_t id) const override {
        return std::any_of(automatable_.begin(),automatable_.end(),[&](const auto &p){return p.id==id;});
    }
    bool setAutomationParameter(std::uint32_t id,double value) override {
        if(!std::isfinite(value) || value<0 || value>1)return false;
        for(const auto &info:automatable_)if(info.id==id){
            Event e{};e.param.header={sizeof(clap_event_param_value_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,CLAP_EVENT_DONT_RECORD};
            e.param.param_id=id;e.param.cookie=info.cookie;
            e.param.note_id=-1;e.param.port_index=-1;e.param.channel=-1;e.param.key=-1;
            e.param.value=info.min_value+value*(info.max_value-info.min_value);
            if(info.flags&CLAP_PARAM_IS_STEPPED)e.param.value=std::clamp(std::round(e.param.value),info.min_value,info.max_value);
            for(unsigned i=0;i<automationCount_;++i)if(automationValues_[i].param_id==id){automationValues_[i]=e.param;return true;}
            if(automationCount_==automationValues_.size())return false;
            automationValues_[automationCount_++]=e.param;return true;
        }
        return false;
    }
    void setParameter(std::uint32_t id, double value) override {
        if (!params_ || !std::isfinite(value))
            return;
        clap_param_info_t info{};
        for (std::uint32_t i = 0; i < params_->count(plugin_); ++i)
            if (params_->get_info(plugin_, i, &info) && info.id == id) {
                auto write = paramWrite_.load(), next = (write + 1) % 128;
                if (next == paramRead_.load(std::memory_order_acquire))
                    return;
                parameterQueue_[write] = {id,
                                          info.min_value + std::clamp(value, 0., 1.) *
                                                               (info.max_value - info.min_value),
                                          bool(info.flags & CLAP_PARAM_REQUIRES_PROCESS)};
                paramWrite_.store(next, std::memory_order_release);
                return;
            }
    }
    // Caller must suspend audio processing before state capture (as AudioEngine/UI do).
    void flushBeforeSave() {
        auto read = paramRead_.load(std::memory_order_relaxed);
        const auto write = paramWrite_.load(std::memory_order_acquire);
        if (read == write && !flushRequested_.load()) return;
        if (!params_ || !params_->flush) throw std::runtime_error("CLAP pending parameters cannot be flushed before save");
        std::array<clap_event_param_value_t,128> values{};
        std::uint32_t count=0;
        for (auto cursor=read;cursor!=write;cursor=(cursor+1)%128) {
            const auto &change=parameterQueue_[cursor];
            if (change.requiresProcess) throw std::runtime_error("CLAP parameter requires audio processing; play before saving");
            auto &event=values[count++];
            event.header={sizeof(event),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,0};
            event.param_id=change.id;event.note_id=event.port_index=event.channel=event.key=-1;event.value=change.value;
        }
        struct Batch {const clap_event_param_value_t *values;std::uint32_t count;} batch{values.data(),count};
        const clap_input_events_t input{&batch,
            [](const clap_input_events_t *q) {return static_cast<const Batch *>(q->ctx)->count;},
            [](const clap_input_events_t *q,std::uint32_t i) -> const clap_event_header_t * {
                const auto &batch=*static_cast<const Batch *>(q->ctx);return i<batch.count ? &batch.values[i].header : nullptr;
            }};
        const bool requested=flushRequested_.exchange(false);
        std::exception_ptr error;
        try {
            std::thread worker([&] {
                AudioThreadScope scope(this);
                try {OutputScope outputs(*this,0);params_->flush(plugin_, &input, &outEvents_);} catch (...) {error=std::current_exception();}
            });
            worker.join();
            if (error) std::rethrow_exception(error);
        } catch (...) {if (requested) flushRequested_.store(true);throw;}
        paramRead_.store(write,std::memory_order_release);
    }
    std::vector<std::uint8_t> saveState() override {
        flushBeforeSave();
        std::vector<std::uint8_t> bytes;
        if (state_) {
            clap_ostream_t stream{
                &bytes,
                [](const clap_ostream_t *s, const void *data, std::uint64_t size) -> std::int64_t {
                    auto &b = *static_cast<std::vector<std::uint8_t> *>(s->ctx);
                    if (b.size() + size > 64 * 1024 * 1024)
                        return -1;
                    auto *p = static_cast<const std::uint8_t *>(data);
                    b.insert(b.end(), p, p + size);
                    return std::int64_t(size);
                }};
            if (!state_->save(plugin_, &stream))
                throw std::runtime_error("CLAP state save failed");
        }
        return bytes;
    }
    void loadState(const std::vector<std::uint8_t> &bytes) override {
        if (!state_)
            throw std::runtime_error("CLAP state extension unavailable");
        if (processing_)
            throw std::runtime_error("CLAP state restore requires stopped processing");
        if (activated_) {
            plugin_->deactivate(plugin_);
            activated_ = false;
        }
        // State replacement invalidates pending playback events and voices.
        eventCount_=0;
        automationCount_=0;
        voices_={};
        paramRead_.store(paramWrite_.load(std::memory_order_acquire),std::memory_order_release);
        inputSources_.fill(nullptr);
        struct Reader {
            const std::vector<std::uint8_t> &data;
            std::size_t pos = 0;
        } reader{bytes};
        clap_istream_t stream{
            &reader, [](const clap_istream_t *s, void *data, std::uint64_t size) -> std::int64_t {
                auto &r = *static_cast<Reader *>(s->ctx);
                auto count = std::min<std::uint64_t>(size, r.data.size() - r.pos);
                std::memcpy(data, r.data.data() + r.pos, count);
                r.pos += count;
                return std::int64_t(count);
            }};
        if (!state_->load(plugin_, &stream))
            throw std::runtime_error("CLAP state load failed");
        scanParameters();
        scanNotePorts();
        // Audio port metadata may change with native state. Scan while inactive,
        // rebuilding buffer pointers before activating the restored instance.
        inputSources_.fill(nullptr);
        inputs_.clear();
        outputs_.clear();
        inputInfo_.clear();
        outputInfo_.clear();
        audioPorts(true);
        audioPorts(false);
        if (!plugin_->activate(plugin_, rate_, 1, 256))
            throw std::runtime_error("CLAP restored state activation failed");
        activated_ = true;
        stateResetPending_=true;
    }
    void hideEditor() override{if(guiCreated_ && gui_ && gui_->hide)gui_->hide(plugin_);editor_.hide();}
    bool showEditor() override {
        if(offlineRender_)return false;
        if (!gui_ || !gui_->is_api_supported(plugin_, CLAP_WINDOW_API_WIN32, false))
            return false;
        if (!guiCreated_) {
            if (!gui_->create(plugin_, CLAP_WINDOW_API_WIN32, false))
                return false;
            guiCreated_ = true;
            std::uint32_t width = 640, height = 480;
            if(!gui_->get_size || !gui_->get_size(plugin_, &width, &height) || !width || !height || width>16384 || height>16384){gui_->destroy(plugin_);guiCreated_=false;return false;}
            editor_.context=this;editor_.closed=[](void *context){static_cast<ClapInstrument *>(context)->hideEditor();};
            editor_.constrain=[](void *context,int &width,int &height){auto &self=*static_cast<ClapInstrument *>(context);if(!self.guiCreated_ || !self.gui_->adjust_size)return false;auto w=std::uint32_t(std::clamp(width,1,16384)),h=std::uint32_t(std::clamp(height,1,16384));if(!self.gui_->adjust_size(self.plugin_,&w,&h) || !w || !h || w>16384 || h>16384)return false;width=int(w);height=int(h);return true;};
            editor_.resized=[](void *context,int width,int height){auto &self=*static_cast<ClapInstrument *>(context);if(!self.guiCreated_ || !self.gui_->set_size)return;if(!self.gui_->set_size(self.plugin_,width,height)){std::uint32_t w=0,h=0;if(self.gui_->get_size(self.plugin_,&w,&h))self.editor_.resizeClient(w,h);}};
            clap_window_t window{};
            window.api = CLAP_WINDOW_API_WIN32;
            window.win32 = editor_.create(width, height);
            if (!window.win32 || !gui_->set_parent(plugin_, &window)){gui_->destroy(plugin_);guiCreated_=false;editor_.hide();return false;}
            editor_.setUserResizable(gui_->can_resize && gui_->can_resize(plugin_));editor_.resizeClient(width,height);
        } else
            editor_.show();
        return gui_->show(plugin_);
    }
};
std::unique_ptr<IInstrument> makeClap(const std::filesystem::path &path, double rate, int index) {
    return std::make_unique<ClapInstrument>(path, rate, index);
}
} // namespace cw
