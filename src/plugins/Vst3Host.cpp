#include "core/Paths.h"
#include "plugins/Vst3ModulePath.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginEventClock.h"
#include "plugins/NativeEditor.h"
#include "plugins/DirectPluginReceiver.h"
#include "platform/Process.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginStopPolicy.h"
#include "plugins/PluginLocalContext.h"
#include "plugins/PluginPitchAdjustment.h"
#include "core/MidiTuning.h"
#include "plugins/SharedPitchParts.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/Vst3StatePolicy.h"
#include "plugins/Vst3ProcessingPolicy.h"
#include "plugins/Vst3PianoWheels.h"
#include "plugins/Vst3ProgramCompatibility.h"
#include "plugins/Vst3ComponentHandler.h"
#include "plugins/Vst3PlugFrame.h"
#include "plugins/ParameterFeedback.h"
#include "plugins/Vst3ParameterChanges.h"
#include "plugins/MidiParameterState.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <semaphore>
#include <system_error>
#include <thread>
#include <iterator>
#include <exception>
#include <utility>
#include <variant>

#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <pluginterfaces/vst/ivsthostapplication.h>
#include <pluginterfaces/vst/ivstmessage.h>
#include <pluginterfaces/vst/ivstmidicontrollers.h>
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstphysicalui.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/ivstunits.h>
namespace cw {
using namespace Steinberg;
using namespace Steinberg::Vst;
namespace {
// Enabled only around a measured restart on its SDK control owner.
thread_local Vst3RestartPreparationTiming *restartPreparationTiming=nullptr;
struct Vst3RestartMeasurement {
    Vst3RestartPreparationTiming *previous;
    explicit Vst3RestartMeasurement(Vst3RestartPreparationTiming *timing) noexcept
        :previous(std::exchange(restartPreparationTiming,timing)){}
    ~Vst3RestartMeasurement(){restartPreparationTiming=previous;}
};
class Vst3PreparationStep {
    using Clock=std::chrono::steady_clock;
    double *elapsed_;
    Clock::time_point started_;
public:
    explicit Vst3PreparationStep(double Vst3RestartPreparationTiming::*field) noexcept
        :elapsed_(restartPreparationTiming?&(restartPreparationTiming->*field):nullptr),
         started_(elapsed_?Clock::now():Clock::time_point{}){}
    void finish() noexcept {
        if(elapsed_){
            *elapsed_+=std::chrono::duration<double,std::milli>(Clock::now()-started_).count();
            elapsed_=nullptr;
        }
    }
    ~Vst3PreparationStep(){finish();}
};

// One synchronous off-owner SDK process call at a time. The control owner
// retains the instance and ProcessData until the result has been published.
class Vst3ParameterFlushThread {
    struct Task {
        IAudioProcessor &processor;
        ProcessData &data;
        double *processMs;
        tresult result=kResultFalse;
        std::exception_ptr error{};

        void execute() noexcept {
            using Clock=std::chrono::steady_clock;
            const auto started=processMs?Clock::now():Clock::time_point{};
            try{result=processor.process(data);}
            catch(...){error=std::current_exception();}
            if(processMs)
                *processMs=std::chrono::duration<double,std::milli>(Clock::now()-started).count();
        }
    };
    std::mutex submit_;
    std::binary_semaphore ready_{0},done_{0};
    Task *pending_=nullptr;
    std::thread thread_;

    void run() noexcept {
        for(;;){
            ready_.acquire();
            auto *task=std::exchange(pending_,nullptr);
            if(!task)return;
            task->execute();
            done_.release();
        }
    }
public:
    Vst3ParameterFlushThread():thread_([this]{run();}){}
    ~Vst3ParameterFlushThread(){
        std::lock_guard lock(submit_);
        ready_.release();
        thread_.join();
    }

    tresult process(IAudioProcessor &processor,ProcessData &data,double *processMs){
        Task task{processor,data,processMs};
        if(std::unique_lock lock(submit_,std::try_to_lock);lock.owns_lock()){
            pending_=&task;
            ready_.release();
            done_.acquire();
        }else{
            // Another control owner may be exporting. Keep its SDK work
            // independent of this live-restart request.
            std::thread worker([&]{task.execute();});
            worker.join();
        }
        if(task.error)std::rethrow_exception(task.error);
        return task.result;
    }
};

Vst3ParameterFlushThread &vst3ParameterFlushThread(){
    // An executable-owned worker avoids joining a thread during Windows
    // thread-local teardown. An idle worker retains no SDK object.
    static Vst3ParameterFlushThread processor;
    return processor;
}
}
void warmVst3ParameterFlushThread() noexcept {
    try{(void)vst3ParameterFlushThread();}
    catch(const std::system_error &){/* Retry when a flush is needed. */}
}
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
// Objects returned by IHostApplication have independent SDK lifetimes.
template<class Interface,const TUID &interfaceId>
class OwnedHostObject : public Interface {
    std::atomic<uint32> refs_{1};
protected:
    virtual ~OwnedHostObject()=default;
public:
    tresult PLUGIN_API queryInterface(const TUID id,void **out) override {
        if(!out)return kInvalidArgument;
        *out=nullptr;
        if(std::memcmp(id,interfaceId,sizeof(TUID)) && std::memcmp(id,FUnknown_iid,sizeof(TUID)))return kNoInterface;
        *out=static_cast<Interface *>(this);
        addRef();
        return kResultOk;
    }
    uint32 PLUGIN_API addRef() override {return ++refs_;}
    uint32 PLUGIN_API release() override {
        const auto remaining=--refs_;
        if(!remaining)delete this;
        return remaining;
    }
};

struct Vst3EditorMessageGate {
    void *owner;
    std::optional<double> (*retainParameter)(void *,ParamID,double);
};
class HostAttributeList final : public OwnedHostObject<IAttributeList,IAttributeList_iid> {
    using Text=std::basic_string<TChar>;
    using Binary=std::vector<std::uint8_t>;
    std::weak_ptr<const Vst3EditorMessageGate> editorGate_;
    std::map<std::string,std::variant<int64,double,Text,Binary>,std::less<>> values_;
    template<class T>
    tresult replace(AttrID id,T value) {
        if(!id)return kInvalidArgument;
        try{values_.insert_or_assign(id,std::move(value));}
        catch(const std::bad_alloc &){return kOutOfMemory;}
        return kResultOk;
    }
    template<class T>
    const T *find(AttrID id) const {
        if(!id)return nullptr;
        const auto at=values_.find(id);
        return at==values_.end()?nullptr:std::get_if<T>(&at->second);
    }
public:
    explicit HostAttributeList(std::weak_ptr<const Vst3EditorMessageGate> gate={}):editorGate_(std::move(gate)){}
    bool editorParameterMessage=false;
    tresult PLUGIN_API setInt(AttrID id,int64 value) override {return replace(id,value);}
    tresult PLUGIN_API getInt(AttrID id,int64 &value) override {
        if(const auto *stored=find<int64>(id)){value=*stored;return kResultOk;}
        return id?kResultFalse:kInvalidArgument;
    }
    tresult PLUGIN_API setFloat(AttrID id,double value) override {return replace(id,value);}
    tresult PLUGIN_API getFloat(AttrID id,double &value) override {
        if(const auto *stored=find<double>(id)){
            value=*stored;
            if(editorParameterMessage && !std::strcmp(id,"value")){
                const auto *direction=find<int64>("__daf_msg_target__");
                const auto *parameter=find<int64>("rindex");
                if(direction && *direction==1 && parameter && *parameter>=0 && *parameter<=UINT32_MAX)
                    if(const auto gate=editorGate_.lock())
                        if(const auto retained=gate->retainParameter(gate->owner,ParamID(*parameter),value))
                            value=*retained;
            }
            return kResultOk;
        }
        return id?kResultFalse:kInvalidArgument;
    }
    tresult PLUGIN_API setString(AttrID id,const TChar *value) override {
        if(!id || !value)return kInvalidArgument;
        try{return replace(id,Text(value));}catch(const std::bad_alloc &){return kOutOfMemory;}
    }
    tresult PLUGIN_API getString(AttrID id,TChar *value,uint32 bytes) override {
        const auto capacity=bytes/sizeof(TChar);
        if(!id || !value || !capacity)return kInvalidArgument;
        const auto *stored=find<Text>(id);
        if(!stored)return kResultFalse;
        const auto copied=std::min(stored->size(),capacity-1);
        std::copy_n(stored->data(),copied,value);
        value[copied]=0;
        return kResultOk;
    }
    tresult PLUGIN_API setBinary(AttrID id,const void *data,uint32 bytes) override {
        if(!id || (!data && bytes))return kInvalidArgument;
        try{
            Binary value(bytes);
            if(bytes)std::memcpy(value.data(),data,bytes);
            return replace(id,std::move(value));
        }catch(const std::bad_alloc &){return kOutOfMemory;}
    }
    tresult PLUGIN_API getBinary(AttrID id,const void *&data,uint32 &bytes) override {
        if(const auto *stored=find<Binary>(id)){
            data=stored->data();
            bytes=uint32(stored->size());
            return kResultOk;
        }
        return id?kResultFalse:kInvalidArgument;
    }
};

class HostMessage final : public OwnedHostObject<IMessage,IMessage_iid> {
    std::string id_;
    HostAttributeList *attributes_;
public:
    explicit HostMessage(std::weak_ptr<const Vst3EditorMessageGate> gate):attributes_(new HostAttributeList(std::move(gate))){}
    ~HostMessage() override {attributes_->release();}
    FIDString PLUGIN_API getMessageID() override {return id_.empty()?nullptr:id_.c_str();}
    void PLUGIN_API setMessageID(FIDString id) override {
        try{id_=id?id:"";}catch(const std::bad_alloc &){}
        attributes_->editorParameterMessage=id_=="parameter-set";
    }
    IAttributeList *PLUGIN_API getAttributes() override {return attributes_;}
};

class HostApplication final : public IHostApplication {
  public:
    std::shared_ptr<const Vst3EditorMessageGate> editorGate;
    CW_UNKNOWN(IHostApplication)
    tresult PLUGIN_API getName(String128 name) override {
        const char16 title[] = u"Centweave";
        std::copy(std::begin(title), std::end(title), name);
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(TUID classId,TUID interfaceId,void **out) override {
        if(!out)return kInvalidArgument;
        *out=nullptr;
        if(std::memcmp(classId,interfaceId,sizeof(TUID)))return kNoInterface;
        try{
            if(!std::memcmp(classId,IMessage_iid,sizeof(TUID)))*out=static_cast<IMessage *>(new HostMessage(editorGate));
            else if(!std::memcmp(classId,IAttributeList_iid,sizeof(TUID)))*out=static_cast<IAttributeList *>(new HostAttributeList);
        }catch(const std::bad_alloc &){return kOutOfMemory;}
        return *out?kResultOk:kNoInterface;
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
    std::array<bool, 1024> modeRelease{};
    std::array<float, 1024> noteOnFallbackCents{};
    int32 count = 0;
    std::size_t reserved=0;
    std::size_t available() const noexcept {return values.size()-count-reserved;}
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
        if (!available())
            return kResultFalse;
        modeRelease[count]=false;
        noteOnFallbackCents[count]=0;
        values[count++] = event;
        return kResultOk;
    }
};
namespace {
// The loader handle identifies the binary even when instances use different
// paths to it. Only instance lifecycle owners acquire or release a module.
class Vst3Module {
#ifdef __APPLE__
    using ModuleBinary=MacPluginModule;
#else
    using ModuleBinary=SharedLibrary;
#endif
    struct Entry {
        explicit Entry(ModuleBinary binary) : binary(std::move(binary)) {}
        void initialize() {
#ifdef _WIN32
            if (auto init = reinterpret_cast<bool (*)()>(binary.symbol("InitDll")); init && !init())
                throw std::runtime_error("VST3 InitDll failed");
#elif defined(__APPLE__)
            const auto init=reinterpret_cast<bool (*)(CFBundleRef)>(binary.symbol("bundleEntry"));
            if(!binary.bundle() || !init || !binary.symbol("bundleExit") || !init(binary.bundle()))
                throw std::runtime_error("VST3 bundleEntry failed");
#else
            if (auto init = reinterpret_cast<bool (*)(void *)>(binary.symbol("ModuleEntry"));
                !init || !init(binary.handle()))
                throw std::runtime_error("VST3 ModuleEntry failed");
#endif
            entered = true;
            auto getFactory = reinterpret_cast<IPluginFactory *(PLUGIN_API *)()>(binary.symbol("GetPluginFactory"));
            if (!getFactory || (factory = getFactory()) == nullptr)
                throw std::runtime_error("VST3 factory unavailable");
#ifdef _WIN32
            if (!binary.pin())
                throw std::runtime_error("Cannot retain VST3 module for Windows callbacks");
#endif
        }
        ~Entry() {
            if (factory) factory->release();
            if (!entered) return;
#ifdef _WIN32
            if (auto exit = reinterpret_cast<bool (*)()>(binary.symbol("ExitDll"))) exit();
#elif defined(__APPLE__)
            if(auto exit=reinterpret_cast<bool (*)()>(binary.symbol("bundleExit")))exit();
#else
            if (auto exit = reinterpret_cast<bool (*)()>(binary.symbol("ModuleExit"))) exit();
#endif
        }

        ModuleBinary binary;
        IPluginFactory *factory = nullptr;
#ifdef _WIN64
        // SDK loops share this factory. Allow same-thread reentry from native messages.
        std::recursive_mutex factoryMutex;
#endif
        std::size_t leases = 0;
        bool entered = false;
    };
    struct Registry {
        std::mutex mutex;
#ifdef CW_WIN64_PLUGIN_CONTEXT
        // Instance loops can disappear in any order. The binary, its shared
        // factory and the final ExitDll need a single, longer-lived owner.
        // A standalone worker already provides its own SDK message loop.
        std::unique_ptr<DirectPluginThread> loader;
        Registry(){
            if(!PluginLocalContext::workerOwner){
                loader=std::make_unique<DirectPluginThread>();
                loader->start();
            }
        }
#endif
        std::map<void *, Entry> modules;
        void edit(auto &&task){
#ifdef CW_WIN64_PLUGIN_CONTEXT
            // Do not hold the registry mutex while waiting for another STA.
            // This loop never dispatches back to the individual SDK queues.
            if(loader){loader->invoke(task);return;}
#endif
            std::lock_guard lock(mutex);
            task();
        }
    };
    static Registry &registry() {
        static Registry registry;
        return registry;
    }
    Entry *entry_ = nullptr;

public:
    explicit Vst3Module(const std::filesystem::path &path) {
        auto &state = registry();
        state.edit([&]{load(state,path);});
    }
private:
    void load(Registry &state,const std::filesystem::path &path) {
        ModuleBinary binary(path);
#ifdef __APPLE__
        if (!binary.bundle()) throw std::runtime_error("Cannot load macOS VST3 bundle");
#else
        if (!binary.loaded()) throw std::runtime_error("Cannot load x64 VST3 module");
#endif
        auto [position, inserted] = state.modules.try_emplace(binary.handle(), std::move(binary));
        if (inserted) {
            try {
                position->second.initialize();
            } catch (...) {
                state.modules.erase(position);
                throw;
            }
        }
        entry_ = &position->second;
        ++entry_->leases;
    }
public:
    Vst3Module(const Vst3Module &) = delete;
    Vst3Module &operator=(const Vst3Module &) = delete;
    ~Vst3Module() { reset(); }

    // The lease keeps Entry alive. Never hold the registry lock or dispatch
    // to another owner here. Component and controller setup run after return.
    int findAudioClass(int index,PClassInfo &info) const {
#ifdef _WIN64
        std::lock_guard lock(entry_->factoryMutex);
#endif
        auto *factory=entry_->factory;
        int audioIndex=0;
        for(int i=0;i<factory->countClasses();++i){
            PClassInfo candidate{};
            factory->getClassInfo(i,&candidate);
            if(std::strcmp(candidate.category,"Audio Module Class")==0 && audioIndex++==index){
                info=candidate;
                return i;
            }
        }
        throw std::runtime_error("VST3 audio class unavailable");
    }
    bool classInfo(int index,PClassInfo2 &detail) const {
#ifdef _WIN64
        std::lock_guard lock(entry_->factoryMutex);
#endif
        IPluginFactory2 *factory=nullptr;
        if(entry_->factory->queryInterface(IPluginFactory2_iid,reinterpret_cast<void **>(&factory))!=kResultOk ||
           !factory)return false;
        const auto result=factory->getClassInfo2(index,&detail);
        factory->release();
        return result==kResultOk;
    }
#ifdef _WIN32
    bool classInfo(int index,PClassInfoW &detail) const {
#ifdef _WIN64
        std::lock_guard lock(entry_->factoryMutex);
#endif
        IPluginFactory3 *factory=nullptr;
        if(entry_->factory->queryInterface(IPluginFactory3_iid,reinterpret_cast<void **>(&factory))!=kResultOk ||
           !factory)return false;
        const auto result=factory->getClassInfoUnicode(index,&detail);
        factory->release();
        return result==kResultOk;
    }
#endif
    tresult createInstance(FIDString cid,FIDString iid,void **out) const {
#ifdef _WIN64
        std::lock_guard lock(entry_->factoryMutex);
#endif
        return entry_->factory->createInstance(cid,iid,out);
    }

