// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "plugins/NativeEditor.h"
#include "plugins/DirectPluginReceiver.h"
#include "plugins/ClapMidiPitch.h"
#include "plugins/PluginStopPolicy.h"
#include "plugins/ClapMidi2.h"
#include "core/MidiTuning.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginAutomationOrigin.h"
#include "plugins/PluginPitchAdjustment.h"
#include "plugins/SharedPitchParts.h"
#include "platform/Process.h"
#ifdef __APPLE__
#include "platform/macos/PluginBundle.h"
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <clap/clap.h>
#include <clap/ext/audio-ports-config.h>
#include <clap/ext/timer-support.h>
#include <cmath>
#include <cstring>
#include <thread>
#include <chrono>
#include <exception>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <utility>
#ifdef _WIN32
#include <bcrypt.h>
#include <fstream>
#endif
namespace cw {
namespace {
class ClapModule {
#ifdef __APPLE__
    using ModuleBinary = MacPluginModule;
#else
    using ModuleBinary = SharedLibrary;
#endif
    struct Entry {
        Entry(ModuleBinary binary, const clap_plugin_entry_t *entry, const std::filesystem::path &path)
            : binary(std::move(binary)), entry(entry) {
            if (!clap_version_is_compatible(entry->clap_version) || !entry->init(pathToUtf8(path).c_str()))
                throw std::runtime_error("CLAP entry initialization failed");
        }

        ~Entry() { entry->deinit(); }

        ModuleBinary binary;
        const clap_plugin_entry_t *entry;
        std::size_t leases = 0;
    };
    struct Registry {
        std::mutex mutex;
        std::map<const clap_plugin_entry_t *, Entry> modules;
    };
    static Registry &registry() {
        static Registry state;
        return state;
    }
    Entry *entry_ = nullptr;

public:
    explicit ClapModule(const std::filesystem::path &path) {
        auto &state = registry();
        std::lock_guard lock(state.mutex);
        ModuleBinary binary(path);
#ifdef __APPLE__
        if (!binary.loaded()) throw std::runtime_error("Cannot load macOS CLAP module");
        const auto *entry = static_cast<const clap_plugin_entry_t *>(binary.dataSymbol("clap_entry"));
#else
        if (!binary.loaded()) throw std::runtime_error("Cannot load x64 CLAP module");
        const auto *entry = static_cast<const clap_plugin_entry_t *>(binary.symbol("clap_entry"));
#endif
        if (!entry) throw std::runtime_error("CLAP entry initialization failed");
        // The data symbol identifies the loaded DSO even when paths alias it.
        const auto position = state.modules.try_emplace(entry, std::move(binary), entry, path).first;
        entry_ = &position->second;
#ifdef _WIN32
        // Windows can dispatch queued timers and window callbacks after GUI teardown.
        if (entry_->leases == 0 && !entry_->binary.pin()) {
            state.modules.erase(position);
            throw std::runtime_error("Cannot retain CLAP module for Windows callbacks");
        }
#endif
        ++entry_->leases;
    }
    ClapModule(const ClapModule &) = delete;
    ClapModule &operator=(const ClapModule &) = delete;
    ~ClapModule() { reset(); }