    void reset() {
        if (!entry_) return;
        auto &state = registry();
        state.edit([&]{
            if (--entry_->leases == 0) state.modules.erase(entry_->binary.handle());
        });
        entry_ = nullptr;
    }
};
} // namespace
class Vst3Instrument : public IInstrument, public PluginPitchReceiver {
    SharedPitchParts<Vst3Instrument> parts_;
    bool sharedWheel_=false;
    struct PianoSource {
        std::filesystem::path path;
        int index;
        std::uint64_t presetRevision=0;
        ParamID pedalNoise=kNoParamId;
        bool sounding=false;
        unsigned settleFrames=0;
    };
    std::optional<PianoSource> pianoSource_;
    Vst3Instrument *pianoReserve() const noexcept {
        return pianoSource_ && !parts_.empty()?parts_.begin()->get():nullptr;
    }
    std::optional<PluginTransportSound> transportSound_;
#ifdef CW_WIN64_PLUGIN_CONTEXT
    std::optional<PluginLocalContext> renderContext_;
    bool firstProcessPending_=true;
    // A dormant latency-restart receiver has no active buses yet. Retain
    // only its factory arguments until it actually replaces the instrument.
    struct PendingPitchParts {std::filesystem::path path;int index;};
    std::unique_ptr<PendingPitchParts> pendingPitchParts_;
#endif
    ParamID singleWheel_=kNoParamId;
    double wheelRange_=2;
    std::optional<double> pendingBend_;
    int32 processMode_ = kRealtime;
    std::atomic<bool> restart_{false}, stateDirty_{false};
    std::atomic<std::uint32_t> preparedLatency_{0};
    bool activating_ = false;
    struct ActivationScope {
        bool &active;
        explicit ActivationScope(bool &flag) : active(flag) { active = true; }
        ~ActivationScope() { active = false; }
    };
    // Publish only after successful activation on the lifecycle owner.
    void publishActivatedLatency() {
        preparedLatency_.store(processor_->getLatencySamples(),std::memory_order_release);
    }
    Vst3Module module_;
    IComponent *component_ = nullptr;
    IAudioProcessor *processor_ = nullptr;
    IEditController *controller_ = nullptr;
    IPlugView *view_ = nullptr;
    IConnectionPoint *componentConnection_ = nullptr, *controllerConnection_ = nullptr;
    HostApplication host_;
    Vst3ComponentHandler handler_;
    std::vector<ParamID> deferredEditorParameters_;
    std::vector<ParamID> automatable_;
    struct ParameterShape {
        ParamID id;int32 steps,unit,flags;double defaultValue;
        int32 index;
        bool operator==(const ParameterShape &other)const{
            // Order and defaults are presentation data. The automation
            // contract comes from IDs, step counts, units and capabilities.
            return id==other.id && steps==other.steps && unit==other.unit &&
                flags==other.flags;
        }
    };
    std::vector<ParameterShape> parameterShapes_; // Metadata owner only, never read on audio.
    bool parameterShapesValid_=false,classifyingTitles_=false;
    std::atomic<bool> presentationChanged_{false},pendingTitleCheck_{false};
    std::atomic<std::uint64_t> displayParameterRevision_{1};
    std::uint64_t displayCatalogRevision_=0;
    std::vector<PluginParameter> displayCatalog_;
    static ParameterShape parameterShape(const ParameterInfo &info,int32 index){
        return {info.id,info.stepCount,info.unitId,info.flags&~ParameterInfo::kIsHidden,info.defaultNormalizedValue,index};
    }
    bool presentationOnlyTitles(){
        if(currentThreadId()!=metadataThread_ || !parameterShapesValid_ || classifyingTitles_ || !controller_)return false;
        classifyingTitles_=true;struct Finish{bool &flag;~Finish(){flag=false;}} finish{classifyingTitles_};
        try{
            const auto count=controller_->getParameterCount();
            if(count<0 || std::size_t(count)!=parameterShapes_.size())return false;
            std::vector<ParameterShape> next;next.reserve(count);
            for(int32 i=0;i<count;++i){ParameterInfo info{};if(controller_->getParameterInfo(i,info)!=kResultOk)return false;next.push_back(parameterShape(info,i));}
            std::sort(next.begin(),next.end(),[](const auto &a,const auto &b){return a.id<b.id;});
            // Queries may themselves notify a mapping/structure change. Never
            // acknowledge such a nested request as a harmless title update.
            return !metadataReasons_.load(std::memory_order_acquire) && next==parameterShapes_;
        }catch(...){return false;} // SDK callbacks must retain the restart barrier on failure.
    }
    MidiCCCapabilities midiCC_;
    std::array<std::array<ParamID,128>,16> midiCCMapping_{};
    std::vector<ParamID> midiMappedIds_,midiOrderedIds_;
    struct ProgramParameter {ParamID id=UINT32_MAX;int32 steps=0;};
    std::array<ProgramParameter,16> programParameters_{};
    MidiProgramCapabilities midiPrograms_{};
    bool dexed101_=false,duskEq106_=false;
    bool dexedNeedsGridSync_=true;
    unsigned dexedDspPhase_=0;
    std::int64_t eventProjectFrame_=-1;
    std::optional<std::int64_t> transportSamplePosition_;
    bool nativeStateRestored_=false;
    bool awaitingRestartState_=false;
    bool restoringInitialParameterSnapshot_=false;
    std::atomic<bool> programsInvalid_{false};
    std::atomic<std::uint64_t> midiMappingRevision_{0},preparedMidiMappingRevision_{0};
    std::atomic<int32> metadataReasons_{0};
    const std::uint64_t metadataThread_=currentThreadId();
    bool stateRestoreFault_=false;
    std::atomic<bool> commandFlushFault_{false};
    bool refreshingMetadata_=true; // Exclusive owner lifecycle, never set from audio.
    bool loadingStateData_=false; // Only read and written by the metadata owner.
    bool midiMappingValid() const {
        return preparedMidiMappingRevision_.load(std::memory_order_acquire)==midiMappingRevision_.load(std::memory_order_acquire);
    }
    bool programMetadataValid() const {
        return !programsInvalid_.load(std::memory_order_acquire) && midiMappingValid();
    }
    bool obsoleteParameter(ParamID id) const {
        if(metadataReasons_.load(std::memory_order_acquire)&kParamTitlesChanged)return true;
        if(!midiMappingValid() && std::binary_search(midiMappedIds_.begin(),midiMappedIds_.end(),id))return true;
        return !programMetadataValid() &&
            std::any_of(programParameters_.begin(),programParameters_.end(),[&](const auto &p){return p.id!=UINT32_MAX && p.id==id;});
    }
    void cacheProgramParameters(){
        programParameters_={};midiPrograms_={};
        midiPrograms_.restoreSettleMs=std::uint16_t(nativeStateRestored_ && dexed101_?dexed101RestoreSettleMs:0);
        midiPrograms_.restorableProgramSnapshot=dexed101_;
        if(!controller_ || !component_ || component_->getBusCount(kEvent,kInput)<=0)return;
        IUnitInfo *units=nullptr;
        if(controller_->queryInterface(IUnitInfo_iid,reinterpret_cast<void **>(&units))!=kResultOk || !units)return;
        struct Release {IUnitInfo *p;~Release(){p->release();}} release{units};
        BusInfo bus{};if(component_->getBusInfo(kEvent,kInput,0,bus)!=kResultOk)return;
        for(int32 channel=0;channel<std::clamp(bus.channelCount,0,16);++channel){
            UnitID unit=kRootUnitId;
            if(units->getUnitByBus(kEvent,kInput,0,channel,unit)!=kResultOk)continue;
            ProgramListID list=kNoProgramListId;
            for(int32 i=0;i<units->getUnitCount();++i){UnitInfo info{};if(units->getUnitInfo(i,info)==kResultOk && info.id==unit){list=info.programListId;break;}}
            if(list==kNoProgramListId)continue;
            int32 count=0;
            for(int32 i=0;i<units->getProgramListCount();++i){ProgramListInfo info{};if(units->getProgramListInfo(i,info)==kResultOk && info.id==list){count=info.programCount;break;}}
            if(count<=0)continue;
            ProgramParameter selected{};bool ambiguous=false;
            for(int32 i=0;i<controller_->getParameterCount();++i){
                ParameterInfo info{};if(controller_->getParameterInfo(i,info)!=kResultOk || info.unitId!=unit || !(info.flags&ParameterInfo::kIsProgramChange) || (info.flags&ParameterInfo::kIsReadOnly) || info.stepCount<0 || std::int64_t(info.stepCount)+1!=count)continue;
                if(selected.id!=UINT32_MAX){ambiguous=true;break;}selected={info.id,info.stepCount};
            }
            if(!ambiguous && selected.id!=UINT32_MAX){programParameters_[channel]=selected;midiPrograms_.counts[channel]=std::uint16_t(std::min(count,128));}
        }
    }
    MidiParameterState midiControls_;
    std::atomic<bool> controllerError_{false};
    bool midiControlOrderRejected_=false;
    PluginEventClock eventClock_;
    struct Gesture {
        std::atomic<bool> active{false};
        std::atomic<std::uint32_t> latched{0};
    };
    std::unique_ptr<Gesture[]> gestures_;
    std::atomic<std::uint32_t> editorReadGuard_{0};
    std::atomic<std::uint32_t *> sharedEditorGuard_{nullptr};
    std::uint32_t curveGuard() const noexcept {
        // Insert automation can arrive before the next block's guard. Honor
        // the current editor token, including release and a switch to Touch.
        if(auto *shared=sharedEditorGuard_.load(std::memory_order_acquire))
            return std::atomic_ref(*shared).load(std::memory_order_acquire);
        return editorReadGuard_.load(std::memory_order_acquire);
    }
    Gesture *gestureFor(ParamID id) const noexcept {
        if(!gestures_)return nullptr;
        const auto parameter=std::lower_bound(automatable_.begin(),automatable_.end(),id);
        return parameter!=automatable_.end() && *parameter==id?&gestures_[parameter-automatable_.begin()]:nullptr;
    }
    Parameters automationParameters_{0};
    // At offset zero a curve can supersede MIDI or a manual edit in the same
    // slot. Keep that earlier point until the audio owner has copied GUI edits.
    std::array<std::optional<double>,512> curveOverrides_{};
    // Action-mapped CCs are commands, not a last-value parameter curve.
    // Retain repeats and cross-parameter order until the next audio render.
    std::array<MidiParameterValue,maxMidiCCBatch> orderedMidiParameters_{};
    std::array<bool,maxMidiCCBatch> orderedCurves_{};
    std::size_t orderedMidiCount_=0;
    ParameterFeedback feedback_;
    std::atomic<bool> parameterFeedbackPending_{false};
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
    int firstUnsubmittedNoteId_=1;
    unsigned eventChannels_=0;
    bool explicitModeRelease_=false,sixSines121_=false;
    bool noteExpressionSynthUnreportedTail_=false;
    bool magical8bit110_=false,rasterToneMemberPitch_=false,rasterToneOldPitch_=false,pianoteq9_=false;
    struct PitchWheelMember {
        ParamID bend=kNoParamId;
        unsigned value=8192;
        std::uint64_t tailUntil=0;
    };
    std::array<PitchWheelMember,16> pitchMembers_{};
    ParamID magicalBendRange_=kNoParamId,magicalRelease_=kNoParamId,magicalVolumeEnvelope_=kNoParamId;
    std::atomic<unsigned> magicalBendSemitones_{0};
    std::atomic<std::uint64_t> magicalReleaseFrames_{0};
    std::atomic<bool> magicalCustomRelease_{true};
    std::uint64_t pitchWheelClock_=0;
    std::array<const float *,32> inputSources_{};
    struct Voice {
        std::uint64_t id = 0;
        int noteId = 0, key = 0, channel = 0;
        MidiControlAddress owner{UINT64_MAX,0};
        double noteOnSemitones=0;
        bool mappedPitch=false;
        bool released=false;
        std::uint64_t releaseFrames=0;
        bool fixedPitch=false;
        bool sostenutoCaptured=false;
    };
    std::array<Voice, 128> voices_{};
    std::array<bool,16> pitchDamper_{},pitchSostenuto_{};
    std::uint32_t explicitPitchChannels_=0;
    void rememberPitchController(unsigned channel,unsigned cc) noexcept {
        // Pedals already have transient ownership below. Other controller
        // values can persist after Note Off and must keep their channel.
        if(mappedNotePitch() && channel && cc!=64 && cc!=66 && cc!=121)
            explicitPitchChannels_|=1u<<channel;
    }
    bool mappedNotePitch() const noexcept {return !unbentKeys_ && (magical8bit110_ || rasterToneMemberPitch_ || pianoteq9_ || pitchAdjustment_.mappedVst3);}
    bool foreignPitchMember(unsigned channel) const noexcept {
        // Channel zero is never lent to another source. Its own release
        // must not block a pedal-up arriving at that same sample.
        return channel && mappedNotePitch() && (pitchMembers_[channel].tailUntil>pitchWheelClock_ ||
            std::ranges::any_of(voices_,[channel](const auto &voice){
                return voice.id && voice.mappedPitch && voice.channel==int(channel) && voice.owner.channel!=channel;
            }));
    }
    void cacheMagicalParameter(ParamID id,double value) noexcept {
        if(id==kNoParamId || !std::isfinite(value) || value<0 || value>1)return;
        if(id==magicalBendRange_)
            magicalBendSemitones_.store(unsigned(std::lround(value*24)),std::memory_order_relaxed);
        if(id==magicalRelease_)
            magicalReleaseFrames_.store(std::uint64_t(std::ceil(rate_*5*value*value)),std::memory_order_relaxed);
        if(id==magicalVolumeEnvelope_)
            magicalCustomRelease_.store(value>.5,std::memory_order_relaxed);
    }
    static constexpr ParamID magicalJuceId(std::string_view text) noexcept {
        ParamID id=0;
        for(char c:text)id=id*31+unsigned(c);
        return id&0x7fffffffu;
    }
    std::optional<unsigned> mappedWheel(double semitones) const {
        semitones=pitchAdjustment_.offset(semitones);
        const auto range=(rasterToneMemberPitch_ || pianoteq9_ || pitchAdjustment_.mappedVst3)?
            2u:magicalBendSemitones_.load(std::memory_order_relaxed);
        if(!mappedNotePitch() || !midiMappingValid())return {};
        // JUCE's MIDI wrapper converts normalized values back to 14-bit MIDI.
        return Vst3PianoWheels::wheel(semitones,range);
    }
    bool sendMemberWheel(PitchWheelMember &member,unsigned bend) {
        const MidiParameterValue parameter{member.bend,double(bend)/16383};
        if(member.bend==kNoParamId || !enqueueMidiParameters({&parameter,1}))return false;
        member.value=bend;
        return true;
    }
    std::optional<unsigned> pitchWheelMember(double semitones,unsigned sourceChannel,int key=-1,bool fixedPitch=false,
                                             bool *exhausted=nullptr) {
        const auto wheel=mappedWheel(semitones);
        if(!wheel)return {};
        const auto bend=*wheel;
        const bool piano=pianoteq9_ && !sourceChannel && key>=0 && !pitchSostenuto_[0];
        Vst3PianoWheels use;
        if(piano && pitchDamper_[0]){
            use.protectedChannels=explicitPitchChannels_;
            Voice *strike=nullptr;
            for(auto &v:voices_)if(v.id){
                use.observe(unsigned(v.channel),v.owner.channel,v.mappedPitch && v.released,v.mappedPitch && v.fixedPitch);
                if(v.sostenutoCaptured || (v.key==key && (!v.released || pitchMembers_[v.channel].value!=bend)))
                    use.protectedChannels|=1u<<v.channel;
                if(v.key==key && v.mappedPitch && v.released && !v.owner.channel &&
                   pitchMembers_[v.channel].value==bend)strike=&v;
            }
            for(unsigned ch=0;ch<pitchMembers_.size();++ch)
                if((ch && pitchDamper_[ch]) || pitchSostenuto_[ch] ||
                   pitchMembers_[ch].bend==kNoParamId || pitchMembers_[ch].tailUntil>pitchWheelClock_)
                    use.protectedChannels|=1u<<ch;
            // Finish the old key event immediately before re-striking the
            // same string. The native damper stays down and the wheel stays
            // fixed. Reserve space for both events before changing ownership.
            if(strike && (use.canRestrike(unsigned(strike->channel)) ||
                          (fixedPitch && use.canShare(unsigned(strike->channel)))) && events_.available()>=2){
                auto release=noteOffEvent(*strike);
                if(events_.addEvent(release)!=kResultOk)return {};
                const auto output=unsigned(strike->channel);
                rememberMappedRelease(*strike);
                *strike={};
                return output;
            }
            // Reserve independent wheels for different pitches and for
            // expressive notes. Never join an overlapping copy of this key.
            if(fixedPitch && !strike)
                if(auto match=use.matching(bend,pitchMembers_))return match;
        }
        std::optional<unsigned> matchingTail;
        for(unsigned channel=unsigned(pitchMembers_.size()-1);channel>0;--channel){
            auto &member=pitchMembers_[channel];
            if(channel==sourceChannel || member.bend==kNoParamId || (explicitPitchChannels_&(1u<<channel)) ||
               pitchDamper_[channel] || pitchSostenuto_[channel] ||
               (member.tailUntil>pitchWheelClock_ && member.value!=bend) ||
               std::ranges::any_of(voices_,[channel](const auto &voice){
                   return voice.id && (voice.channel==int(channel) || voice.owner.channel==channel);
               }))
                continue;
            // Prefer an idle wheel so a later change cannot bend an old tail.
            if(member.tailUntil>pitchWheelClock_){
                if(!matchingTail)matchingTail=channel;
                continue;
            }
            if(!sendMemberWheel(member,bend))return {};
            return channel;
        }
        if(matchingTail && sendMemberWheel(pitchMembers_[*matchingTail],bend))return matchingTail;
        if(piano && pitchMembers_[0].bend!=kNoParamId){
            // Pianoteq exposes an independent wheel on the source channel
            // as well. Keep it in reserve until all other members are busy.
            auto &origin=pitchMembers_[0];
            if(origin.tailUntil<=pitchWheelClock_ &&
               std::ranges::none_of(voices_,[](const Voice &v){return v.id && !v.channel;})){
                if(sendMemberWheel(origin,bend))return 0;
            }else if(pitchDamper_[0]){
                // No exact wheel. The fallback only borrows a stationary
                // wheel without moving it, so a prepared reserve may still
                // take the attack instead without affecting older keys.
                const auto nearest=use.nearestHeld(bend,pitchMembers_);
                if(exhausted && fixedPitch && pitchMembers_[nearest.value_or(0)].value!=bend)
                    *exhausted=true;
                return nearest;
            }
        }
        return {};
    }
    void rememberMappedRelease(const Voice &voice) noexcept {
        if(!voice.mappedPitch)return;
        // The processor can continue responding to this wheel during its
        // release envelope. Reuse the previous value during that time.
        auto &member=pitchMembers_[voice.channel];
        // RasterTone latches the wheel on Note Off, after the current block
        // has delivered that event. Magical8bitPlug2 hears later wheel moves.
        const auto end=magical8bit110_ && magicalCustomRelease_.load(std::memory_order_relaxed)?
            UINT64_MAX:pitchWheelClock_+voice.releaseFrames+1;
        member.tailUntil=std::max(member.tailUntil,end);
    }
    void updatePitchMemberPedal(unsigned channel,unsigned cc,unsigned value) {
        if(!mappedNotePitch() || (cc!=64 && cc!=66 && cc!=121))return;
        if(auto *part=pianoReserve())part->updatePitchMemberPedal(channel,cc,value);
        const bool down=value>=64;
        if(cc==64 || cc==121)pitchDamper_[channel]=cc==64 && down;
        if(cc==66 || cc==121){
            if(cc==66 && down && !pitchSostenuto_[channel]){
                // Several fixed notes can now occupy the same wheel. Capture
                // only keys held at the instant CC66 goes down.
                for(auto &voice:voices_)if(voice.id && voice.owner.channel==channel &&
                    voice.mappedPitch && !voice.released)voice.sostenutoCaptured=true;
            }else if(!down || cc==121){
                for(auto &voice:voices_)if(voice.id && voice.owner.channel==channel && voice.mappedPitch)
                    voice.sostenutoCaptured=false;
            }
            pitchSostenuto_[channel]=cc==66 && down;
        }
        for(auto &voice:voices_)if(voice.id && voice.owner.channel==channel && voice.mappedPitch && voice.released &&
            !pitchDamper_[channel] && !voice.sostenutoCaptured)noteOff(voice.id);
    }
    struct NoteExpressionRoute {
        NoteExpressionTypeID type = kInvalidTypeID;
        double minimum = 0, maximum = 1;
        bool onsetOnly = false;
        int32 stepCount = 0;
    };
    struct ChannelNoteExpressions {
        NoteExpressionRoute pressure, brightness, tuning, pan;
    };
    std::array<ChannelNoteExpressions, 16> noteExpressions_{};
    bool pressure_ = false, brightness_ = false, notePan_ = false;

    bool noteExpressionMappingValid() const noexcept {
        return !(metadataReasons_.load(std::memory_order_acquire) & kNoteExpressionChanged);
    }
    bool sendNoteExpression(std::uint64_t id, double value,
                            NoteExpressionRoute ChannelNoteExpressions::*route) {
        if (!id || !std::isfinite(value) || value < 0 || value > 1 || !noteExpressionMappingValid())
            return false;
        if(auto *part=pianoReserve();part && part->isNoteHeld(id))
            return part->sendNoteExpression(id,value,route);
        const auto voice = std::find_if(voices_.begin(), voices_.end(),
                                        [id](const auto &v) { return v.id == id; });
        if (voice == voices_.end())
            return false;
        const auto &target = noteExpressions_[voice->channel].*route;
        if (target.type == kInvalidTypeID) return false;
        if (target.onsetOnly) {
            const auto pending = std::span(events_.values).first(std::size_t(events_.count));
            if (std::ranges::none_of(pending, [&](const Event &event) {
                return event.type == Event::kNoteOnEvent && event.noteOn.noteId == voice->noteId;
            })) return false;
        }
        if (target.stepCount > 0)
            value = std::round(value * target.stepCount) / target.stepCount;
        Event event{};
        event.type = Event::kNoteExpressionValueEvent;
        event.noteExpressionValue = {
            target.type, voice->noteId, std::lerp(target.minimum, target.maximum, value)};
        return events_.addEvent(event) == kResultOk;
    }
    std::array<Event,128> damperNoteOffs_{};
    std::size_t damperNoteOffDue_=0;
    bool damperDownQueued(int channel) const noexcept {
        if(!sixSines121_ || !midiMappingValid() || !midiCC_.supports(channel,64))return false;
        const auto id=midiCCMapping_[channel][64];
        const auto guard=curveGuard();
        for(auto index=orderedMidiCount_;index>0;--index)
            if(orderedMidiParameters_[index-1].id==id &&
               (!orderedCurves_[index-1] || !parameterLatched(id,guard)))
                return orderedMidiParameters_[index-1].value>=.5;
        const auto end=automationParameters_.values.begin()+automationParameters_.count;
        const auto found=std::find_if(automationParameters_.values.begin(),end,[id](const auto &queue){return queue.id==id;});
        if(found==end)return false;
        const auto curve=curveOverrides_[found-automationParameters_.values.begin()];
        if(curve && !parameterLatched(id,guard))return *curve>=.5;
        return found->pointCount && found->points[0].offset==0 && found->points[0].value>=.5;
    }
    void submitDamperNoteOffs(std::size_t count,int offset) noexcept {
        if(!count)return;
        const auto total=events_.reserved;
        events_.reserved-=count;
        for(std::size_t i=0;i<count;++i){
            auto &event=damperNoteOffs_[i];event.sampleOffset=offset;
            if(events_.addEvent(event)!=kResultOk)processingError_.store(true);
        }
        std::move(damperNoteOffs_.begin()+count,damperNoteOffs_.begin()+total,damperNoteOffs_.begin());
        damperNoteOffDue_=0;
    }
    static Event noteOffEvent(const Voice &v) noexcept {
        Event e{};
        e.type=Event::kNoteOffEvent;
        e.noteOff.channel=int16(v.channel);
        e.noteOff.pitch=int16(v.key);
        e.noteOff.noteId=v.noteId;
        return e;
    }
    static bool containsMidiChannel(std::uint32_t channels,int channel) noexcept {
        return channel>=0 && channel<16 && (channels&(1u<<channel));
    }
    std::span<const int32> soundOffNoteIds(std::uint32_t channels,std::span<int32> ids) const noexcept {
        std::size_t count=0;
        for(const auto &v:voices_)if(v.id && containsMidiChannel(channels,v.channel))ids[count++]=v.noteId;
        for(int32 i=0;i<events_.count;++i){const auto &e=events_.values[i];
            if(e.type==Event::kNoteOnEvent && containsMidiChannel(channels,e.noteOn.channel))ids[count++]=e.noteOn.noteId;
            else if(e.type==Event::kNoteOffEvent && containsMidiChannel(channels,e.noteOff.channel))ids[count++]=e.noteOff.noteId;
        }
        auto used=ids.first(count);
        std::sort(used.begin(),used.end());
        return used;
    }
    static bool soundOffCovers(const Event &e,std::uint32_t channels,std::span<const int32> ids) noexcept {
        return (e.type==Event::kNoteOnEvent && containsMidiChannel(channels,e.noteOn.channel)) ||
            (e.type==Event::kNoteOffEvent && containsMidiChannel(channels,e.noteOff.channel)) ||
            (e.type==Event::kPolyPressureEvent && containsMidiChannel(channels,e.polyPressure.channel)) ||
            (e.type==Event::kNoteExpressionValueEvent && std::binary_search(ids.begin(),ids.end(),e.noteExpressionValue.noteId));
    }
    void forgetSoundOffVoices(std::uint32_t channels,std::uint32_t explicitRelease) noexcept {
        if(!channels)return;
        std::array<int32,128+1024> ids;
        const auto used=soundOffNoteIds(channels,ids);
        int32 kept=0;
        for(int32 i=0;i<events_.count;++i){const auto &e=events_.values[i];
            const bool killed=soundOffCovers(e,channels,used);
            if(!killed || events_.modeRelease[i]){
                events_.values[kept]=e;
                events_.modeRelease[kept]=events_.modeRelease[i];
                events_.noteOnFallbackCents[kept++]=events_.noteOnFallbackCents[i];
            }
        }
        events_.count=kept;
        for(auto &v:voices_)if(v.id && containsMidiChannel(channels,v.channel)){
            if(explicitRelease&(1u<<v.channel)){
                // The preceding ordered parameter flush applies the original
                // mode command. The typed event also releases plugins that
                // ignore that mode, using their original note identity.
                auto event=noteOffEvent(v);
                const auto slot=events_.count;
                events_.addEvent(event); // The full batch reserved these slots.
                events_.modeRelease[slot]=true;
            }
            v={};
        }
    }
    bool midiAddressAvailable(MidiControlAddress address) const {
        if(!midiMappingValid() || !midiControls_.available(address))return false;
        for(const auto &voice:voices_)if(voice.id && voice.owner!=address &&
            (voice.owner.channel==address.channel || midiControls_.aliases(voice.owner.channel,address.channel)))return false;
        return true;
    }
    Events events_, outputEvents_;
    MidiSysExBuffer sysex_;
    Parameters parameters_{0}, outputParameters_{0};
    struct Change {
        ParamID id;
        ParamValue value;
        std::uint64_t serial;
    };
    // GUI-owner edits are source defaults; CC/automation queues are performance.
    std::uint64_t nextProjectEditSerial_=0;
    std::atomic<std::uint64_t> shadowEditRevision_{0};
    std::atomic<Vst3RestartEditRoute *> restartEditRoute_{nullptr};
    std::array<Change,pluginParameterCapacity> projectEdits_{};
    unsigned projectEditCount_=0;
    unsigned reservedProjectEdits_=0; // Controller owner only, including nested performEdit.
    std::array<Change, 128> changes_{};
    std::atomic<unsigned> read_{0}, write_{0};
    // Protect only replacement of an *already published* tail during a
    // long editor gesture. The audio thread never waits or calls a plugin
    // under this flag. Ordinary SPSC appends don't need it.
    std::atomic_flag copyingEdits_=ATOMIC_FLAG_INIT;
    std::vector<AudioBusBuffers> inputs_, outputs_;
    std::vector<PluginOutputBus> inputInfo_, outputInfo_;
    std::vector<std::optional<SpeakerArrangement>> inputArrangements_, outputArrangements_;
    std::atomic<bool> portNamesPending_{false},portNamesChanged_{false};
    mutable std::mutex portNamesMutex_; // GUI copies while the SDK owner publishes names.
    std::array<std::array<float, 256>, 128> audio_{};
    std::array<float *, 128> pointers_{};
    std::size_t boundAudioChannels_=0;
    void clearAudioBuffers(int frames) noexcept {
        for(auto &channel:std::span(audio_).first(boundAudioChannels_))
            std::fill_n(channel.data(),frames,0.f);
    }
    static std::string busName(const BusInfo &info) {
        const auto end=std::find(std::begin(info.name),std::end(info.name),TChar(0));
        return pathToUtf8(std::filesystem::path(std::u16string(std::begin(info.name),end)));
    }
    std::optional<SpeakerArrangement> busArrangement(BusDirection direction, int32 index) const {
        SpeakerArrangement arrangement{};
        if(processor_->getBusArrangement(direction,index,arrangement)!=kResultOk)return std::nullopt;
        return arrangement;
    }
    bool refreshBusNames(bool adoptNames=true) {
        auto query=[&](BusDirection direction,const auto &layout,const auto &arrangements,auto &names){
            if(component_->getBusCount(kAudio,direction)!=int32(layout.size()))return false;
            for(std::size_t i=0;i<layout.size();++i){
                BusInfo info{};
                const auto &bus=layout[i];
                if(component_->getBusInfo(kAudio,direction,int32(i),info)!=kResultOk ||
                   info.channelCount!=int32(bus.channels) || (info.busType==kMain)!=bus.main ||
                   busArrangement(direction,int32(i))!=arrangements[i])return false;
                names[i]=busName(info);
                if(!adoptNames && names[i]!=bus.name)return false;
            }
            return true;
        };
        std::array<std::string,32> inputs,outputs;
        if(!query(kInput,inputInfo_,inputArrangements_,inputs) ||
           !query(kOutput,outputInfo_,outputArrangements_,outputs))return false;
        if(!adoptNames)return true;
        std::lock_guard lock(portNamesMutex_);
        for(std::size_t i=0;i<inputInfo_.size();++i)inputInfo_[i].name.swap(inputs[i]);
        for(std::size_t i=0;i<outputInfo_.size();++i)outputInfo_[i].name.swap(outputs[i]);
        return true;
    }
    void buses(BusDirection dir) {
        auto &buffers = dir == kInput ? inputs_ : outputs_;
        auto &arrangements = dir == kInput ? inputArrangements_ : outputArrangements_;
        arrangements.clear();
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
                metadata.push_back({std::uint32_t(i),busName(info),std::uint32_t(info.channelCount),info.busType==kMain,false});
            }
            auto &b = buffers[i];
            b.numChannels = info.channelCount;
            b.channelBuffers32 = pointers_.data() + offset;
            for (int c = 0; c < info.channelCount; ++c)
                pointers_[offset + c] = audio_[offset + c].data();
            offset += info.channelCount;
            if(component_->activateBus(kAudio,dir,i,true)!=kResultOk)
                throw std::runtime_error("VST3 audio bus activation failed");
            arrangements.push_back(busArrangement(dir,i));
        }
        // Both directions occupy one contiguous prefix. Recompute it
        // whenever a newly activated layout binds its channel pointers.
        boundAudioChannels_=std::size_t(offset);
    }
    void scanNoteExpression() {
        expression_ = pressure_ = brightness_ = notePan_ = false;
        noteExpressions_ = {};
        INoteExpressionController *expression = nullptr;
        if (!controller_ ||
            controller_->queryInterface(INoteExpressionController_iid,
                                        reinterpret_cast<void **>(&expression)) != kResultOk ||
            !expression)
            return;

        INoteExpressionPhysicalUIMapping *physical = nullptr;
        if (controller_->queryInterface(INoteExpressionPhysicalUIMapping_iid,
                                        reinterpret_cast<void **>(&physical)) != kResultOk)
            physical = nullptr;
        // The host and worker report an instance-wide capability. Cache each
        // channel's route, and advertise it only when every input channel has one.
        pressure_ = brightness_ = eventChannels_ != 0;
        for (unsigned channel = 0; channel < std::max(1u, eventChannels_); ++channel) {
            PhysicalUIMap mappings[] = {{kPUIPressure, kInvalidTypeID},
                                        {kPUIYMovement, kInvalidTypeID}};
            PhysicalUIMapList mappingList{2, mappings};
            const auto midiChannel = static_cast<int16>(channel);
            const bool mapped = physical &&
                physical->getPhysicalUIMapping(0, midiChannel, mappingList) == kResultOk;
            NoteExpressionRoute pressure, brightness, slide, tuning, pan;
            const int32 count = expression->getNoteExpressionCount(0, midiChannel);
            for (int32 i = 0; i < count; ++i) {
                NoteExpressionTypeInfo info{};
                if (expression->getNoteExpressionInfo(0, midiChannel, i, info) != kResultOk)
                    continue;
                const auto &desc = info.valueDesc;
                const bool scalarType = info.typeId <= kBrightnessTypeID ||
                    (info.typeId >= kCustomStart && info.typeId <= kCustomEnd);
                const bool onsetOnly=(info.flags & NoteExpressionTypeInfo::kIsOneShot)!=0;
                if (info.typeId == kPanTypeID) {
                    if (desc.stepCount >= 0 && std::isfinite(desc.minimum) && std::isfinite(desc.maximum) &&
                        desc.minimum >= 0 && desc.maximum <= 1 && desc.minimum < desc.maximum)
                        pan = {info.typeId, desc.minimum, desc.maximum, onsetOnly, desc.stepCount};
                }
                if (!scalarType || (onsetOnly && info.typeId != kTuningTypeID) || desc.stepCount != 0 ||
                    !std::isfinite(desc.minimum) || !std::isfinite(desc.maximum) ||
                    desc.minimum < 0 || desc.maximum > 1 || desc.minimum >= desc.maximum)
                    continue;
                const NoteExpressionRoute route{info.typeId, desc.minimum, desc.maximum,onsetOnly};
                if (info.typeId == kTuningTypeID) {
                    tuning = route;
                    continue;
                }
                if (mapped && info.typeId == mappings[0].noteExpressionTypeID)
                    pressure = route;
                if (mapped && info.typeId == mappings[1].noteExpressionTypeID)
                    slide = route;
                if (info.typeId == kBrightnessTypeID)
                    brightness = route;
            }
            if (brightness.type == kInvalidTypeID || brightness.type == pressure.type)
                brightness = slide.type == pressure.type ? NoteExpressionRoute{} : slide;
            noteExpressions_[channel] = {pressure, brightness, tuning, pan};
            expression_ |= tuning.type != kInvalidTypeID && !tuning.onsetOnly;
            notePan_ |= pan.type != kInvalidTypeID;
            pressure_ &= pressure.type != kInvalidTypeID;
            brightness_ &= brightness.type != kInvalidTypeID;
        }
        if (physical)
            physical->release();
        expression->release();
    }
    void scanParameters() {
        displayParameterRevision_.fetch_add(1,std::memory_order_release);
        parameterShapesValid_=false;parameterShapes_.clear();
        eventChannels_=0;
        if(component_->getBusCount(kEvent,kInput)>0){BusInfo input{};if(component_->getBusInfo(kEvent,kInput,0,input)==kResultOk)eventChannels_=unsigned(std::clamp(input.channelCount,0,16));}
        automatable_.clear();
        midiCC_={};for(auto &channel:midiCCMapping_)channel.fill(UINT32_MAX);
        for(auto &member:pitchMembers_)member.bend=kNoParamId;
        magicalBendRange_=magicalRelease_=magicalVolumeEnvelope_=kNoParamId;
        magicalBendSemitones_.store(0,std::memory_order_relaxed);
        magicalReleaseFrames_.store(std::uint64_t(rate_*5),std::memory_order_relaxed);
        magicalCustomRelease_.store(true,std::memory_order_relaxed);
        midiMappedIds_.clear();midiOrderedIds_.clear();
        cacheProgramParameters();
        gestures_.reset();
        const auto parameterCount=controller_?controller_->getParameterCount():0;
        if(parameterCount<0 || std::size_t(parameterCount)>pluginParameterCapacity)
            throw std::runtime_error("VST3 parameter count "+std::to_string(parameterCount)+
                " is outside the supported range 0-"+std::to_string(pluginParameterCapacity));
        // Allocate each fixed audio queue at its final size before rendering.
        const auto capacity=std::clamp(std::size_t(parameterCount),std::size_t(128),curveOverrides_.size());
        automationParameters_.reserve(capacity);parameters_.reserve(capacity);outputParameters_.reserve(capacity);
        if(!controller_)return;
        std::vector<ParamID> feedbackIds,writable;
        feedbackIds.reserve(parameterCount);
        writable.reserve(parameterCount);
        parameterShapes_.reserve(parameterCount);
        automatable_.reserve(parameterCount);
        for(int32 index=0;index<parameterCount;++index){
            ParameterInfo info{};
            if(controller_->getParameterInfo(index,info)==kResultOk){
                parameterShapes_.push_back(parameterShape(info,index));
                feedbackIds.push_back(info.id);
                if(!(info.flags&ParameterInfo::kIsReadOnly)){
                    writable.push_back(info.id);
                    if(magical8bit110_){
                        const auto end=std::find(std::begin(info.title),std::end(info.title),char16{});
                        const auto title=std::u16string_view(info.title,std::size_t(end-std::begin(info.title)));
                        // The released 1.1.0 VST3 controller reports zero
                        // steps even for the synth's integer Bend Range.
                        if(info.id==magicalJuceId("bendRange") && title==u"Bend Range")magicalBendRange_=info.id;
                        if(info.id==magicalJuceId("release") && title==u"Release")magicalRelease_=info.id;
                        if(info.id==magicalJuceId("isVolumeSequenceEnabled_raw") && title==u"Enabled")
                            magicalVolumeEnvelope_=info.id;
                        if(info.id==magicalBendRange_ || info.id==magicalRelease_ || info.id==magicalVolumeEnvelope_)
                            cacheMagicalParameter(info.id,controller_->getParamNormalized(info.id));
                    }
                    if(info.flags&ParameterInfo::kCanAutomate)automatable_.push_back(info.id);
                }
            }
        }
        std::sort(parameterShapes_.begin(),parameterShapes_.end(),[](const auto &a,const auto &b){return a.id<b.id;});
        parameterShapesValid_=parameterShapes_.size()==std::size_t(parameterCount) &&
            std::adjacent_find(parameterShapes_.begin(),parameterShapes_.end(),[](const auto &a,const auto &b){return a.id==b.id;})==parameterShapes_.end();
        feedback_.prepare(feedbackIds);
        parameterFeedbackPending_.store(false,std::memory_order_relaxed);
        std::sort(automatable_.begin(),automatable_.end());
        gestures_=std::make_unique<Gesture[]>(automatable_.size());
        // IMidiMapping is a UI-thread interface. Cache assignments here and only
        // enqueue parameter changes from the audio owner.
        if(component_->getBusCount(kEvent,kInput)<=0)return;
        BusInfo bus{};if(component_->getBusInfo(kEvent,kInput,0,bus)!=kResultOk)return;
        IMidiMapping *mapping=nullptr;
        if(controller_->queryInterface(IMidiMapping_iid,reinterpret_cast<void **>(&mapping))!=kResultOk || !mapping)return;
        struct ReleaseMapping {IMidiMapping *value;~ReleaseMapping(){value->release();}} release{mapping};
        std::sort(writable.begin(),writable.end());
        // Classify parameter IDs across all channels: one ID may alias both a
        // regular controller and a command whose updates cannot be coalesced.
        std::vector<ParamID> mappedIds,orderedIds;
        for(unsigned channel=0;channel<unsigned(std::clamp(bus.channelCount,0,16));++channel)for(unsigned cc=0;cc<128;++cc){
            ParamID id=UINT32_MAX;
            if(mapping->getMidiControllerAssignment(0,int16(channel),CtrlNumber(cc),id)==kResultOk && id!=UINT32_MAX && std::binary_search(writable.begin(),writable.end(),id)){
                midiCCMapping_[channel][cc]=id;midiCC_.enable(channel,cc);
                mappedIds.push_back(id);
                if(cc==96 || cc==97 || cc>=120)orderedIds.push_back(id);
            }
        }
        for(auto *ids:{&mappedIds,&orderedIds}){
            std::sort(ids->begin(),ids->end());
            ids->erase(std::unique(ids->begin(),ids->end()),ids->end());
        }
        midiMappedIds_.swap(mappedIds);midiOrderedIds_.swap(orderedIds);
        if(sharedWheel_){
            const auto wheel=pitchBendAssignments()[0];
            singleWheel_=wheel && std::binary_search(writable.begin(),writable.end(),*wheel) &&
                std::binary_search(writable.begin(),writable.end(),3u)?*wheel:kNoParamId;
            const double range=controller_->getParamNormalized(3);
            if(range>=0 && range<=1)wheelRange_=std::round(range*12);
        }
        if(rasterToneMemberPitch_ || pianoteq9_ || magicalBendRange_!=kNoParamId || pitchAdjustment_.mappedVst3){
            auto assignments=pitchBendAssignments();
            for(unsigned channel=pianoteq9_?0u:1u;channel<assignments.size();++channel)
                if(const auto id=assignments[channel];id && std::ranges::count(assignments,id)==1 &&
                   std::binary_search(writable.begin(),writable.end(),*id) &&
                   !std::binary_search(midiMappedIds_.begin(),midiMappedIds_.end(),*id))
                    pitchMembers_[channel].bend=*id;
            if(pitchAdjustment_.mappedVst3 && (sharedWheel_ || magical8bit110_ || rasterToneMemberPitch_ ||
                pianoteq9_ || std::ranges::none_of(pitchMembers_,[](const auto &m){return m.bend!=kNoParamId;})))
                throw std::runtime_error("No independent VST3 pitch wheel mapping available");
        }
    }
    void cleanup() {
        if (view_) {
            frame_.unbindUserResize();
            view_->setFrame(nullptr);
            frame_.view = nullptr;
            frame_.editor = nullptr;
            view_->removed();
        }
        editor_.destroy();
        if (view_) {
            view_->release();
            view_ = nullptr;
        }
        if (componentConnection_ && controllerConnection_) {
            componentConnection_->disconnect(controllerConnection_);
            controllerConnection_->disconnect(componentConnection_);
        }
        if (componentConnection_)
            componentConnection_->release();
        if (controllerConnection_)
            controllerConnection_->release();
        componentConnection_ = controllerConnection_ = nullptr;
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
#ifdef CW_WIN64_PLUGIN_CONTEXT
        // Destroy any fiber-local plug-in data while the module is loaded.
        renderContext_.reset();
#endif
        module_.reset();
    }

    void attachComponentHandler() {
        if(controller_)controller_->setComponentHandler(&handler_);
    }
    void restoreInitialState(const std::string &state) {
        Vst3PreparationStep restore(&Vst3RestartPreparationTiming::restoreMs);
        // The saved state establishes the buses, processing setup and parameter tables at first activation.
        restoringInitialParameterSnapshot_=pluginStateHasParameterSnapshot(state);
        struct Finish {bool &restoring;~Finish(){restoring=false;}} finish{restoringInitialParameterSnapshot_};
        restorePluginState(*this,state);
    }