    const clap_plugin_factory_t *factory() const {
        return static_cast<const clap_plugin_factory_t *>(entry_->entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    }

    void reset() {
        if (!entry_) return;
        auto &state = registry();
        std::lock_guard lock(state.mutex);
        if (--entry_->leases == 0) state.modules.erase(entry_->entry);
        entry_ = nullptr;
    }
};

#ifdef _WIN32
bool isObtuseGlobalBendV011(const std::filesystem::path &module,std::string_view pluginId) {
    // These releases have no descriptor version. Match only binaries verified to bend globally.
    struct KnownRelease {
        std::string_view id;
        std::size_t size;
        std::array<unsigned char,32> sha;
    };
    constexpr std::array<KnownRelease,2> releases{{
        {"obtuse.synthfm",361984,{
            0xc6,0xf4,0xa2,0xae,0x85,0xe3,0xb2,0x97,0x90,0xb3,0x64,0xbe,0xa3,0x74,0xee,0x28,
            0xa7,0x94,0xa2,0xb4,0xb9,0x05,0x2f,0x12,0xbe,0x4b,0x35,0x39,0xfb,0xd4,0xfa,0xcc
        }},
        {"obtuse.sampler",4753408,{
            0xdc,0x54,0x4a,0xad,0x21,0xf0,0x4b,0x39,0xa1,0xc3,0x10,0xae,0x5e,0x0a,0x0c,0xf6,
            0x9e,0x44,0x5a,0x72,0x7f,0x70,0x5c,0x68,0x8e,0x6c,0x1f,0x45,0xa5,0xd5,0x1e,0xde
        }}
    }};
    const auto release=std::find_if(releases.begin(),releases.end(),[&](const auto &build){return build.id==pluginId;});
    if(release==releases.end())return false;
    std::ifstream input(module,std::ios::binary|std::ios::ate);
    if(!input || input.tellg()!=static_cast<std::streamoff>(release->size))return false;
    std::vector<unsigned char> bytes(release->size);
    input.seekg(0);
    if(!input.read(reinterpret_cast<char *>(bytes.data()),bytes.size()))return false;
    BCRYPT_ALG_HANDLE provider=nullptr;
    if(BCryptOpenAlgorithmProvider(&provider,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
    std::array<unsigned char,32> hash{};
    const auto status=BCryptHash(provider,nullptr,0,bytes.data(),static_cast<ULONG>(bytes.size()),
                                 hash.data(),static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(provider,0);
    return status>=0 && hash==release->sha;
}
#endif
}
class ClapInstrument : public IInstrument, public PluginPitchReceiver {
    SharedPitchParts<ClapInstrument> parts_;
    bool sharedTuning_=false;
    bool surgeInitRescan_=false;
    std::atomic<bool> settlingParameters_{false};
    std::uint64_t mainThread_ = currentThreadId();
    inline static thread_local const ClapInstrument *audioThreadOwner_ = nullptr;
    struct AudioThreadScope {
        const ClapInstrument *previous;
        explicit AudioThreadScope(const ClapInstrument *owner) : previous(audioThreadOwner_) {audioThreadOwner_ = owner;}
        ~AudioThreadScope() {audioThreadOwner_ = previous;}
    };
    bool offlineRender_=false;
    bool dexed101_=false,nativeStateRestored_=false;
    std::atomic<bool> dexedRestoreFeedbackPending_{false};
    std::int64_t dexedRestoreFeedbackEndFrame_=0; // Set while stopped or by the audio owner.
    bool playbackPreparing_=false;
    bool stopTransportOnProgramRetirement_=false;
    bool sixSines121_=false;
    bool exakt140_=false;
    bool dsynth010_=false;
    bool polyphone273_=false;
    bool globalPitchBendOnly_=false;
    ClapMidiPitch midiPitch_;
    MpeDamperMembers mpeDamper_;
    MpeDeferredPedals deferredPedals_;
    unsigned dexedMpeRange_=0;
    static constexpr unsigned dexedQuantum=64;
    unsigned dexedPhase_=0;
    bool dexedTimelineAligned_=false;
    bool dexedDumpQueued_=false;
    using DexedDumpClock=std::chrono::steady_clock;
    std::atomic<DexedDumpClock::duration::rep> dexedDumpFeedbackUntil_{0};
    bool hasDexedDumpFeedback() const noexcept {
        const auto until=dexedDumpFeedbackUntil_.load(std::memory_order_acquire);
        return until && DexedDumpClock::now().time_since_epoch().count()<until;
    }
    std::atomic<std::uint32_t> preparedLatency_{0};
    // Called only by the main-thread activation owner, before processing starts.
    // Readers must not query a live SDK instance to plan a different PDC graph.
    std::uint32_t activatedLatency() const {
        auto *latency=static_cast<const clap_plugin_latency_t *>(plugin_->get_extension(plugin_,CLAP_EXT_LATENCY));
        return latency?latency->get(plugin_):0;
    }
    void publishActivatedLatency() {
        preparedLatency_.store(activatedLatency(),std::memory_order_release);
    }
    enum GuiRequest : std::uint32_t { ShowGui=1,HideGui,ClosedGui };
    std::atomic<std::uint64_t> guiResize_{0},guiVisibility_{0},guiHints_{0},guiDestroyed_{0};
    std::atomic<std::uint32_t> guiGeneration_{0}; // Odd: creating/live; even: no GUI. Never wrap.
    bool guiSizing_=false; // Main-thread SDK size transaction; reentrant requests are queued.
    float guiScale_=0,pendingGuiScale_=0;
    std::uint32_t pendingGuiScaleGeneration_=0;
    bool queueGuiRequest(std::atomic<std::uint64_t> &slot,std::uint32_t value,std::uint32_t generation) noexcept {
        if(!(generation&1))return false;
        auto previous=slot.load(std::memory_order_relaxed);
        const auto request=(std::uint64_t(generation)<<32)|value;
        for(unsigned attempt=0;attempt<4;++attempt){
            if(guiGeneration_.load(std::memory_order_acquire)!=generation || (previous>>32)>generation)return false;
            if(slot.compare_exchange_weak(previous,request,std::memory_order_release,std::memory_order_relaxed))return true;
        }
        return false;
    }
    bool currentGuiRequest(std::uint64_t request) const noexcept {
        const auto generation=guiGeneration_.load(std::memory_order_acquire);
        return request && (generation&1) && std::uint32_t(request>>32)==generation;
    }
    bool beginGuiGeneration() noexcept {
        const auto generation=guiGeneration_.load(std::memory_order_relaxed);
        if((generation&1) || generation>=UINT32_MAX-1)return false;
        guiScale_=pendingGuiScale_=0;pendingGuiScaleGeneration_=0;
        guiGeneration_.store(generation+1,std::memory_order_release);return true;
    }
    void destroyGui(){
        const auto generation=guiGeneration_.load(std::memory_order_relaxed);
        if(generation&1)guiGeneration_.store(generation+1,std::memory_order_release);
        guiScale_=pendingGuiScale_=0;pendingGuiScaleGeneration_=0;
        const bool created=guiCreated_;guiCreated_=false;guiFloating_=false;
        floatingWindow_=FloatingWindow::Hidden;
        editor_.clearCallbacks();
        if(created && gui_)gui_->destroy(plugin_);
        editor_.destroy();
    }
    void updateGuiScale(float scale,bool resizeParent=true){
        if(currentThreadId()!=mainThread_ || !guiCreated_ || !gui_ || !gui_->set_scale || !std::isfinite(scale) || scale<=0)return;
        if(guiSizing_){pendingGuiScale_=scale;pendingGuiScaleGeneration_=guiGeneration_.load(std::memory_order_acquire);return;}
        pendingGuiScale_=0;pendingGuiScaleGeneration_=0;
        guiSizing_=true;struct Finish {bool &flag;~Finish(){flag=false;}}finish{guiSizing_};
        const auto readSize=[&]() -> std::optional<std::array<std::uint32_t,2>> {
            std::uint32_t width=0,height=0;
            if(!gui_->get_size || !gui_->get_size(plugin_,&width,&height) || !width || !height || width>16384 || height>16384)return {};
            return std::array{width,height};
        };
        const float oldScale=guiScale_;
        const bool correctSixSines=resizeParent && sixSines121_ && gui_->set_size && oldScale>0 && oldScale!=scale;
        const auto oldSize=correctSixSines?readSize():std::nullopt;
        if(oldScale!=scale){
            // Detach the old request before calling the plugin. A request
            // posted during set_scale can have the same generation and size.
            const auto previous=guiResize_.exchange(0,std::memory_order_acq_rel);
            if(!gui_->set_scale(plugin_,scale)){
                if(currentGuiRequest(previous)){
                    std::uint64_t empty=0;
                    guiResize_.compare_exchange_strong(empty,previous,std::memory_order_acq_rel,std::memory_order_acquire);
                }
                return;
            }
            guiScale_=scale;
        }
        if(!resizeParent)return;
        auto size=readSize();
        // This Six Sines shim feeds its transformed dimensions back into its
        // unscaled container. Preserve its current editor zoom across DPI
        // steps, unless the plugin requested a new size during set_scale.
        if(oldSize && size && !currentGuiRequest(guiResize_.load(std::memory_order_acquire))){
            const double ratio=double(scale)/oldScale;
            const double width=std::round(double((*oldSize)[0])*ratio);
            const double height=std::round(double((*oldSize)[1])*ratio);
            if(width>=1 && height>=1 && width<=16384 && height<=16384 &&
               (std::abs(width-(*size)[0])>1 || std::abs(height-(*size)[1])>1) &&
               gui_->set_size(plugin_,std::uint32_t(width),std::uint32_t(height))){
                if(const auto corrected=readSize())size=corrected;
            }
        }
        if(size)editor_.resizeClient(int((*size)[0]),int((*size)[1]));
    }
    bool canUserResizeGui() const {
        if(!guiCreated_ || !gui_ || !gui_->can_resize || !gui_->can_resize(plugin_))return false;
        clap_gui_resize_hints_t hints{};
        return !gui_->get_resize_hints || !gui_->get_resize_hints(plugin_,&hints) || hints.can_resize_horizontally || hints.can_resize_vertically;
    }
    bool canMaximizeGui() const {
        clap_gui_resize_hints_t hints{};
        return !gui_ || !gui_->get_resize_hints || !gui_->get_resize_hints(plugin_,&hints) ||
            (hints.can_resize_horizontally && hints.can_resize_vertically && !hints.preserve_aspect_ratio);
    }
    bool constrainGuiSize(int &width,int &height,int priorWidth=0,int priorHeight=0){
        if(currentThreadId()!=mainThread_ || !guiCreated_ || !gui_ || !gui_->adjust_size ||
           !gui_->can_resize || width<=0 || height<=0 || width>16384 || height>16384)return false;
        const bool previous=guiSizing_;guiSizing_=true;struct Finish {bool &flag;bool previous;~Finish(){flag=previous;}}finish{guiSizing_,previous};
        if(!gui_->can_resize(plugin_))return false;
        clap_gui_resize_hints_t hints{};const bool known=gui_->get_resize_hints && gui_->get_resize_hints(plugin_,&hints);
        int currentWidth=priorWidth,currentHeight=priorHeight;
        if(known){
            if((!hints.can_resize_horizontally && !hints.can_resize_vertically) ||
               ((!currentWidth || !currentHeight) && !editor_.clientSize(currentWidth,currentHeight)) ||
               currentWidth<=0 || currentHeight<=0 || currentWidth>16384 || currentHeight>16384)return false;
            if(!hints.can_resize_horizontally)width=currentWidth;
            if(!hints.can_resize_vertically)height=currentHeight;
            // CLAP ignores aspect hints when either direction is locked.
            if(hints.can_resize_horizontally && hints.can_resize_vertically && hints.preserve_aspect_ratio){
                if(!hints.aspect_ratio_width || !hints.aspect_ratio_height)return false;
                const auto ratio=double(hints.aspect_ratio_width)/hints.aspect_ratio_height;
                if(std::abs(double(width-currentWidth))>=std::abs(double(height-currentHeight))*ratio){
                    const auto adjusted=std::round(width/ratio);if(adjusted<1 || adjusted>16384)return false;height=int(adjusted);
                }else{
                    const auto adjusted=std::round(height*ratio);if(adjusted<1 || adjusted>16384)return false;width=int(adjusted);
                }
            }
        }
        auto w=std::uint32_t(width),h=std::uint32_t(height);
        if(!gui_->adjust_size(plugin_,&w,&h) || !w || !h || w>16384 || h>16384)return false;
        if(known && ((!hints.can_resize_horizontally && w!=unsigned(currentWidth)) || (!hints.can_resize_vertically && h!=unsigned(currentHeight))))return false;
        width=int(w);height=int(h);return true;
    }
    void commitUserGuiSize(int width,int height){
        if(guiSizing_ || !guiCreated_ || !gui_ || !gui_->set_size || !gui_->get_size)return;
        guiSizing_=true;struct Finish {bool &flag;~Finish(){flag=false;}}finish{guiSizing_};
        std::uint32_t oldWidth=0,oldHeight=0;
        if(!gui_->get_size(plugin_,&oldWidth,&oldHeight) || !oldWidth || !oldHeight || oldWidth>16384 || oldHeight>16384)return;
        const auto proposedWidth=width,proposedHeight=height;
        if(!constrainGuiSize(width,height,int(oldWidth),int(oldHeight))){editor_.restoreClientSize(int(oldWidth),int(oldHeight));return;}
        if((width!=proposedWidth || height!=proposedHeight) && !editor_.restoreClientSize(width,height)){
            editor_.restoreClientSize(int(oldWidth),int(oldHeight));return;
        }
        if(!gui_->set_size(plugin_,unsigned(width),unsigned(height))){
            editor_.restoreClientSize(int(oldWidth),int(oldHeight));
            gui_->set_size(plugin_,oldWidth,oldHeight);
        }
    }
    ClapModule module_;
    const clap_plugin_t *plugin_ = nullptr;
    clap_host_t host_{};
    const clap_plugin_params_t *params_ = nullptr;
    struct OutputParameter {
        clap_param_info_t info;
        bool editing=false;
        std::uint32_t latch=0;
        double lastValue=0.;
        std::uint64_t curveBlock=0;
        unsigned curveEvent=0;
    };
    std::vector<OutputParameter> outputParameters_;
    PluginEditEvents edits_;
    bool acceptingOutput_=false;
    unsigned outputFrames_=0;
    std::uint64_t outputStartNs_=0;
    struct OutputScope {
        ClapInstrument &owner;unsigned frames_;bool anchored_;
        OutputScope(ClapInstrument &self,unsigned frames):owner(self),frames_(frames),anchored_(self.callbackNs_ && self.callbackConsumed_<self.callbackFrames_ && frames<=self.callbackFrames_-self.callbackConsumed_){
            owner.acceptingOutput_=true;owner.outputFrames_=frames;
            // SDK offsets belong to the submitted audio block, not the wall
            // time spent executing DSP. Fast sub-blocks and delayed callbacks
            // must not move a recorded gesture backwards in musical time.
            owner.outputStartNs_=anchored_?self.callbackNs_+std::uint64_t(double(self.callbackConsumed_)/self.rate_*1e9):
                std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }
        ~OutputScope(){if(anchored_)owner.callbackConsumed_+=frames_;owner.acceptingOutput_=false;}
    };
    bool acceptOutput(const clap_event_header_t *header){
        const bool outputThread=audioThreadOwner_==this || (currentThreadId()==mainThread_ && !activated_);
        if(!outputThread || !acceptingOutput_ || !header || header->size<sizeof(clap_event_header_t) || header->space_id!=CLAP_CORE_EVENT_SPACE_ID || (outputFrames_ ? header->time>=outputFrames_ : header->time!=0))return false;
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
            if(isLatchGuard(parameterTouchGuard_) && !(header->flags&CLAP_EVENT_DONT_RECORD)){
                // A plugin may read input after emitting a native edit. If a
                // previous correction itself races a newer gesture, carry
                // only the last value forward, once per parameter and block.
                if(outputFrames_ && found->curveBlock==latchBlock_ &&
                   events_[found->curveEvent].param.value!=value){
                    if(latchRestoreCount_==latchRestore_.size())return false;
                    latchRestore_[latchRestoreCount_++]=unsigned(found-outputParameters_.begin());
                    found->curveBlock=0;
                }
                found->lastValue=value;
                found->latch=parameterTouchGuard_;
            }
            value=(value-found->info.min_value)/(found->info.max_value-found->info.min_value);stateDirty_.store(true);
            if(audioThreadOwner_==this && !(header->flags&CLAP_EVENT_DONT_RECORD))
                for(auto &part:parts_)part->setAutomationParameter(id,value);
        }else{
            if(found->info.flags&CLAP_PARAM_IS_READONLY)return false;
            const bool begin=kind==PluginEditKind::Begin;
            if(found->editing==begin)return false;
            found->editing=begin;
        }
        if(!(header->flags&CLAP_EVENT_DONT_RECORD))edits_.push({kind,id,value,outputStartNs_+std::uint64_t(double(header->time)/rate_*1e9),0,header->time,steady_+header->time,projectFrame_<0?-1:projectFrame_+header->time});
        return true;
    }
    std::array<clap_event_param_value_t,512> automationValues_{};
    std::array<unsigned,512> automationPositions_{};
    unsigned automationCount_=0;
    std::uint32_t parameterTouchGuard_=0;
    // At most one restore for each distinct queued automation parameter.
    std::array<unsigned,512> latchRestore_{};
    unsigned latchRestoreCount_=0;
    std::uint64_t latchBlock_=0;
    void markLatchInputs() {
        // Inspect the actual post-filter queue, including restored values.
        // A later GUI or manual value wins. No scan outside native Latch.
        for(unsigned i=0;i<eventCount_;++i){
            const auto &event=events_[i];
            if(event.header.space_id!=CLAP_CORE_EVENT_SPACE_ID || event.header.type!=CLAP_EVENT_PARAM_VALUE)continue;
            const auto id=event.param.param_id;
            auto p=std::lower_bound(outputParameters_.begin(),outputParameters_.end(),id,
                [](const auto &entry,clap_id target){return entry.info.id<target;});
            if(p==outputParameters_.end() || p->info.id!=id)continue;
            const auto flags=event.header.flags;
            p->curveBlock=(flags&CLAP_EVENT_DONT_RECORD) && !(flags&CLAP_EVENT_IS_LIVE)?latchBlock_:0;
            p->curveEvent=i;
        }
    }
    const clap_plugin_state_t *state_ = nullptr;
    const clap_plugin_tail_t *tail_ = nullptr;
    const clap_plugin_gui_t *gui_ = nullptr;
    const clap_plugin_timer_support_t *timerSupport_=nullptr;
    using TimerClock=std::chrono::steady_clock;
    struct Timer {
        clap_id id=CLAP_INVALID_ID;
        std::chrono::milliseconds period{};
        TimerClock::time_point next{};
    };
    std::array<Timer,32> timers_{};
    clap_id nextTimerId_=1;
    std::atomic<unsigned> registeredTimers_{0};
    std::atomic<bool> callback_{false}, restart_{false}, flushRequested_{false}, stateDirty_{false}, tailChanged_{false};
    std::atomic<bool> flushSupported_{false};
    std::atomic<bool> metadataReactivation_{false}, latencyRefresh_{false};
    std::atomic<bool> allowDeferredRestart_{false},deferredRestart_{false};
    bool metadataSuspended() const noexcept {
        return metadataReactivation_.load(std::memory_order_acquire) ||
               latencyRefresh_.load(std::memory_order_acquire);
    }
    std::atomic<bool> presentationChanged_{false};
    std::atomic<std::uint64_t> displayParameterRevision_{1};
    std::uint64_t displayCatalogRevision_=0;
    struct DisplayParameter {
        PluginParameter parameter;
        double minimum,maximum;
    };
    std::vector<DisplayParameter> displayCatalog_;
    bool stateRestoreFault_=false;
    bool guiFloating_=false;
    // Floating GUIs have no NativeEditor HWND. Only the SDK owner changes
    // this state and destroyGui clears it before a new generation can open.
    enum class FloatingWindow { Hidden,Visible,Suspended };
    FloatingWindow floatingWindow_=FloatingWindow::Hidden;
    bool activating_=false, activationRescan_=false; // Main-thread CLAP activation and rescan callbacks.
    bool stateResetPending_ = false;
    bool renderStarted_ = false;
    bool activated_ = false, processing_ = false, guiCreated_ = false,
         nativeNotes_ = false, midiNotes_ = false, midi2Notes_ = false, mpeNotes_ = false, mpeZoneConfigured_ = false;
    double rate_ = 48000;
    std::optional<unsigned> projectMidiSource_;
    bool privateAllDialects_=false;
    MpeOutputConfig mpeOutput_;
    double mpeMasterPitchCents_=0;
    std::optional<double> mpeMasterPressure_,mpeMasterBrightness_;
    MpeMidiSelector userSelector_;
    std::int64_t steady_ = 0, projectFrame_ = -1;
    std::uint64_t callbackNs_=0;std::uint32_t callbackFrames_=0,callbackConsumed_=0;
    void setEventProjectFrame(std::int64_t frame) override {projectFrame_=frame;}
    int nextId_ = 1;
    std::array<const float *,32> inputSources_{};
    struct Voice {
        std::uint64_t id = 0;
        int noteId = 0, key = 0, channel = 0;
        double hz=0;
        std::uint16_t attack79=0;
    };
    std::array<Voice, 128> voices_{};
    // Surge XT 1.3.4 keeps its native note gates across reset(). Remember
    // the last successful process, not the events still waiting for it.
    struct DeliveredNotes {
        std::array<Voice,128> voices{};
        bool release=false,changed=false;
    };
    std::unique_ptr<DeliveredNotes> delivered_;
    union Event {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_note_expression_t expression;
        clap_event_param_value_t param;
        clap_event_midi_t midi;
        clap_event_midi2_t midi2;
        clap_event_midi_sysex_t sysex;
    };
    // Two zone RPNs, manager sensitivity and bend, pressure/brightness,
    // and up to two messages restoring the user's RPN/NRPN selector.
    static constexpr unsigned mpeZoneSetupCapacity=17+2+2;
    std::array<Event,mpeOrdinaryEventCapacity+mpeZoneSetupCapacity> events_{};
    std::uint32_t eventCount_ = 0;
    unsigned mpeZoneSetupQueued_=0;
    MidiSysExBuffer sysex_;
    struct ParamChange {
        clap_id id;
        double value;
        bool requiresProcess = false;
    };
    std::array<ParamChange, 128> parameterQueue_{};
    std::atomic<unsigned> paramRead_{0}, paramWrite_{0};
    std::vector<clap_audio_buffer_t> inputs_, outputs_;
    std::vector<PluginOutputBus> inputInfo_, outputInfo_;
    struct AudioPortConfiguration {
        std::uint32_t flags;
        clap_id inPlacePair;
        std::string type;
        bool operator==(const AudioPortConfiguration &) const = default;
    };
    std::vector<AudioPortConfiguration> inputPortConfiguration_, outputPortConfiguration_;
    std::vector<PluginAudioConfiguration> audioConfigurations_;
    std::optional<std::uint32_t> audioConfiguration_;
    std::atomic<bool> portNamesPending_{false},portNamesChanged_{false};
    mutable std::mutex portNamesMutex_; // GUI copies while the SDK owner publishes names.
    std::array<std::array<float, 256>, 128> audio_{};
    std::array<float *, 128> pointers_{};
    NativeEditor editor_;
#ifdef _WIN32
    const char *pluginTitle_="Centweave - Plugin";
#endif
    std::atomic<const char *> editorFailure_{""};
    bool editorFailed(const char *reason) noexcept {editorFailure_ = reason;return false;}
    clap_input_events_t inEvents_{};
    clap_output_events_t outEvents_{};
    unsigned availableEvents() const noexcept {return mpeOrdinaryEventCapacity+mpeZoneSetupQueued_-eventCount_;}
    bool add(Event e) {
        if (!availableEvents())
            return false;
        events_[eventCount_++] = e;
        return true;
    }
    void clear() {
        dexedDumpQueued_=false;
        eventCount_ = 0;
        mpeZoneSetupQueued_=0;
        sysex_.clear();
        automationCount_=0;
    }
    std::int16_t notePort_=0;
    bool acceptsMidiCC_=false;
    std::uint8_t midiStatus(int status) const noexcept {
        // These receivers keep their MPE manager on channel 1. Mirror the
        // private upper-zone MIDI stream at the plugin boundary so member
        // ordering is retained and the reserved manager stays separate.
        if((sixSines121_ || dexed101_ || dsynth010_ || exakt140_) && mpeNotes_ && !nativeNotes_ && mpeOutput_.upper)
            status^=15;
        return static_cast<std::uint8_t>(status);
    }
    bool midi2Event(clapMidi2::Message message) {
        Event event{};
        event.midi2.header={sizeof(clap_event_midi2_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI2,0};
        event.midi2.port_index=std::uint16_t(notePort_);
        event.midi2.data[0]=message.first;
        event.midi2.data[1]=message.second;
        event.midi2.data[2]=event.midi2.data[3]=0;
        if(add(event))return true;
        processingError_.store(true);
        return false;
    }
    bool midiEvent(int status,int a,int b) {
        if((status&0xf0)==0xe0 && usesSharedMidiPitchBend()){
            const int bend=pitchAdjustment_.wheel(a|(b<<7));
            a=bend&127;
            b=bend>>7;
        }
        Event e{};e.midi.header={sizeof(clap_event_midi_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI,0};
        e.midi.port_index=static_cast<std::uint16_t>(notePort_);e.midi.data[0]=midiStatus(status);e.midi.data[1]=std::uint8_t(a);e.midi.data[2]=std::uint8_t(b);
        if(add(e))return true;
        processingError_.store(true);return false;
    }
    bool needsMpeZoneSetup() const {
        return !unbentKeys_ && mpeNotes_ && !nativeNotes_ && !mpeZoneConfigured_ && !defersMpeNoteOffForPedals();
    }
    void configureMpeZone() {
        if(unbentKeys_)return;
        if(defersMpeNoteOffForPedals()){mpeZoneConfigured_=true;return;}
        if(!mpeZoneConfigured_){
            const auto before=eventCount_;
            mpeZoneSetupQueued_=mpeZoneSetupCapacity;
            const int manager=int(mpeOutput_.manager()),other=15-manager;
            auto zone=[&](int channel,unsigned members){midiEvent(0xb0|channel,101,0);midiEvent(0xb0|channel,100,6);midiEvent(0xb0|channel,6,int(members));midiEvent(0xb0|channel,101,127);midiEvent(0xb0|channel,100,127);};
            zone(other,0);zone(manager,mpeOutput_.members);
            midiEvent(0xb0|manager,101,0);midiEvent(0xb0|manager,100,0);midiEvent(0xb0|manager,6,2);midiEvent(0xb0|manager,38,0);midiEvent(0xb0|manager,101,127);midiEvent(0xb0|manager,100,127);
            const auto bend=std::clamp(int(std::lround(8192+mpeMasterPitchCents_*8192/200)),0,16383);
            midiEvent(0xe0|manager,bend&127,bend>>7);
            if(mpeMasterPressure_)midiEvent(0xd0|manager,int(std::lround(*mpeMasterPressure_*127)),0);
            if(mpeMasterBrightness_)midiEvent(0xb0|manager,74,int(std::lround(*mpeMasterBrightness_*127)));
              // A dialect change may occur after user RPN/NRPN selectors.
              // Restore the selection, never replay Data Entry/increments.
              if(userSelector_.selected){const int msb=userSelector_.nrpn?userSelector_.nrpnMsb:userSelector_.rpnMsb,lsb=userSelector_.nrpn?userSelector_.nrpnLsb:userSelector_.rpnLsb;
                  if(msb>=0)midiEvent(0xb0|manager,userSelector_.nrpn?99:101,msb);
                  if(lsb>=0)midiEvent(0xb0|manager,userSelector_.nrpn?98:100,lsb);}
            mpeZoneSetupQueued_=eventCount_-before;
            mpeZoneConfigured_=true;
        }
    }
    void configureMpeChannel(int channel) {
        if(unbentKeys_)return;
        configureMpeZone();
        if(defersMpeNoteOffForPedals())return;
        midiEvent(0xb0|channel,101,0);midiEvent(0xb0|channel,100,0);
        midiEvent(0xb0|channel,6,int(mpeOutput_.bendSemitones));midiEvent(0xb0|channel,38,0);
        midiEvent(0xb0|channel,101,127);midiEvent(0xb0|channel,100,127);
        if(!sixSines121_ && !exakt140_)resetMemberExpression(channel);
    }
    void resetMemberExpression(int channel) {
        // Member channels are reused: expressions must not leak from the old note.
        midiEvent(0xd0|channel,0,0);
        midiEvent(0xb0|channel,74,64);
    }
    bool noteEvent(const Voice &v, double velocity, bool on) {
        if(midi2Notes_)return midi2Event(clapMidi2::note(v.channel,v.key,velocity,on));
        Event e{};
        if (!nativeNotes_ && (midiNotes_ || mpeNotes_)) {
            e.midi.header = {sizeof(clap_event_midi_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
            e.midi.port_index = static_cast<std::uint16_t>(notePort_);
            e.midi.data[0] = midiStatus((on ? 0x90 : 0x80) | v.channel);
            e.midi.data[1] = std::uint8_t(v.key);
            e.midi.data[2] = on ? std::uint8_t(std::clamp(std::lround(velocity * 127), 1l, 127l)) : 0;
            if(!add(e)){processingError_.store(true);return false;}return true;
        }
        if(delivered_)delivered_->changed=true;
        e.note.header = {sizeof(clap_event_note_t), 0, CLAP_CORE_EVENT_SPACE_ID,
                         std::uint16_t(on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
        e.note.note_id = v.noteId;
        e.note.port_index = notePort_;
        e.note.channel = std::int16_t(v.channel);
        e.note.key = std::int16_t(v.key);
        e.note.velocity = velocity;
        if(!add(e)){processingError_.store(true);return false;}return true;
    }
    std::optional<int> mpeMemberBend(const Voice &voice,double hz,double masterCents) const noexcept {
        if(hz>=rate_/2)return {};
        const double semitones=69+12*std::log2(hz/440)-voice.key+masterCents/100+pitchAdjustment_.keyOffset(voice.key);
        const double offset=pitchAdjustment_.offset(semitones);
        // A held MIDI note keeps its key and its last playable bend. At a
        // valid endpoint the centre compensation may run out of wheel travel.
        if(std::abs(offset)>mpeOutput_.bendSemitones+pitchAdjustment_.centreLossCents/100)return {};
        return std::clamp(int(std::lround(8192+offset*8192/mpeOutput_.bendSemitones)),0,16383);
    }
    bool tuneKey(int key,double semitones) {
        const auto pitch=mts::pitchValue(semitones);
        if(!pitch)return false;
        const auto data=mts::tune(key,*pitch);
        const MidiSysExView message{data};
        return sendMidiSysExBatch({&message,1});
    }
    static constexpr unsigned pitch79Range=48;
    bool pitchEvent(const Voice &v, double hz) {
        if(unbentKeys_)return true;
        if(pitchAdjustment_.mts)return hz<rate_/2 && tuneKey(v.key,69+12*std::log2(hz/440)+pitchAdjustment_.keyOffset(v.key));
        if(pitchAdjustment_.pitch79){
            const auto bend=clapMidi2::bend(v.channel,v.key,69+12*std::log2(hz/440)+pitchAdjustment_.keyOffset(v.key)-v.attack79/512.,pitch79Range);
            return bend && midi2Event(*bend);
        }
        if(midi2Notes_){
            const auto pitch=clapMidi2::pitchValue(69+12*std::log2(hz/440)+pitchAdjustment_.keyOffset(v.key));
            if(!pitch){processingError_.store(true);return false;}
            return midi2Event(clapMidi2::pitch(v.channel,v.key,*pitch));
        }
        if (!nativeNotes_) {
            if(usesSharedMidiPitchBend()){
                if(hz>=rate_/2)return false;
                const auto bend=midiPitch_.retune(unsigned(v.channel),v.key,69+12*std::log2(hz/440));
                if(!bend)return false;
                if(midiPitch_.needsBend(unsigned(v.channel),*bend)){
                    if(!availableEvents() || !midiEvent(0xe0|v.channel,*bend&127,*bend>>7))return false;
                    midiPitch_.setBend(unsigned(v.channel),*bend);
                }
                return true;
            }
            if(!mpeNotes_)return false;
            const bool deferred=defersMpeNoteOffForPedals();
            const auto bend=mpeMemberBend(v,hz,deferred?mpeMasterPitchCents_:0);
            if(!bend)return false;
            if(!deferred && !availableEvents()){processingError_.store(true);return false;}
            return midiEvent(0xe0|v.channel,*bend&127,*bend>>7);
        }
        Event e{};
        e.expression.header = {sizeof(clap_event_note_expression_t), 0, CLAP_CORE_EVENT_SPACE_ID,
                               CLAP_EVENT_NOTE_EXPRESSION, 0};
        e.expression.expression_id = CLAP_NOTE_EXPRESSION_TUNING;
        e.expression.note_id = v.noteId;
        e.expression.port_index = notePort_;
        e.expression.channel = std::int16_t(v.channel);
        e.expression.key = std::int16_t(v.key);
        e.expression.value = pitchAdjustment_.offset(69 + 12 * std::log2(hz / 440) - v.key + pitchAdjustment_.keyOffset(v.key));
        if(add(e))return true;
        processingError_.store(true);return false;
    }
    std::uint32_t parameterCount() const {
        const auto count=params_?params_->count(plugin_):0;
        if(count>pluginParameterCapacity)throw std::runtime_error("Plugin parameter capacity exceeded");
        return count;
    }
    clap_param_info_t parameterInfo(std::uint32_t index) const {
        clap_param_info_t info{};
        if(!params_->get_info(plugin_,index,&info))throw std::runtime_error("CLAP parameter metadata query failed");
        if(info.id==CLAP_INVALID_ID || !std::isfinite(info.min_value) || !std::isfinite(info.max_value) ||
           info.max_value<info.min_value || !std::isfinite(info.max_value-info.min_value) ||
           !std::isfinite(info.default_value) || info.default_value<info.min_value || info.default_value>info.max_value ||
           std::find(std::begin(info.name),std::end(info.name),'\0')==std::end(info.name))
            throw std::runtime_error("Invalid CLAP parameter metadata");
        return info;
    }
    void scanParameters() {
        if(currentThreadId()!=mainThread_)throw std::runtime_error("CLAP parameter metadata requires owner thread");
        const auto revision=displayParameterRevision_.fetch_add(1,std::memory_order_acq_rel)+1;
        const auto count=parameterCount();
        std::vector<OutputParameter> outputs;
        std::vector<DisplayParameter> catalog;catalog.reserve(count);
        std::vector<clap_id> ids;outputs.reserve(count);ids.reserve(count);
        for(std::uint32_t i=0;i<count;++i){
            const auto info=parameterInfo(i);ids.push_back(info.id);
            if(info.max_value==info.min_value)continue; // Constant parameters cannot be normalized.
            outputs.push_back({info,false});
            catalog.push_back({describedParameter(info),info.min_value,info.max_value});
        }
        std::sort(ids.begin(),ids.end());
        if(std::adjacent_find(ids.begin(),ids.end())!=ids.end())throw std::runtime_error("CLAP duplicate parameter ID");
        std::sort(outputs.begin(),outputs.end(),[](const auto &a,const auto &b){return a.info.id<b.info.id;});
        // Retain the prepared tables if any SDK query or allocation fails.
        outputParameters_.swap(outputs);
        latchRestoreCount_=0;
        displayCatalog_.swap(catalog);displayCatalogRevision_=revision;
    }
    // Keep the established order for existing ports. Use MIDI 2.0 by
    // default only for receivers with no other playable input.
    enum NotePortRank { NoNotes, Midi2Notes, MidiNotes, MpeNotes, NativeNotes };
    struct NotePortChoice {
        NotePortRank rank=NoNotes;
        std::int16_t port=0;
        std::uint32_t supportedDialects=0;
        clap_id id=CLAP_INVALID_ID;
        bool uniqueId=false;
        bool operator==(const NotePortChoice &) const = default;
    };
    NotePortChoice automaticNotePort_,midiMpeNotePort_;
    void selectNotePort(const NotePortChoice &choice)noexcept{
        notePort_=choice.port;
        nativeNotes_=choice.rank==NativeNotes;
        midi2Notes_=choice.rank==Midi2Notes;
        // The verified Obtuse release reads MIDI note messages on its MPE port,
        // but sends every channel's bend to the same synth-wide pitch control.
        mpeNotes_=choice.rank==MpeNotes && !globalPitchBendOnly_;
        midiNotes_=choice.rank==MidiNotes || (choice.rank==MpeNotes && globalPitchBendOnly_);
        acceptsMidiCC_=(choice.supportedDialects&(CLAP_NOTE_DIALECT_MIDI|CLAP_NOTE_DIALECT_MIDI_MPE))!=0;
        mpeZoneConfigured_=false;
    }
    static unsigned dexedMpeRange(std::span<const std::uint8_t> bytes) noexcept {
        if(bytes.empty())return 0;
        const std::string_view text(reinterpret_cast<const char *>(bytes.data()),bytes.size());
        const auto tag=text.find("<dexedState ");
        const auto end=text.find('>',tag);
        if(tag==text.npos || end==text.npos)return 0;
        const auto root=text.substr(tag,end-tag);
        if(root.find(" mpeEnabled=\"1\"")==root.npos || root.find(" monoMode=\"0\"")==root.npos)return 0;
        constexpr std::string_view field=" mpePitchBendRange=\"";
        const auto offset=root.find(field);
        if(offset==root.npos)return 0;
        const auto *last=root.data()+root.size();
        unsigned range=0;
        const auto parsed=std::from_chars(root.data()+offset+field.size(),last,range);
        return parsed.ec==std::errc{} && parsed.ptr<last && *parsed.ptr=='"' && range>=1 && range<=96?range:0;
    }
    void scanNotePorts(ClapNotePortScan *scan) {
        const auto previousAutomaticId=automaticNotePort_.uniqueId?automaticNotePort_.id:CLAP_INVALID_ID;
        const auto previousMpeId=midiMpeNotePort_.uniqueId?midiMpeNotePort_.id:CLAP_INVALID_ID;
        automaticNotePort_={};midiMpeNotePort_={};
        NotePortChoice manualMidiPort;
        auto *ports = static_cast<const clap_plugin_note_ports_t *>(
            plugin_->get_extension(plugin_, CLAP_EXT_NOTE_PORTS));
        if(scan){
            scan->hasNotePorts=ports!=nullptr;
            scan->inputs.clear();
            scan->selectedInput.reset();
        }
        if (ports) {
            const auto count=ports->count(plugin_,true);
            if(count>32768)throw std::runtime_error("CLAP exceeds note port index range");
            NotePortChoice previousAutomatic,previousMpe,previousManualMidi;
            std::vector<clap_id> ids;
            ids.reserve(count);
            if(scan)scan->inputs.reserve(count);
            for(std::uint32_t index=0;index<count;++index){
                clap_note_port_info_t info{};
                if(!ports->get(plugin_,index,true,&info))throw std::runtime_error("CLAP note port query failed");
                if(scan){
                    const auto end=std::find(std::begin(info.name),std::end(info.name),'\0');
                    scan->inputs.push_back({index,info.id,std::string(info.name,end),
                                            info.supported_dialects,info.preferred_dialect});
                }
                ids.push_back(info.id);
                const bool preferredMpe=!globalPitchBendOnly_ &&
                    info.preferred_dialect==CLAP_NOTE_DIALECT_MIDI_MPE &&
                    (info.supported_dialects&CLAP_NOTE_DIALECT_MIDI_MPE);
                const auto dialects=info.supported_dialects;
                auto rank=(dialects&CLAP_NOTE_DIALECT_MIDI2)?Midi2Notes:NoNotes;
                if(pitchAdjustment_.mts)rank=(dialects&CLAP_NOTE_DIALECT_MIDI)?MidiNotes:NoNotes;
                else if(!pitchAdjustment_.clapMidi2){
                    if(preferredMpe)rank=MpeNotes;
                    else if(dialects&CLAP_NOTE_DIALECT_CLAP)rank=NativeNotes;
                    else if(dialects&CLAP_NOTE_DIALECT_MIDI_MPE)rank=MpeNotes;
                    else if(dialects&CLAP_NOTE_DIALECT_MIDI)rank=MidiNotes;
                }
                const auto port=static_cast<std::int16_t>(index);
                const NotePortChoice candidate{rank,port,info.supported_dialects,info.id};
                if(rank>automaticNotePort_.rank)automaticNotePort_=candidate;
                if(info.id==previousAutomaticId)previousAutomatic=candidate;
                auto midiCandidate=candidate;midiCandidate.rank=MpeNotes;
                if(info.supported_dialects&CLAP_NOTE_DIALECT_MIDI_MPE){
                    if(!midiMpeNotePort_.rank)midiMpeNotePort_=midiCandidate;
                    if(info.id==previousMpeId)previousMpe=midiCandidate;
                }
                if(info.supported_dialects&CLAP_NOTE_DIALECT_MIDI){
                    if(!manualMidiPort.rank)manualMidiPort=midiCandidate;
                    if(info.id==previousMpeId)previousManualMidi=midiCandidate;
                }
            }
            // A stable ID breaks ties after a rescan, unless the plugin uses it
            // for more than one input. New receivers still take the first match.
            const auto unique=[&](clap_id id){return id!=CLAP_INVALID_ID && std::count(ids.begin(),ids.end(),id)==1;};
            if(previousAutomatic.rank && previousAutomatic.rank==automaticNotePort_.rank && unique(previousAutomaticId))
                automaticNotePort_=previousAutomatic;
            if(unique(previousMpeId)){
                if(previousMpe.rank)midiMpeNotePort_=previousMpe;
                if(previousManualMidi.rank)manualMidiPort=previousManualMidi;
            }
            automaticNotePort_.uniqueId=unique(automaticNotePort_.id);
            midiMpeNotePort_.uniqueId=unique(midiMpeNotePort_.id);
            manualMidiPort.uniqueId=unique(manualMidiPort.id);
        }
        // Some instruments accept MIDI-MPE only after enabling it in their
        // editor. Use raw MIDI for that explicit override, after declared MPE.
        if(pitchAdjustment_.mts && automaticNotePort_.rank!=MidiNotes)
            throw std::runtime_error("CLAP MIDI input unavailable for MTS");
        if(pitchAdjustment_.clapMidi2 && automaticNotePort_.rank!=Midi2Notes)
            throw std::runtime_error("CLAP MIDI 2.0 input unavailable");
        if(!midiMpeNotePort_.rank)midiMpeNotePort_=manualMidiPort;
        if(mpeOutput_.useMidiMpe && (!midiMpeNotePort_.rank || (dexed101_ && mpeOutput_.bendSemitones!=dexedMpeRange_)))
            throw std::runtime_error("CLAP no longer supports the selected MIDI-MPE output configuration");
        const auto &selected=mpeOutput_.useMidiMpe?midiMpeNotePort_:automaticNotePort_;
        selectNotePort(selected);
        if(scan && selected.rank){
            const std::uint32_t dialect=selected.rank==NativeNotes?CLAP_NOTE_DIALECT_CLAP:
                selected.rank==MpeNotes?CLAP_NOTE_DIALECT_MIDI_MPE:
                selected.rank==Midi2Notes?CLAP_NOTE_DIALECT_MIDI2:CLAP_NOTE_DIALECT_MIDI;
            scan->selectedInput=ClapNotePortScan::SelectedInput{std::uint32_t(selected.port),selected.id,dialect};
        }
    }
    const clap_plugin_audio_ports_config_t *scanAudioConfigurations() {
        audioConfigurations_.clear();
        const auto *extension=static_cast<const clap_plugin_audio_ports_config_t *>(
            plugin_->get_extension(plugin_,CLAP_EXT_AUDIO_PORTS_CONFIG));
        if(!extension || !extension->count || !extension->get || !extension->select)return nullptr;
        const auto count=std::min<std::uint32_t>(extension->count(plugin_),pluginAudioConfigurationCapacity);
        for(std::uint32_t i=0;i<count;++i){
            clap_audio_ports_config_t config{};
            if(!extension->get(plugin_,i,&config) || config.id==CLAP_INVALID_ID ||
               !config.output_port_count || config.output_port_count>32 || config.input_port_count>32)continue;
            if(std::any_of(audioConfigurations_.begin(),audioConfigurations_.end(),[&](const auto &other){return other.id==config.id;}))
                throw std::runtime_error("Duplicate CLAP audio layout ID");
            const auto end=std::find(std::begin(config.name),std::end(config.name),'\0');
            if(end==std::begin(config.name) || end==std::end(config.name))continue;
            audioConfigurations_.push_back({config.id,std::string(std::begin(config.name),end),
                                            config.input_port_count,config.output_port_count});
        }
        return extension;
    }
    void audioPorts(bool input) {
        auto &configuration = input ? inputPortConfiguration_ : outputPortConfiguration_;
        configuration.clear();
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
                configuration.push_back({info.flags, info.in_place_pair, info.port_type ? info.port_type : ""});
            }
            auto &buffer = buffers[i];
            buffer.channel_count = info.channel_count;
            buffer.data32 = pointers_.data() + offset;
            for (std::uint32_t ch = 0; ch < info.channel_count; ++ch)
                pointers_[offset + ch] = audio_[offset + ch].data();
            offset += info.channel_count;
        }
    }
    bool registerTimer(std::uint32_t milliseconds,clap_id *assigned) noexcept {
        if(currentThreadId()!=mainThread_ || !milliseconds || !assigned || nextTimerId_==CLAP_INVALID_ID)
            return false;
        const auto available=std::find_if(timers_.begin(),timers_.end(),
                                          [](const Timer &timer){return timer.id==CLAP_INVALID_ID;});
        if(available==timers_.end())return false;
        const auto period=std::chrono::milliseconds(std::max(milliseconds,16u));
        *available={nextTimerId_++,period,TimerClock::now()+period};
        *assigned=available->id;
        ++registeredTimers_;
        return true;
    }
    bool unregisterTimer(clap_id id) noexcept {
        if(currentThreadId()!=mainThread_ || id==CLAP_INVALID_ID)return false;
        const auto timer=std::find_if(timers_.begin(),timers_.end(),
                                     [id](const Timer &candidate){return candidate.id==id;});
        if(timer==timers_.end())return false;
        *timer={};
        --registeredTimers_;
        return true;
    }
    void tickTimers() {
        if(!registeredTimers_ || !timerSupport_ || !timerSupport_->on_timer ||
           currentThreadId()!=mainThread_)return;
        const auto now=TimerClock::now();
        for(auto &timer:timers_){
            if(timer.id==CLAP_INVALID_ID || timer.next>now)continue;
            const auto id=timer.id;
            // Skip elapsed periods and advance before calling into the plugin,
            // which may unregister this timer or start a new one.
            timer.next+=((now-timer.next)/timer.period+1)*timer.period;
            timerSupport_->on_timer(plugin_,id);
        }
    }
    void scanStoppedLayout(ClapNotePortScan *scan) {
        inputSources_.fill(nullptr);
        inputs_.clear();
        outputs_.clear();
        inputInfo_.clear();
        outputInfo_.clear();
        audioPorts(true);
        audioPorts(false);
        scanNotePorts(scan);
        scanParameters();
    }
    bool activateWithLayout(ClapNotePortScan *scan=nullptr) {
        for(int attempt=0;attempt<2;++attempt){
            scanStoppedLayout(scan);
            activationRescan_=false;
            activating_=true;
            const bool active=plugin_->activate(plugin_,rate_,1,256);
            activating_=false;
            if(!active)return false;
            activated_=true;
            if(!activationRescan_){
                if (outputs_.empty() && !automaticNotePort_.rank) {
                    const auto *ports = static_cast<const clap_plugin_note_ports_t *>(
                        plugin_->get_extension(plugin_, CLAP_EXT_NOTE_PORTS));
                    if (!ports || !ports->count || ports->count(plugin_, false) == 0)
                        throw std::runtime_error("CLAP has no audio output or note ports");
                }
                return true;
            }
            // A late structural scan must still run while deactivated, before audio starts.
            activated_=false;
            plugin_->deactivate(plugin_);
        }
        throw std::runtime_error("CLAP changed its layout repeatedly during activation");
    }
    void cleanup() {
        if (plugin_) {
            destroyGui();
            if (processing_) {
                AudioThreadScope scope(this);
                plugin_->stop_processing(plugin_);
            }
            if (activated_)
                plugin_->deactivate(plugin_);
            plugin_->destroy(plugin_);
            plugin_ = nullptr;
        }
        module_.reset();
    }

  public:
    ClapInstrument(const std::filesystem::path &path, double sr, int index,ClapNotePortScan *scan=nullptr)
        : module_(path), rate_(sr) {
#ifdef _WIN32
        editor_.setIconModule(path);
#endif
        try {
            const auto *factory = module_.factory();
            if (!factory || index < 0 || std::uint32_t(index) >= factory->get_plugin_count(factory))
                throw std::runtime_error("CLAP descriptor unavailable");
            const auto *desc = factory->get_plugin_descriptor(factory, index);
            if(!desc || !desc->id)throw std::runtime_error("CLAP descriptor unavailable");
            const std::string_view pluginId=desc->id;
            surgeInitRescan_=pluginId=="org.surge-synth-team.surge-xt" && desc->version &&
                             std::string_view(desc->version)=="1.3.4";
            // This version accepts CLAP tuning events, but the last event
            // retunes the whole oscillator bank even across MIDI channels.
            sharedTuning_=pluginId=="com.chiptunesynth.osc" && desc->version &&
                          std::string_view(desc->version)=="0.2.0";
            if(scan){
                scan->descriptorId=pluginId;
                scan->descriptorVersion=desc->version?desc->version:"";
            }
            stopTransportOnProgramRetirement_=pluginId=="io.github.cadeli.ordrumbox";
            // Six Sines 1.2.1 applies member bends only to voices that already exist.
            sixSines121_=desc->version && std::string_view(desc->version)=="1.2.0.18ecb36" &&
                (pluginId=="org.baconpaul.six-sines" || pluginId=="org.baconpaul.six-sines.seven-outs");
            // Exakt 1.4.0 handles member pitch only after it has a voice.
            exakt140_=pluginId=="com.Sonicbits.Exakt" && desc->version &&
                std::string_view(desc->version)=="v1.4.0";
            // dsuite v0.1.3 reports dsynth 0.1.0 in its CLAP descriptor.
            // Sustain keeps each release sensitive to its member channel.
            dsynth010_=pluginId=="com.dustify.dsynth" && desc->version &&
                std::string_view(desc->version)=="0.1.0";
            // Polyphone retains key state per MIDI member under sustain.
            polyphone273_=pluginId=="io.polyphone.plugin" && desc->version &&
                std::string_view(desc->version)=="2.7.3";
#ifdef _WIN32
            if(desc->name && editor_.setPluginTitle(desc->name))pluginTitle_=desc->name;
            globalPitchBendOnly_=(!desc->version || !*desc->version) && isObtuseGlobalBendV011(path,pluginId);
            dexed101_=desc->name && desc->vendor && desc->version &&
                std::string_view(desc->id)=="com.digital-suburban.dexed" &&
                std::string_view(desc->name)=="Dexed" &&
                std::string_view(desc->vendor)=="Digital Suburban" &&
                std::string_view(desc->version)=="1.0.1";
#endif
            host_.clap_version = CLAP_VERSION;
            host_.host_data = this;
            host_.name = "Centweave";
            host_.vendor = "BingAlpha";
            host_.url = "https://github.com";
            host_.version = "0.4.0";
            host_.get_extension = [](const clap_host_t *, const char *id) -> const void * {
                static const clap_host_tail_t tail{[](const clap_host_t *h) {
                    static_cast<ClapInstrument *>(h->host_data)->tailChanged_.store(true,std::memory_order_release);
                }};
                if(std::strcmp(id,CLAP_EXT_TAIL)==0)return &tail;
                static const clap_host_latency_t latency{[](const clap_host_t *h) {
                    auto *self = static_cast<ClapInstrument *>(h->host_data);
                    if(self->activated_){
                        if(currentThreadId()==self->mainThread_ &&
                           (self->dexedRestoreFeedbackPending_.load(std::memory_order_acquire) ||
                            self->hasDexedDumpFeedback()) && self->activatedLatency()==self->latencyFrames())
                            return;
                        if(self->dexed101_)self->latencyRefresh_.store(true);
                        else self->metadataReactivation_.store(true);
                        self->restart_.store(true);
                    }
                }};
                static const clap_host_thread_check_t threads{
                    [](const clap_host_t *h) {return currentThreadId() == static_cast<ClapInstrument *>(h->host_data)->mainThread_;},
                    [](const clap_host_t *h) {return audioThreadOwner_ == static_cast<ClapInstrument *>(h->host_data);}
                };
                static const clap_host_params_t hostParams{
                    [](const clap_host_t *h, clap_param_rescan_flags flags) {
                        auto &self=*static_cast<ClapInstrument *>(h->host_data);
                        constexpr auto presentation=CLAP_PARAM_RESCAN_TEXT|CLAP_PARAM_RESCAN_INFO;
                        if(flags & presentation)self.presentationChanged_.store(true,std::memory_order_release);
                        if(flags & (CLAP_PARAM_RESCAN_INFO|CLAP_PARAM_RESCAN_ALL))
                            self.displayParameterRevision_.fetch_add(1,std::memory_order_release);
                        // Dexed repeats its native restore's values and presentation
                        // notification on the Windows message loop after activation.
                        // The restored values already belong to this instance.
                        if(self.activated_ && currentThreadId()==self.mainThread_ &&
                           self.dexedRestoreFeedbackPending_.load(std::memory_order_acquire) &&
                           (flags&CLAP_PARAM_RESCAN_VALUES) &&
                           !(flags&~(CLAP_PARAM_RESCAN_VALUES|presentation))){
                            if(flags&CLAP_PARAM_RESCAN_INFO)
                                self.dexedRestoreFeedbackPending_.store(false,std::memory_order_release);
                            return;
                        }
                        // A private Dexed receiver already owns the voice dump
                        // event in its history. These nonstructural notifications
                        // describe that event; they do not invalidate the replay.
                        if(self.activated_ && currentThreadId()==self.mainThread_ &&
                           self.hasDexedDumpFeedback() &&
                           (flags&CLAP_PARAM_RESCAN_VALUES) &&
                           !(flags&~(CLAP_PARAM_RESCAN_VALUES|presentation))){
                            if(flags&CLAP_PARAM_RESCAN_INFO)self.dexedDumpFeedbackUntil_.store(0,std::memory_order_release);
                            self.stateDirty_.store(true,std::memory_order_release);
                            return;
                        }
                        // INFO changes names/module/hidden/periodic only. The UI
                        // queries those live; audio-owned ranges/cookies and
                        // automation capabilities remain immutable. VALUES may
                        // represent an opaque preset, so retains the history barrier.
                        if(self.activating_ && (flags&CLAP_PARAM_RESCAN_ALL))self.activationRescan_=true;
                        if(self.activated_ && (flags & ~presentation)){
                            // Only within the silent preparation below. Never
                            // discard a live preset, latency or layout change.
                            if(flags==(CLAP_PARAM_RESCAN_VALUES|presentation) &&
                               self.settlingParameters_.load(std::memory_order_acquire))return;
                            // A values rescan can represent a preset change,
                            // even when it does not alter the port metadata.
                            self.allowDeferredRestart_.store(false,std::memory_order_release);
                            if(flags & ~(CLAP_PARAM_RESCAN_VALUES|presentation))self.metadataReactivation_.store(true);
                            self.restart_.store(true);
                        }
                    },
                    [](const clap_host_t *h, clap_id, clap_param_clear_flags) {auto &self=*static_cast<ClapInstrument *>(h->host_data);if(self.activated_){self.metadataReactivation_.store(true);self.restart_.store(true);}},
                    [](const clap_host_t *h) {static_cast<ClapInstrument *>(h->host_data)->flushRequested_.store(true);}
                };
                static const clap_host_audio_ports_t hostAudioPorts{
                    [](const clap_host_t *, std::uint32_t flag) {
                        constexpr std::uint32_t supported=CLAP_AUDIO_PORTS_RESCAN_NAMES|CLAP_AUDIO_PORTS_RESCAN_FLAGS|CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT|CLAP_AUDIO_PORTS_RESCAN_PORT_TYPE|CLAP_AUDIO_PORTS_RESCAN_IN_PLACE_PAIR|CLAP_AUDIO_PORTS_RESCAN_LIST;
                        return flag!=0 && (flag & ~supported)==0;
                    },
                    [](const clap_host_t *h, std::uint32_t flags) {
                        // Never resize buffers in a plugin callback. Re-query only after deactivation.
                        auto &self=*static_cast<ClapInstrument *>(h->host_data);
                        if(self.activating_ && (flags&~CLAP_AUDIO_PORTS_RESCAN_NAMES))
                            self.activationRescan_=true;
                        if(flags==CLAP_AUDIO_PORTS_RESCAN_NAMES && self.activated_)
                            self.portNamesPending_.store(true,std::memory_order_release);
                        else if(flags && self.activated_){self.metadataReactivation_.store(true);self.restart_.store(true);}
                    }
                };
                if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &hostAudioPorts;
                static const clap_host_note_ports_t hostNotePorts{
                    [](const clap_host_t *) -> std::uint32_t {return CLAP_NOTE_DIALECT_CLAP|CLAP_NOTE_DIALECT_MIDI|CLAP_NOTE_DIALECT_MIDI_MPE|CLAP_NOTE_DIALECT_MIDI2;},
                    [](const clap_host_t *h,std::uint32_t flags){
                        auto &self=*static_cast<ClapInstrument *>(h->host_data);
                        if(flags&CLAP_NOTE_PORTS_RESCAN_ALL){
                            if(self.activating_)self.activationRescan_=true;
                            if(self.activated_){self.metadataReactivation_.store(true);self.restart_.store(true);}
                        }
                        // Names are not used in the current single-port instrument interface.
                    }
                };
                if(std::strcmp(id,CLAP_EXT_NOTE_PORTS)==0)return &hostNotePorts;
                static const clap_host_gui_t hostGui{
                    [](const clap_host_t *h){auto &self=*static_cast<ClapInstrument *>(h->host_data);self.queueGuiRequest(self.guiHints_,1,self.guiGeneration_.load(std::memory_order_acquire));},
                    [](const clap_host_t *h,std::uint32_t width,std::uint32_t height){
                        auto &self=*static_cast<ClapInstrument *>(h->host_data);if(!width || !height || width>16384 || height>16384)return false;
                        const auto generation=self.guiGeneration_.load(std::memory_order_acquire);if(!(generation&1))return false;
                        int currentWidth = 0, currentHeight = 0;
                        if (currentThreadId() == self.mainThread_ && self.guiCreated_ && !self.guiFloating_ &&
                            !self.guiSizing_ && self.editor_.clientSize(currentWidth, currentHeight)) {
                            // This synchronous request supersedes sizes already
                            // acknowledged on a background thread. Clear before
                            // resizing so requests arriving during the call survive.
                            const auto previous=self.guiResize_.exchange(0,std::memory_order_acq_rel);
                            const bool accepted=self.editor_.resizeClient(width,height);
                            if(!accepted && self.currentGuiRequest(previous)){
                                std::uint64_t empty=0;self.guiResize_.compare_exchange_strong(empty,previous,std::memory_order_acq_rel,std::memory_order_acquire);
                            }
                            return accepted;
                        }
                        return self.queueGuiRequest(self.guiResize_,(width<<16)|height,generation);
                    },
                    [](const clap_host_t *h){auto &self=*static_cast<ClapInstrument *>(h->host_data);return self.queueGuiRequest(self.guiVisibility_,ShowGui,self.guiGeneration_.load(std::memory_order_acquire));},
                    [](const clap_host_t *h){auto &self=*static_cast<ClapInstrument *>(h->host_data);return self.queueGuiRequest(self.guiVisibility_,HideGui,self.guiGeneration_.load(std::memory_order_acquire));},
                    [](const clap_host_t *h,bool destroyed){auto &self=*static_cast<ClapInstrument *>(h->host_data);const auto generation=self.guiGeneration_.load(std::memory_order_acquire);if(destroyed)self.queueGuiRequest(self.guiDestroyed_,1,generation);self.queueGuiRequest(self.guiVisibility_,ClosedGui,generation);}
                };
                if(std::strcmp(id,CLAP_EXT_GUI)==0)return &hostGui;
                static const clap_host_state_t hostState{[](const clap_host_t *h) {
                    static_cast<ClapInstrument *>(h->host_data)->stateDirty_.store(true);
                }};
                if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &hostState;
                static const clap_host_timer_support_t hostTimers{
                    [](const clap_host_t *h,std::uint32_t period,clap_id *timer){
                        return static_cast<ClapInstrument *>(h->host_data)->registerTimer(period,timer);
                    },
                    [](const clap_host_t *h,clap_id timer){
                        return static_cast<ClapInstrument *>(h->host_data)->unregisterTimer(timer);
                    }
                };
                if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) return &hostTimers;
                if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &hostParams;
                if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &threads;
                return std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &latency : nullptr;
            };
            host_.request_restart = [](const clap_host_t *h) {
                auto &self=*static_cast<ClapInstrument *>(h->host_data);
                // CLAP allows request_restart to be deferred while the old
                // activation is still usable. Active rescans and latency
                // changes use their separate, immediate suspension latch.
                if(self.allowDeferredRestart_.load(std::memory_order_acquire))
                    self.deferredRestart_.store(true,std::memory_order_release);
                else self.metadataReactivation_.store(true,std::memory_order_release);
                self.restart_.store(true,std::memory_order_release);
            };
            host_.request_process = [](const clap_host_t *) {};
            host_.request_callback = [](const clap_host_t *h) {
                static_cast<ClapInstrument *>(h->host_data)->callback_ = true;
            };
            plugin_ = factory->create_plugin(factory, &host_, desc->id);
            if (!plugin_ || !plugin_->init(plugin_))
                throw std::runtime_error("CLAP plugin initialization failed");
            tail_=static_cast<const clap_plugin_tail_t *>(plugin_->get_extension(plugin_,CLAP_EXT_TAIL));
            timerSupport_=static_cast<const clap_plugin_timer_support_t *>(
                plugin_->get_extension(plugin_,CLAP_EXT_TIMER_SUPPORT));
            scanAudioConfigurations();
            params_ = static_cast<const clap_plugin_params_t *>(
                plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
            // request_flush may arrive during init, before the extension is known.
            flushSupported_.store(params_ && params_->flush,std::memory_order_release);
            state_ = static_cast<const clap_plugin_state_t *>(
                plugin_->get_extension(plugin_, CLAP_EXT_STATE));
            gui_ = static_cast<const clap_plugin_gui_t *>(
                plugin_->get_extension(plugin_, CLAP_EXT_GUI));
            if (!activateWithLayout(scan))
                throw std::runtime_error("CLAP activation failed");
            publishActivatedLatency();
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
            if(surgeInitRescan_ && nativeNotes_)delivered_=std::make_unique<DeliveredNotes>();
            settleInitialParameters();
        } catch (...) {
            cleanup();
            throw;
        }
    }
    void preparePitchParts(const std::filesystem::path &path,double rate,int index) {
        if(sharedTuning_ && nativeNotes_ && outputs_.size()==1 && inputs_.empty())
            parts_.prepare([&]{return std::make_unique<ClapInstrument>(path,rate,index);});
    }
    ~ClapInstrument() override {
        cleanup();
    }
    // 1.3.4 publishes its initial patch values from process() after about
    // 3072 frames. Finish that notification before publishing the receiver.
    // Verify the values on the stopped owner; do not special-case real edits.
    void settleInitialParameters(){
        if(!surgeInitRescan_ || guiCreated_ || processing_ || metadataSuspended() || restart_)return;
        const auto before=parameters();
        const auto started=renderStarted_;
        std::array<float,512> discard{};
        settlingParameters_.store(true,std::memory_order_release);
        for(int i=0;i<32 && !restart_ && !processingError_;++i)render(discard.data(),256);
        settlingParameters_.store(false,std::memory_order_release);
        stopProcessing();
        renderStarted_=started;
        if(processingError_ || restart_)throw std::runtime_error("CLAP changed during initial processing");
        const auto after=parameters();
        if(before.size()!=after.size() || !std::equal(before.begin(),before.end(),after.begin(),[](auto &a,auto &b){
               return a.id==b.id && (a.readOnly || std::abs(a.value-b.value)<=1.e-6);
           }))throw std::runtime_error("CLAP patch values changed during initial processing");
    }
    void stopProcessing() override {
        for(auto &part:parts_)part->stopProcessing();
        if(processing_){
            AudioThreadScope scope(this);
            plugin_->stop_processing(plugin_);
            processing_=false;
        }
    }
    void setPlaybackPreparation(bool enabled,std::stop_token,bool) override {
        playbackPreparing_=enabled;
        // Seek can replay seconds of history before the native owner gets
        // its first message. Start the remaining window at audio handoff.
        if(!enabled && dexedRestoreFeedbackPending_.load(std::memory_order_acquire))
            dexedRestoreFeedbackEndFrame_=steady_+std::int64_t(std::ceil(rate_*.050));
    }
    void setOfflineRender(bool offline) override {
        for(auto &part:parts_)part->setOfflineRender(offline);
        auto *render = static_cast<const clap_plugin_render_t *>(plugin_->get_extension(plugin_, CLAP_EXT_RENDER));
        if (!render) {offlineRender_=offline;return;}
        if (offline == offlineRender_) return;
        if (currentThreadId()!=mainThread_ || processing_ || !activated_ || metadataSuspended())
            throw std::runtime_error("CLAP render mode change requires a stable stopped plugin");
        if (offline && render->has_hard_realtime_requirement(plugin_))
            throw std::runtime_error("CLAP plugin requires realtime processing; offline export unavailable");
        // Some CLAP implementations read the requested mode during activate.
        // Apply it while inactive so offline rendering is reliable from block one.
        stateRestoreFault_=true;
        activated_=false;
        plugin_->deactivate(plugin_);
        if (!render->set(plugin_, offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME))
            throw std::runtime_error("CLAP plugin rejected render mode");
        if (!activateWithLayout())
            throw std::runtime_error("CLAP render mode activation failed");
        publishActivatedLatency();
        if (takeRestartRequest())
            throw std::runtime_error("CLAP render mode change requested another restart");
        offlineRender_=offline;
        stateRestoreFault_=false;
    }
    std::atomic<bool> processingError_{false};
    bool takeProcessingError() override {return processingError_.exchange(false);}
    bool takeStateDirty() override {return stateDirty_.exchange(false);}
    bool requiresIdleEventProcessing() const noexcept override {
        return flushRequested_.load(std::memory_order_acquire) && flushSupported_.load(std::memory_order_acquire);
    }
    bool resetStoppedInsert() noexcept {
        // Do not call silence(): pending editor events and the restored value
        // of a lane removed at the end of playback belong to the next block.
        if(!renderStarted_ || !inputBusCount())return false;
        stateResetPending_=true;
        return true;
    }
    void allowDeferredRestart() noexcept {allowDeferredRestart_.store(true,std::memory_order_release);}
    bool canRenderDeferredRestart() const noexcept {
        return deferredRestart_.load(std::memory_order_acquire) &&
               allowDeferredRestart_.load(std::memory_order_acquire) && !metadataSuspended();
    }
    void deactivateForRestartCapture() {
        if(!activated_ || (!metadataReactivation_.load(std::memory_order_acquire) &&
                           !deferredRestart_.load(std::memory_order_acquire)))return;
        if(currentThreadId()!=mainThread_)
            throw std::runtime_error("CLAP restart capture requires the owner thread");
        stopProcessing(); // Headless owners may not have an audio stop callback.
        allowDeferredRestart_.store(false,std::memory_order_release);
        deferredRestart_.store(false,std::memory_order_release);
        // A plugin may commit pending ports and preset only on deactivation.
        // Keep old route metadata for the engine to reconcile.
        activated_=false;
        plugin_->deactivate(plugin_);
    }
    bool takeRestartRequest() override {return restart_.exchange(false);}
    bool processingSuspendedForRestart() const noexcept override {return metadataSuspended();}
    bool takeParameterPresentationChange() override {return presentationChanged_.exchange(false,std::memory_order_acq_rel);}
    bool takeAudioPortNameChange() override {
        return portNamesChanged_.exchange(false,std::memory_order_acq_rel);
    }
    bool refreshStoppedMetadata(bool keepPorts) override {
        if(keepPorts)return false;
        if(currentThreadId()!=mainThread_ || !activated_ || stateRestoreFault_ || processing_ || logicalVoices() || eventCount_ || automationCount_ || paramRead_.load()!=paramWrite_.load())return false;
        if(deferredRestart_.exchange(false,std::memory_order_acq_rel)){
            allowDeferredRestart_.store(false,std::memory_order_release);
            metadataReactivation_.store(true,std::memory_order_release);
        }
        // CLAP reports latency changes on the main thread. A stopped
        // receiver can confirm a redundant notification without resetting DSP.
        // Keep structural requests and actual latency changes on the original
        // reactivation path.
        if(latencyRefresh_.exchange(false,std::memory_order_acq_rel) && activatedLatency()!=latencyFrames())
            metadataReactivation_.store(true,std::memory_order_release);
        if(metadataReactivation_.load()){
            // A new instance can settle before any audio or input history
            // exists. Later reactivation is restricted to private receivers.
            if((renderStarted_ && !projectMidiSource_) || guiCreated_)return false;
            const auto oldAutomaticNotePort=automaticNotePort_,oldMidiMpeNotePort=midiMpeNotePort_;
            const auto oldInputs=inputInfo_,oldOutputs=outputInfo_;
            const auto oldInputConfiguration=inputPortConfiguration_,oldOutputConfiguration=outputPortConfiguration_;
            const auto oldLatency=latencyFrames();
            stateRestoreFault_=true;activated_=false;plugin_->deactivate(plugin_);
            metadataReactivation_.store(false);restart_.store(false);
            if(!activateWithLayout())return false;
            const bool noteInputChanged=oldAutomaticNotePort!=automaticNotePort_ || oldMidiMpeNotePort!=midiMpeNotePort_;
            const auto same=[](const auto &a,const auto &b){return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),[](const auto &x,const auto &y){return x.id==y.id && x.channels==y.channels && x.main==y.main && x.stableId==y.stableId;});};
            if(!same(oldInputs,inputInfo_) || !same(oldOutputs,outputInfo_) ||
               oldInputConfiguration!=inputPortConfiguration_ || oldOutputConfiguration!=outputPortConfiguration_)return false;
            const auto latency=activatedLatency();
            if((renderStarted_ && !noteInputChanged && latency==oldLatency) ||
               restart_.load(std::memory_order_acquire) || metadataSuspended())return false;
            preparedLatency_.store(latency,std::memory_order_release);
            dexedPhase_=0;dexedTimelineAligned_=false;
            stateRestoreFault_=false;
        }
        restart_.store(false,std::memory_order_release);scanParameters();
        return !restart_.load(std::memory_order_acquire) && !metadataSuspended();
    }
    MidiCCCapabilities midiCCCapabilities() const override {
        MidiCCCapabilities result;
        if(acceptsMidiCC_)for(auto &channel:result.channels)channel.fill(UINT64_MAX);
        else if(midi2Notes_){
            for(unsigned channel=0;channel<result.channels.size();++channel)
                for(unsigned cc=0;cc<128;++cc)
                    if(clapMidi2::supportsControl(cc))result.enable(channel,cc);
        }
        else if(nativeNotes_)for(unsigned channel=0;channel<result.channels.size();++channel){
            result.enable(channel,120);
            result.enable(channel,123);
        }
        return result;
    }
    bool midiSysExTransportSupported() const override {return activated_ && acceptsMidiCC_;}
    bool sendMidiSysExBatch(std::span<const MidiSysExView> batch) override {
        if(batch.empty())return true;
        if(!midiSysExTransportSupported() || batch.size()>availableEvents() || !sysex_.canAppend(batch))return false;
        for(const auto &m:batch){
            const auto bytes=sysex_.appendValidated(m);Event event{};
            if(dexed101_ && projectMidiSource_ && (bytes.size()==163 || bytes.size()==4104) &&
               bytes[1]==0x43 && bytes[2]<0x10){
                const bool singleVoice=bytes.size()==163 && bytes[3]==0 && bytes[4]==1 && bytes[5]==27;
                const bool cartridge=bytes.size()==4104 && bytes[3]==9 && bytes[4]==0x20 && bytes[5]==0;
                if(singleVoice || cartridge){
                    // Voice data and checksum must sum to zero mod 128.
                    unsigned sum=0;
                    for(auto at=bytes.begin()+6;at!=bytes.end()-1;++at)sum+=*at;
                    dexedDumpQueued_|=(sum&0x7f)==0;
                }
            }
            event.sysex.header={sizeof(clap_event_midi_sysex_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI_SYSEX,0};
            event.sysex.port_index=std::uint16_t(notePort_);event.sysex.buffer=bytes.data();event.sysex.size=std::uint32_t(bytes.size());
            add(event);
        }
        return true;
    }
    MidiProgramCapabilities midiProgramCapabilities() const override {
        MidiProgramCapabilities result;
        if(acceptsMidiCC_ || midi2Notes_){
            result.counts.fill(128);
            result.stopTransportOnRetirement=stopTransportOnProgramRetirement_;
            // This Dexed build ignores Program Change briefly after restoring
            // native state. Only the non-realtime preparation owner waits.
            if(dexed101_ && nativeStateRestored_)result.restoreSettleMs=2100;
        }
        return result;
    }
    bool configureProjectMidiSource(unsigned channel,bool allDialects=false) override {
        if(channel>15 || eventCount_ || logicalVoices())return false;
        projectMidiSource_=channel;privateAllDialects_=allDialects;return true;
    }
    std::optional<MpeOutputConfig> mpeOutputConfiguration() const override {return mpeOutput_;}
    bool configureMpeOutput(MpeOutputConfig config) override {
        if(currentThreadId()!=mainThread_ || stateRestoreFault_ || !config.valid() || logicalVoices() || eventCount_ || automationCount_)return false;
        if(config.useMidiMpe && (pitchAdjustment_.clapMidi2 || pitchAdjustment_.mts || !midiMpeNotePort_.rank ||
           (dexed101_ && config.bendSemitones!=dexedMpeRange_)))return false;
        if(config!=mpeOutput_){
            if(processing_)return false;
            silence();mpeOutput_=config;userSelector_={};
            selectNotePort(config.useMidiMpe?midiMpeNotePort_:automaticNotePort_);
        }
        return true;
    }
    bool sendMidiProgramBatch(std::span<const MidiProgramMessage> messages) override {
        if(messages.empty())return true;
        if((!acceptsMidiCC_ && !midi2Notes_) || messages.size()>maxMidiCCBatch)return false;
        for(const auto &message:messages)if(!message.valid())return false;
        const bool scoped=projectMidiSource_ && (privateAllDialects_ || (mpeNotes_ && !nativeNotes_));
        const auto forwarded=std::size_t(std::count_if(messages.begin(),messages.end(),[&](const auto &m){return !scoped || m.channel==*projectMidiSource_;}));
        if(forwarded>availableEvents())return false;
        if(forwarded && needsMpeZoneSetup())configureMpeZone();
        for(const auto &message:messages)if(!scoped || message.channel==*projectMidiSource_){
            const auto channel=scoped?(mpeNotes_ && !nativeNotes_?mpeOutput_.manager():0):message.channel;
            if(midi2Notes_)midi2Event(clapMidi2::program(channel,message.program));
            else midiEvent(0xc0|int(channel),int(message.program),0);
        }
        return true;
    }
    bool sendMidiCC(MidiCCMessage message) override {return sendMidiCCBatch({&message,1});}
    bool sendDexedMpeControls(std::span<const MidiCCMessage> messages) {
        auto next=deferredPedals_;
        auto selector=userSelector_;
        unsigned active=0;
        for(const auto &voice:voices_)if(voice.id)active|=1u<<voice.channel;
        const auto manager=mpeOutput_.manager();
        std::array<MpeDeferredPedals::Control,maxMidiCCBatch> steps{};
        std::size_t needed=0;
        for(std::size_t i=0;i<messages.size();++i){
            const auto &message=messages[i];
            auto &step=steps[i];
            if(projectMidiSource_ && message.channel!=*projectMidiSource_){step.forward=false;continue;}
            const auto channel=projectMidiSource_?manager:message.channel;
            const bool config=projectMidiSource_ && selector.blocksInput(message.controller);
            step=next.control(channel,manager,message.controller,message.value,active);
            step.forward&=!config;
            if(channel==manager)selector.observe(message.controller,message.value);
            active&=~(step.release|step.choke);
            needed+=std::popcount(step.release)+unsigned(step.forward);
        }
        if(needed>availableEvents())return false;
        for(std::size_t i=0;i<messages.size();++i){
            const auto &step=steps[i];
            for(auto &voice:voices_)if(voice.id && ((step.release|step.choke)&(1u<<voice.channel))){
                if(step.release&(1u<<voice.channel))noteEvent(voice,0,false);
                voice={};
            }
            if(step.forward){
                const auto &message=messages[i];
                midiEvent(0xb0|int(projectMidiSource_?manager:message.channel),message.controller,message.value);
            }
        }
        deferredPedals_=next;
        userSelector_=selector;
        return true;
    }
    bool sendMidiCCBatch(std::span<const MidiCCMessage> messages) override {
        if(messages.empty())return true;
        if(messages.size()>maxMidiCCBatch)return false;
        // Native CLAP voices own note IDs. Some receivers apply raw CC123
        // only to MIDI voices, so deliver the actual key releases in CLAP.
        const auto nativeAllNotesOff=[this](unsigned controller){return nativeNotes_ && controller==123;};
        const auto nativeSoundOff=[this](unsigned controller){return nativeNotes_ && controller==120;};
        for(const auto &message:messages)
            if(!message.validForPlayback() || (!acceptsMidiCC_ &&
               !(midi2Notes_ && clapMidi2::supportsControl(message.controller)) &&
               !nativeAllNotesOff(message.controller) && !nativeSoundOff(message.controller)))return false;
        if(defersMpeNoteOffForPedals())return sendDexedMpeControls(messages);
        const bool rawMpe=mpeNotes_ && !nativeNotes_;
        const bool scoped=projectMidiSource_ && (privateAllDialects_ || rawMpe);
        const unsigned manager=rawMpe?mpeOutput_.manager():0;
        const bool trackDamper=reservesMpeDamperMembers();
        const bool trackSostenuto=reservesMpeSostenutoMembers();
        const auto channelsForMode=[&](unsigned channel){
            return rawMpe && channel==manager?0xffffu:1u<<channel;
        };
        const auto needsExplicitRelease=[&](unsigned controller){
            return controller>=124 || nativeAllNotesOff(controller) || (controller==123 && rawMpe);
        };
        MpeMidiCcPlan plan;
        if(rawMpe){
            unsigned activeMembers=0;
            for(const auto &voice:voices_)if(voice.id)activeMembers|=1u<<voice.channel;
            plan=planMpeMidiCc(messages,mpeOutput_,projectMidiSource_,userSelector_,mpeDamper_,
                              trackDamper,trackSostenuto,activeMembers);
        }else{
            plan.selector=userSelector_;
            unsigned endedChannels=0,explicitReleaseChannels=0;
            for(std::size_t i=0;i<messages.size();++i){
                const auto &message=messages[i];
                if(scoped && message.channel!=*projectMidiSource_)continue;
                const auto channel=scoped?manager:message.channel;
                plan.forward[i]=true;
                if(nativeSoundOff(message.controller))++plan.eventCount;
                if((acceptsMidiCC_ || midi2Notes_) && !nativeAllNotesOff(message.controller))++plan.eventCount;
                if(usesSharedMidiPitchBend() && message.controller==121)++plan.eventCount;
                if(channel==manager)plan.selector.observe(message.controller,message.value);
                if(message.controller==120 || message.controller>=123){
                    const auto channels=channelsForMode(channel);
                    if(needsExplicitRelease(message.controller))explicitReleaseChannels|=channels & ~endedChannels;
                    endedChannels|=channels;
                }
            }
            if(explicitReleaseChannels)plan.eventCount+=std::size_t(std::count_if(voices_.begin(),voices_.end(),[&](const auto &voice){
                return voice.id && (explicitReleaseChannels&(1u<<voice.channel));
            }));
        }
        if(plan.eventCount>availableEvents())return false;
        // Initialize before user selectors/data entry, not at the first note:
        // configuring RPN 6 later would destroy the project's NRPN selection.
        if(plan.addressed && needsMpeZoneSetup())configureMpeZone();
        for(std::size_t i=0;i<messages.size();++i)if(plan.forward[i]){
            const auto &message=messages[i];
            const unsigned channel=scoped?manager:message.channel;
            if(message.controller==120 || message.controller>=123){
                const auto channels=channelsForMode(channel);
                for(auto &voice:voices_)if(voice.id && (channels&(1u<<voice.channel))){
                    // MPE notes need a release on their allocated member. An
                    // explicit Note Off also keeps the receiver's pedal tails.
                    if(needsExplicitRelease(message.controller)){
                        noteEvent(voice,0,false);
                        mpeDamper_.release(unsigned(voice.channel));
                    }
                    voice={};
                }
            }
            if(nativeSoundOff(message.controller)){
                // The receiver also owns already released voices. Choke the
                // entire addressed channel, including tails without host IDs.
                Event choke{};
                choke.note.header={sizeof(clap_event_note_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_NOTE_CHOKE,0};
                choke.note.port_index=notePort_;
                choke.note.channel=std::int16_t(channel);
                choke.note.key=-1;
                choke.note.note_id=-1;
                add(choke);
            }
            // Some receivers leave pedal tails sounding after CC121 alone.
            if(trackDamper){
                const auto reset=mpeDamper_.resetPedals(channel,manager,message.controller,trackSostenuto);
                if(reset&MpeDamperMembers::damperUp)midiEvent(0xb0|int(channel),64,0);
                if(reset&MpeDamperMembers::sostenutoUp)midiEvent(0xb0|int(channel),66,0);
            }
            // Mixed ports may also have MIDI-side sound or older wrappers.
            if(midi2Notes_ && clapMidi2::supportsControl(message.controller))
                midi2Event(clapMidi2::control(channel,message.controller,message.value));
            else if(acceptsMidiCC_ && !nativeAllNotesOff(message.controller))
                midiEvent(0xb0|int(channel),int(message.controller),int(message.value));
            if(usesSharedMidiPitchBend()){
                midiPitch_.control(channel,message.controller,message.value);
                if(message.controller==121){
                    if(const auto bend=midiPitch_.bendAfterControllerReset()){
                        midiEvent(0xe0|int(channel),*bend&127,*bend>>7);
                        midiPitch_.setBend(channel,*bend);
                    }
                }
            }
            if(trackDamper){
                unsigned active=0;
                if(trackSostenuto && message.controller==66 && message.value>=64)
                    for(const auto &voice:voices_)if(voice.id)active|=1u<<voice.channel;
                mpeDamper_.control(channel,manager,message.controller,message.value,trackSostenuto,active);
            }
        }
        userSelector_=plan.selector;
        return true;
    }
    std::uint32_t midiNoteChannelMask() const override {return nativeNotes_ || midiNotes_ || midi2Notes_?0xffffu:0;}
    bool noteOn(std::uint64_t id,double hz,double velocity) override {return startNote(id,hz,velocity,0,false);}
    bool noteOnMidiChannel(std::uint64_t id,double hz,double velocity,unsigned channel) override {
        if(channel>15 || (!nativeNotes_ && mpeNotes_))return false; // MPE member allocation has a separate contract.
        return startNote(id,hz,velocity,int(channel),true);
    }
    bool startMidi2Note(Voice &slot,std::uint64_t id,double hz,double semitones,double velocity,int channel) {
        if(!clapMidi2::pitchValue(semitones) || velocity<=0 || availableEvents()<3)return false;
        // Rotate note numbers only on overlap. Pitch is carried separately.
        // Detach before reuse so a release tail does not follow the new note.
        std::array<bool,128> used{};
        for(const auto &voice:voices_){
            if(voice.id==id)return false;
            if(voice.id && voice.channel==channel)used[voice.key]=true;
        }
        int key=std::min(int(std::round(semitones)),127);
        while(used[key])key=(key+1)%128; // slot is free, so at most 127 are occupied
        semitones+=pitchAdjustment_.keyOffset(key);
        const auto pitch=clapMidi2::pitchValue(semitones);
        if(!pitch || (pitchAdjustment_.pitch79 && !clapMidi2::pitch79(semitones)))return false;
        Voice next{id,0,key,channel,hz};
        midi2Event(clapMidi2::detachAndReset(channel,key));
        if(pitchAdjustment_.pitch79){
            next.attack79=*clapMidi2::pitch79(semitones);
            midi2Event(clapMidi2::sensitivity(channel,pitch79Range));
            midi2Event(clapMidi2::note79(channel,key,velocity,next.attack79));
        }else{
            if(!unbentKeys_)midi2Event(clapMidi2::pitch(channel,key,*pitch));
            noteEvent(next,velocity,true);
        }
        slot=next;
        return true;
    }
    bool startNote(std::uint64_t id, double hz, double velocity,int requestedChannel,bool explicitChannel) {
        if(projectMidiSource_ && privateAllDialects_ && (nativeNotes_ || midiNotes_ || midi2Notes_)){
            if(explicitChannel && requestedChannel!=int(*projectMidiSource_))return false;
            requestedChannel=0;
        }
        if ((!nativeNotes_ && !midiNotes_ && !mpeNotes_ && !midi2Notes_) || !id || !std::isfinite(velocity) || velocity < 0 || velocity > 1 || !std::isfinite(hz) || hz <= 0 || hz >= rate_ / 2 ||
            availableEvents() < (mpeNotes_ && !nativeNotes_ ? mpeNoteOnAdmission : usesSharedMidiPitchBend() ? 2u : midi2Notes_ ? 3u : 4u))
            return false;
        auto it = std::find_if(voices_.begin(), voices_.end(), [](auto &v) { return !v.id; });
        if (it == voices_.end())
            return false;
        const double semitones=69+12*std::log2(hz/440);
        if(pitchAdjustment_.mts){
            if(!midiNotes_ || !(semitones>=0 && semitones<128) || velocity<=0)return false;
            std::array<bool,128> used{};
            for(const auto &voice:voices_){
                if(voice.id==id)return false;
                if(voice.id)used[voice.key]=true;
            }
            const int key=mts::availableKey(std::min(int(std::round(semitones)),127),used);
            const Voice next{id,0,key,requestedChannel,hz};
            if(key<0 || !tuneKey(key,semitones+pitchAdjustment_.keyOffset(key)) || !noteEvent(next,velocity,true))return false;
            *it=next;
            return true;
        }
        if(midi2Notes_)return startMidi2Note(*it,id,hz,semitones,velocity,requestedChannel);
        const double nearest=std::round(semitones);
        const bool sharedPitch=usesSharedMidiPitchBend();
        const auto sharedNote=sharedPitch?midiPitch_.note(unsigned(requestedChannel),semitones,velocity):std::nullopt;
        if(sharedPitch && !sharedNote)return false;
        const auto baseKey=sharedNote?std::optional<int>(sharedNote->key):mpeNotes_ && !nativeNotes_ ? mpeOutput_.keyForPitch(
            semitones+(defersMpeNoteOffForPedals()?mpeMasterPitchCents_/100:0)) :
            (nearest>=0 && nearest<=127 ? std::optional<int>(int(nearest)) : std::nullopt);
        if(!baseKey)return false;
        const int key=*baseKey;
        if (!nativeNotes_ && !mpeNotes_ && !sharedPitch) {
            if (velocity <= 0 || !standardMidiKeyForPitch(semitones)) return false;
            if (std::any_of(voices_.begin(), voices_.end(), [&](const auto &v){return v.id && v.key == key && v.channel==requestedChannel;})) return false;
        }
        if(std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;}))return false;
        if(!parts_.empty()){
            if(parts_.owner(id))return false;
            if(std::abs(semitones-key)>1e-9 ||
               std::ranges::any_of(voices_,[](const Voice &v){return v.id!=0;})){
                if(auto *part=parts_.available())
                    return part->startNote(id,hz,velocity,requestedChannel,explicitChannel);
                // Never bend the unison bank when all independent parts are busy.
                hz=440*std::exp2((key-69)/12.);
            }
        }
        int channel=requestedChannel;
        if(!explicitChannel && !nativeNotes_ && mpeNotes_){
            if(velocity<=0)return false;
            unsigned occupied=mpeDamper_.reserved;
            for(const auto &voice:voices_)if(voice.id)occupied|=1u<<voice.channel;
            const auto member=mpeOutput_.freeMember(occupied);
            if(!member)return false;
            channel=int(*member);
        }
        *it = {id, nextId_++, key, channel,hz};
        const bool pitchAfterNote=(sixSines121_ || exakt140_ || defersMpeNoteOffForPedals()) !=
                                  pitchAdjustment_.reverseBendOrder;
        if(!nativeNotes_ && mpeNotes_){
            configureMpeChannel(channel);
            if(!pitchAfterNote)pitchEvent(*it,hz);
        }
        if(sharedNote){
            if(!unbentKeys_ && midiPitch_.needsBend(unsigned(channel),sharedNote->bend))
                midiEvent(0xe0|channel,sharedNote->bend&127,sharedNote->bend>>7);
            midiPitch_.noteOn(unsigned(channel),*sharedNote);
        }
        noteEvent(*it, velocity, true);
        if(nativeNotes_ || (mpeNotes_ && pitchAfterNote))pitchEvent(*it,hz);
        // These receivers apply member controls to an already allocated voice.
        if((sixSines121_ && reservesMpeDamperMembers()) || (exakt140_ && mpeNotes_ && !nativeNotes_))
            resetMemberExpression(channel);
        return true;
    }
    void noteOff(std::uint64_t id) override {
        if(auto *part=parts_.owner(id))return part->noteOff(id);
        if(!id)return;
        for (auto &v : voices_)
            if (v.id == id) {
                // Keep the key/member lease until its actual Note Off is queued.
                // A full buffer must not make the held voice unreachable.
                if(defersMpeNoteOffForPedals() && !deferredPedals_.release(1u<<v.channel))break;
                if(noteEvent(v, 0, false)){
                    mpeDamper_.release(unsigned(v.channel));
                    if(usesSharedMidiPitchBend())midiPitch_.noteOff(unsigned(v.channel),v.key);
                    v = {};
                }
            }
    }
    void setPitch(std::uint64_t id, double hz) override {
        if(auto *part=parts_.owner(id))return part->setPitch(id,hz);
        if(!parts_.empty() && std::ranges::count_if(voices_,[](const Voice &v){return v.id!=0;})>1)return;
        if (!id || hz <= 0 || !std::isfinite(hz))
            return;
        for (auto &v : voices_)
            if (v.id == id){
                if(pitchEvent(v,hz))v.hz=hz;
                return;
            }
    }
    bool supportsPressure() const override{return nativeNotes_ || midi2Notes_ || (mpeNotes_ && !dexed101_);}
    bool isNoteHeld(std::uint64_t id) const override{return parts_.owner(id) || id && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;});}
    bool supportsLivePitch() const override{return pitchAdjustment_.mts || nativeNotes_ || midi2Notes_ || mpeNotes_ || usesSharedMidiPitchBend();}
    bool usesSharedMidiPitchBend() const override{return !pitchAdjustment_.mts && midiNotes_ && !globalPitchBendOnly_;}
    bool usesMidi2NotePitch() const override{return midi2Notes_;}
    bool supportsMpeMasterPitch() const override{return mpeNotes_ && !nativeNotes_;}
    bool reservesMpeDamperMembers() const override{
        return (sixSines121_ || dsynth010_ || polyphone273_) && supportsMpeMasterPitch();
    }
    bool reservesMpeSostenutoMembers() const override{return polyphone273_ && supportsMpeMasterPitch();}
    bool defersMpeNoteOffForPedals() const override{return dexed101_ && mpeOutput_.useMidiMpe && mpeNotes_ && !nativeNotes_;}
    bool isMpeNoteOffDeferred(std::uint64_t id) const override {
        return id && deferredPedals_.pending && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){
            return v.id==id && (deferredPedals_.pending&(1u<<v.channel));
        });
    }
    bool setMpeMasterPitch(double cents) override {
        const bool hostEmulated=defersMpeNoteOffForPedals();
        if(stateRestoreFault_ || !supportsMpeMasterPitch() || !validMpeMasterPitch(cents,hostEmulated))return false;
        if(hostEmulated){
            // There is at most one active or pedal-held voice per MIDI member.
            std::array<std::pair<int,int>,16> bends{};
            unsigned count=0;
            for(const auto &voice:voices_)if(voice.id)
                if(const auto bend=mpeMemberBend(voice,voice.hz,cents))bends[count++]={voice.channel,*bend};
            if(count>availableEvents())return false;
            // Out-of-range members stay at their previous playable bend.
            mpeMasterPitchCents_=cents;
            for(unsigned i=0;i<count;++i){
                const auto [channel,bend]=bends[i];
                midiEvent(0xe0|channel,bend&127,bend>>7);
            }
            return true;
        }
        if(!availableEvents())return false;
        mpeMasterPitchCents_=cents;
        if(!mpeZoneConfigured_){
            configureMpeZone();
            --mpeZoneSetupQueued_; // The first bend shares a message with zone setup.
        }else {const auto bend=std::clamp(int(std::lround(8192+cents*8192/200)),0,16383);midiEvent(0xe0|int(mpeOutput_.manager()),bend&127,bend>>7);}
        return true;
    }
    bool supportsMpeMasterExpression(bool) const override{return mpeNotes_ && !nativeNotes_ && !dexed101_;}
    bool setMpeMasterExpression(double value,bool brightness) override {
        if(stateRestoreFault_ || !supportsMpeMasterExpression(brightness) || !std::isfinite(value) || value<0 || value>1)return false;
        auto &cached=brightness?mpeMasterBrightness_:mpeMasterPressure_;
        if(!availableEvents())return false;
        cached=value;
        if(!mpeZoneConfigured_){
            configureMpeZone();
            --mpeZoneSetupQueued_;
        }else if(brightness)midiEvent(0xb0|int(mpeOutput_.manager()),74,int(std::lround(value*127)));
        else midiEvent(0xd0|int(mpeOutput_.manager()),int(std::lround(value*127)),0);
        return true;
    }
    bool supportsBrightness() const override{return nativeNotes_ || (mpeNotes_ && !dexed101_);}
    bool supportsNotePan() const override {return nativeNotes_;}
    void setNotePan(std::uint64_t id, double pan) override {
        if(auto *part=parts_.owner(id))return part->setNotePan(id,pan);
        if (!nativeNotes_ || !id) return;
        for (const auto &voice : voices_) if (voice.id == id) {
            Event event{};
            event.expression.header = {sizeof(clap_event_note_expression_t), 0, CLAP_CORE_EVENT_SPACE_ID,
                                       CLAP_EVENT_NOTE_EXPRESSION, 0};
            event.expression.expression_id = CLAP_NOTE_EXPRESSION_PAN;
            event.expression.note_id = voice.noteId;
            event.expression.port_index = notePort_;
            event.expression.channel = std::int16_t(voice.channel);
            event.expression.key = std::int16_t(voice.key);
            event.expression.value = (pan + 1.) * .5;
            if (!add(event)) processingError_.store(true);
            return;
        }
    }
    bool setPressure(std::uint64_t id,double value) override {
        if(auto *part=parts_.owner(id))return part->setPressure(id,value);
        if(!supportsPressure() || !id || !std::isfinite(value) || value<0 || value>1)return false;
        for(const auto &voice:voices_)if(voice.id==id){
            if(midi2Notes_)return midi2Event(clapMidi2::pressure(voice.channel,voice.key,value));
            Event event{};
            if(nativeNotes_){
                event.expression.header={sizeof(clap_event_note_expression_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_NOTE_EXPRESSION,0};
                event.expression.expression_id=CLAP_NOTE_EXPRESSION_PRESSURE;
                event.expression.note_id=voice.noteId;event.expression.port_index=notePort_;
                event.expression.channel=std::int16_t(voice.channel);event.expression.key=std::int16_t(voice.key);event.expression.value=value;
            }else if(mpeNotes_){
                if(!availableEvents())return false;
                event.midi.header={sizeof(clap_event_midi_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI,0};
                event.midi.port_index=std::uint16_t(notePort_);event.midi.data[0]=midiStatus(0xd0|voice.channel);
                event.midi.data[1]=std::uint8_t(std::lround(value*127));
            }else return false;
            if(add(event))return true;
            processingError_.store(true);return false;
        }
        return false;
    }
    bool setBrightness(std::uint64_t id,double value) override {
        if(auto *part=parts_.owner(id))return part->setBrightness(id,value);
        if(!supportsBrightness() || !id || !std::isfinite(value) || value<0 || value>1)return false;
        for(const auto &voice:voices_)if(voice.id==id){
            Event event{};
            if(nativeNotes_){
                event.expression.header={sizeof(clap_event_note_expression_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_NOTE_EXPRESSION,0};
                event.expression.expression_id=CLAP_NOTE_EXPRESSION_BRIGHTNESS;
                event.expression.note_id=voice.noteId;event.expression.port_index=notePort_;
                event.expression.channel=std::int16_t(voice.channel);event.expression.key=std::int16_t(voice.key);event.expression.value=value;
            }else if(mpeNotes_){
                if(!availableEvents())return false;
                event.midi.header={sizeof(clap_event_midi_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI,0};
                event.midi.port_index=std::uint16_t(notePort_);event.midi.data[0]=midiStatus(0xb0|voice.channel);
                event.midi.data[1]=74;event.midi.data[2]=std::uint8_t(std::lround(value*127));
            }else return false;
            if(add(event))return true;
            processingError_.store(true);return false;
        }
        return false;
    }
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override {
        for(auto &part:parts_)part->releaseAllNotes(throughId);
        for (const auto &voice : voices_) if (voice.id && voice.id<=throughId) noteOff(voice.id);
    }
    void silence() override {
        parts_.silence();
        if(delivered_)delivered_->release=true;
        renderedOutputFrames_=0;
        clear();
        voices_ = {};
        mpeDamper_={};deferredPedals_={};
        mpeZoneConfigured_=false;
        mpeMasterPitchCents_=0;
        if(mpeMasterPressure_)mpeMasterPressure_=0;
        if(mpeMasterBrightness_)mpeMasterBrightness_=64./127;
        if (plugin_ && activated_) {
            AudioThreadScope scope(this);
            plugin_->reset(plugin_);
            if(usesSharedMidiPitchBend())
                for(unsigned channel=0;channel<16;++channel)
                    if(midiPitch_.needsCenter(channel))midiEvent(0xe0|int(channel),0,64);
        }
        midiPitch_.reset();
    }
    bool takeTailChange() override {return tailChanged_.exchange(false,std::memory_order_acquire);}
    bool takeAudioTailChange(std::optional<std::uint32_t> &frames) noexcept override {
        if(!takeTailChange())return false;
        AudioThreadScope scope(this);
        frames=ClapInstrument::tailFrames(); // Audio-thread CLAP tail notification.
        return true;
    }
    std::optional<std::uint32_t> tailFrames() const override {
        if(!tail_)return std::nullopt;
        const auto frames=tail_->get(plugin_);
        return frames>=0x7fffffffu ? 0xffffffffu : frames;
    }
    std::uint32_t latencyFrames() const override {
        return preparedLatency_.load(std::memory_order_acquire);
    }
    std::size_t logicalVoices() const override {
        return parts_.held()+std::count_if(voices_.begin(), voices_.end(), [](auto &v) { return v.id != 0; });
    }
    bool usesGlobalPitchBendOnly() const override{return !pitchAdjustment_.mts && globalPitchBendOnly_ && midiNotes_;}
    const char *pitchSupport() const override {
        if(pitchAdjustment_.mts)return "MIDI Tuning Standard (single-note tuning)";
        if(pitchAdjustment_.pitch79)return "CLAP MIDI 2.0 Pitch 7.9";
        if(midi2Notes_)return "CLAP MIDI 2.0 per-note pitch (plugin response requires verification)";
        if(!parts_.empty())return "Shared tuning with four independent pitch parts";
        if(usesGlobalPitchBendOnly())return globalPitchBendOnlyStatus;
        if(usesSharedMidiPitchBend())return sharedMidiPitchStatus;
        return nativeNotes_ ? "CLAP per-note expression (plugin response requires verification)"
                            : mpeNotes_ ? "CLAP MPE: configured zone and bend range (plugin response requires verification)"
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
    std::vector<PluginInputBus> inputBusInfo() const override {
        std::lock_guard lock(portNamesMutex_);
        return inputInfo_;
    }
    bool setAudioInputBus(std::size_t bus,const float *input) override {
        if(bus>=inputs_.size())return false;
        inputSources_[bus]=input;return true;
    }
    int renderedOutputFrames_=0;
    bool completedAudio_=false;
    bool completedAudioBeforeRestart() const noexcept override {return completedAudio_;}
    // Event-only CLAP plugins still occupy an instrument slot. Expose a
    // silent host bus without adding audio ports to the CLAP process call.
    std::size_t outputBusCount() const override {return std::max<std::size_t>(1, outputs_.size());}
    std::vector<PluginOutputBus> outputBusInfo() const override {
        std::lock_guard lock(portNamesMutex_);
        if (outputInfo_.empty()) return {{0, "Note events (silent)", 2, true, false}};
        return outputInfo_;
    }
    std::span<const PluginAudioConfiguration> audioConfigurations() const override{return audioConfigurations_;}
    std::optional<std::uint32_t> audioConfiguration() const override{return audioConfiguration_;}
    bool copyOutputBus(std::size_t index,float *out,int frames) const override {
        if (!out || index >= outputBusCount() || frames < 1 || frames > renderedOutputFrames_) return false;
        if (outputs_.empty()) {std::fill_n(out, frames * 2, 0.f);return true;}
        const auto &bus=outputs_[index];
        if(bus.channel_count<1)return false;
        for(int i=0;i<frames;++i){out[2*i]=bus.data32[0][i];out[2*i+1]=bus.data32[bus.channel_count>1?1:0][i];}
        return true;
    }
    bool alignDexedTimeline() {
        if(!dexed101_ || dexedTimelineAligned_ || !inputs_.empty() || projectFrame_<0 ||
            !(transport_.flags&CLAP_TRANSPORT_IS_PLAYING))return true;
        // Private preset preparation may already have processed a small
        // control block. Align that DSP phase to the arrangement once, before
        // sending timed events. The prefix contributes no project audio.
        const auto target=unsigned(projectFrame_%dexedQuantum);
        const auto prefix=(target+dexedQuantum-dexedPhase_)%dexedQuantum;
        if(prefix){
            for(auto &channel:audio_)std::fill_n(channel.data(),prefix,0.f);
            const clap_input_events_t noInput{nullptr,
                [](const clap_input_events_t *) -> std::uint32_t {return 0;},
                [](const clap_input_events_t *,std::uint32_t) -> const clap_event_header_t * {return nullptr;}};
            const clap_output_events_t discard{nullptr,
                [](const clap_output_events_t *,const clap_event_header_t *) {return true;}};
            clap_process_t process{};
            process.steady_time=steady_;
            process.frames_count=prefix;
            process.audio_outputs=outputs_.data();
            process.audio_outputs_count=std::uint32_t(outputs_.size());
            process.in_events=&noInput;
            process.out_events=&discard;
            if(plugin_->process(plugin_,&process)==CLAP_PROCESS_ERROR)return false;
            steady_+=prefix;
        }
        dexedPhase_=target;
        dexedTimelineAligned_=true;
        return true;
    }
    void render(float *out, int frames) override {
        renderedOutputFrames_=0;
        completedAudio_=false;
        std::fill_n(out, frames * 2, 0.f);
        if (frames < 1 || frames > 256)
            return;
        renderStarted_=true;
        if(!playbackPreparing_ && dexedRestoreFeedbackPending_.load(std::memory_order_acquire) &&
           steady_>=dexedRestoreFeedbackEndFrame_)
            dexedRestoreFeedbackPending_.store(false,std::memory_order_release);
        if (!activated_ || stateRestoreFault_) {
            inputSources_.fill(nullptr);
            processingError_.store(true);
            return;
        }
        // A full rescan/reactivation request suspends this instance until the
        // control owner has joined audio and rebuilt/refreshed it. Keep this
        // latch separate from the consumable notification: another sub-block
        // must not process the old layout after takeRestartRequest().
        if(metadataSuspended()){
            for(auto &channel:audio_)std::fill_n(channel.data(),frames,0.f);
            renderedOutputFrames_=frames; // Every declared output is valid silence.
            inputSources_.fill(nullptr);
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
        if(!alignDexedTimeline()){
            processingError_.store(true);clear();inputSources_.fill(nullptr);return;
        }
        for (auto &channel : audio_)
            std::fill_n(channel.data(), frames, 0.f);
        for(std::size_t bus=0;bus<inputs_.size();++bus)if(const auto *source=inputSources_[bus])
            for(std::uint32_t ch=0;ch<std::uint32_t(inputs_[bus].channel_count);++ch)
                for(int i=0;i<frames;++i)
                    inputs_[bus].data32[ch][i]=inputs_[bus].channel_count==1 ? .5f*(source[2*i]+source[2*i+1]) : source[2*i+std::min(ch,1u)];
        if(delivered_ && delivered_->release && nativeNotes_){
            // Preserve order across multiple stops, even when a new attack
            // on the same key is already queued for this block.
            const auto pending=eventCount_;
            for(const auto &v:delivered_->voices)if(v.id && !noteEvent(v,0,false))return;
            std::rotate(events_.begin(),events_.begin()+pending,events_.begin()+eventCount_);
            for(unsigned i=0;i<automationCount_;++i)automationPositions_[i]+=eventCount_-pending;
            delivered_->release=false;
        }
        auto read = paramRead_.load(std::memory_order_relaxed),
             write = paramWrite_.load(std::memory_order_acquire);
        const auto guiCount=(write+128-read)%128;

        const bool prepend=automationCount_ && guiCount;
        if(prepend){
            if(guiCount>availableEvents()){processingError_.store(true);clear();inputSources_.fill(nullptr);return;}
            std::move_backward(events_.begin(),events_.begin()+eventCount_,events_.begin()+eventCount_+guiCount);
            eventCount_+=guiCount;for(unsigned i=0;i<automationCount_;++i)automationPositions_[i]+=guiCount;
        }
        unsigned guiIndex=0;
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
            if(prepend)events_[guiIndex++]=e;else if(!add(e))processingError_.store(true);
            read = (read + 1) % 128;
        }
        paramRead_.store(read, std::memory_order_release);
        // A flush can start a native gesture after the host queued this
        // block's automation. Keep the editor value for the touched parameter.
        if(parameterTouchGuard_ && automationCount_){
            const auto end=std::remove_if(events_.begin(),events_.begin()+eventCount_,[this](const Event &event){
                return event.header.space_id==CLAP_CORE_EVENT_SPACE_ID && event.header.type==CLAP_EVENT_PARAM_VALUE &&
                       (event.header.flags&CLAP_EVENT_DONT_RECORD) && !(event.header.flags&CLAP_EVENT_IS_LIVE) &&
                       automationReadHeld(event.param.param_id,parameterTouchGuard_);
            });
            eventCount_=unsigned(end-events_.begin());
        }
        const auto restores=latchRestoreCount_;
        if(restores){
            // Keep later GUI, MIDI and explicit user changes in their original
            // order. Never leak a value into a different recording or playback.
            const auto count=std::exchange(latchRestoreCount_,0u);
            if(isLatchGuard(parameterTouchGuard_)){
                if(count>availableEvents()){processingError_.store(true);clear();inputSources_.fill(nullptr);return;}
                std::move_backward(events_.begin(),events_.begin()+eventCount_,events_.begin()+eventCount_+count);
                eventCount_+=count;
                for(unsigned i=0;i<count;++i){
                    const auto &p=outputParameters_[latchRestore_[i]];
                    events_[i]=automationEvent(p.info,p.lastValue);
                }
            }
        }
        if(isLatchGuard(parameterTouchGuard_)){
            ++latchBlock_;
            if(automationCount_ || restores)markLatchInputs();
        }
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
        // Dexed can deliver its voice-dump feedback through the native message loop.
        // Expire the exception if the final INFO notification never arrives.
        if(dexedDumpQueued_){
            const auto until=DexedDumpClock::now()+std::chrono::milliseconds(250);
            dexedDumpFeedbackUntil_.store(until.time_since_epoch().count(),std::memory_order_release);
        }
        for(auto &part:parts_){
            part->transport_=transport_;
            for(unsigned i=0;i<eventCount_;++i){
                auto event=events_[i];
                if(event.header.type==CLAP_EVENT_PARAM_VALUE){
                    // GUI edits have their own per-instance queue. Do not
                    // copy a parameter cookie into another plugin instance.
                    if(!(event.header.flags&CLAP_EVENT_DONT_RECORD))continue;
                    event.param.cookie=nullptr;
                }
                else if(event.header.type!=CLAP_EVENT_MIDI)continue;
                if(!part->add(event))processingError_.store(true);
            }
        }
        if (plugin_->process(plugin_, &process) != CLAP_PROCESS_ERROR) {
            if(delivered_ && delivered_->changed){
                delivered_->voices=voices_;
                delivered_->changed=false;
            }
            if(!parts_.empty() && !parts_.mix(outputs_[0].data32,outputs_[0].channel_count,frames))
                processingError_.store(true);
            renderedOutputFrames_=frames;
            completedAudio_=true;
            for (auto &buffer : outputs_)
                for (int i = 0; i < frames; ++i) {
                    out[2 * i] += buffer.data32[0][i];
                    out[2 * i + 1] += buffer.data32[buffer.channel_count > 1 ? 1 : 0][i];
                }
        } else {
            if(dexedDumpQueued_)dexedDumpFeedbackUntil_.store(0,std::memory_order_release);
            processingError_.store(true);
        }
        steady_ += frames;
        if(dexed101_)dexedPhase_=(dexedPhase_+unsigned(frames))%dexedQuantum;
        clear();
        inputSources_.fill(nullptr);
    }
    void setParameterTouchGuard(std::uint32_t guard) override {
        if(parameterTouchGuard_!=guard)latchRestoreCount_=0;
        parameterTouchGuard_=guard;
    }
    bool parameterLatched(std::uint32_t id,std::uint32_t guard) const override {
        const auto found=std::lower_bound(outputParameters_.begin(),outputParameters_.end(),id,[](const auto &p,clap_id target){return p.info.id<target;});
        return isLatchGuard(guard) && found!=outputParameters_.end() && found->info.id==id && found->latch==guard;
    }
    bool parameterGestureActive(std::uint32_t id) const override {
        const auto found=std::lower_bound(outputParameters_.begin(),outputParameters_.end(),id,[](const auto &p,clap_id target){return p.info.id<target;});
        return found!=outputParameters_.end() && found->info.id==id && found->editing;
    }
    void publishUiEventClock(std::int64_t,std::uint32_t frames,double rate,std::uint64_t stamp) override {
        // Remote packets may share one device callback; keep their sub-block cursor.
        if(stamp!=callbackNs_ || frames!=callbackFrames_){callbackNs_=stamp;callbackFrames_=rate==rate_?frames:0;callbackConsumed_=0;}
    }
    bool popPluginEdit(PluginEditEvent &event) override {return edits_.pop(event);}
    bool takePluginEditOverflow() override {return edits_.takeOverflow();}
    // Direct receivers can skip an empty round trip to the SDK owner.
    // A live GUI still pumps scale, resize and close even if it is hidden.
    bool pendingEditorControl() const noexcept {
        return (guiGeneration_.load(std::memory_order_acquire)&1u) ||
            guiVisibility_.load(std::memory_order_acquire) ||
            guiDestroyed_.load(std::memory_order_acquire) ||
            guiResize_.load(std::memory_order_acquire) ||
            guiHints_.load(std::memory_order_acquire) ||
            portNamesPending_.load(std::memory_order_acquire);
    }
    bool needsEditorIdle() const noexcept {
        return pendingEditorControl() || callback_.load(std::memory_order_acquire) ||
            registeredTimers_.load(std::memory_order_acquire) ||
            std::ranges::any_of(parts_,[](const auto &part){return part->needsEditorIdle();});
    }
    bool feedbackOnly() const noexcept {return parts_.empty() && !pendingEditorControl();}
    void pumpFeedback() {
        if(callback_.exchange(false))plugin_->on_main_thread(plugin_);
        tickTimers();
    }
    void acknowledgeGuiDestruction(){
        if(const auto closed=guiDestroyed_.exchange(0);currentGuiRequest(closed) && guiCreated_)destroyGui();
    }
    void mainThreadTick() override {
        for(auto &part:parts_)part->mainThreadTick();
        acknowledgeGuiDestruction();
        if(const auto hints=guiHints_.exchange(0);currentGuiRequest(hints) && guiCreated_ && !guiFloating_)editor_.setUserResizable(canUserResizeGui(),canMaximizeGui());
        if(pendingGuiScale_ && guiCreated_ && pendingGuiScaleGeneration_==guiGeneration_.load(std::memory_order_acquire)){
            const auto scale=pendingGuiScale_;pendingGuiScale_=0;pendingGuiScaleGeneration_=0;updateGuiScale(scale);
        }
        if(const auto size=guiResize_.exchange(0);currentGuiRequest(size) && guiCreated_ && !guiFloating_){
            if(!editor_.resizeClient(int((size>>16)&65535),int(size&65535))){int width=0,height=0;if(editor_.clientSize(width,height) && gui_->set_size)gui_->set_size(plugin_,width,height);}
        }
        const auto visibility=guiVisibility_.exchange(0);
        if(currentGuiRequest(visibility)){
            if(std::uint32_t(visibility)==ShowGui)showEditor();
            else if(guiFloating_ && std::uint32_t(visibility)==ClosedGui)floatingWindow_=FloatingWindow::Hidden;
            else hideEditor();
        }
#ifdef _WIN32
        // An explicit hide/close takes precedence over restoring a retained
        // editor. The guard can also outlive the snapshot on a worker.
        if(floatingWindow_==FloatingWindow::Suspended && !pluginGraphInputBlocked() && !pluginEditorModalBlocked())
            showEditor();
#endif
        pumpFeedback();
        if(portNamesPending_.exchange(false,std::memory_order_acq_rel) && !metadataSuspended()){
            auto *ports=static_cast<const clap_plugin_audio_ports_t *>(plugin_->get_extension(plugin_,CLAP_EXT_AUDIO_PORTS));
            auto queryNames=[&](bool input,const auto &layout,const auto &configuration,auto &names){
                if(!ports || ports->count(plugin_,input)!=layout.size())return false;
                for(std::uint32_t index=0;index<layout.size();++index){
                    clap_audio_port_info_t info{};
                    const auto &bus=layout[index];
                    const auto &port=configuration[index];
                    if(!ports->get(plugin_,index,input,&info) || info.id!=bus.id ||
                       info.channel_count!=bus.channels || info.flags!=port.flags ||
                       info.in_place_pair!=port.inPlacePair || port.type!=(info.port_type ? info.port_type : ""))
                        return false;
                    const auto end=std::find(std::begin(info.name),std::end(info.name),'\0');
                    if(end==std::end(info.name))return false;
                    names[index].assign(std::begin(info.name),end);
                }
                return true;
            };
            std::array<std::string,32> inputs,outputs;
            if(!queryNames(true,inputInfo_,inputPortConfiguration_,inputs) ||
               !queryNames(false,outputInfo_,outputPortConfiguration_,outputs)){
                metadataReactivation_.store(true);restart_.store(true);
            }else{
                std::lock_guard lock(portNamesMutex_);
                for(std::size_t i=0;i<inputInfo_.size();++i)inputInfo_[i].name.swap(inputs[i]);
                for(std::size_t i=0;i<outputInfo_.size();++i)outputInfo_[i].name.swap(outputs[i]);
                portNamesChanged_=true;
            }
        }
    }
    double parameterValue(clap_id id,double minimum,double maximum) {
        double value=0;
        if(!params_->get_value(plugin_,id,&value) || !std::isfinite(value) || value<minimum || value>maximum)
            throw std::runtime_error("CLAP parameter value query failed");
        // Accepted host edits can still be waiting for their audio consumer.
        const auto pendingEnd=paramWrite_.load(std::memory_order_acquire);
        for(auto at=paramRead_.load(std::memory_order_acquire);at!=pendingEnd;at=(at+1)%128)
            if(parameterQueue_[at].id==id)value=parameterQueue_[at].value;
        return (value-minimum)/(maximum-minimum);
    }
    static PluginParameter describedParameter(const clap_param_info_t &info,double value=0) {
        return {info.id,info.name,value,false,bool(info.flags&CLAP_PARAM_IS_HIDDEN),
                bool(info.flags&CLAP_PARAM_IS_READONLY),(info.default_value-info.min_value)/(info.max_value-info.min_value)};
    }
    std::vector<PluginParameter> parameters() override {
        return readParameters(true,{});
    }
    std::vector<PluginParameter> displayParameters(bool,const KeepHiddenPluginParameter &keepHidden) override {
        return readParameters(false,keepHidden);
    }
    void refreshDisplayCatalog() {
        if(currentThreadId()!=mainThread_)throw std::runtime_error("CLAP parameter query requires owner thread");
        const auto revision=displayParameterRevision_.load(std::memory_order_acquire);
        if(displayCatalogRevision_!=revision){
            std::vector<DisplayParameter> catalog;
            const auto count=parameterCount();
            catalog.reserve(count);
            std::vector<clap_id> ids;ids.reserve(count);
            for(std::uint32_t index=0;index<count;++index){
                const auto info=parameterInfo(index);ids.push_back(info.id);
                if(info.max_value!=info.min_value)
                    catalog.push_back({describedParameter(info),info.min_value,info.max_value});
            }
            std::sort(ids.begin(),ids.end());
            if(std::adjacent_find(ids.begin(),ids.end())!=ids.end())throw std::runtime_error("CLAP duplicate parameter ID");
            displayCatalog_=std::move(catalog);
            displayCatalogRevision_=revision;
        }
    }
    std::vector<std::uint32_t> playbackParameterIds() override {
        refreshDisplayCatalog();
        std::vector<std::uint32_t> ids;
        ids.reserve(displayCatalog_.size());
        for(const auto &entry:displayCatalog_)ids.push_back(entry.parameter.id);
        return ids;
    }
    std::vector<PlaybackParameterValue> playbackParameterValues() override {
        refreshDisplayCatalog();
        std::vector<PlaybackParameterValue> values;
        values.reserve(displayCatalog_.size());
        for(const auto &entry:displayCatalog_){
            const auto id=entry.parameter.id;
            values.push_back({id,parameterValue(id,entry.minimum,entry.maximum),entry.parameter.programSelector});
        }
        return values;
    }
    std::vector<PluginParameter> readParameters(bool includeHidden,const KeepHiddenPluginParameter &keepHidden) {
        refreshDisplayCatalog();
        std::vector<PluginParameter> values;
        values.reserve(displayCatalog_.size());
        for(const auto &entry:displayCatalog_){
            const auto &parameter=entry.parameter;
            if(!includeHidden && parameter.hidden && (!keepHidden || !keepHidden(parameter.id)))continue;
            auto &value=values.emplace_back(parameter);
            value.value=parameterValue(parameter.id,entry.minimum,entry.maximum);
        }
        return values;
    }
    const clap_param_info_t *automationInfo(std::uint32_t id) const noexcept {
        // The output catalog is already sorted. A full linear scan per
        // parameter made every seek quadratic for large instruments.
        const auto found=std::lower_bound(outputParameters_.begin(),outputParameters_.end(),id,
            [](const auto &p,clap_id key){return p.info.id<key;});
        if(found==outputParameters_.end() || found->info.id!=id)return nullptr;
        const auto flags=found->info.flags;
        return (flags&CLAP_PARAM_IS_AUTOMATABLE) && !(flags&CLAP_PARAM_IS_READONLY)?&found->info:nullptr;
    }
    bool canPrimeAutomation(std::uint32_t id) const noexcept {
        const auto *info=automationInfo(id);
        return params_ && params_->flush && info && !(info->flags&CLAP_PARAM_REQUIRES_PROCESS);
    }
    bool supportsParameterAutomation(std::uint32_t id) const override {
        return automationInfo(id)!=nullptr;
    }
    static Event automationEvent(const clap_param_info_t &info,double plain){
        Event e{};e.param.header={sizeof(clap_event_param_value_t),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_PARAM_VALUE,CLAP_EVENT_DONT_RECORD};
        e.param.param_id=info.id;e.param.cookie=info.cookie;
        e.param.note_id=-1;e.param.port_index=-1;e.param.channel=-1;e.param.key=-1;
        e.param.value=plain;
        return e;
    }
    bool setAutomationParameter(std::uint32_t id,double value) override {return queueParameter(id,value,false);}
    bool setManualAutomationParameter(std::uint32_t id,double value) override {return queueParameter(id,value,true);}
    bool queueParameter(std::uint32_t id,double value,bool manual) {
        if(!std::isfinite(value) || value<0 || value>1)return false;
        if(const auto *parameter=automationInfo(id)){
            const auto &info=*parameter;
            Event e=automationEvent(info,info.min_value+value*(info.max_value-info.min_value));
            if(manual && parameterTouchGuard_)e.param.header.flags|=CLAP_EVENT_IS_LIVE;
            if(info.flags&CLAP_PARAM_IS_STEPPED)e.param.value=std::clamp(std::round(e.param.value),info.min_value,info.max_value);
            for(unsigned i=0;i<automationCount_;++i)if(automationValues_[i].param_id==id){
                if(automationPositions_[i]+1==eventCount_){events_[automationPositions_[i]]=e;automationValues_[i]=e.param;return true;}
                if(!add(e))return false;automationPositions_[i]=eventCount_-1;automationValues_[i]=e.param;return true;
            }
            if(automationCount_==automationValues_.size())return false;
            if(!add(e))return false;automationPositions_[automationCount_]=eventCount_-1;automationValues_[automationCount_++]=e.param;return true;
        }
        return false;
    }
    void setParameter(std::uint32_t id, double value) override {
        applyProjectParameter(id,value);
    }
    std::optional<double> applyProjectParameter(std::uint32_t id,double value) override {
        if(currentThreadId()!=mainThread_)throw std::runtime_error("CLAP parameter edit requires owner thread");
        if(!params_ || !std::isfinite(value))return {};
        const auto count=parameterCount();
        for(std::uint32_t i=0;i<count;++i){
            const auto info=parameterInfo(i);
            if(info.id!=id)continue;
            if(info.max_value==info.min_value || (info.flags&CLAP_PARAM_IS_READONLY))return {};
            const auto write=paramWrite_.load(),next=(write+1)%128;
            if(next==paramRead_.load(std::memory_order_acquire))return {};
            // Match the automation path. A discrete selector must report the
            // accepted step, including when restoring a pending slider edit.
            const auto range=info.max_value-info.min_value;
            auto plain=info.min_value+std::clamp(value,0.,1.)*range;
            if(info.flags&CLAP_PARAM_IS_STEPPED)
                plain=std::clamp(std::round(plain),info.min_value,info.max_value);
            const auto accepted=(plain-info.min_value)/range;
            parameterQueue_[write]={id,plain,bool(info.flags&CLAP_PARAM_REQUIRES_PROCESS)};
            for(auto &part:parts_)part->setParameter(id,accepted);
            paramWrite_.store(next,std::memory_order_release);
            return accepted;
        }
        return {};
    }
    // Caller must suspend audio processing before state capture (as AudioEngine/UI do).
    void flushBeforeSave() {
        auto read = paramRead_.load(std::memory_order_relaxed);
        const auto write = paramWrite_.load(std::memory_order_acquire);
        for(auto &part:parts_)part->flushBeforeSave();
        if (read == write && !requiresIdleEventProcessing()) return;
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
            if(activated_){
                std::thread worker([&] {
                    AudioThreadScope scope(this);
                    try {OutputScope outputs(*this,0);params_->flush(plugin_, &input, &outEvents_);} catch (...) {error=std::current_exception();}
                });
                worker.join();
            }else{
                OutputScope outputs(*this,0);
                params_->flush(plugin_, &input, &outEvents_);
            }
            if (error) std::rethrow_exception(error);
        } catch (...) {if (requested) flushRequested_.store(true);throw;}
        paramRead_.store(write,std::memory_order_release);
    }
    void flushRestoredParameterEdits() override {flushBeforeSave();}
    std::vector<std::uint8_t> saveState() override {
#ifdef _WIN32
        // A floating window can refuse set_transient and has no host input
        // hook. Hide just this receiver before flushing any final GUI edits.
        if(guiFloating_ && pluginGraphInputBlocked()){
            acknowledgeGuiDestruction();
            const auto pending=guiVisibility_.load(std::memory_order_acquire);
            if(currentGuiRequest(pending) && std::uint32_t(pending)==ClosedGui)
                floatingWindow_=FloatingWindow::Hidden;
            if(floatingWindow_==FloatingWindow::Visible){
                hideEditor();
                if(floatingWindow_==FloatingWindow::Visible)
                    throw std::runtime_error("Close the floating CLAP editor before changing the audio graph.");
                floatingWindow_=FloatingWindow::Suspended;
            }
        }
#endif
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
        for(auto &part:parts_){
            part->pitchAdjustment_=pitchAdjustment_;
            part->loadState(bytes);
        }
        restoreState(bytes,audioConfiguration_);
    }
    void loadStateWithAudioConfiguration(const std::vector<std::uint8_t> &bytes,std::uint32_t configuration) override {
        for(auto &part:parts_){
            part->pitchAdjustment_=pitchAdjustment_;
            part->loadStateWithAudioConfiguration(bytes,configuration);
        }
        restoreState(bytes,configuration);
    }
    void restoreState(const std::vector<std::uint8_t> &bytes,std::optional<std::uint32_t> configuration) {
        stateRestoreFault_=true;metadataReactivation_.store(false);latencyRefresh_.store(false);restart_.store(false);
        allowDeferredRestart_.store(false,std::memory_order_release);
        deferredRestart_.store(false,std::memory_order_release);userSelector_={};mpeMasterPitchCents_=0;
        dexedDumpQueued_=false;dexedDumpFeedbackUntil_.store(0,std::memory_order_release);
        dexedRestoreFeedbackPending_.store(false,std::memory_order_release);
        if(mpeMasterPressure_)mpeMasterPressure_=0;
        if(mpeMasterBrightness_)mpeMasterBrightness_=64./127;
        if (!state_)
            throw std::runtime_error("CLAP state extension unavailable");
        if (processing_)
            throw std::runtime_error("CLAP state restore requires stopped processing");
        if (activated_) {
            plugin_->deactivate(plugin_);
            activated_ = false;
        }
        // State replacement invalidates pending playback events and voices.
        if(delivered_)*delivered_={};
        eventCount_=0;mpeZoneSetupQueued_=0;sysex_.clear();
        automationCount_=0;
        voices_={};
        mpeDamper_={};deferredPedals_={};
        midiPitch_.reset();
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
        dexedMpeRange_=dexed101_?dexedMpeRange(bytes):0;
        // A restore may request a flush to apply parameters and port changes.
        // Service it while inactive, before taking the restored metadata snapshot.
        if(params_ && params_->flush && flushRequested_.load())flushBeforeSave();
        const auto *layouts=scanAudioConfigurations();
        if(configuration && (!layouts ||
           std::none_of(audioConfigurations_.begin(),audioConfigurations_.end(),[&](const auto &layout){return layout.id==*configuration;}) ||
           !layouts->select(plugin_,*configuration)))
            throw std::runtime_error("CLAP rejected the saved audio layout");
        if (!activateWithLayout())
            throw std::runtime_error("CLAP restored state activation failed");
        if(configuration){
            const auto selected=std::find_if(audioConfigurations_.begin(),audioConfigurations_.end(),
                [&](const auto &layout){return layout.id==*configuration;});
            if(inputs_.size()!=selected->inputs || outputs_.size()!=selected->outputs)
                throw std::runtime_error("CLAP selected audio layout differs from its declaration");
        }
        publishActivatedLatency();
        stateResetPending_=true;
        dexedPhase_=0;dexedTimelineAligned_=false;
        nativeStateRestored_=true;
#ifdef _WIN32
        if(dexed101_ && !guiCreated_){
            // Leave room for the native owner to dispatch the message
            // after activation. Preparation audio doesn't use this window.
            dexedRestoreFeedbackEndFrame_=steady_+std::int64_t(std::ceil(rate_*.050));
            dexedRestoreFeedbackPending_.store(true,std::memory_order_release);
        }
#endif
        audioConfiguration_=configuration;
        stateRestoreFault_=false;
        settleInitialParameters();
    }
    bool editorVisible() const noexcept override{return guiFloating_?floatingWindow_==FloatingWindow::Visible:editor_.visible();}
    void hideEditor() override{
        if(guiFloating_){
            if(floatingWindow_==FloatingWindow::Visible && (!gui_->hide || !gui_->hide(plugin_)))return;
            floatingWindow_=FloatingWindow::Hidden;
            return;
        }
        if(guiCreated_ && gui_ && gui_->hide)gui_->hide(plugin_);
        editor_.hide();
    }
    void setEditorAppearance(const PluginEditorAppearance &appearance) noexcept override {editor_.setAppearance(appearance);}
    PluginPresetAction takePresetMenuRequest() noexcept override{return editor_.takePresetMenuRequest();}
    std::string_view editorOpenError() const noexcept override{return editorFailure_.load(std::memory_order_acquire);}
    bool showEditor() override {
        editorFailure_ = "";
        if(offlineRender_)return editorFailed("CLAP editor is unavailable during offline rendering.");
#ifndef _WIN32
        return editorFailed("CLAP native editors require Windows.");
#else
        if (currentThreadId() != mainThread_) return editorFailed("CLAP editor must open on the plugin main thread.");
        if (!gui_ || !gui_->is_api_supported || !gui_->create || !gui_->show || !gui_->destroy)
            return editorFailed("The plugin does not provide a complete CLAP GUI extension.");
        if (pluginEditorModalBlocked()) return editorFailed("A native dialog is currently blocking the plugin editor.");
        if (guiCreated_) {
            if (guiFloating_) return showFloatingWindow();
            return showEmbeddedEditor();
        }
        const char *preferredApi = nullptr;
        bool preferFloating = false;
        if (gui_->get_preferred_api)
            preferFloating = gui_->get_preferred_api(plugin_, &preferredApi, &preferFloating) && preferFloating &&
                (!preferredApi || !*preferredApi || std::strcmp(preferredApi, CLAP_WINDOW_API_WIN32) == 0);
        const bool canFloat = gui_->is_api_supported(plugin_, CLAP_WINDOW_API_WIN32, true);
        const bool useDefaultFloatingApi = preferFloating && (!preferredApi || !*preferredApi);
        if (gui_->set_parent && gui_->is_api_supported(plugin_, CLAP_WINDOW_API_WIN32, false) && showEmbeddedEditor())
            return true;
        if (useDefaultFloatingApi && showFloatingEditor("")) return true;
        if (canFloat && showFloatingEditor(CLAP_WINDOW_API_WIN32)) return true;
        if (!*editorFailure_.load(std::memory_order_relaxed)) editorFailed("The plugin does not support a Win32 CLAP GUI.");
        return false;
#endif
    }
#ifdef _WIN32
    bool showFloatingWindow(){
        if(pluginGraphInputBlocked())return editorFailed("The audio graph is being updated.");
        // Retry a suspended editor once, even if the plugin refuses to show.
        if(floatingWindow_==FloatingWindow::Suspended)floatingWindow_=FloatingWindow::Hidden;
        if(!gui_->show(plugin_))return editorFailed("CLAP floating GUI show failed.");
        floatingWindow_=FloatingWindow::Visible;
        editorFailure_="";
        return true;
    }
    bool showFloatingEditor(const char *api) {
        if(pluginGraphInputBlocked())return editorFailed("The audio graph is being updated.");
        if (!beginGuiGeneration()) return editorFailed("Cannot begin a CLAP GUI session.");
        if (!gui_->create(plugin_, api, true)) {destroyGui();return editorFailed("CLAP floating GUI create failed.");}
        guiCreated_ = guiFloating_ = true;
        if (gui_->set_transient) {
            if (const auto owner = pluginEditorWindowOwner()) {
                clap_window_t parent{};
                parent.api = CLAP_WINDOW_API_WIN32;
                parent.win32 = owner;
                gui_->set_transient(plugin_, &parent);
            }
        }
        if (gui_->suggest_title) gui_->suggest_title(plugin_, pluginTitle_);
        if (showFloatingWindow())return true;
        destroyGui();
        return false;
    }
    bool showEmbeddedEditor() {
        dexedRestoreFeedbackPending_.store(false,std::memory_order_release);
        int currentWidth=0,currentHeight=0;
        if(guiCreated_ && !editor_.clientSize(currentWidth,currentHeight)){
            destroyGui();
        }
        if (!guiCreated_) {
            if(!beginGuiGeneration())return editorFailed("Cannot begin a CLAP GUI session.");
            if (!gui_->create(plugin_, CLAP_WINDOW_API_WIN32, false)){
                destroyGui();return editorFailed("CLAP embedded GUI create failed.");
            }
            guiCreated_ = true;
            const auto initialScale=editor_.scale();
            updateGuiScale(initialScale,false);
            std::uint32_t width = 640, height = 480;
            const auto readSize=[&]{
                return gui_->get_size && gui_->get_size(plugin_,&width,&height) && width && height && width<=16384 && height<=16384;
            };
            if(!readSize()){destroyGui();return editorFailed("CLAP embedded GUI did not return a valid size.");}
            editor_.context=this;editor_.closed=[](void *context){static_cast<ClapInstrument *>(context)->hideEditor();};
            editor_.constrain=[](void *context,int &width,int &height){return static_cast<ClapInstrument *>(context)->constrainGuiSize(width,height);};
            editor_.resized=[](void *context,int width,int height){static_cast<ClapInstrument *>(context)->commitUserGuiSize(width,height);};
            clap_window_t window{};
            window.api = CLAP_WINDOW_API_WIN32;
            // An SDK refusal must not leave a visible empty parent behind.
            editor_.scaleChanged=nullptr;
            window.win32 = editor_.create(width, height, false);
            if(!window.win32){destroyGui();return editorFailed("Could not create the Win32 parent for the CLAP GUI.");}
            // Recreating a parent on another display may change the actual
            // DPI. Give CLAP the recovered viewport before attaching its GUI.
            if(const auto recoveredScale=editor_.scale();recoveredScale!=initialScale){
                updateGuiScale(recoveredScale,false);
                if(!readSize() || !editor_.resizeClient(int(width),int(height))){
                    destroyGui();return editorFailed("Could not resize the Win32 parent for the CLAP GUI.");
                }
            }
            editor_.scaleChanged=[](void *context,float scale){static_cast<ClapInstrument *>(context)->updateGuiScale(scale);};
            if (!gui_->set_parent(plugin_, &window)){destroyGui();return editorFailed("CLAP embedded GUI set_parent failed.");}
            editor_.setUserResizable(canUserResizeGui(),canMaximizeGui());
            editor_.scaleChanged(this,editor_.scale());
        }
        if (!editor_.show()) {destroyGui();return editorFailed("Could not show the Win32 parent for the CLAP GUI.");}
        if (gui_->show(plugin_)) {editorFailure_="";return true;}
        // Some embedded Win32 GUIs make their child visible in set_parent()
        // and do not implement separate show/hide actions. The parent owns
        // visibility here; require an observable embedded view before accepting.
        if (editor_.hasVisibleEmbeddedChild()) {
            editorFailure_="CLAP embedded GUI is visible even though show returned false.";
            return true;
        }
        destroyGui();
        return editorFailed("CLAP embedded GUI show failed.");
    }
#endif
};
bool canPrimeClapAutomation(const IInstrument &plugin,std::uint32_t id) noexcept {
    auto *clap=dynamic_cast<const ClapInstrument *>(&plugin);
    return !clap || clap->canPrimeAutomation(id);
}
void deactivateClapForRestartCapture(IInstrument &source) {
    if(auto *clap=dynamic_cast<ClapInstrument *>(&source))
        invokePluginControl(source,[&]{clap->deactivateForRestartCapture();});
}
bool resetStoppedClapInsert(IInstrument &source) noexcept {
    auto *clap=dynamic_cast<ClapInstrument *>(&source);
    return clap && clap->resetStoppedInsert();
}
void allowDeferredClapRestart(IInstrument &source) noexcept {
    if(auto *clap=dynamic_cast<ClapInstrument *>(&source))clap->allowDeferredRestart();
}
bool canRenderDeferredClapRestart(const IInstrument &source) noexcept {
    const auto *clap=dynamic_cast<const ClapInstrument *>(&source);
    return clap && clap->canRenderDeferredRestart();
}
std::unique_ptr<IInstrument> makeClap(const std::filesystem::path &path, double rate, int index) {
    auto host=makeNativeReceiver<ClapInstrument>(path,rate,index);
    host->preparePitchParts(path,rate,index);
    return host;
}
std::unique_ptr<IInstrument> makeClap(const std::filesystem::path &path,double rate,int index,ClapNotePortScan &scan) {
    auto host=makeNativeReceiver<ClapInstrument>(path,rate,index,&scan);
    host->preparePitchParts(path,rate,index);
    return host;
}
} // namespace cw