  public:
    enum class Startup { Immediate, AwaitRestartState };
    Vst3Instrument(const std::filesystem::path &path,double sr,int index,const std::string &initialState={},
                   Startup startup=Startup::Immediate)
        : module_([&]{
            Vst3PreparationStep step(&Vst3RestartPreparationTiming::moduleMs);
#ifdef __APPLE__
            return Vst3Module(path);
#else
            return Vst3Module(vst3ModuleBinary(path));
#endif
        }()), rate_(sr) {
#ifdef _WIN32
        editor_.setIconModule(vst3ModuleBinary(path));
#endif
        try {
            Vst3PreparationStep objects(&Vst3RestartPreparationTiming::objectsMs);
            PClassInfo info{};
            const int selectedFactoryClass=module_.findAudioClass(index,info);
            const auto bounded=[](const auto &text) {
                return std::string_view(text,std::find(std::begin(text),std::end(text),'\0')-std::begin(text));
            };
#ifdef _WIN32
            editor_.setPluginTitle(bounded(info.name));
#endif
            {
                PClassInfo2 detail{};
                if(module_.classInfo(selectedFactoryClass,detail)){
#ifdef _WIN32
                    editor_.setPluginTitle(bounded(detail.name));
#endif
                    const FUID duskEqId(0x44504620,0x6173636C,0x71467344,0x6B737544);
                    duskEq106_=FUID::fromTUID(detail.cid)==duskEqId && bounded(detail.name)=="4K EQ 2" &&
                        bounded(detail.vendor)=="Dusk Audio" && bounded(detail.version)=="1.0.6";
                    dexed101_=vst3IsDexed101(detail.cid,bounded(detail.name),bounded(detail.vendor),bounded(detail.version));
                    sixSines121_=vst3IsSixSines121(detail.cid,bounded(detail.name),bounded(detail.vendor),bounded(detail.version));
                    const auto name=bounded(detail.name),version=bounded(detail.version),vendor=bounded(detail.vendor);
                    // This wrapper ignores NoteOn tuning and maps one wheel
                    // for the whole instrument. Verify the mapping after scan.
                    sharedWheel_=name=="FAMISYNTH-II" && vendor=="mu-station" && version=="1.0.0.0";
                    const FUID magicalDspId(0xABCDEF01,0x9182FAEB,0x596D636B,0x73796E6A);
                    magical8bit110_=FUID::fromTUID(detail.cid)==magicalDspId &&
                        (name=="Magical8bitPlug2" || name=="Magical 8bit Plug 2") &&
                        (vendor=="YMCK" || vendor=="Ymck") && (version=="1.1.0" || version=="1.1.0.0");
                    // Pianoteq 9 ignores NoteOn::tuning but exposes a separate
                    // MIDI pitch wheel per channel (default range +/-2 semitones).
                    pianoteq9_=name=="Pianoteq 9" && vendor=="Modartt";
                    if(pianoteq9_ && (version=="9.0.2" || version=="9.0.2.0"))
                        pianoSource_=PianoSource{path,index};
                    const bool rasterTone=name=="RasterTone" && vendor=="RasterTone Private Project";
                    rasterToneMemberPitch_=rasterTone && (version=="0.1.23" || version=="0.1.23.0");
                    rasterToneOldPitch_=rasterTone && (version=="0.1.22" || version=="0.1.22.0");
                    explicitModeRelease_=dexed101_ || sixSines121_;
#ifdef _WIN32
                    const FUID noteExpressionSynthWithUi(0x41466D9B,0xB0654576,0xB641098F,0x686371B3);
                    noteExpressionSynthUnreportedTail_=
                        FUID::fromTUID(detail.cid)==noteExpressionSynthWithUi &&
                        bounded(detail.name)=="Note Expression Synth With UI" && bounded(detail.version)=="3.8.0.0";
#endif
                }
            }
#ifdef _WIN32
            {
                PClassInfoW detail{};
                if(module_.classInfo(selectedFactoryClass,detail)){
                    const auto end=std::find(std::begin(detail.name),std::end(detail.name),u'\0');
                    editor_.setPluginTitle(std::wstring(std::begin(detail.name),end));
                }
            }
#endif
            if (module_.createInstance(info.cid, IComponent_iid,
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
                    module_.createInstance(cid, IEditController_iid,
                                           reinterpret_cast<void **>(&controller_)) == kResultOk &&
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
                // State-first restart synchronizes the controller from the
                // saved component stream before activating. Only default
                // construction needs to ask the component for its initial state.
                if(startup==Startup::Immediate && initialState.empty()){
                    Stream initial;
                    if(component_->getState(&initial)==kResultOk){
                        initial.position=0;
                        checkVst3ComponentStateSync(controller_->setComponentState(&initial));
                    }
                }
            }
            handler_.context = this;
            handler_.eventProjectFrame=[](void *owner,std::uint64_t stamp){return static_cast<Vst3Instrument *>(owner)->eventClock_.frameAt(stamp);};
            handler_.gestureChanged=[](void *owner,ParamID id,bool active){
                auto &self=*static_cast<Vst3Instrument *>(owner);
                if(auto *gesture=self.gestureFor(id))gesture->active.store(active,std::memory_order_relaxed);
            };
            handler_.parameterEdit=[](void *owner,ParamID id,ParamValue value) -> tresult {
                auto &self=*static_cast<Vst3Instrument *>(owner);
                return self.applyParameterEdit(id,value,self.curveGuard())?kResultOk:kResultFalse;
            };
            handler_.deferParameterEdit=[](void *owner,ParamID id){
                const auto &parameters=static_cast<Vst3Instrument *>(owner)->deferredEditorParameters_;
                return std::ranges::find(parameters,id)!=parameters.end();
            };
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
            if(startup==Startup::AwaitRestartState){
#ifdef CW_WIN64_PLUGIN_CONTEXT
                if(sharedWheel_ && !PluginLocalContext::workerOwner)
                    pendingPitchParts_=std::make_unique<PendingPitchParts>(path,index);
#endif
                awaitingRestartState_=true;
                return;
            }
            attachComponentHandler();
            objects.finish();
            if(!initialState.empty()){
                restoreInitialState(initialState);
                return;
            }
            // Event inputs belong to the component even without an edit controller.
            Vst3PreparationStep metadata(&Vst3RestartPreparationTiming::metadataMs);
            const auto mappingRevision=midiMappingRevision_.load(std::memory_order_acquire);
            scanParameters();
            setMidiControlPreparation(true);
            setMidiControlPreparation(false);
            scanNoteExpression();
            preparedMidiMappingRevision_.store(mappingRevision,std::memory_order_release);
            refreshingMetadata_=false;
            metadata.finish();
            Vst3PreparationStep activation(&Vst3RestartPreparationTiming::activationMs);
            buses(kInput);
            buses(kOutput);
            if (outputs_.empty())
                throw std::runtime_error("VST3 has no audio output");
            for (int dir = 0; dir < 2; ++dir)
                for (int i = 0; i < component_->getBusCount(kEvent, BusDirection(dir)); ++i)
                    component_->activateBus(kEvent, BusDirection(dir), i, true);
            ActivationScope activationScope(activating_);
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
            if (!vst3ProcessingNotificationAccepted(processingResult))
                throw std::runtime_error("VST3 processing activation failed (result="+std::to_string(processingResult)+")");
            processing_ = true;
            publishActivatedLatency();
        } catch (...) {
            cleanup();
            throw;
        }
    }
    bool supportsPedalPitchReserve() const override {return pianoSource_.has_value();}
    void preparePedalPitchReserve() override {
        if(!pianoSource_ || !controller_ || !active_ || stateRestoreFault_ || pitchAdjustment_.mts ||
           currentThreadId()!=metadataThread_ || logicalVoices() || processingSuspendedForRestart() ||
           !midiMappingValid() || eventChannels_!=16 || !midiCC_.supports(0,64))return;
        auto &source=*pianoSource_;
        if(auto *part=pianoReserve();part && source.presetRevision==handler_.dirtyRevision() &&
           !part->processingSuspendedForRestart() && part->pitchAdjustment_==pitchAdjustment_)return;
        parts_.clear();
        source.sounding=false;
        source.settleFrames=0;
        // Only the primary piano should emit the pedal mechanism itself.
        // Never change its parameters or silence damper/key release noises.
        const auto noise=[](IEditController &controller){
            const auto n=controller.getParameterCount();
            for(int32 i=0;i<n;++i){
                ParameterInfo info{};
                if(controller.getParameterInfo(i,info)!=kResultOk || (info.flags&ParameterInfo::kIsReadOnly))continue;
                auto end=std::find(std::begin(info.title),std::end(info.title),char16{});
                if(std::u16string_view(info.title,std::size_t(end-std::begin(info.title)))==u"Pedal Noise")return info.id;
            }
            return ParamID(kNoParamId);
        };
        try{
            source.pedalNoise=noise(*controller_);
            if(source.pedalNoise==kNoParamId)return;
            const auto state=readNativeState();
            auto part=std::make_unique<Vst3Instrument>(source.path,rate_,source.index);
            part->pitchAdjustment_=pitchAdjustment_;
            part->loadState(state);
            if(!part->pianoSource_ || !part->controller_ || noise(*part->controller_)!=source.pedalNoise)return;
            // Pending host edits might not yet be represented by getState().
            const auto end=write_.load(std::memory_order_acquire);
            for(auto i=read_.load(std::memory_order_acquire);i!=end;i=(i+1)%changes_.size()){
                const auto &edit=changes_[i];
                if(edit.id!=source.pedalNoise && !part->applyProjectParameter(edit.id,edit.value))return;
            }
            if(part->applyProjectParameter(source.pedalNoise,0.)!=0.)return;
            if(processMode_==kOffline)part->setOfflineRender(true);
            if(!part->midiMappingValid() || part->processingSuspendedForRestart() ||
               part->latencyFrames()!=latencyFrames() || part->eventChannels_!=eventChannels_ ||
               part->midiCCMapping_!=midiCCMapping_ || part->outputArrangements_!=outputArrangements_ ||
               !matchingPianoBuses(*part))return;
            if(!processing_)part->stopProcessing();
            source.presetRevision=handler_.dirtyRevision();
            parts_.add(std::move(part));
        }catch(const std::exception &){
            // A plug-in that cannot clone its state still plays on the
            // primary, with the existing non-destructive wheel fallback.
        }
    }
    bool matchingPianoBuses(const Vst3Instrument &part) const noexcept {
        if(part.outputs_.size()!=outputs_.size())return false;
        for(std::size_t bus=0;bus<outputs_.size();++bus)
            if(part.outputs_[bus].numChannels!=outputs_[bus].numChannels)return false;
        return true;
    }
    void preparePitchParts(const std::filesystem::path &path,int index,const std::string &restoredState={}) {
        if(!sharedWheel_)return;
        if(singleWheel_!=kNoParamId && outputs_.size()==1 && inputs_.empty())
            parts_.prepare([&]{
                auto part=std::make_unique<Vst3Instrument>(path,rate_,index);
                // Restarts have already restored the parent. Ordinary loads
                // propagate the state to all parts later in loadState().
                if(!restoredState.empty())restorePluginState(*part,restoredState);
                return part;
            });
#ifdef CW_WIN64_PLUGIN_CONTEXT
        // FAMISYNTH-II consumes the CRT random stream in process(). Match
        // the worker: one continuous stream for the parent and all pitch parts.
        if(!PluginLocalContext::workerOwner){
            transportSound_.emplace();
            renderContext_.emplace().prime();
        }
#endif
    }
    ~Vst3Instrument() override {
        cleanup();
    }
    void reserveInactiveRestartParameters(const Vst3Instrument &origin) {
        if(currentThreadId()!=metadataThread_ || metadataThread_!=origin.metadataThread_ || !awaitingRestartState_)
            throw std::runtime_error("VST3 restart parameter reserve requires the creating thread and an inactive receiver");
        // The activated candidate's own scan still sets each logical capacity.
        automationParameters_.reserveStorage(origin.automationParameters_.values.size());
        parameters_.reserveStorage(origin.parameters_.values.size());
        outputParameters_.reserveStorage(origin.outputParameters_.values.size());
    }
    void restoreInactiveRestartReceiver(const std::string &state) {
        if(currentThreadId()!=metadataThread_ || !awaitingRestartState_ || active_ || processing_ || state.empty())
            throw std::runtime_error("VST3 restart receiver requires a saved state on its creating thread");
        awaitingRestartState_=false;
        attachComponentHandler();
        restoreInitialState(state);
#ifdef CW_WIN64_PLUGIN_CONTEXT
        if(auto pending=std::move(pendingPitchParts_))
            preparePitchParts(pending->path,pending->index,state);
#endif
    }
    std::uint32_t midiNoteChannelMask() const override {return (1u<<eventChannels_)-1;}
    std::array<std::optional<std::uint32_t>,16> pitchBendAssignments() const {
        std::array<std::optional<std::uint32_t>,16> result{};
        if(!controller_ || currentThreadId()!=metadataThread_)return result;
        IMidiMapping *mapping=nullptr;
        if(controller_->queryInterface(IMidiMapping_iid,reinterpret_cast<void **>(&mapping))!=kResultOk || !mapping)
            return result;
        for(unsigned channel=0;channel<eventChannels_;++channel){
            ParamID id=kNoParamId;
            if(mapping->getMidiControllerAssignment(0,int16(channel),kPitchBend,id)==kResultOk && id!=kNoParamId)
                result[channel]=id;
        }
        mapping->release();
        return result;
    }
    bool noteOnWithMidi(std::uint64_t id,double hz,double velocity,MidiControlAddress address) override {
        return startProjectNote(id,hz,velocity,address,false);
    }
    bool noteOnFixedPitch(std::uint64_t id,double hz,double velocity,MidiControlAddress address) override {
        return startProjectNote(id,hz,velocity,address,true);
    }
    bool startProjectNote(std::uint64_t id,double hz,double velocity,MidiControlAddress address,bool fixedPitch){
        if(!midiControls_.available(address) || !startChannelNote(id,hz,velocity,address.channel,fixedPitch))return false;
        if(auto *part=parts_.owner(id)){
            for(auto &voice:part->voices_)if(voice.id==id){voice.owner=address;break;}
            return true;
        }
        for(auto &voice:voices_)if(voice.id==id){voice.owner=address;break;}return true;
    }
    bool noteOn(std::uint64_t id,double hz,double velocity) override {return noteOnMidiChannel(id,hz,velocity,0);}
    bool tuneKey(int key,double pitch) {
        const auto value=mts::pitchValue(pitch);
        if(!value)return false;
        const auto data=mts::tune(key,*value);
        const MidiSysExView message{data};
        return sendMidiSysExBatch({&message,1});
    }
    bool noteOnMidiChannel(std::uint64_t id, double hz, double velocity,unsigned channel) override {
        return startChannelNote(id,hz,velocity,channel,false);
    }
    bool startChannelNote(std::uint64_t id,double hz,double velocity,unsigned channel,bool fixedPitch,
                          bool exactOnly=false){
        if (commandFlushFault_.load(std::memory_order_acquire) || channel>=eventChannels_ || !id || !std::isfinite(velocity) || velocity<0 || velocity>1 || std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;}) || !std::isfinite(hz) || hz <= 0 || hz >= rate_ / 2)
            return false;
        auto it = std::find_if(voices_.begin(), voices_.end(), [](auto &v) { return !v.id; });
        if (it == voices_.end())
            return false;
        double midi=69+12*std::log2(hz/440);
        // Keep an exact +50 cent tie on its lower key despite log2 rounding.
        // The per-note offset still carries the original, unrounded pitch.
        const auto nearest=Vst3PianoWheels::noteKey(midi);
        if(!nearest)return false;
        int key=*nearest;
        if(pitchAdjustment_.mts){
            if(events_.available()<2)return false;
            std::array<bool,128> used{};
            for(const auto &other:voices_)if(other.id)used[other.key]=true;
            key=mts::availableKey(key,used);
            if(key<0 || !tuneKey(key,midi+pitchAdjustment_.keyOffset(key)))return false;
        }else if(sharedWheel_ && !parts_.empty()){
            if(parts_.owner(id))return false;
            // The first block can latch only the last simultaneous attack.
            // Keep a separate part for additional attacks as well as bends.
            if(std::abs(midi-key)>1e-9 ||
               std::ranges::any_of(voices_,[](const Voice &v){return v.id!=0;}))
                if(auto *part=parts_.available()){
                    const auto accepted=part->noteOnMidiChannel(id,hz,velocity,channel);
                    if(accepted && transportSound_)transportSound_->play();
                    return accepted;
                }
        }
        midi+=pitchAdjustment_.keyOffset(key);
        const double offset=unbentKeys_ || pitchAdjustment_.mts?0:pitchAdjustment_.offset(midi-key);
        const auto cents = float(offset * 100);
        const auto tuning = .5 + offset / 240;
        const auto &route = noteExpressions_[channel].tuning;
        const bool expressionOnset = !pitchAdjustment_.mappedVst3 && !pitchAdjustment_.preferNoteTuning &&
            tuning != .5 && noteExpressionMappingValid() &&
            route.type == kTuningTypeID && tuning >= route.minimum && tuning <= route.maximum;
        if(events_.available() < (expressionOnset ? 2u : 1u))return false;

        // Only explicit controller state outlives a note. Exclude its source
        // for this allocation without permanently consuming a wheel channel.
        const bool bentOrigin=!pitchAdjustment_.mts && mappedNotePitch() && pitchMembers_[channel].value!=8192;
        // A centered attack can bend later. Reserve the wheel before Note On:
        // moving a sounding note to another channel would retrigger it.
        bool exhausted=false;
        auto member=!pitchAdjustment_.mts && mappedNotePitch() && !expressionOnset?
            pitchWheelMember(midi-key,channel,key,fixedPitch,&exhausted):std::optional<unsigned>{};
        if(exactOnly && (exhausted || !member))return false;
        if(exhausted){
            if(auto *part=pianoReserve();part && pianoSource_->presetRevision==handler_.dirtyRevision() &&
               !part->processingSuspendedForRestart() && part->startChannelNote(id,hz,velocity,channel,true,true)){
                pianoSource_->sounding=true;
                return true;
            }
        }
        unsigned fallback=channel;
        if(!member && bentOrigin){
            auto &origin=pitchMembers_[channel];
            const bool free=origin.tailUntil<=pitchWheelClock_ &&
                std::ranges::none_of(voices_,[channel](const auto &v){return v.id && v.channel==int(channel);});
            const MidiParameterValue center{origin.bend,8192./16383};
            if(free && origin.bend!=kNoParamId && enqueueMidiParameters({&center,1}))origin.value=8192;
            else{
                member=pitchWheelMember(0,channel);
                fallback=0;
            }
        }
        const unsigned output=member.value_or(fallback);
        const Voice voice{id,nextId_,key,int(output),{UINT64_MAX,channel},
            expressionOnset || member?0:cents/100.,bool(member),false,
            member && magical8bit110_?magicalReleaseFrames_.load(std::memory_order_relaxed):0,fixedPitch};
        Event e{};
        e.type = Event::kNoteOnEvent;
        e.flags = Event::kIsLive;
        e.noteOn.channel = int16(output);
        e.noteOn.pitch = int16(key);
        if(!pitchAdjustment_.mts && singleWheel_!=kNoParamId)pendingBend_=parts_.empty()?midi-key:0.;
        e.noteOn.tuning = expressionOnset || member || singleWheel_!=kNoParamId?0:cents;
        e.noteOn.velocity = float(velocity);
        e.noteOn.noteId = voice.noteId;
        const auto onset = events_.count;
        events_.addEvent(e);
        if(expressionOnset){
            // Order the same-sample pair by Note ID. A neutral Note On also
            // avoids double-counting pitch in additive expression processors.
            Event expression{};
            expression.type = Event::kNoteExpressionValueEvent;
            expression.noteExpressionValue = {kTuningTypeID, voice.noteId, tuning};
            events_.addEvent(expression);
            events_.noteOnFallbackCents[onset] = cents;
        }
        if(transportSound_)transportSound_->play();
        *it=voice;++nextId_;return true;
    }
    void noteOff(std::uint64_t id) override {
        if(auto *part=parts_.owner(id))return part->noteOff(id);
        if(!id)return;
        for (auto &v : voices_)
            if (v.id == id) {
                if(v.mappedPitch && (pitchDamper_[v.owner.channel] || v.sostenutoCaptured)){
                    v.released=true;
                    return;
                }
                auto e=noteOffEvent(v);
                // This wrapper submits notes before mapped controls at a tie.
                // Give a preceding damper-down one sample before Note Off.
                if(damperDownQueued(v.channel)){
                    if(events_.reserved==damperNoteOffs_.size() || !events_.available()){processingError_.store(true);return;}
                    damperNoteOffs_[events_.reserved++]=e;rememberMappedRelease(v);v={};
                }else if(events_.addEvent(e)==kResultOk){rememberMappedRelease(v);v={};}
                else processingError_.store(true);
            }
    }
    bool isNoteHeld(std::uint64_t id) const override{return parts_.owner(id) || id && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id && !v.released;});}
    bool supportsLivePitch() const override {
        return pitchAdjustment_.mts || expression_ || singleWheel_!=kNoParamId || (mappedNotePitch() && midiMappingValid() &&
            std::ranges::any_of(pitchMembers_,[](const auto &member){return member.bend!=kNoParamId;}));
    }
    bool supportsPressure() const override { return pressure_; }
    bool supportsBrightness() const override { return brightness_; }
    bool supportsNotePan() const override {return notePan_ && noteExpressionMappingValid();}
    void setNotePan(std::uint64_t id, double pan) override {
        if (supportsNotePan()) sendNoteExpression(id, (pan + 1.) * .5, &ChannelNoteExpressions::pan);
    }
    bool setPressure(std::uint64_t id, double value) override {
        return pressure_ && sendNoteExpression(id, value, &ChannelNoteExpressions::pressure);
    }
    bool setBrightness(std::uint64_t id, double value) override {
        return brightness_ && sendNoteExpression(id, value, &ChannelNoteExpressions::brightness);
    }
    bool midiSysExTransportSupported() const override {return eventChannels_!=0 && programMetadataValid();}
    bool sendMidiSysExBatch(std::span<const MidiSysExView> batch) override {
        if(batch.empty())return true;
        if(!midiSysExTransportSupported() || batch.size()>events_.available() || !sysex_.canAppend(batch))return false;
        for(const auto &m:batch){
            const auto bytes=sysex_.appendValidated(m);Event event{};
            event.busIndex=0;event.type=Event::kDataEvent;
            event.data={std::uint32_t(bytes.size()),DataEvent::kMidiSysEx,bytes.data()};
            events_.addEvent(event);
        }
        return true;
    }
    void setPitch(std::uint64_t id, double hz) override {
        if(auto *part=parts_.owner(id))return part->setPitch(id,hz);
        if(pitchAdjustment_.mts){
            if(id && hz>0 && hz<rate_/2)
                for(const auto &voice:voices_)if(voice.id==id && !voice.released){
                    if(!tuneKey(voice.key,69+12*std::log2(hz/440)+pitchAdjustment_.keyOffset(voice.key)))processingError_.store(true);
                    break;
                }
            return;
        }
        if(mappedNotePitch() && id && hz>0 && std::isfinite(hz)){
            for(const auto &voice:voices_)if(voice.id==id && voice.mappedPitch){
                auto &member=pitchMembers_[voice.channel];
                const auto wheel=mappedWheel(69+12*std::log2(hz/440)-voice.key+pitchAdjustment_.keyOffset(voice.key));
                // A release tail or a later explicit MIDI channel can share
                // this wheel. Do not retune another voice as a side effect.
                if(!wheel || member.value==*wheel || voice.released || member.tailUntil>pitchWheelClock_ ||
                   std::ranges::any_of(voices_,[&](const auto &other){
                       return other.id && other.id!=id && other.channel==voice.channel;
                   }))return;
                if(!sendMemberWheel(member,*wheel))processingError_.store(true);
                return;
            }
        }
        if(singleWheel_!=kNoParamId && id && hz>0 && std::isfinite(hz)){
            if(!parts_.empty() && std::ranges::count_if(voices_,[](const Voice &v){return v.id!=0;})>1)return;
            for(const auto &voice:voices_)if(voice.id==id){
                pendingBend_=69+12*std::log2(hz/440)-voice.key+pitchAdjustment_.keyOffset(voice.key);
                return;
            }
        }
        if (!id || !expression_ || hz <= 0 || !std::isfinite(hz) || !noteExpressionMappingValid())
            return;
        for (auto &v : voices_)
            if (v.id == id) {
                const auto &route = noteExpressions_[v.channel].tuning;
                if(route.type != kTuningTypeID || route.onsetOnly)return;
                const auto semitones = pitchAdjustment_.offset(69 + 12 * std::log2(hz / 440) - v.key + pitchAdjustment_.keyOffset(v.key)) - v.noteOnSemitones;
                Event e{};
                e.type = Event::kNoteExpressionValueEvent;
                e.noteExpressionValue = {kTuningTypeID, v.noteId,
                    std::clamp(.5 + semitones / 240, route.minimum, route.maximum)};
                events_.addEvent(e);
            }
    }
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override {
        for(auto &part:parts_)part->releaseAllNotes(throughId);
        for (const auto &voice : voices_) if (voice.id && voice.id<=throughId) noteOff(voice.id);
    }
    void silence() override {
        parts_.silence();
        pendingBend_.reset();
        lastPlaybackOutputEnd_.store(UINT64_MAX,std::memory_order_release);
        renderedOutputFrames_=0;
        // Match native CLAP and the isolated proxy: cancel pending performance,
        // while retaining already-applied controller values and GUI edits.
        automationParameters_.count=0;orderedMidiCount_=0;
        pitchDamper_.fill(false);pitchSostenuto_.fill(false);
        // Consecutive stops/seeks can precede the next DSP block. Preserve
        // releases already owed to the processor, but discard onsets and
        // releases for notes which have never reached it.
        int32 kept=0;
        for(int32 i=0;i<events_.count;++i){
            const auto &event=events_.values[i];
            if(event.type!=Event::kNoteOffEvent || event.noteOff.noteId>=firstUnsubmittedNoteId_)continue;
            events_.values[kept]=event;
            events_.modeRelease[kept]=events_.modeRelease[i];
            events_.noteOnFallbackCents[kept++]=0;
        }
        events_.count=kept;sysex_.clear();
        const auto deferredEnd=damperNoteOffs_.begin()+events_.reserved;
        events_.reserved=std::remove_if(damperNoteOffs_.begin(),deferredEnd,[&](const Event &event){
            return event.noteOff.noteId>=firstUnsubmittedNoteId_;
        })-damperNoteOffs_.begin();
        damperNoteOffDue_=events_.reserved;
        for(auto &voice:voices_)if(voice.id){
            if(voice.noteId>=firstUnsubmittedNoteId_)voice={};
            else noteOff(voice.id);
        }
        position_ = 0;
    }
    void stopProcessing() override {
        for(auto &part:parts_)part->stopProcessing();
        if(!processing_)return;
        if(!vst3ProcessingNotificationAccepted(processor_->setProcessing(false))){processingError_.store(true);return;}
        processing_=false;
    }
    void setOfflineRender(bool offline) override {
        for(auto &part:parts_)part->setOfflineRender(offline);
        const int32 mode = offline ? kOffline : kRealtime;
        if (mode == processMode_) return;
        ActivationScope activationScope(activating_);
        if (processing_) {
            if (!vst3ProcessingNotificationAccepted(processor_->setProcessing(false)))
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
        dexedNeedsGridSync_=true;dexedDspPhase_=0;
        if (!vst3ProcessingNotificationAccepted(processor_->setProcessing(true)))
            throw std::runtime_error("VST3 render mode processing activation failed");
        processing_ = true;
        publishActivatedLatency();
        if (takeRestartRequest())
            throw std::runtime_error("VST3 render mode requested further restart; export unavailable");
    }
    std::atomic<bool> processingError_{false};
    bool takeProcessingError() override {const bool control=controllerError_.exchange(false);return processingError_.exchange(false) || control;}
    void setMidiControlPreparation(bool enabled) override {
        if(enabled){
            if(!refreshingMetadata_ && !midiMappingValid())throw std::runtime_error("VST3 MIDI mapping requires stopped metadata refresh");
            MidiParameterState::Map map{};
            for(unsigned c=0;c<16;++c)for(unsigned cc=0;cc<128;++cc)if(midiCC_.supports(c,cc)){
                const auto id=midiCCMapping_[c][cc];map[c][cc]={id,controller_->getParamNormalized(id)};
            }
            midiControls_.configure(map);controllerError_.store(false);
            projectEditCount_=0;
        }
        midiControls_.preparation(enabled);
    }
    bool supportsMidiController(unsigned cc) const override {return midiMappingValid() && midiControls_.supports(cc);}
    bool beginMidiControls(MidiControlAddress address) override {
        if(midiAddressAvailable(address) && midiControls_.begin(address))return true;controllerError_=true;return false;
    }
    bool canAcceptMidiContext(MidiControlAddress address) const override {return midiAddressAvailable(address);}
    bool controlChange(MidiControlAddress address,unsigned cc,unsigned value) override {
        if(!midiAddressAvailable(address) || !MidiCCMessage{address.channel,cc,value}.validForPlayback()){controllerError_=true;return false;}
        if(cc==123){
            // Keep snapshot bookkeeping, but also commit the command's voice
            // ownership through the same atomic path as raw MIDI input.
            if(midiControls_.change(address,cc,value,[&](auto){return sendMidiCC({address.channel,cc,value});}))return true;
            controllerError_=true;return false;
        }
        if(cc==120 || (cc>=124 && cc<=127)){
            if(value<=127 && midiCC_.supports(address.channel,cc) &&
               (midiControls_.preparing() || sendMidiCC({address.channel,cc,value})) && midiControls_.begin(address))return true;
            controllerError_=true;return false;
        }
        if(midiControls_.change(address,cc,value,[&](auto values){
            return foreignPitchMember(address.channel) || enqueueMidiParameters(values);
        })){
            rememberPitchController(address.channel,cc);
            updatePitchMemberPedal(address.channel,cc,value);
            return true;
        }
        controllerError_=true;return false;
    }
    void endMidiControls(MidiControlAddress address) override {
        if(!midiControls_.active(address))return;
        if(!midiControls_.end(address,[&](auto values){
            return foreignPitchMember(address.channel) || enqueueMidiParameters(values);
        })){controllerError_=true;return;}
        updatePitchMemberPedal(address.channel,121,0);
        if(auto *part=pianoReserve())
            for(auto &voice:part->voices_)if(voice.id && voice.owner==address)part->noteOff(voice.id);
        for(auto &voice:voices_)if(voice.id && voice.owner==address)noteOff(voice.id);
    }
    void clearMidiControls(bool playbackOnly=false) override {
        for(unsigned c=0;c<16;++c)if(auto lease=midiControls_.lease(c);lease && (!playbackOnly || lease->context))endMidiControls(*lease);
    }
    std::vector<std::uint8_t> midiControlState(MidiControlAddress address) const override {
        if(!midiMappingValid())throw std::runtime_error("VST3 MIDI mapping invalidated before context capture");
        return midiControls_.capture(address);
    }
    bool restoreMidiControlState(MidiControlAddress address,std::span<const std::uint8_t> bytes) override {
        if(midiAddressAvailable(address) && midiControls_.restore(address,bytes,[&](auto values){return enqueueMidiParameters(values);}))return true;
        controllerError_=true;return false;
    }
    bool restoreMidiNoteState(std::uint64_t id,bool released,bool sostenuto) override {
        if(sostenuto || !isNoteHeld(id))return false;
        if(!released)return true;
        noteOff(id);
        return !isNoteHeld(id);
    }
    MidiCCCapabilities midiCCCapabilities() const override {return midiMappingValid()?midiCC_:MidiCCCapabilities{};}
    std::optional<MidiParameterMap> midiParameterMap() const override {return midiMappingValid()?std::optional<MidiParameterMap>(midiControls_.mapping()):std::nullopt;}
    bool supportsMidiParameter(std::uint32_t id) const override {
        return midiMappingValid() && std::binary_search(midiMappedIds_.begin(),midiMappedIds_.end(),id);
    }
    bool sendMidiParameterBatch(std::span<const MidiParameterValue> values) override {
        for(const auto &value:values)if(!supportsMidiParameter(value.id))return false;
        if(!enqueueMidiParameters(values))return false;
        if(mappedNotePitch())for(const auto &value:values)
            for(unsigned channel=0;channel<eventChannels_;++channel)
                for(const unsigned cc:{64u,66u,121u})if(value.id==midiCCMapping_[channel][cc])
                    updatePitchMemberPedal(channel,cc,unsigned(std::lround(value.value*127)));
        return true;
    }
    MidiProgramCapabilities midiProgramCapabilities() const override {return programMetadataValid()?midiPrograms_:MidiProgramCapabilities{};}
    bool sendMidiProgramBatch(std::span<const MidiProgramMessage> messages) override {
        if(!programMetadataValid() || messages.size()>maxMidiCCBatch)return false;
        std::array<MidiParameterValue,maxMidiCCBatch> values{};
        for(std::size_t i=0;i<messages.size();++i){
            const auto &m=messages[i];if(!m.valid() || !midiPrograms_.supports(m.channel,m.program))return false;
            const auto &p=programParameters_[m.channel];values[i]={p.id,p.steps?double(m.program)/p.steps:0};
        }
        return enqueueMidiParameters({values.data(),messages.size()});
    }
    bool sendMidiCC(MidiCCMessage message) override {return sendMidiCCBatch({&message,1});}
    bool takeMidiControlOrderRejection() noexcept override {
        const bool rejected=midiControlOrderRejected_;
        midiControlOrderRejected_=false;
        return rejected;
    }
    bool sendMidiCCBatch(std::span<const MidiCCMessage> messages) override {
        midiControlOrderRejected_=false;
        if(!midiMappingValid() || messages.size()>maxMidiCCBatch)return false;
        std::array<MidiParameterValue,maxMidiCCBatch> values{};
        std::size_t count=0;
        std::uint32_t killed=0,explicitRelease=0,leadingSoundOff=0;
        bool needsNoteOrdering=false;
        for(const auto &message:messages){
            if(!message.validForPlayback() || !midiCC_.supports(message.channel,message.controller))return false;
            auto channels=foreignPitchMember(message.channel)?0u:1u<<message.channel;
            if(mappedNotePitch() && message.controller==120){
                for(const auto &voice:voices_)if(voice.id && voice.mappedPitch && voice.owner.channel==message.channel &&
                    midiCC_.supports(unsigned(voice.channel),120))channels|=1u<<voice.channel;
            }
            for(auto remaining=channels;remaining;remaining&=remaining-1){
                const auto output=std::countr_zero(remaining);
                if(count==values.size())return false;
                values[count++]={midiCCMapping_[output][message.controller],double(message.value)/127};
            }
            if(message.controller>=123)needsNoteOrdering=true;
            else if(!needsNoteOrdering && message.controller==120)leadingSoundOff|=channels;
            if(explicitModeRelease_ && message.controller>=124)explicitRelease|=channels & ~killed;
            if(message.controller==120 || message.controller>=123)killed|=channels;
        }
        // VST3 cannot order a mode parameter after pending note events.
        // A preceding All Sound Off can remove those events before the mode
        // command, but only on the channels it actually covers.
        if(needsNoteOrdering && events_.count){
            std::array<int32,128+1024> ids;
            const auto used=leadingSoundOff?soundOffNoteIds(leadingSoundOff,ids):std::span<const int32>{};
            for(int32 i=0;i<events_.count;++i){
                const auto &e=events_.values[i];
                if(events_.modeRelease[i] || soundOffCovers(e,leadingSoundOff,used))continue;
                if(e.type==Event::kNoteOnEvent || e.type==Event::kNoteOffEvent ||
                   e.type==Event::kNoteExpressionValueEvent || e.type==Event::kPolyPressureEvent){
                    midiControlOrderRejected_=true;
                    return false;
                }
            }
        }
        if(explicitRelease){
            const auto needed=std::count_if(voices_.begin(),voices_.end(),[&](const auto &v){
                return v.id && (explicitRelease&(1u<<v.channel));
            });
            if(std::size_t(needed)>events_.available())return false;
        }
        if(!enqueueMidiParameters({values.data(),count}))return false;
        // Commit voice ownership only after the complete CC batch is queued.
        // CC120 precedes any later Note On; earlier queued note events must not
        // resurrect a voice after the processor applies the sound-off parameter.
        forgetSoundOffVoices(killed,explicitRelease);
        if(mappedNotePitch())for(const auto &message:messages){
            rememberPitchController(message.channel,message.controller);
            updatePitchMemberPedal(message.channel,message.controller,message.value);
            if(message.controller==120 || message.controller>=123){
                if(message.controller==120)updatePitchMemberPedal(message.channel,121,0);
                if(auto *part=pianoReserve())
                    for(auto &voice:part->voices_)if(voice.id && voice.owner.channel==message.channel)
                        part->noteOff(voice.id);
                for(auto &voice:voices_)if(voice.id && voice.owner.channel==message.channel && voice.mappedPitch)
                    noteOff(voice.id);
            }
        }
        return true;
    }
    bool queuePerformancePoint(ParamID id,double value,bool curve) {
        int32 index=0;
        auto *queue=automationParameters_.addParameterData(id,index);
        if(!queue)return false;
        if(curve){
            curveOverrides_[index]=value;
            return true;
        }
        curveOverrides_[index].reset();
        return queue->addPoint(0,value,index)==kResultOk;
    }
    template<class Keep>
    void filterOrderedParameters(Keep keep) {
        std::size_t kept=0;
        for(std::size_t i=0;i<orderedMidiCount_;++i){
            if(!keep(orderedMidiParameters_[i].id,orderedCurves_[i]))continue;
            if(kept!=i){
                orderedMidiParameters_[kept]=orderedMidiParameters_[i];
                orderedCurves_[kept]=orderedCurves_[i];
            }
            ++kept;
        }
        orderedMidiCount_=kept;
    }
    bool enqueueMidiParameters(std::span<const MidiParameterValue> messages,bool curve=false) {
        if(commandFlushFault_.load(std::memory_order_acquire) || messages.size()>maxMidiCCBatch)return false;
        const bool ordered=orderedMidiCount_ || std::any_of(messages.begin(),messages.end(),[&](const auto &message){
            return std::binary_search(midiOrderedIds_.begin(),midiOrderedIds_.end(),message.id);
        });
        if(ordered && messages.size()>orderedMidiParameters_.size()-orderedMidiCount_)return false;
        std::array<ParamID,512> added{};std::size_t addedCount=0;
        // No controller calls, allocation, or mutation before full preflight.
        for(const auto &message:messages){
            if(message.id==UINT32_MAX || obsoleteParameter(message.id) || !std::isfinite(message.value) || message.value<0 || message.value>1)return false;
            const auto id=message.id;
            auto existing=std::find_if(automationParameters_.values.begin(),automationParameters_.values.begin()+automationParameters_.count,[&](const auto &q){return q.id==id;});
            if(existing!=automationParameters_.values.begin()+automationParameters_.count){
                const auto &q=*existing;
                if(q.maximumOffset<0 || (q.pointCount==q.points.size() && std::none_of(q.points.begin(),q.points.begin()+q.pointCount,[](const auto &point){return point.offset==0;})))return false;
            }else if(std::find(added.begin(),added.begin()+addedCount,id)==added.begin()+addedCount){
                if(addedCount>=added.size() || std::size_t(automationParameters_.count)+addedCount>=automationParameters_.values.size())return false;
                added[addedCount++]=id;
            }
        }
        if(ordered){
            for(const auto &message:messages){
                orderedCurves_[orderedMidiCount_]=curve;
                orderedMidiParameters_[orderedMidiCount_++]=message;
            }
            return true;
        }
        for(const auto &message:messages)queuePerformancePoint(message.id,message.value,curve); // Preflighted above.
        return true;
    }
    void publishUiEventClock(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t stamp) override {eventClock_.publish(frame,frames,rate,stamp);}
    std::int64_t uiEventFrameAt(std::uint64_t stamp) const override {return eventClock_.frameAt(stamp);}
    void setEditorReadGuard(std::uint32_t guard) noexcept override {
        editorReadGuard_.store(guard,std::memory_order_release);
    }
    void bindEditorReadGuard(std::uint32_t *token) noexcept override {
        sharedEditorGuard_.store(token,std::memory_order_release);
    }
    bool parameterGestureActive(std::uint32_t id) const override {
        const auto *gesture=gestureFor(id);
        return gesture && gesture->active.load(std::memory_order_relaxed);
    }
    bool parameterLatched(std::uint32_t id,std::uint32_t guard) const override {
        if(!isLatchGuard(guard))return false;
        const auto *gesture=gestureFor(id);
        return gesture && gesture->latched.load(std::memory_order_acquire)==guard;
    }
    void deferEditorParameter(std::uint32_t id) override {
        if(!supportsParameterAutomation(id) || std::ranges::find(deferredEditorParameters_,id)!=deferredEditorParameters_.end())
            return;
        deferredEditorParameters_.push_back(id);
        // DAF's editor writes through its private message before performing
        // the SDK edit. For the verified 4K EQ 2 build, retain its old value
        // here and send the requested value through the host's dry handoff.
        constexpr ParamID duskOversampling=23;
        if(!duskEq106_ || id!=duskOversampling)return;
        host_.editorGate=std::make_shared<Vst3EditorMessageGate>(Vst3EditorMessageGate{
            this,[](void *opaque,ParamID parameter,double plain)->std::optional<double>{
                auto &self=*static_cast<Vst3Instrument *>(opaque);
                if(parameter!=duskOversampling || !std::isfinite(plain) || !self.controller_ ||
                   currentThreadId()!=self.metadataThread_)return {};
                const auto current=self.controller_->getParamNormalized(parameter);
                const auto requested=self.controller_->plainParamToNormalized(parameter,plain);
                if(!(current>=0 && current<=1 && requested>=0 && requested<=1) || current==requested)return {};
                const auto retained=self.controller_->normalizedParamToPlain(parameter,current);
                if(!std::isfinite(retained))return {};
                self.handler_.deferMessageEdit(parameter,requested,current);
                return retained;
            }});
    }
    bool popPluginEdit(PluginEditEvent &event) override {return handler_.popEdit(event);}
    bool takePluginEditOverflow() override {return handler_.takeEditOverflow();}
    bool takeStateDirty() override {const bool own=stateDirty_.exchange(false);return handler_.takeDirty() || own;}
    void publishParameterFeedback(const Parameters &input,const Parameters &output,bool invalidateShadow=false) {
        bool published=false;
        const auto lastReply=output.values.begin()+output.count;
        for(int32 i=0;i<input.count;++i){
            const auto &submitted=input.values[i];
            if(!submitted.pointCount)continue;
            // Note bends belong to the performance. Publishing the last wheel to
            // the controller would also seed the next export with that bend.
            if(!submitted.authoredSerial){
                if(singleWheel_!=kNoParamId && submitted.id==singleWheel_)continue;
                if(mappedNotePitch() && std::ranges::any_of(pitchMembers_,
                    [&](const auto &member){return member.bend==submitted.id;}))continue;
            }
            published|=feedback_.publish(submitted.id,submitted.value,submitted.authoredSerial);
            // Associate feedback only with a live edit submitted in this call.
            // Performance CC and automation have no authored serial.
            if(!submitted.authoredSerial)continue;
            const auto reply=std::find_if(output.values.begin(),lastReply,[&](const auto &queue){
                return queue.id==submitted.id && queue.pointCount;
            });
            if(reply!=lastReply)feedback_.settleAuthoredEdit(reply->id,submitted.authoredSerial,reply->value);
        }
        for(int32 i=0;i<output.count;++i){
            const auto &returned=output.values[i];
            if(!returned.pointCount)continue;
            if(invalidateShadow && controller_ && std::isfinite(returned.value) && returned.value>=0 && returned.value<=1){
                // Controller feedback can change subsequent DSP output. Close
                // the cache gate before making this value visible to it.
                shadowEditRevision_.fetch_add(1,std::memory_order_release);
                invalidateShadow=false;
            }
            if(feedback_.publish(returned.id,returned.value)){
                stateDirty_.store(true);
                published=true;
            }
        }
        if(published)parameterFeedbackPending_.store(true,std::memory_order_release);
    }
    void settleProjectEdits() noexcept {
        for(unsigned i=0;i<projectEditCount_;++i){
            auto &edit=projectEdits_[i];
            feedback_.settledAuthoredValue(edit.id,edit.serial,edit.value);
        }
    }
    std::optional<std::uint64_t> projectEditWatermark() const noexcept {
        if(currentThreadId()!=metadataThread_)return {};
        return nextProjectEditSerial_;
    }
    void publishRestartEditRoute(Vst3RestartEditRoute &route) noexcept {
        restartEditRoute_.store(&route,std::memory_order_release);
    }
    void clearRestartEditRoute(Vst3RestartEditRoute &route) noexcept {
        auto *expected=&route;
        restartEditRoute_.compare_exchange_strong(expected,nullptr,std::memory_order_relaxed);
    }
    bool forwardRestartEdits(Vst3Instrument &incoming,std::uint64_t &watermark) const {
        const auto latest=projectEditWatermark();
        if(!latest || watermark>*latest)return false;
        if(watermark==*latest)return true;
        if(processing_ || !processingSuspendedForRestart() || !incoming.projectEditWatermark())return false;
        // Capture leaves this quiesced receiver's pending queue intact. The
        // serial filters commands captured in the snapshot, including repeated IDs.
        const auto end=write_.load(std::memory_order_acquire);
        for(auto at=read_.load(std::memory_order_relaxed);at!=end;at=(at+1)%changes_.size()){
            const auto &edit=changes_[at];
            if(edit.serial<=watermark)continue;
            if(edit.serial!=watermark+1 || !incoming.applyProjectParameter(edit.id,edit.value))return false;
            watermark=edit.serial;
        }
        return watermark==nextProjectEditSerial_;
    }
    std::uint64_t projectEditSerial(std::uint32_t id) const noexcept {
        if(currentThreadId()!=metadataThread_)return 0;
        const auto end=projectEdits_.begin()+projectEditCount_;
        const auto edit=std::find_if(projectEdits_.begin(),end,[id](const auto &entry){return entry.id==id;});
        return edit==end?0:edit->serial;
    }
    bool processedProjectEdit(std::uint32_t id,std::uint64_t serial) const noexcept {
        return serial && currentThreadId()==metadataThread_ && !processing_ &&
            processingSuspendedForRestart() && projectEditSerial(id)==serial && feedback_.processedAuthoredEdit(id,serial);
    }
    void checkPendingTitles() {
        if(pendingTitleCheck_.load(std::memory_order_acquire) && currentThreadId()==metadataThread_ &&
           pendingTitleCheck_.exchange(false,std::memory_order_acq_rel))
            requestRestart(kParamTitlesChanged);
    }
    bool syncParameterFeedback(bool obsoleteTitles=false) {
        parameterFeedbackPending_.exchange(false,std::memory_order_acq_rel);
        struct PendingOnFailure {
            std::atomic<bool> &pending;
            bool drained=false;
            ~PendingOnFailure(){if(!drained)pending.store(true,std::memory_order_release);}
        } pending{parameterFeedbackPending_};
        pending.drained=feedback_.drain([&](std::uint32_t id,double value){
            // A foreign title notice can also arrive inside the previous setter.
            // Classify it before sending another value from the old parameter list.
            checkPendingTitles();
            return obsoleteTitles || obsoleteParameter(id) || (controller_ && controller_->setParamNormalized(id,value)==kResultOk);
        });
        checkPendingTitles(); // Empty drain or a notice from the last setter.
        return pending.drained;
    }
    bool pendingEditorControl() const noexcept {
        return frame_.scalePending() || handler_.editorRequestPending() ||
            pendingTitleCheck_.load(std::memory_order_acquire) ||
            portNamesPending_.load(std::memory_order_acquire);
    }
    bool needsEditorIdle() const noexcept {
        return pendingEditorControl() || parameterFeedbackPending_.load(std::memory_order_acquire) ||
            std::ranges::any_of(parts_,[](const auto &part){return part->needsEditorIdle();});
    }
    bool feedbackOnly() const noexcept {return parts_.empty() && !pendingEditorControl();}
    void pumpFeedback() {syncParameterFeedback();}
    void mainThreadTick() override {
        for(auto &part:parts_)part->mainThreadTick();
        frame_.pumpScale();
        syncParameterFeedback();
        if(portNamesPending_.exchange(false,std::memory_order_acq_rel) &&
           !(metadataReasons_.load(std::memory_order_acquire)&(kReloadComponent|kIoChanged))){
            if(refreshBusNames())portNamesChanged_=true;
            else requestRestart(kIoChanged);
        }
        if(handler_.takeEditorRequest() && processMode_!=kOffline) showEditor();
    }
    bool takeRestartRequest() override {return restart_.exchange(false);}
    bool processingSuspendedForRestart() const noexcept override {
        return (metadataReasons_.load(std::memory_order_acquire) &
                (kReloadComponent|kIoChanged|kLatencyChanged|kParamTitlesChanged))!=0;
    }
    bool restartInvalidatedEvents() const noexcept override {
        return !programMetadataValid() || !noteExpressionMappingValid() || processingSuspendedForRestart();
    }
    bool takeAudioPortNameChange() override {
        return portNamesChanged_.exchange(false,std::memory_order_acq_rel);
    }
    bool takeParameterPresentationChange() override {return presentationChanged_.exchange(false,std::memory_order_acq_rel);}
    std::optional<std::uint32_t> announcedRestartLatency() const override {
        if(currentThreadId()!=metadataThread_ || !active_ || processing_ ||
           metadataReasons_.load(std::memory_order_acquire)!=kLatencyChanged)return {};
        // The optional indicates a pure latency restart. Some processors
        // keep reporting the active latency until they are reactivated.
        return processor_->getLatencySamples();
    }
    bool activateLatencyForSnapshot() {
        if(!announcedRestartLatency() || stateRestoreFault_ || commandFlushFault_.load(std::memory_order_acquire))return false;
        // This instance is retiring. Keep its cached layout and latency for
        // the outgoing audio, and keep the suspension until replacement.
        return reactivateForLatency(false);
    }
private:
    bool reactivateForLatency(bool publishLatency) {
        ActivationScope activationScope(activating_);
        stateRestoreFault_=true;
        if(component_->setActive(false)!=kResultOk)return false;
        active_=false;
        if(component_->setActive(true)!=kResultOk)return false;
        active_=true;
        dexedNeedsGridSync_=true;
        dexedDspPhase_=0;
        if(publishLatency)publishActivatedLatency();
        stateRestoreFault_=false;
        return true;
    }
public:
    void discardStoppedAudio() noexcept {
        if(transportSound_)transportSound_->stopIfPlaying();
    }
    StoppedRelease stoppedRelease() const noexcept {
        if(pianoteq9_)return StoppedRelease::ResetAndDiscard;
        return (sharedWheel_ || rasterToneMemberPitch_)?StoppedRelease::Discard:StoppedRelease::Native;
    }
    bool refreshStoppedMetadata(bool keepPorts) override {
        if(currentThreadId()!=metadataThread_ || !active_ || stateRestoreFault_ || commandFlushFault_.load(std::memory_order_acquire) || processing_ || logicalVoices() || events_.count)return false;
        // A CC-assignment restart or a failed mapping scan can pause the worker before the GUI command
        // that caused it reaches DSP. Keep unrelated parameter edits queued,
        // but discard obsolete mapped controls before replacing their cache.
        // An isolated latency notification preserves parameter identities.
        // Keep its accepted GUI edits queued until the processor is active.
        checkPendingTitles(); // Validate before entering the stopped metadata rescan.
        const auto pendingReasons=metadataReasons_.load(std::memory_order_acquire);
        const bool mappingOnly=!(pendingReasons & ~kMidiCCAssignmentChanged) && !midiMappingValid();
        const bool queuedPerformance=automationParameters_.count || orderedMidiCount_;
        const bool queuedEdits=read_.load()!=write_.load();
        const auto blocked=[&](int32 reasons){
            if(mappingOnly && !(reasons & ~kMidiCCAssignmentChanged))return false;
            return queuedPerformance || (queuedEdits && reasons!=kLatencyChanged);
        };
        if(blocked(pendingReasons))return false;
        const auto flags=metadataReasons_.exchange(0,std::memory_order_acq_rel);
        constexpr int32 supported=kParamTitlesChanged|kMidiCCAssignmentChanged|kNoteExpressionChanged|kLatencyChanged;
        if((flags & ~supported) || blocked(flags) || (keepPorts && flags!=kLatencyChanged)){
            metadataReasons_.fetch_or(flags);return false;
        }
        if(mappingOnly){
            auto cursor=read_.load(std::memory_order_relaxed),kept=cursor;
            const auto end=write_.load(std::memory_order_acquire);
            while(cursor!=end){if(!obsoleteParameter(changes_[cursor].id)){changes_[kept]=changes_[cursor];kept=(kept+1)%128;}cursor=(cursor+1)%128;}
            write_.store(kept,std::memory_order_release);
            int32 count=0;for(int32 i=0;i<automationParameters_.count;++i)if(!obsoleteParameter(automationParameters_.values[i].id)){
                if(count!=i){auto &to=automationParameters_.values[count];const auto &from=automationParameters_.values[i];to.id=from.id;to.points=from.points;to.pointCount=from.pointCount;to.maximumOffset=from.maximumOffset;to.value=from.value;curveOverrides_[count]=curveOverrides_[i];}
                ++count;
            }
            automationParameters_.count=count;
            filterOrderedParameters([&](ParamID id,bool){return !obsoleteParameter(id);});
        }
        restart_.store(false,std::memory_order_release);
        const bool previous=refreshingMetadata_;refreshingMetadata_=true;
        struct Finish {bool &flag;bool previous;~Finish(){flag=previous;}}finish{refreshingMetadata_,previous};
        if(flags & kLatencyChanged){
            // SDK: latency is valid after deactivation/reactivation. This path
            // is already restricted to the stopped, note-free control owner.
            // Some effects change auxiliary ports along with latency
            // without including kIoChanged in the original notification.
            if(keepPorts && !refreshBusNames(false)){requestRestart(kIoChanged);return false;}
            if(!reactivateForLatency(true))return false;
            if(keepPorts && !refreshBusNames(false)){requestRestart(kIoChanged);return false;}
        }
        // A stopped Program boundary also requests a refresh without an SDK
        // invalidation. Consume its still-valid feedback first: it can notify
        // a new program list. Marking every Program obsolete before this drain
        // loses that notification and normalizes the next Program using the
        // old list, depending on whether a GUI tick happened before stopping.
        // Actual prior invalidations keep their existing stale-feedback guard.
        try {
            if(!syncParameterFeedback((flags&kParamTitlesChanged)!=0))throw std::runtime_error("VST3 metadata feedback synchronization failed");
        } catch(...) {programsInvalid_.store(true,std::memory_order_release);throw;}
        programsInvalid_.store(true,std::memory_order_release);
        const auto mappingRevision=midiMappingRevision_.fetch_add(1,std::memory_order_acq_rel)+1;
        settleProjectEdits();
        scanParameters();scanNoteExpression();setMidiControlPreparation(true);setMidiControlPreparation(false);
        if(metadataReasons_.load(std::memory_order_acquire) || restart_.load(std::memory_order_acquire))return false;
        preparedMidiMappingRevision_.store(mappingRevision,std::memory_order_release);
        programsInvalid_.store(false,std::memory_order_release);
        // A retained receiver may already have processed several private
        // samples for Bank, SysEx or CC. Align its first project block using
        // that actual phase after the stopped preparation checkpoint.
        dexedNeedsGridSync_=true;
        return true;
    }
    tresult requestRestart(int32 flags) {
        if (currentThreadId() == metadataThread_ && activating_ && (flags & kLatencyChanged)) {
            // The lifecycle owner queries the resulting latency after activation.
            flags &= ~kLatencyChanged;
            if (!flags) return kResultOk;
        }
        if(flags&kIoTitlesChanged){
            if(!(flags&(kReloadComponent|kIoChanged)))portNamesPending_.store(true,std::memory_order_release);
            flags&=~kIoTitlesChanged;
            if(!flags)return kResultOk;
        }
        // Some controllers publish presentation changes from their own
        // worker after state restore. Only the metadata owner can query the
        // controller or read its shape cache. Coalesce title-only notices
        // until that tick; never defer a latency, mapping or layout barrier.
        if(flags==kParamTitlesChanged && currentThreadId()!=metadataThread_){
            if(!pendingTitleCheck_.exchange(true,std::memory_order_release))notifyPluginRestartOwner();
            return kResultOk;
        }
        if(flags&kParamTitlesChanged)displayParameterRevision_.fetch_add(1,std::memory_order_release);
        // State setters on the metadata owner may report changes that the
        // mandatory post-restore scan has yet to read. A later request (even
        // during that scan) and any structural flags still need their own handling.
        constexpr auto rescannedAfterState = kMidiCCAssignmentChanged | kNoteExpressionChanged;
        if ((flags & rescannedAfterState) && currentThreadId() == metadataThread_ && loadingStateData_) {
            flags &= ~rescannedAfterState;
            if(!flags)return kResultOk;
        }
        if(flags & (kReloadComponent | kIoChanged | kMidiCCAssignmentChanged))midiMappingRevision_.fetch_add(1,std::memory_order_release);
        // Initialization/state restore already performs a complete owner-thread
        // rescan. A controller may notify while attaching or loading its state.
        const bool consumedTitles=(flags&kParamTitlesChanged) && currentThreadId()==metadataThread_ && refreshingMetadata_;
        if(consumedTitles)flags&=~kParamTitlesChanged;
        if(consumedTitles && !flags)return kResultOk;
        // A display-only update must not turn a latency notification into
        // a structural restart. Verify the parameter shape first.
        constexpr int32 titleAndLatency=kParamTitlesChanged|kLatencyChanged;
        if((flags&kParamTitlesChanged) && !(flags&~titleAndLatency) && presentationOnlyTitles()){
            presentationChanged_.store(true,std::memory_order_release);
            flags&=~kParamTitlesChanged;
            if(!flags)return kResultOk;
        }
        // A title notification which failed the display-only classification
        // can also change mapped IDs, steps or writability. Invalidate CC as
        // well as Programs until the stopped owner rebuilds both tables.
        if(flags&kParamTitlesChanged)midiMappingRevision_.fetch_add(1,std::memory_order_release);
        if(flags & (kReloadComponent | kIoChanged | kMidiCCAssignmentChanged | kParamTitlesChanged))programsInvalid_.store(true,std::memory_order_release);
        if (flags & (kReloadComponent | kIoChanged | kLatencyChanged | kMidiCCAssignmentChanged | kParamTitlesChanged | kNoteExpressionChanged)) {
            metadataReasons_.fetch_or(flags,std::memory_order_release);
            if(!restart_.exchange(true,std::memory_order_acq_rel))notifyPluginRestartOwner();
            return kResultOk;
        }
        return kResultFalse;
    }
    std::optional<std::uint32_t> tailFrames() const override {
        const auto frames=processor_->getTailSamples();
        // These verified versions report zero despite audible note-release envelopes.
        if(frames==0 && (noteExpressionSynthUnreportedTail_ || dexed101_))return std::nullopt;
        return frames==kInfiniteTail ? 0xffffffffu : frames;
    }
    std::uint32_t latencyFrames() const override {
        return preparedLatency_.load(std::memory_order_acquire);
    }
    std::size_t logicalVoices() const override {
        return parts_.held()+std::count_if(voices_.begin(), voices_.end(), [](auto &v) { return v.id != 0; });
    }
    const char *pitchSupport() const override {
        if(pianoReserve())return "VST3 per-channel pitch bend with pedal reserve";
        if(!parts_.empty())return "Shared tuning with four independent pitch parts";
        if(pitchAdjustment_.mts)return "MIDI Tuning Standard (single-note tuning)";
        if(rasterToneOldPitch_)return rasterToneLegacyPitchStatus;
        if(mappedNotePitch() && supportsLivePitch())return "VST3 pitch bend per MIDI channel";
        return expression_
                   ? "VST3 per-note tuning expression (plugin response requires verification)"
                   : "VST3 initial note tuning only; plugin accuracy unverified, glide unsupported";
    }
    void setTransport(double bpm, double beat, int n, int d, bool playing, bool loop, double a,
                      double b) override {
        for(auto &part:parts_)part->setTransport(bpm,beat,n,d,playing,loop,a,b);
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
    std::vector<PluginInputBus> inputBusInfo() const override {
        std::lock_guard lock(portNamesMutex_);
        return inputInfo_;
    }
    bool setAudioInputBus(std::size_t bus,const float *input) override {
        if(bus>=inputs_.size())return false;
        inputSources_[bus]=input;return true;
    }
    std::atomic<std::uint64_t> lastPlaybackOutputEnd_{UINT64_MAX};
    std::uint64_t playbackLoopOffset_=0;
    int renderedOutputFrames_=0;
    DirectVst3ShadowState shadowState() const noexcept {
        return {shadowEditRevision_.load(std::memory_order_acquire)+handler_.dirtyRevision(),
                metadataReasons_.load(std::memory_order_acquire)==kLatencyChanged};
    }
    std::optional<std::uint64_t> restartTransportCut() const noexcept {
        const auto end=lastPlaybackOutputEnd_.load(std::memory_order_acquire);
        return !processingSuspendedForRestart() || end==UINT64_MAX?std::nullopt:std::optional{end};
    }
    bool canDeferRestartRetirement() const noexcept {
        return currentThreadId()==metadataThread_ && !view_ && !processing_ && processingSuspendedForRestart();
    }
    unsigned restartRenderPrefix() const noexcept override {return completedAudio_?unsigned(renderedOutputFrames_):0u;}
    bool completedAudio_=false;
    bool completedAudioBeforeRestart() const noexcept override {return completedAudio_;}
    std::size_t outputBusCount() const override {return outputs_.size();}
    std::vector<PluginOutputBus> outputBusInfo() const override {
        std::lock_guard lock(portNamesMutex_);
        return outputInfo_;
    }
    bool copyOutputBus(std::size_t index,float *out,int frames) const override {
        if(!out || index>=outputs_.size() || frames<1 || frames>renderedOutputFrames_)return false;
        const auto &bus=outputs_[index];
        if(bus.numChannels<1)return false;
        for(int i=0;i<frames;++i){out[2*i]=bus.channelBuffers32[0][i];out[2*i+1]=bus.channelBuffers32[bus.numChannels>1?1:0][i];}
        return true;
    }
    void setEventProjectFrame(std::int64_t frame) override {eventProjectFrame_=frame;}
    void setTransportSamplePosition(std::optional<std::int64_t> frame) override {transportSamplePosition_=frame;}
    void setTransportLoopOffset(std::uint64_t offset) override {playbackLoopOffset_=offset;}
    bool isDirectFamisynth() const noexcept {
#ifdef CW_WIN64_PLUGIN_CONTEXT
        // Only the verified direct FAMISYNTH-II parent owns this context.
        return sharedWheel_ && renderContext_;
#else
        return false;
#endif
    }
    bool canShareTransport() const noexcept {
        return isDirectFamisynth() && currentThreadId()==metadataThread_ &&
            inputs_.empty() && outputs_.size()==1 && active_ && !restart_.load() &&
            !metadataReasons_.load(std::memory_order_acquire) && !stateRestoreFault_ && !commandFlushFault_.load();
    }
    bool needsDevicePrefill() const noexcept {
#ifdef CW_WIN64_PLUGIN_CONTEXT
        return isDirectFamisynth() && firstProcessPending_;
#else
        return false;
#endif
    }
    void render(float *out, int frames) override {
#ifdef CW_WIN64_PLUGIN_CONTEXT
        if(renderContext_){
            renderContext_->run([&]{renderBlock(out,frames);});
            if(completedAudio_)firstProcessPending_=false;
            return;
        }
#endif
        renderBlock(out,frames);
    }
    // The copy receives identical controller values, including half-pedal
    // depth and CC67, at the original block boundaries. Its wheels must
    // remain independent. Authored edits already arrive via applyProjectParameter.
    void mirrorPianoControls(Vst3Instrument &part) {
        auto mirror=[&](ParamID id,double value){
            if(id==pianoSource_->pedalNoise || std::ranges::any_of(pitchMembers_,
                [id](const auto &m){return m.bend==id;}))return;
            const MidiParameterValue change{id,value};
            if(!part.enqueueMidiParameters({&change,1}))processingError_.store(true);
        };
        for(int32 i=0;i<parameters_.count;++i){
            const auto &q=parameters_.values[i];
            if(!q.authoredSerial && q.pointCount)mirror(q.id,q.points[q.pointCount-1].value);
        }
        for(std::size_t i=0;i<orderedMidiCount_;++i)
            mirror(orderedMidiParameters_[i].id,orderedMidiParameters_[i].value);
    }
    bool renderPianoReserve(Vst3Instrument &part,int frames) {
        // No string has been struck in the reserve yet. Consume each
        // control on its actual frame, allow 100 ms for pedal smoothing,
        // then skip idle DSP. Never clip a sounding key or its release.
        int process=frames;
        if(!pianoSource_->sounding){
            auto &remaining=pianoSource_->settleFrames;
            if(part.automationParameters_.count || part.orderedMidiCount_ ||
               part.read_.load(std::memory_order_relaxed)!=part.write_.load(std::memory_order_acquire))
                remaining=unsigned(std::ceil(rate_*.1));
            process=int(std::min(remaining,unsigned(frames)));
            remaining-=unsigned(process);
        }
        // Preserve each microphone/output pair. The stereo sum is formed
        // exactly once by the ordinary host after the per-bus merge.
        std::array<float,512> stereo;
        if(process){
            part.render(stereo.data(),process);
            if(part.takeProcessingError() || !part.completedAudio_ || !matchingPianoBuses(part))return false;
        }
        part.pitchWheelClock_+=unsigned(frames-process);
        part.position_+=frames-process;
        if(!pianoSource_->sounding)return true;
        for(std::size_t b=0;b<outputs_.size();++b)
            for(int c=0;c<outputs_[b].numChannels;++c){
                auto *dst=outputs_[b].channelBuffers32[c];
                const auto *src=part.outputs_[b].channelBuffers32[c];
                for(int i=0;i<frames;++i)dst[i]+=src[i];
            }
        return true;
    }
    void renderBlock(float *out,int frames) {
        const auto loopOffset=std::exchange(playbackLoopOffset_,0);
        const auto projectFrame=std::exchange(eventProjectFrame_,std::int64_t(-1));
        const auto transportFrame=std::exchange(transportSamplePosition_,std::nullopt);
        renderedOutputFrames_=0;
        completedAudio_=false;
        std::fill_n(out, frames * 2, 0.f);
        if (frames < 1 || frames > 256)
            return;
        if (!active_ || stateRestoreFault_ || commandFlushFault_.load(std::memory_order_acquire)) {
            inputSources_.fill(nullptr);
            processingError_.store(true);
            return;
        }
        const auto muteSuspendedBlock=[&]{
            clearAudioBuffers(frames);
            renderedOutputFrames_=frames;
            inputSources_.fill(nullptr);
        };
        if(processingSuspendedForRestart()){
            muteSuspendedBlock();
            return;
        }
        const auto suspendedDuringBlock=[&]{
            if(!processingSuspendedForRestart())return false;
            // A preliminary DSP call can require deactivation before audio.
            // The timeline rebuild owns the unsent note and controller events.
            events_.count=0;
            automationParameters_.count=0;
            orderedMidiCount_=0;
            sysex_.clear();
            muteSuspendedBlock();
            return true;
        };
        if(!processing_){
            if(!vst3ProcessingNotificationAccepted(processor_->setProcessing(true))){
                inputSources_.fill(nullptr);processingError_.store(true);return;
            }
            processing_=true;
            if(suspendedDuringBlock())return;
        }
        // Dexed carries excess samples from its 64-frame synth blocks.
        // Bring an input-free receiver onto the project grid without
        // consuming its queued events in the alignment audio.
        const bool syncGrid=dexed101_ && dexedNeedsGridSync_ && inputs_.empty() && projectFrame>=0;
        const int prefix=syncGrid?int((unsigned(projectFrame%64)+64-dexedDspPhase_)%64):0;
        clearAudioBuffers(std::max(frames,prefix));
        for(std::size_t bus=0;bus<inputs_.size();++bus)if(const auto *source=inputSources_[bus])
            for(std::uint32_t ch=0;ch<std::uint32_t(inputs_[bus].numChannels);++ch)
                for(int i=0;i<frames;++i)
                    inputs_[bus].channelBuffers32[ch][i]=inputs_[bus].numChannels==1 ? .5f*(source[2*i]+source[2*i+1]) : source[2*i+std::min(ch,1u)];
        parameters_.count = 0;parameters_.maximumOffset=frames-1;
        auto read = read_.load(std::memory_order_relaxed),
             write = write_.load(std::memory_order_acquire);
        if(read!=write && !copyingEdits_.test_and_set(std::memory_order_acquire)){
            while (read != write) {
                auto change = changes_[read];
                int32 index=0,point=0;
                if(auto *queue=obsoleteParameter(change.id)?nullptr:parameters_.addParameterData(change.id,index);
                   queue && queue->addPoint(0,change.value,point)==kResultOk)
                    parameters_.values[index].authoredSerial=change.serial;
                read = (read + 1) % 128;
            }
            read_.store(read, std::memory_order_release);
            copyingEdits_.clear(std::memory_order_release);
        }
        const auto guard=curveGuard();
        for(int32 i=0;i<automationParameters_.count;++i){
            int32 index=0;auto &change=automationParameters_.values[i];
            if(obsoleteParameter(change.id))continue;
            // The SDK callback may have completed after the curve was queued.
            if(const auto curve=curveOverrides_[i];curve && !parameterLatched(change.id,guard))
                if(change.addPoint(0,*curve,index)!=kResultOk)processingError_.store(true);
            if(!change.pointCount)continue;
            if(auto *queue=parameters_.addParameterData(change.id,index)){
                parameters_.values[index].authoredSerial=0;
                for(int32 point=0;point<change.pointCount;++point)
                    if(queue->addPoint(change.points[point].offset,change.points[point].value,index)!=kResultOk)processingError_.store(true);
            }
            else processingError_.store(true);
        }
        automationParameters_.count=0;
        if(isLatchGuard(guard) && orderedMidiCount_)
            filterOrderedParameters([&](ParamID id,bool curve){return !curve || !parameterLatched(id,guard);});
        if(auto *part=pianoReserve()){
            part->eventProjectFrame_=projectFrame;
            part->transportSamplePosition_=transportFrame;
            part->playbackLoopOffset_=loopOffset;
            mirrorPianoControls(*part);
        }
        if(singleWheel_!=kNoParamId){
            // Resolve the wheel after this block's parameter changes. The
            // instrument maps its Bend Range control to 0..12 semitones.
            for(int32 i=0;i<parameters_.count;++i){
                const auto &q=parameters_.values[i];
                if(!q.pointCount)continue;
                const double value=q.points[q.pointCount-1].value;
                if(q.id==3)wheelRange_=std::round(value*12);
                if(q.authoredSerial || q.id==singleWheel_)continue;
                const MidiParameterValue change{q.id,value};
                for(auto &part:parts_)if(!part->enqueueMidiParameters({&change,1}))processingError_.store(true);
            }
            for(auto &part:parts_)if(orderedMidiCount_ &&
                !part->enqueueMidiParameters({orderedMidiParameters_.data(),orderedMidiCount_}))processingError_.store(true);
            if(pendingBend_){
                const double wheel=wheelRange_>0?std::clamp(.5+.5*pitchAdjustment_.offset(*pendingBend_)/wheelRange_,0.,1.):.5;
                int32 index=0,point=0;
                auto *queue=parameters_.addParameterData(singleWheel_,index);
                if(!queue || queue->addPoint(0,wheel,point)!=kResultOk)processingError_.store(true);
                pendingBend_.reset();
            }
        }
        outputParameters_.count = 0;outputParameters_.maximumOffset=frames-1;
        outputEvents_.count = 0;
        ProcessContext context{};
        context.state = (playing_ ? ProcessContext::kPlaying : 0) | ProcessContext::kTempoValid |
                        ProcessContext::kTimeSigValid | ProcessContext::kProjectTimeMusicValid |
                        ProcessContext::kCycleValid | (looping_ ? ProcessContext::kCycleActive : 0);
        context.sampleRate = rate_;
        context.projectTimeSamples = transportFrame ? *transportFrame : std::int64_t(beat_ * 60 / bpm_ * rate_);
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
        if(prefix){
            auto prefixContext=context;
            prefixContext.projectTimeSamples=(transportFrame ? *transportFrame : projectFrame)-prefix;
            prefixContext.state&=~ProcessContext::kProjectTimeMusicValid;
            auto prefixData=data;
            prefixData.numSamples=prefix;
            prefixData.inputEvents=nullptr;
            prefixData.outputEvents=nullptr;
            prefixData.inputParameterChanges=nullptr;
            prefixData.outputParameterChanges=nullptr;
            prefixData.processContext=&prefixContext;
            if(processor_->process(prefixData)!=kResultOk){
                processingError_.store(true);events_.count=0;sysex_.clear();inputSources_.fill(nullptr);
                return;
            }
            dexedDspPhase_=(dexedDspPhase_+unsigned(prefix))%64;
            if(suspendedDuringBlock())return;
            clearAudioBuffers(frames);
            for(auto &bus:outputs_)bus.silenceFlags=0;
        }
        if(syncGrid)dexedNeedsGridSync_=false;
        const auto orderedCount=orderedMidiCount_;orderedMidiCount_=0;
        if(orderedCount){
            // A VST3 queue has one value per parameter/sample. Flush command
            // transactions separately at numSamples=0, with no pending notes,
            // so repeats and order survive without advancing the DSP clock.
            data.numSamples=0;data.inputEvents=nullptr;
            auto flush=[&]{
                outputParameters_.count=0;outputParameters_.maximumOffset=0;outputEvents_.count=0;
                if(processor_->process(data)!=kResultOk)return false;
                publishParameterFeedback(parameters_,outputParameters_,processMode_==kRealtime);
                return true;
            };
            bool accepted=!parameters_.count || flush();
            for(std::size_t i=0;accepted && i<orderedCount && !processingSuspendedForRestart();++i){
                const auto &command=orderedMidiParameters_[i];if(obsoleteParameter(command.id))continue;
                parameters_.count=0;parameters_.maximumOffset=0;
                int32 index=0;auto *queue=parameters_.addParameterData(command.id,index);
                accepted=queue && queue->addPoint(0,command.value,index)==kResultOk && flush();
            }
            parameters_.count=0;parameters_.maximumOffset=frames-1;
            outputParameters_.count=0;outputParameters_.maximumOffset=frames-1;outputEvents_.count=0;
            data.numSamples=frames;data.inputEvents=&events_;
            if(!accepted){
                // Earlier commands may have changed DSP state already. Do not
                // let the next block make that partial transaction audible.
                commandFlushFault_.store(true,std::memory_order_release);
                processingError_.store(true);events_.count=0;sysex_.clear();
                position_+=frames;inputSources_.fill(nullptr);return;
            }
            if(suspendedDuringBlock())return;
        }
        submitDamperNoteOffs(damperNoteOffDue_,0);
        if(frames>1)submitDamperNoteOffs(events_.reserved,1);
        if (!noteExpressionMappingValid()) {
            // Keep note gates while the controller rescans. Even predefined
            // expression types can disappear when a plugin changes programs.
            // Retain the base pitch of queued onsets when their pair is removed.
            for(int32 i=0;i<events_.count;++i){
                const auto cents=events_.noteOnFallbackCents[i];
                auto &event=events_.values[i];
                if(event.type!=Event::kNoteOnEvent || cents==0)continue;
                event.noteOn.tuning=cents;
                for(auto &voice:voices_)if(voice.id && voice.noteId==event.noteOn.noteId){
                    voice.noteOnSemitones=cents/100.;
                    break;
                }
            }
            const auto end = events_.values.begin() + events_.count;
            events_.count = static_cast<int32>(std::remove_if(
                events_.values.begin(), end, [](const Event &event) {
                    return event.type == Event::kNoteExpressionValueEvent;
                }) - events_.values.begin());
        }
        if (processor_->process(data) == kResultOk) {
            if(auto *part=pianoReserve()){
                if(!renderPianoReserve(*part,frames))processingError_.store(true);
            }else if(!parts_.empty() && !parts_.mix(outputs_[0].channelBuffers32,outputs_[0].numChannels,frames))
                processingError_.store(true);
            // Apply the gate after mixing the four tuned parts so dedicated
            // bus output and the stereo sum agree on the first audible frame.
            if(transportSound_ && transportSound_->stopped())clearAudioBuffers(frames);
            if(mappedNotePitch())pitchWheelClock_+=unsigned(frames);
            firstUnsubmittedNoteId_=nextId_;
            if(dexed101_)dexedDspPhase_=(dexedDspPhase_+unsigned(frames))%64;
            renderedOutputFrames_=frames;
            completedAudio_=true;
            const bool playback=processMode_!=kOffline && playing_ && projectFrame>=0 &&
                transportFrame==projectFrame && loopOffset<UINT64_MAX-std::uint64_t(projectFrame)-unsigned(frames);
            lastPlaybackOutputEnd_.store(playback?loopOffset+std::uint64_t(projectFrame)+unsigned(frames):UINT64_MAX,
                                         std::memory_order_release);
            publishParameterFeedback(parameters_,outputParameters_,processMode_==kRealtime);
            for (auto &b : outputs_)
                for (int i = 0; i < frames; ++i) {
                    out[2 * i] += b.channelBuffers32[0][i];
                    out[2 * i + 1] += b.channelBuffers32[b.numChannels > 1 ? 1 : 0][i];
                }
        } else processingError_.store(true);
        events_.count = 0;sysex_.clear();
        if(frames==1)damperNoteOffDue_=events_.reserved;
        position_ += frames;
        inputSources_.fill(nullptr);
    }
    std::vector<PluginParameter> readParameterList(bool includeValues) {
        std::vector<PluginParameter> list;
        if (!controller_)
            return list;
        const auto count=controller_->getParameterCount();
        if(count<0 || std::size_t(count)>pluginParameterCapacity)
            throw std::runtime_error("VST3 parameter count "+std::to_string(count)+
                " is outside the supported range 0-"+std::to_string(pluginParameterCapacity));
        list.reserve(count);
        for (int i = 0; i < count; ++i) {
            ParameterInfo info{};
            if (controller_->getParameterInfo(i, info) == kResultOk) {
                std::string name;
                for (auto c : info.title) {
                    if (!c)
                        break;
                    name += c < 128 ? char(c) : '?';
                }
                list.push_back({info.id, std::move(name), includeValues ? controller_->getParamNormalized(info.id) : 0,
                    bool(info.flags&ParameterInfo::kIsProgramChange),bool(info.flags&ParameterInfo::kIsHidden),
                    bool(info.flags&ParameterInfo::kIsReadOnly),
                    std::isfinite(info.defaultNormalizedValue) && info.defaultNormalizedValue >= 0 && info.defaultNormalizedValue <= 1
                        ? std::optional<double>{info.defaultNormalizedValue} : std::nullopt});
            }
        }
        return list;
    }
    std::vector<PluginParameter> parameters() override {return readParameterList(true);}
    void refreshDisplayCatalog() {
        const auto revision=displayParameterRevision_.load(std::memory_order_acquire);
        if(displayCatalogRevision_!=revision){
            displayCatalog_=readParameterList(false);
            displayCatalogRevision_=revision;
        }
    }
    void refreshPlaybackCatalog() {
        if(controller_->getParameterCount()!=int(displayCatalog_.size()))displayCatalogRevision_=0;
        refreshDisplayCatalog();
    }
    std::vector<std::uint32_t> playbackParameterIds() override {
        if(!controller_)return {};
        refreshPlaybackCatalog();
        std::vector<std::uint32_t> ids;
        ids.reserve(displayCatalog_.size());
        for(const auto &p:displayCatalog_)ids.push_back(p.id);
        return ids;
    }
    std::vector<PlaybackParameterValue> playbackParameterValues() override {
        if(!controller_)return {};
        refreshPlaybackCatalog();
        std::vector<PlaybackParameterValue> values;
        values.reserve(displayCatalog_.size());
        for(const auto &p:displayCatalog_)values.push_back({p.id,controller_->getParamNormalized(p.id),p.programSelector});
        return values;
    }
    std::vector<PluginParameter> displayParameters(bool,const KeepHiddenPluginParameter &keepHidden) override {
        refreshDisplayCatalog();
        std::vector<PluginParameter> values;
        for(const auto &parameter:displayCatalog_){
            if(parameter.hidden && (!keepHidden || !keepHidden(parameter.id)))continue;
            auto &value=values.emplace_back(parameter);
            value.value=controller_->getParamNormalized(parameter.id);
        }
        return values;
    }
    std::vector<PluginParameter> projectParameters() override {
        auto list=parameters();
        auto replace=[&](std::uint32_t id,double value){
            auto found=std::find_if(list.begin(),list.end(),[&](const auto &parameter){return parameter.id==id;});
            if(found==list.end())list.push_back({id,{},value});else found->value=value;
        };
        midiControls_.projectBaseline([&](const auto &entry){replace(entry.id,entry.value);});
        for(unsigned i=0;i<projectEditCount_;++i)replace(projectEdits_[i].id,projectEdits_[i].value);
        return list;
    }
    std::optional<double> applyProjectParameter(std::uint32_t id,double value) override {
        return applyParameterEdit(id,value,0);
    }
    std::optional<double> applyParameterEdit(std::uint32_t id,double value,std::uint32_t editorGuard) {
        if (commandFlushFault_.load(std::memory_order_acquire) || !controller_ || obsoleteParameter(id) || !std::isfinite(value) || value < 0 || value > 1) return {};
        const auto count=controller_->getParameterCount();
        ParameterInfo info{};
        bool found=false;
        if(currentThreadId()==metadataThread_ && parameterShapesValid_){
            const auto entry=std::lower_bound(parameterShapes_.begin(),parameterShapes_.end(),id,
                [](const auto &shape,auto parameter){return shape.id<parameter;});
            if(entry!=parameterShapes_.end() && entry->id==id){
                // Treat the index as a hint. The controller may reorder the
                // list or change writability after the last metadata scan.
                const auto index=entry->index;
                found=index<count && controller_->getParameterInfo(index,info)==kResultOk && info.id==id;
            }
        }
        for(int32 i=0;!found && i<count;++i)
            found=controller_->getParameterInfo(i,info)==kResultOk && info.id==id;
        if(!found || (info.flags & ParameterInfo::kIsReadOnly) || obsoleteParameter(id) ||
           nextProjectEditSerial_>=UINT64_MAX-reservedProjectEdits_)return {};
        // A controller call can synchronously perform another edit. Reserve
        // capacity, never a slot: the inner call may publish it to audio.
        const auto queued=(write_.load(std::memory_order_relaxed)+128-read_.load(std::memory_order_acquire))%128;
        if(queued+reservedProjectEdits_>=changes_.size()-1)return {};
        const auto findEdit=[&]{
            return std::find_if(projectEdits_.begin(),projectEdits_.begin()+projectEditCount_,
                                [&](const auto &entry){return entry.id==id;});
        };
        if(projectEditCount_+reservedProjectEdits_>=projectEdits_.size() &&
           findEdit()==projectEdits_.begin()+projectEditCount_)return {};
        double previous,accepted;
        {
            struct Reservation {
                unsigned &count;
                explicit Reservation(unsigned &n):count(n){++count;}
                ~Reservation(){--count;}
            } reservation(reservedProjectEdits_);
            previous=controller_->getParamNormalized(id);
            if(controller_->setParamNormalized(id,value)!=kResultOk)return {};
            // Preserve the actual accepted value for quantizing controllers.
            accepted=controller_->getParamNormalized(id);
        }
        const auto write=write_.load(std::memory_order_relaxed),next=(write+1)%128;
        auto edit=findEdit();
        if(edit==projectEdits_.begin()+projectEditCount_)++projectEditCount_;
        // A continuous parameter can still report its old value until the
        // processor consumes the change. Keep the submitted value in that
        // case; an explicit processor reply still wins in settleProjectEdits.
        const bool unchanged=info.stepCount==0 && accepted==previous && value!=previous;
        // Only an accepted performEdit owns a latch. Publish before either
        // the SPSC append or a folded tail becomes visible to the processor.
        if(isLatchGuard(editorGuard))
            if(auto *gesture=gestureFor(id))gesture->latched.store(editorGuard,std::memory_order_release);
        // Without a running audio callback, native editors can produce
        // hundreds of moves. Adjacent changes to one continuous control
        // would collapse to the same point at offset zero in ParamQueue.
        // Keep the pending point's serial: the restart handoff requires a
        // contiguous sequence. Never fold across a restart or a program.
        bool folded=false;
        if((write+128-read_.load(std::memory_order_acquire))%128>=16 &&
           !info.stepCount && !(info.flags & ParameterInfo::kIsProgramChange) &&
           !restart_.load(std::memory_order_acquire) && !restartEditRoute_.load(std::memory_order_acquire) &&
           !processingSuspendedForRestart() && !copyingEdits_.test_and_set(std::memory_order_acquire)){
            auto &tail=changes_[(write+127)%128];
            if(read_.load(std::memory_order_acquire)!=write && tail.id==id && tail.serial==nextProjectEditSerial_){
                tail.value=value;
                folded=true;
            }
            copyingEdits_.clear(std::memory_order_release);
        }
        if(!folded)changes_[write]={id,value,++nextProjectEditSerial_};
        *edit={id,!unchanged && std::isfinite(accepted) && accepted>=0 && accepted<=1?accepted:value,nextProjectEditSerial_};
        shadowEditRevision_.fetch_add(1,std::memory_order_release);
        if(!folded)write_.store(next,std::memory_order_release);
        stateDirty_.store(true);
        const auto result=edit->value;
        if(magical8bit110_)cacheMagicalParameter(id,result);
        for(auto &part:parts_)if((!pianoSource_ || id!=pianoSource_->pedalNoise) &&
            !part->applyProjectParameter(id,value))processingError_.store(true);
        if(currentThreadId()==metadataThread_){
            if(auto *route=restartEditRoute_.load(std::memory_order_acquire)){
                try{
                    forwardDirectVst3RestartEdits(*this,*route->incoming,route->forwardedThrough);
                }catch(...){
                    // The original edit stays queued. Reclamation can retry the unforwarded suffix.
                }
            }
        }
        return result;
    }
    std::optional<std::span<const std::uint32_t>> restartAutomationIds() const noexcept {
        if(currentThreadId()!=metadataThread_ || !nativeStateRestored_ || !active_ || stateRestoreFault_ ||
           refreshingMetadata_ || !parameterShapesValid_ || metadataReasons_.load(std::memory_order_acquire) ||
           commandFlushFault_.load(std::memory_order_acquire))return {};
        return std::span<const std::uint32_t>(automatable_);
    }
    bool supportsParameterAutomation(std::uint32_t id) const override {
        return std::binary_search(automatable_.begin(),automatable_.end(),id);
    }
    bool setAutomationParameter(std::uint32_t id,double value) override {
        return setPerformanceParameter(id,value,true);
    }
    bool setManualAutomationParameter(std::uint32_t id,double value) override {
        return setPerformanceParameter(id,value,false);
    }
    bool setPerformanceParameter(std::uint32_t id,double value,bool curve) {
        if(commandFlushFault_.load(std::memory_order_acquire) || obsoleteParameter(id) || !supportsParameterAutomation(id) || !std::isfinite(value) || value<0 || value>1)return false;
        if(curve && parameterLatched(id,curveGuard()))return true;
        const MidiParameterValue change{id,value};
        const bool accepted=orderedMidiCount_?enqueueMidiParameters({&change,1},curve):queuePerformancePoint(id,value,curve);
        if(accepted && magical8bit110_)cacheMagicalParameter(id,value);
        return accepted;
    }
    void setParameter(std::uint32_t id, double value) override {applyProjectParameter(id,value);}
    // Audio processing must be suspended by the caller before capturing state.
    void flushBeforeSave() {
        const auto read=read_.load(std::memory_order_relaxed),write=write_.load(std::memory_order_acquire);
        if (read==write) return;
        if(!active_ || stateRestoreFault_)throw std::runtime_error("VST3 is unavailable for pending parameter flush");
        if(processingSuspendedForRestart())throw std::runtime_error("VST3 parameter flush requested restart; rebuild before saving");
        Vst3PreparationStep buffers(&Vst3RestartPreparationTiming::flushBuffersMs);
        // The caller owns the receiver exclusively while rendering is
        // suspended. The zero-frame flush can reuse its process queues.
        auto &changes=parameters_;
        auto &outputChanges=outputParameters_;
        struct ResetScratch {
            Parameters &input,&output;
            Events &events;
            ~ResetScratch(){
                input.count=output.count=events.count=0;
                input.maximumOffset=output.maximumOffset=255;
            }
        } reset{changes,outputChanges,outputEvents_};
        changes.count=outputChanges.count=outputEvents_.count=0;
        changes.maximumOffset=outputChanges.maximumOffset=0;
        Events emptyEvents;
        for(auto cursor=read;cursor!=write;cursor=(cursor+1)%128) {
            if(obsoleteParameter(changes_[cursor].id))continue;
            int32 index=0,point=0;
            auto *queue=changes.addParameterData(changes_[cursor].id,index);
            if (!queue || queue->addPoint(0,changes_[cursor].value,point)!=kResultOk)
                throw std::runtime_error("VST3 pending parameter batch unavailable");
            changes.values[index].authoredSerial=changes_[cursor].serial;
            if(singleWheel_!=kNoParamId && changes_[cursor].id==3)
                wheelRange_=std::round(changes_[cursor].value*12);
        }
        ProcessContext context{};
        context.sampleRate=rate_;context.tempo=bpm_;context.projectTimeMusic=beat_;
        context.projectTimeSamples=position_;
        context.state=ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
        ProcessData data{};
        data.processMode=processMode_;data.symbolicSampleSize=kSample32;data.numSamples=0;
        // Dexed's JUCE wrapper calls its DSP on a zero-frame block if
        // audio buses are present. A state-save parameter flush has no audio.
        if(!dexed101_){
            data.numInputs=int(inputs_.size());data.numOutputs=int(outputs_.size());
            data.inputs=inputs_.data();data.outputs=outputs_.data();
        }
        data.inputEvents=&emptyEvents;data.outputEvents=&outputEvents_;
        data.inputParameterChanges=&changes;data.outputParameterChanges=&outputChanges;data.processContext=&context;
        buffers.finish();
        // A zero-frame process call still requires the VST3 processing state.
        // Preserve the caller's stopped state when saving after audio has stopped.
        const bool resumeForFlush=!processing_;
        if(resumeForFlush){
            if(!vst3ProcessingNotificationAccepted(processor_->setProcessing(true)))
                throw std::runtime_error("VST3 refused to start pending parameter flush");
            processing_=true;
        }
        std::exception_ptr error;
        const auto requiresRestart=[&]{return restart_.load() || processingSuspendedForRestart();};
        try {
            if(processingSuspendedForRestart())
                throw std::runtime_error("VST3 parameter flush requested restart; rebuild before saving");
            auto *measurement=restartPreparationTiming;
            double processMs=0;
            Vst3PreparationStep roundTrip(&Vst3RestartPreparationTiming::flushRoundTripMs);
            const auto result=vst3ParameterFlushThread().process(*processor_,data,measurement?&processMs:nullptr);
            roundTrip.finish();
            if(measurement)measurement->flushProcessMs+=processMs;
            if(result!=kResultOk)throw std::runtime_error("VST3 rejected pending parameter flush before save");
            if(requiresRestart())throw std::runtime_error("VST3 parameter flush requested restart; rebuild before saving");
        } catch (...) {error=std::current_exception();}
        if(resumeForFlush){
            try {stopProcessing();}
            catch (...) {
                processingError_.store(true);
                if(!error)error=std::current_exception();
            }
        }
        if(error) std::rethrow_exception(error);
        if(resumeForFlush && processing_)throw std::runtime_error("VST3 refused to stop pending parameter flush");
        if(requiresRestart())throw std::runtime_error("VST3 parameter flush requested restart; rebuild before saving");
        publishParameterFeedback(changes,outputChanges);
        read_.store(write,std::memory_order_release);
    }
    std::vector<std::uint8_t> saveState() override {return saveNativeState(true);}
    void flushRestoredParameterEdits() override {
        for(auto &part:parts_)part->flushRestoredParameterEdits();
        Vst3PreparationStep flush(&Vst3RestartPreparationTiming::parameterFlushMs);
        settleStateParameters(true);
    }
    std::vector<std::uint8_t> saveSuspendedState(std::vector<std::uint32_t> &pending) {
        const auto read=read_.load(std::memory_order_relaxed),write=write_.load(std::memory_order_acquire);
        for(auto cursor=read;cursor!=write;cursor=(cursor+1)%changes_.size())pending.push_back(changes_[cursor].id);
        return saveNativeState(false);
    }
    std::optional<std::vector<std::uint8_t>> captureStoppedShadowNativeState() {
        if(currentThreadId()!=metadataThread_)return {};
        const auto canCapture=[&]{
            return active_ && !processing_ && !refreshingMetadata_ && !stateRestoreFault_ &&
                !commandFlushFault_.load(std::memory_order_acquire) && !processingError_.load(std::memory_order_acquire) &&
                !controllerError_.load(std::memory_order_acquire) && !metadataReasons_.load(std::memory_order_acquire) &&
                !restart_.load(std::memory_order_acquire) && !portNamesPending_.load(std::memory_order_acquire) &&
                !parameterFeedbackPending_.load(std::memory_order_acquire) &&
                read_.load(std::memory_order_relaxed)==write_.load(std::memory_order_acquire) &&
                !logicalVoices() && !automationParameters_.count && !orderedMidiCount_ && !sysex_.messages &&
                std::all_of(events_.values.begin(),events_.values.begin()+events_.count,[](const Event &event){
                    return event.type==Event::kNoteOffEvent;
                });
        };
        if(!canCapture())return {};
        const auto editRevision=shadowState().editRevision;
        auto state=readNativeState();
        if(!canCapture() || shadowState().editRevision!=editRevision)return {};
        return state;
    }
private:
    void settleStateParameters(bool flush) {
        if(commandFlushFault_.load(std::memory_order_acquire))throw std::runtime_error("VST3 command processing failed; reload a known state before saving");
        if(flush)flushBeforeSave();
        if(!syncParameterFeedback())throw std::runtime_error("VST3 controller rejected parameter feedback; state not saved");
        settleProjectEdits();
    }
    std::vector<std::uint8_t> saveNativeState(bool flush) {
        settleStateParameters(flush);
        return readNativeState();
    }
    std::vector<std::uint8_t> readNativeState() {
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
public:
    void loadState(const std::vector<std::uint8_t> &bytes) override {
        // A new patch can change the bus layout and the pedal control.
        // Only the stopped plan preparation may stage a matching copy.
        if(pianoReserve())parts_.clear();
        for(auto &part:parts_){
            part->pitchAdjustment_=pitchAdjustment_;
            part->loadState(bytes);
        }
        pendingBend_.reset();
        Vst3PreparationStep state(&Vst3RestartPreparationTiming::stateMs);
        stateRestoreFault_=true;
        midiMappingRevision_.fetch_add(1,std::memory_order_release);
        // Failed restores must not advertise a mapping from the previous state.
        programsInvalid_.store(true,std::memory_order_release);
        refreshingMetadata_=true;
        struct FinishRefresh {bool &value;~FinishRefresh(){value=false;}} finishRefresh{refreshingMetadata_};
        if (bytes.size() < 4)
            throw std::runtime_error("Invalid VST3 state");
        std::uint32_t count = 0;
        for (int i = 0; i < 4; ++i)
            count |= std::uint32_t(bytes[i]) << (i * 8);
        if (count > bytes.size() - 4)
            throw std::runtime_error("Invalid VST3 component state");
        // Owner control path: no concurrent audio callback may use this instance.
        if (processing_) {
            if (!vst3ProcessingNotificationAccepted(processor_->setProcessing(false)))
                throw std::runtime_error("VST3 refused stop for state restore");
            processing_ = false;
        }
        if (active_) {
            if (component_->setActive(false) != kResultOk)
                throw std::runtime_error("VST3 refused deactivation for state restore");
            active_ = false;
        }
        events_.count=0;sysex_.clear();events_.reserved=damperNoteOffDue_=0;
        automationParameters_.count=0;orderedMidiCount_=0;
        voices_={};
        read_.store(write_.load(std::memory_order_acquire),std::memory_order_release);
        inputSources_.fill(nullptr);
        feedback_.clear();
        parameterFeedbackPending_.store(false,std::memory_order_relaxed);
        // This exclusive full state/lifecycle replacement supersedes requests
        // from the old instance state. Clear them before applying the new
        // state, so any later notification remains pending. The fault latch
        // stays set if restoration fails; old DSP can never resume that way.
        metadataReasons_.store(0,std::memory_order_release);
        restart_.store(false,std::memory_order_release);
        portNamesPending_.store(false,std::memory_order_release);
        portNamesChanged_=false;
        Stream component;
        component.bytes.assign(bytes.begin() + 4, bytes.begin() + 4 + count);
        {
            loadingStateData_=true;
            struct FinishStateData {bool &flag;~FinishStateData(){flag=false;}} finishStateData{loadingStateData_};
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
        }
        state.finish();
        Vst3PreparationStep activation(&Vst3RestartPreparationTiming::activationMs);
        inputSources_.fill(nullptr);
        inputs_.clear();outputs_.clear();inputInfo_.clear();outputInfo_.clear();
        buses(kInput);buses(kOutput);
        if (outputs_.empty())throw std::runtime_error("VST3 restored state has no output");
        for(int dir=0;dir<2;++dir)
            for(int i=0;i<component_->getBusCount(kEvent,BusDirection(dir));++i)
                component_->activateBus(kEvent,BusDirection(dir),i,true);
        {
        ActivationScope activationScope(activating_);
        ProcessSetup setup{};setup.processMode=processMode_;setup.symbolicSampleSize=kSample32;
        setup.maxSamplesPerBlock=256;setup.sampleRate=rate_;
        if(processor_->setupProcessing(setup)!=kResultOk || component_->setActive(true)!=kResultOk)
            throw std::runtime_error("VST3 restored state activation failed");
        active_=true;
        dexedNeedsGridSync_=true;dexedDspPhase_=0;
        if(!vst3ProcessingNotificationAccepted(processor_->setProcessing(true)))
            throw std::runtime_error("VST3 restored state processing failed");
        processing_=true;
        publishActivatedLatency();
        }
        nativeStateRestored_=true;
        activation.finish();
        Vst3PreparationStep metadata(&Vst3RestartPreparationTiming::metadataMs);
        const auto mappingRevision=midiMappingRevision_.load(std::memory_order_acquire);
        scanParameters();
        scanNoteExpression();
        // A new receiver's project snapshot applies its parameter overlay
        // before initializing the MIDI baseline in restorePluginState.
        if(!restoringInitialParameterSnapshot_){
            setMidiControlPreparation(true);
            setMidiControlPreparation(false);
        }
        preparedMidiMappingRevision_.store(mappingRevision,std::memory_order_release);
        programsInvalid_.store(false,std::memory_order_release);
        stateRestoreFault_=false;commandFlushFault_.store(false,std::memory_order_release);
        if (sixSines121_ && controller_) {
            // The wrapped processor can stay silent after restoring an
            // unchanged patch. Resend its saved output gain to latch the DSP
            // state, including an intentional zero gain.
            constexpr ParamID outputGain = 556;
            const bool wasDirty = stateDirty_.load(std::memory_order_relaxed);
            if (applyProjectParameter(outputGain, controller_->getParamNormalized(outputGain))) {
                flushRestoredParameterEdits();
                stateDirty_.store(wasDirty, std::memory_order_relaxed);
            }
        }
    }
    bool editorVisible() const noexcept override{return editor_.visible();}
    void hideEditor() override{editor_.hide();}
    void setEditorAppearance(const PluginEditorAppearance &appearance) noexcept override {editor_.setAppearance(appearance);}
    PluginPresetAction takePresetMenuRequest() noexcept override{return editor_.takePresetMenuRequest();}
    void preparePlaybackEditor(){
#ifdef _WIN32
        // Constructing this JUCE view resets sustained notes in v1.1.0.
        // A hidden, attached view can subsequently be shown without a reset.
        if(magical8bit110_ && pluginEditorWindowOwner())openEditor(false);
#endif
    }
    bool showEditor() override {return openEditor(true);}
    bool openEditor([[maybe_unused]] bool visible) {
        if(processMode_==kOffline)return false;
        if (!controller_)
            return false;
        if (view_) {
            int width=0,height=0;
            if(editor_.clientSize(width,height)){
                return !visible || editor_.show();
            }
            // The native parent was destroyed outside normal hide/reopen.
            // Detach the obsolete SDK view before constructing a new parent.
            frame_.unbindUserResize();view_->setFrame(nullptr);
            frame_.view=nullptr;frame_.editor=nullptr;
            view_->removed();view_->release();view_=nullptr;
        }
#ifndef _WIN32
        return false; // Embedded editors need a native parent window; Win32 only for now.
#else
        view_ = controller_->createView("editor");
        if (!view_)
            return false;
        if (view_->isPlatformTypeSupported(kPlatformTypeHWND) != kResultOk) {
            view_->release();
            view_ = nullptr;
            return false;
        }
        ViewRect rect{};
        if(view_->getSize(&rect)!=kResultOk || Steinberg::int64(rect.right)-rect.left<=0 || Steinberg::int64(rect.bottom)-rect.top<=0 ||
           Steinberg::int64(rect.right)-rect.left>16384 || Steinberg::int64(rect.bottom)-rect.top>16384) {
            view_->release();view_=nullptr;return false;
        }
        if(transportSound_)editor_.instrumentSound=&*transportSound_;
        auto window = editor_.create(rect.right - rect.left,
                                     rect.bottom - rect.top, false);
        frame_.view=view_;frame_.editor=&editor_;
        if(!window || view_->setFrame(&frame_)!=kResultOk) {
            view_->setFrame(nullptr);frame_.view=nullptr;frame_.editor=nullptr;
            view_->release();view_=nullptr;editor_.hide();return false;
        }
        if (view_->attached(window, kPlatformTypeHWND) != kResultOk) {
            view_->setFrame(nullptr);frame_.view=nullptr;frame_.editor=nullptr;
            view_->release();
            view_ = nullptr;
            editor_.hide();
            return false;
        }
        frame_.bindUserResize();
        frame_.updateScale(editor_.scale());
        return !visible || editor_.show();
#endif
    }
};
std::optional<std::vector<std::uint8_t>> captureSuspendedVst3State(IInstrument &source,std::vector<std::uint32_t> &pending) {
    auto *vst3=dynamic_cast<Vst3Instrument *>(&source);
    if(vst3 && vst3->processingSuspendedForRestart())
        return invokePluginControl(source,[&]{return vst3->saveSuspendedState(pending);});
    return std::nullopt;
}
std::optional<std::vector<std::uint8_t>> captureStoppedDirectVst3ShadowNativeState(IInstrument &source) {
    if(auto *vst3=dynamic_cast<Vst3Instrument *>(&source))
        return invokePluginControl(source,[&]{return vst3->captureStoppedShadowNativeState();});
    return {};
}
bool activateSuspendedVst3LatencyForSnapshot(IInstrument &source) {
    auto *vst3=dynamic_cast<Vst3Instrument *>(&source);
    return vst3 && invokePluginControl(source,[&]{return vst3->activateLatencyForSnapshot();});
}
bool directVst3CanDeferRestartRetirement(const IInstrument &source) noexcept {
    const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source);
    return vst3 && invokePluginControl(source,[&]{return vst3->canDeferRestartRetirement();});
}
std::optional<DirectVst3ShadowState> directVst3ShadowState(const IInstrument &source) noexcept {
    if(const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source))return vst3->shadowState();
    return std::nullopt;
}
std::optional<std::uint64_t> directVst3RestartTransportCut(const IInstrument &source) noexcept {
    if(const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source))return vst3->restartTransportCut();
    return std::nullopt;
}
std::optional<std::span<const std::uint32_t>> directVst3RestartAutomationIds(const IInstrument &source) noexcept {
    if(const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source))
        return invokePluginControl(source,[&]{return vst3->restartAutomationIds();});
    return std::nullopt;
}
std::optional<std::uint64_t> directVst3ProjectEditWatermark(const IInstrument &source) noexcept {
    if(const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source))
        return invokePluginControl(source,[&]{return vst3->projectEditWatermark();});
    return std::nullopt;
}
void publishDirectVst3RestartEditRoute(IInstrument &outgoing,IInstrument &incoming,Vst3RestartEditRoute &route) noexcept {
    auto *old=dynamic_cast<Vst3Instrument *>(&outgoing);
    if(!old)return;
    route.incoming=&incoming;
    old->publishRestartEditRoute(route);
}
void clearDirectVst3RestartEditRoute(IInstrument &outgoing,Vst3RestartEditRoute &route) noexcept {
    if(auto *old=dynamic_cast<Vst3Instrument *>(&outgoing))old->clearRestartEditRoute(route);
}
bool forwardDirectVst3RestartEdits(const IInstrument &outgoing,IInstrument &incoming,std::uint64_t &watermark) {
    const auto *old=dynamic_cast<const Vst3Instrument *>(&outgoing);
    auto *next=dynamic_cast<Vst3Instrument *>(&incoming);
    return old && next && invokePluginControl(outgoing,[&]{return old->forwardRestartEdits(*next,watermark);});
}
std::uint64_t directVst3ProjectEditSerial(const IInstrument &source,std::uint32_t parameter) noexcept {
    const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source);
    return vst3?invokePluginControl(source,[&]{return vst3->projectEditSerial(parameter);}):0;
}
bool directVst3ProcessedProjectEdit(const IInstrument &source,std::uint32_t parameter,std::uint64_t serial) noexcept {
    const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source);
    return vst3 && invokePluginControl(source,[&]{return vst3->processedProjectEdit(parameter,serial);});
}
std::unique_ptr<IInstrument> makeVst3(const std::filesystem::path &path, double sr, int index) {
    auto host=makeNativeReceiver<Vst3Instrument>(path,sr,index);
    host->preparePitchParts(path,index);
    host->preparePlaybackEditor();
    return host;
}
void discardStoppedVst3Audio(IInstrument &source) noexcept {
    if(auto *vst3=dynamic_cast<Vst3Instrument *>(&source))vst3->discardStoppedAudio();
}
bool canShareDirectVst3Transport(const IInstrument &source) noexcept {
    const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source);
    return vst3 && invokePluginControl(source,[&]{return vst3->canShareTransport();});
}
bool needsDirectVst3ControlGrid(const IInstrument &source) noexcept {
    const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source);
    return vst3 && vst3->isDirectFamisynth();
}
bool needsDirectVst3Prefill(const IInstrument &source) noexcept {
    const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source);
    return vst3 && vst3->needsDevicePrefill();
}
StoppedRelease vst3StoppedRelease(const IInstrument &source) noexcept {
    if(const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source))return vst3->stoppedRelease();
    return StoppedRelease::Native;
}
std::array<std::optional<std::uint32_t>,16> vst3PitchBendAssignments(const IInstrument &source) {
    if(const auto *vst3=dynamic_cast<const Vst3Instrument *>(&source))
        return invokePluginControl(source,[&]{return vst3->pitchBendAssignments();});
    return {};
}
std::unique_ptr<IInstrument> makeVst3ForLatencyRestart(const std::filesystem::path &path,double sr,int index,
                                                     const std::string &state,Vst3RestartPreparationTiming *timing) {
    Vst3RestartMeasurement measurement(timing);
    if(timing)++timing->constructionAttempts;
    try{
        auto host=makeNativeReceiver<Vst3Instrument>(path,sr,index,state);
#ifdef CW_WIN64_PLUGIN_CONTEXT
        if(!PluginLocalContext::workerOwner)host->preparePitchParts(path,index,state);
#endif
        return host;
    }catch(const std::runtime_error &){
        // Some plugins only accept state after an initial default activation.
        if(timing){++timing->constructionAttempts;++timing->compatibilityFallbacks;}
        Vst3PreparationStep fallback(&Vst3RestartPreparationTiming::compatibilityMs);
        return makePlugin(path,sr,index,state);
    }
}
std::unique_ptr<IInstrument> makeInactiveDirectVst3RestartReceiver(const std::filesystem::path &path,double sr,int index) {
    Vst3RestartMeasurement unmeasured(nullptr);
    return makeNativeReceiver<Vst3Instrument>(path,sr,index,std::string{},Vst3Instrument::Startup::AwaitRestartState);
}
void reserveInactiveDirectVst3RestartParameters(IInstrument &receiver,const IInstrument &origin) {
    auto *standby=dynamic_cast<Vst3Instrument *>(&receiver);
    const auto *source=dynamic_cast<const Vst3Instrument *>(&origin);
    if(!standby || !source)throw std::runtime_error("VST3 restart parameter reserve requires direct receivers");
    invokePluginControl(receiver,[&]{standby->reserveInactiveRestartParameters(*source);});
}
void restoreInactiveDirectVst3RestartReceiver(IInstrument &instrument,const std::string &state,
                                              Vst3RestartPreparationTiming *timing) {
    auto *vst3=dynamic_cast<Vst3Instrument *>(&instrument);
    if(!vst3)throw std::runtime_error("VST3 restart receiver is unavailable");
    invokePluginControl(instrument,[&]{
        Vst3RestartMeasurement measurement(timing);
        vst3->restoreInactiveRestartReceiver(state);
    });
}
void restoreVst3RestartState(IInstrument &instrument,const std::string &state,Vst3RestartPreparationTiming &timing) {
    Vst3RestartMeasurement measurement(&timing);
    Vst3PreparationStep restore(&Vst3RestartPreparationTiming::restoreMs);
    restorePluginState(instrument,state);
}
} // namespace cw
