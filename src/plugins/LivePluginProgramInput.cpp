// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginHost.h"
#include "engine/DirectSourceRender.h"
#ifdef _WIN64
#include "plugins/RemoteInstrument.h"
#include "plugins/DirectPluginThread.h"
#include "core/PluginFormat.h"
#include "platform/Process.h"
#endif
#include "plugins/PluginInputContinuation.h"
#include <algorithm>
#include <bit>
#include <stdexcept>
namespace cw {
using Epoch=PluginProgramInputEpoch;using Input=DeferredProgramInput;
unsigned mpeInputNoteChannel(const IInstrument &instrument,unsigned source,bool mpeMember) noexcept {
    if(!mpeMember || !instrument.supportsLivePitch() || instrument.supportsMpeMasterPitch())return source;
    const auto mask=instrument.midiNoteChannelMask();
    return std::has_single_bit(mask)?unsigned(std::countr_zero(mask)):source;
}
namespace {
bool isPedalRelease(unsigned controller,unsigned value) noexcept {
    return (controller==64 || controller==66) && value<64;
}
}
struct LivePluginProgramInput::Impl {
    enum State:unsigned {Free,Requested,Published,Returned};
    struct Slot {
        std::atomic<unsigned> state{Free};std::unique_ptr<Epoch> owned;Epoch *audio=nullptr;
        unsigned channel=0,count=0;std::uint64_t key=0,frame=0;bool selected=false,cancelled=false;
        std::array<Input::Event,Input::capacity> waiting{};
        std::array<bool,16> damper{},sostenuto{};
        double initialMaster=0;std::optional<double> initialPressure,initialBrightness;
        bool restorePerformancePedals=false;
        std::atomic<std::uint64_t> preparationDelay{UINT64_MAX};
    };
    struct Control {bool program;unsigned channel,number,value,slot;std::uint64_t frame,key;bool parameter=false;double normalized=0;std::uint64_t inputOrder=0;bool origin=false,rejected=false;};
    // A nonzero ID without a receiver belongs to a rejected, unstarted key
    // until its final release. Keep it out of the editable project source.
    struct Claim {std::uint64_t id=0;unsigned slot=capacity,press=0;};
    const std::thread::id owner=std::this_thread::get_id();Epoch::Config config;
    MidiCCCapabilities controls;bool programs=false,sourceScoped=false;
#ifdef _WIN64
    bool automaticBridge=false;
#endif
    std::array<std::uint32_t,pluginParameterCapacity> parameterIds{};unsigned parameterCount=0;
    std::array<std::array<std::uint32_t,2>,16> pedalParameters{};
    std::array<std::array<std::uint32_t,128>,16> mappedParameterIds{};bool mapped=false;
    std::unique_ptr<PluginProgramVoices> bank;
    // Construct lazily on the control owner. Published entries never move
    // until the processing owner is detached. One source stays on audio.
    std::array<std::unique_ptr<DirectSourceRender>,PluginProgramVoices::maxMonitorWorkers> lanes;
    std::atomic<unsigned> readyLanes{0};
    void addMonitorLane(){
#ifdef _WIN64
        if(automaticBridge)return;
#endif
        if(!config.directPool || !config.worker.empty() || config.offline || !deviceSession)return;
        const unsigned count=readyLanes.load(std::memory_order_relaxed);
        if(count>=lanes.size() || count>=std::thread::hardware_concurrency()/2)return;
        try{lanes[count]=std::make_unique<DirectSourceRender>();}
        catch(const std::system_error &){return;} // Serial DSP remains available.
        readyLanes.store(count+1,std::memory_order_release);
    }
    std::unique_ptr<IInstrument> seed;
    std::array<Slot,capacity> slots;
    std::array<unsigned,16> current{},admitted{}; // Pending input destination and last admitted receiver, respectively.
    // Live isolated MIDI reserves a route, not a running plugin, for every
    // as-yet unused logical source. Only the processing owner changes this mask.
    std::uint16_t deferredOrigins=0;
    unsigned rejectedNotes=0,pressSerial=0;
    bool request(unsigned channel,std::optional<unsigned> program,std::uint64_t frame,std::uint64_t inputOrder)noexcept;
    std::array<Claim,256> claims{};
    std::array<bool,16> damper{},sostenuto{};
    std::array<double,16> masterPitch{};
    std::array<std::optional<double>,16> masterPressure{},masterBrightness{};
    PluginInputPedals performancePedals;
    std::array<Control,1024> commands{};std::atomic<unsigned> read{0},write{0};
    std::vector<PluginPresetControl> history;std::vector<std::uint64_t> inputOrders;std::uint64_t deviceSession=0;bool collapsedDevicePrefix=false;std::vector<PluginInputDeviceControl> rejectedDeviceControls;std::size_t inheritedControls=0;
    std::atomic<bool> error{false};std::string reason;
    std::uint64_t serial=1,frame=0;std::atomic<bool> closed{false};
    bool receivedInput=true; // Processing owner while the device is running.
    unsigned preparingProgram=capacity;std::size_t preparingHistoryIndex=SIZE_MAX; // Control owner.
    Impl(Epoch::Config c,IInstrument *source,std::optional<std::uint32_t> fixedLatency):config(std::move(c)){
        if(!source)throw std::invalid_argument("Missing input budget source");controls=source->midiCCCapabilities();const auto available=source->midiProgramCapabilities();programs=std::any_of(available.counts.begin(),available.counts.end(),[](auto count){return count!=0;});
        // A zero mask with live pitch denotes automatic member allocation.
        // Such an output cannot carry independent logical source CC on the
        // same physical zone. Reserve a separate route for each logical source.
        sourceScoped=!source->midiNoteChannelMask() && source->supportsLivePitch();
#ifdef _WIN64
        // Direct playback can still require an x86 bridge. Follow the
        // prepared host's decision instead of probing the DLL from the UI.
        // A staged seed's own SDK loop takes precedence. A synchronous
        // continuation can still borrow the arrangement's original loop.
        if(config.directPool && pluginFileKind(config.plugin)=="vst2")
            if(auto *owner=directPluginOwner(*source))config.legacyOwner=owner;
        automaticBridge=sourceScoped && !config.offline && config.worker.empty() &&
            isolatedSchedulingFlags(*source).has_value();
#endif
        // Admission needs IDs only. Fetch neither the display names nor
        // the current values of every control while opening the monitor.
        for(const auto id:source->playbackParameterIds())
            if(id!=UINT32_MAX && parameterCount<parameterIds.size() && source->supportsParameterAutomation(id))
                parameterIds[parameterCount++]=id;
        std::sort(parameterIds.begin(),parameterIds.begin()+parameterCount);
        for(auto &p:pedalParameters)p.fill(UINT32_MAX);
        if(auto mapping=source->midiParameterMap()){mapped=true;for(unsigned ch=0;ch<16;++ch){pedalParameters[ch]={(*mapping)[ch][64].id,(*mapping)[ch][66].id};for(unsigned cc=0;cc<128;++cc)mappedParameterIds[ch][cc]=(*mapping)[ch][cc].id;}}
        bank=std::make_unique<PluginProgramVoices>(*source,fixedLatency);
        current.fill(capacity);admitted.fill(capacity);history.reserve(4096);inputOrders.reserve(4096);
    }
    void control()const{if(std::this_thread::get_id()!=owner)throw std::logic_error("Live Program input requires its control owner");}
    void fail(const char *text){reason=text;error.store(true,std::memory_order_release);}
    bool push(Control event)noexcept{receivedInput=true;if(closed || error.load(std::memory_order_acquire))return false;const auto w=write.load(std::memory_order_relaxed);const auto next=unsigned((w+1)%commands.size());if(next==read.load(std::memory_order_acquire)){error=true;return false;}commands[w]=event;write.store(next,std::memory_order_release);return true;}
    bool append(unsigned index,const Input::Event &event)noexcept{
        receivedInput=true;
        // A rejected request must not trap an earlier receiver's keys or pedals.
        const bool release=event.kind==Input::Kind::NoteOff || event.kind==Input::Kind::PhysicalRelease ||
            (event.kind==Input::Kind::Controller && isPedalRelease(event.controller,event.midiValue));
        if(index>=capacity || closed || (error.load(std::memory_order_acquire) && !release))return false;auto &slot=slots[index];if(slot.cancelled)return false;
        if(slot.audio){const bool okay=slot.audio->append(event);if(!okay)error=true;return okay;}
        if(slot.count==slot.waiting.size()){slot.cancelled=true;error=true;return false;}
        slot.waiting[slot.count++]=event;return true;
    }
    Claim *claim(std::uint64_t id)noexcept{auto it=std::find_if(claims.begin(),claims.end(),[&](const auto &c){return c.id==id;});return it==claims.end()?nullptr:&*it;}
    void clear(unsigned index)noexcept{for(auto &c:claims)if(c.id && c.slot==index)c={};for(auto &c:current)if(c==index)c=capacity;for(auto &c:admitted)if(c==index)c=capacity;slots[index].audio=nullptr;slots[index].state.store(Returned,std::memory_order_release);}
};
LivePluginProgramInput::LivePluginProgramInput(Epoch::Config config,std::unique_ptr<IInstrument> source,
                                                 std::optional<std::uint32_t> fixedLatency)
    :impl_(std::make_unique<Impl>(std::move(config),source.get(),fixedLatency)){
    impl_->seed=std::move(source);
}
LivePluginProgramInput::LivePluginProgramInput(Epoch::Config config,IInstrument &prototype,std::uint32_t fixedLatency)
    :impl_(std::make_unique<Impl>(std::move(config),&prototype,fixedLatency)){}
LivePluginProgramInput::~LivePluginProgramInput(){
    if(std::this_thread::get_id()!=impl_->owner)std::terminate();
#ifdef _WIN64
    if(impl_->config.directPool && impl_->bank){
        // Drop the routes and outstanding requests on their control owner
        // before detaching the last references to any adopted receiver.
        for(auto &slot:impl_->slots)slot.owned.reset();
        impl_->bank->retireDirectInputs(*impl_->config.directPool);
    }
#endif
}
bool LivePluginProgramInput::supportsPrograms()const noexcept{return impl_->programs;}
bool LivePluginProgramInput::supportsController(unsigned channel,unsigned cc)const noexcept{return impl_->controls.supports(channel,cc);}
bool LivePluginProgramInput::supportsParameter(std::uint32_t id)const noexcept{return std::binary_search(impl_->parameterIds.begin(),impl_->parameterIds.begin()+impl_->parameterCount,id);}
namespace {
template<class Pedals,class Mappings>
void continuationGates(std::array<bool,16> &damper,std::array<bool,16> &sostenuto,std::span<const PluginPresetControl> controls,bool mapped,const Pedals &pedals,const Mappings &mappings){
    auto parameter=[&](std::uint32_t id,bool down){if(id==UINT32_MAX)return;for(unsigned ch=0;ch<16;++ch){if(pedals[ch][0]==id)damper[ch]=down;if(pedals[ch][1]==id)sostenuto[ch]=down;}};
    for(const auto &event:controls){
        if(const auto *value=std::get_if<PluginPresetParameter>(&event)){if(mapped)parameter(value->id,value->value>=.5);}
        else if(const auto *cc=std::get_if<MidiCCMessage>(&event)){
            if(mapped)parameter(mappings[cc->channel][cc->controller],cc->value>=64);
            else{if(cc->controller==64)damper[cc->channel]=cc->value>=64;if(cc->controller==66)sostenuto[cc->channel]=cc->value>=64;}
            if(cc->controller==121){damper[cc->channel]=false;sostenuto[cc->channel]=false;}
        }
        // Program inherits host gates; SDK preset resets do not release the input pedal.
    }
}
}
void LivePluginProgramInput::prime(const PluginInputContinuation &snapshot,std::uint64_t frame,
                                   std::unique_ptr<Epoch::Preload> preload){
    auto &s=*impl_;s.control();if(s.serial!=1 || s.closed)throw std::logic_error("Input continuation requires a new session");
    auto plans=planPluginInputContinuation(snapshot); // Validate before changing this candidate.
    const bool streaming=!s.seed;
    const bool pristine=snapshot.pristine();
    if(streaming && (s.config.worker.empty() || s.config.offline || !pristine))
        throw std::logic_error("Automatic input requires a fresh isolated receiver");
    s.receivedInput=!pristine;
    s.masterPitch=snapshot.masterPitch;s.masterPressure=snapshot.masterPressure;s.masterBrightness=snapshot.masterBrightness;
    if(snapshot.pedals)s.performancePedals=*snapshot.pedals;
    // A fresh device monitor can use the prepared seed for channel zero.
    // Keep direct history restores and non-device sessions fully prepared.
    const bool onDemand=s.sourceScoped && !s.config.offline && !s.config.projectMidiSource &&
        (!s.config.worker.empty() || (snapshot.deviceSession && pristine));
    if(s.sourceScoped){
        std::vector<PluginInputReceiverPlan> privatePlans;privatePlans.reserve(16);
        for(const auto &plan:plans)for(unsigned ch=0;ch<16;++ch)if(plan.channels&(1u<<ch)){
            // Keep a ready default channel. Program changes must still be
            // validated before restoring a session, even on a silent channel.
            if(onDemand && ch!=0 && !plan.selectedProgram){
                s.deferredOrigins|=std::uint16_t(1u<<ch);
                continue;
            }
            auto split=plan;
            split.channels=std::uint16_t(1u<<ch);
            privatePlans.push_back(std::move(split));
        }
        plans=std::move(privatePlans);
    }
    if(s.config.origin!=snapshot.origin)throw std::invalid_argument("Continuation origin differs from the prepared input baseline");
    s.history=snapshot.controls;s.inputOrders=snapshot.inputOrders;if(s.inputOrders.empty())s.inputOrders.resize(s.history.size(),0);s.deviceSession=snapshot.deviceSession;s.collapsedDevicePrefix=snapshot.collapsedDevicePrefix;
    s.rejectedDeviceControls=snapshot.rejectedDeviceControls;
    s.inheritedControls=snapshot.inheritedControls;
    std::vector<std::vector<PluginPresetControl>> histories;histories.reserve(plans.size());
    for(std::size_t i=0;i<plans.size();++i){
        const auto &plan=plans[i];auto &slot=s.slots[i];slot.channel=16;
        if(plan.selectedProgram)slot.channel=std::get<MidiProgramMessage>(snapshot.controls[*plan.selectedProgram]).channel;
        if(s.sourceScoped)for(unsigned ch=0;ch<16;++ch)if(plan.channels&(1u<<ch)){slot.channel=ch;break;}
        slot.key=++s.serial;slot.frame=frame;slot.selected=true;slot.initialMaster=slot.channel<16?s.masterPitch[slot.channel]:0;slot.initialPressure=slot.channel<16?s.masterPressure[slot.channel]:std::nullopt;slot.initialBrightness=slot.channel<16?s.masterBrightness[slot.channel]:std::nullopt;
        if(snapshot.pedals){slot.restorePerformancePedals=slot.channel<16 && (snapshot.pedals->channels&(1u<<slot.channel));for(unsigned ch=0;ch<16;++ch)if(snapshot.pedals->channels&(1u<<ch)){slot.damper[ch]=snapshot.pedals->damper[ch];slot.sostenuto[ch]=snapshot.pedals->sostenuto[ch];}}
        auto config=s.config;config.receiverKey=slot.key;
        if(s.sourceScoped || plan.selectedProgram)config.projectMidiSource=slot.channel;
        slot.owned=std::make_unique<Epoch>(*s.bank,std::move(config),Epoch::Request{{slot.key,1},{0,slot.channel<16?slot.channel:0},{},frame});
        histories.push_back(pluginInputReceiverHistory(snapshot,plan));
        const bool ready=s.seed && plans.size()==1 && (slot.channel==16 || onDemand) &&
            !s.config.projectMidiSource && histories.back().empty();
        if(!(ready?slot.owned->startPrepared(std::move(s.seed)):slot.owned->start(histories.back(),std::move(preload))))
            throw std::runtime_error(slot.owned->status().reason);
        for(unsigned ch=0;ch<16;++ch)if(plan.channels&(1u<<ch))s.current[ch]=unsigned(i);
    }
    if(streaming){
        // The real-time path already timestamps and buffers notes during
        // Program preparation. Use it for the first private receiver as well.
        for(std::size_t i=0;i<plans.size();++i)s.slots[i].state.store(Impl::Published,std::memory_order_release);
        return;
    }
    s.seed.reset();
    for(bool waiting=true;waiting;){waiting=false;
        for(std::size_t i=0;i<plans.size();++i){auto &slot=s.slots[i];if(slot.state.load(std::memory_order_relaxed)==Impl::Published)continue;
            slot.owned->pump();const auto status=slot.owned->status();
            if(status.preparation==Epoch::Preparation::Failed || status.preparation==Epoch::Preparation::Cancelled)throw std::runtime_error(status.reason.empty()?"Input continuation preparation failed":status.reason);
            if(status.preparation==Epoch::Preparation::Submitted)slot.state.store(Impl::Published,std::memory_order_release);else waiting=true;
        }
        if(waiting)std::this_thread::yield();
    }
    // Initial admission is a quiescent ownership handoff, exactly as prime(frame).
    // There are no queued notes and no DSP is rendered on this control owner.
    process(frame);
    for(std::size_t i=0;i<plans.size();++i){auto &slot=s.slots[i];slot.owned->pump();
        const auto status=slot.owned->status();
        if(status.preparation==Epoch::Preparation::Failed || slot.owned->playbackPhase()!=Epoch::Playback::Playing)throw std::runtime_error(status.reason.empty()?"Input continuation admission failed":status.reason);
        const auto *view=slot.owned->view();if(!view)throw std::runtime_error("Input continuation metadata unavailable");
        if(plans[i].selectedProgram){
            const auto split=*plans[i].selectedProgram+1;
            continuationGates(slot.damper,slot.sostenuto,std::span(snapshot.controls).first(split),s.mapped,s.pedalParameters,s.mappedParameterIds);
            continuationGates(slot.damper,slot.sostenuto,std::span(snapshot.controls).subspan(split),view->mapped,view->pedalParameters,view->mappedParameterIds);
        }else continuationGates(slot.damper,slot.sostenuto,histories[i],view->mapped,view->pedalParameters,view->mappedParameterIds);
        if(snapshot.pedals)for(unsigned ch=0;ch<16;++ch)if(snapshot.pedals->channels&(1u<<ch)){slot.damper[ch]=snapshot.pedals->damper[ch];slot.sostenuto[ch]=snapshot.pedals->sostenuto[ch];}
    }
    continuationGates(s.damper,s.sostenuto,s.history,s.mapped,s.pedalParameters,s.mappedParameterIds);
    if(snapshot.pedals)for(unsigned ch=0;ch<16;++ch)if(snapshot.pedals->channels&(1u<<ch)){s.damper[ch]=snapshot.pedals->damper[ch];s.sostenuto[ch]=snapshot.pedals->sostenuto[ch];}
}
void LivePluginProgramInput::prime(std::uint64_t frame){
    PluginInputContinuation initial;initial.origin=impl_->config.origin;
    prime(initial,frame);
}
void LivePluginProgramInput::invalidateHistory(const char *reason){
    auto &s=*impl_;s.control();if(s.reason.empty())s.reason=reason?reason:"Plugin input history incomplete";
    s.error.store(true,std::memory_order_release);
}
void LivePluginProgramInput::pump(){
    auto &s=*impl_;s.control();
    try{
        // FIFO journal, including controls received before the first Program.
        auto r=s.read.load(std::memory_order_relaxed);const auto w=s.write.load(std::memory_order_acquire);
        while(r!=w){
            const auto command=s.commands[r];
            // Resolve the earlier Program before replaying this prefix for another.
            if(command.program && s.preparingProgram!=capacity && !s.closed.load(std::memory_order_acquire) && !s.error.load(std::memory_order_acquire))break;
            r=unsigned((r+1)%s.commands.size());
            if(command.origin){
                // A new logical source gets the same prefix as the baseline
                // plan (all CC/parameter edits, no other source's Programs).
                // Its creation is not itself a Program or a journal entry.
                auto &slot=s.slots[command.slot];
                if(s.closed || s.error){
                    // No epoch has been published, and closed sessions reject
                    // further requests. Retire the reservation without a job.
                    slot.state.store(Impl::Free,std::memory_order_release);
                    continue;
                }
                auto config=s.config;
#ifdef _WIN64
                // Only a new device origin needs a fresh headless process.
                // Preload opens/restores it asynchronously; the UI adopts
                // the ready Standby before binding the bridge's control owner.
                if(s.automaticBridge)config.worker=currentExecutable();
#endif
                config.receiverKey=command.key;
                config.projectMidiSource=command.channel;
                std::vector<PluginPresetControl> history;
                history.reserve(s.history.size());
                for(const auto &event:s.history)
                    if(!std::holds_alternative<MidiProgramMessage>(event))history.push_back(event);
                slot.owned=std::make_unique<Epoch>(*s.bank,std::move(config),
                    Epoch::Request{{command.key,1},{0,command.channel},{},command.frame});
                if(!slot.owned->start(history))s.fail(slot.owned->status().reason.c_str());
                else s.addMonitorLane();
                slot.state.store(Impl::Published,std::memory_order_release);
                continue;
            }
            const bool full=s.history.size()+s.rejectedDeviceControls.size()>=PluginInputContinuation::capacity;
            if(full)s.fail("Live Program history capacity reached; reconnect input to recover");
            if(command.rejected){
                // This device receipt prevents a discarded CC from coming
                // back as an unobserved edit on the next monitor/record handoff.
                if(!full)s.rejectedDeviceControls.push_back({command.inputOrder,
                    MidiCCMessage{command.channel,command.number,command.value}});
                continue;
            }
            if(!full)s.inputOrders.push_back(command.inputOrder);
            if(command.program){
                if(s.preparingProgram==capacity){s.preparingProgram=command.slot;s.preparingHistoryIndex=full?SIZE_MAX:s.history.size();}
                if(!full)s.history.emplace_back(MidiProgramMessage{command.channel,command.number});auto &slot=s.slots[command.slot];
                auto config=s.config;config.receiverKey=command.key;
                config.projectMidiSource=command.channel;
                slot.owned=std::make_unique<Epoch>(*s.bank,std::move(config),Epoch::Request{{command.key,1},{0,command.channel},command.number,command.frame});
                if(!slot.owned->start(full?std::span<const PluginPresetControl>{}:std::span<const PluginPresetControl>{s.history})){s.fail(slot.owned->status().reason.c_str());}
                slot.state.store(Impl::Published,std::memory_order_release);
            }else if(!full){if(command.parameter)s.history.emplace_back(PluginPresetParameter{command.number,command.normalized});else s.history.emplace_back(MidiCCMessage{command.channel,command.number,command.value});}
        }
        s.read.store(r,std::memory_order_release);
        for(unsigned i=0;i<capacity;++i){
            auto &slot=s.slots[i];const auto state=slot.state.load(std::memory_order_acquire);
            if(state!=Impl::Returned && state!=Impl::Published)continue;
            slot.owned->pump();const auto status=slot.owned->status();
            if(i==s.preparingProgram && status.preparation!=Epoch::Preparation::Loading && status.preparation!=Epoch::Preparation::Submitted){
                if(status.preparation==Epoch::Preparation::LatencyRejected){
                    if(!s.error.load(std::memory_order_acquire))s.reason="Program exceeds the audio latency budget.";
                    const auto at=s.preparingHistoryIndex;
                    if(at!=SIZE_MAX){
                        if(s.deviceSession && s.inputOrders[at])s.rejectedDeviceControls.push_back({s.inputOrders[at],s.history[at]});
                        s.history.erase(s.history.begin()+at);s.inputOrders.erase(s.inputOrders.begin()+at);
                    }
                }
                s.preparingProgram=capacity;s.preparingHistoryIndex=SIZE_MAX;
            }
            if(state==Impl::Returned){slot.owned.reset();slot.state.store(Impl::Free,std::memory_order_release);}
            else if(status.preparation==Epoch::Preparation::Failed)s.fail(status.reason.c_str());
            else if(status.playback==Epoch::Playback::Failed)s.fail("Live Program input delivery failed; original recording is retained");
        }
    }catch(const std::exception &e){s.fail(e.what());}catch(...){s.fail("Live Program input callback failed");}
}
PluginInputContinuation LivePluginProgramInput::captureContinuation(){
    auto &s=*impl_;s.control();pump();
    // An unresolved Program is provisional and must never become a cached
    // baseline, even if its receipt has already reached the recorder.
    const bool incomplete=s.preparingProgram!=capacity || s.read.load(std::memory_order_relaxed)!=s.write.load(std::memory_order_acquire);
    return {s.config.origin,s.history,incomplete || s.error.load(std::memory_order_acquire),s.inputOrders,s.deviceSession,s.collapsedDevicePrefix,s.rejectedDeviceControls,s.inheritedControls,s.masterPitch,s.performancePedals,s.masterPressure,s.masterBrightness};
}
LivePluginProgramInput::Status LivePluginProgramInput::status()const{
    const auto &s=*impl_;s.control();Status result{0,0,0,s.error.load(),s.reason};
    result.processingFailure=s.bank->receiverFailure();
    if(result.processingFailure){result.failed=true;result.reason=result.processingFailure->reason.data();}
    for(const auto &slot:s.slots){const auto state=slot.state.load(std::memory_order_acquire);if(state==Impl::Requested)++result.preparing;
        if(state==Impl::Published){const auto status=slot.owned->status();const auto preparedDelay=slot.preparationDelay.load(std::memory_order_acquire);
            const bool playing=status.playback==Epoch::Playback::Playing || status.playback==Epoch::Playback::Releasing;
            // Admission changes the epoch phase before process() returns. Do
            // not publish readiness until its matching wait duration is visible.
            if(status.preparation==Epoch::Preparation::Loading || status.preparation==Epoch::Preparation::Submitted || (playing && preparedDelay==UINT64_MAX))++result.preparing;
            else if(playing)++result.active;
            result.delayFrames=std::max(result.delayFrames,status.delayFrames);if(preparedDelay!=UINT64_MAX){result.preparationDelayFrames=std::max(result.preparationDelayFrames,preparedDelay);if(slot.key>result.readyRequestKey){result.readyRequestKey=slot.key;result.readyFrame=slot.frame+preparedDelay;}}}}
    return result;
}
bool LivePluginProgramInput::Impl::request(unsigned channel,std::optional<unsigned> program,
                                            std::uint64_t at,std::uint64_t inputOrder)noexcept{
    if(channel>15 || (program && *program>127) || closed || error.load() || serial==UINT64_MAX)return false;
    unsigned index=0;
    while(index<capacity && slots[index].state.load(std::memory_order_acquire)!=Free)++index;
    if(index==capacity){error=true;return false;}
    auto &slot=slots[index];
    slot.channel=channel;slot.key=++serial;slot.frame=at;slot.count=0;
    slot.audio=nullptr;slot.cancelled=false;slot.selected=true;
    slot.damper=damper;slot.sostenuto=sostenuto;
    slot.initialMaster=masterPitch[channel];
    slot.initialPressure=masterPressure[channel];
    slot.initialBrightness=masterBrightness[channel];
    slot.preparationDelay.store(UINT64_MAX,std::memory_order_relaxed);
    slot.restorePerformancePedals=(performancePedals.channels&(1u<<channel))!=0;
    if(slot.restorePerformancePedals){
        slot.damper[channel]=performancePedals.damper[channel];
        slot.sostenuto[channel]=performancePedals.sostenuto[channel];
    }
    slot.state.store(Requested,std::memory_order_release);
    if(!push({program.has_value(),channel,program.value_or(0),0,index,at,slot.key,false,0,inputOrder,!program})){
        slot.state.store(Free,std::memory_order_release);
        return false;
    }
    deferredOrigins&=std::uint16_t(~(1u<<channel));
    const auto previous=current[channel];
    current[channel]=index;
    if(previous!=capacity)slots[previous].selected=std::find(current.begin(),current.end(),previous)!=current.end();
    return true;
}
bool LivePluginProgramInput::program(unsigned channel,unsigned program,std::uint64_t frame,std::uint64_t inputOrder)noexcept{
    return impl_->request(channel,program,frame,inputOrder);
}
bool LivePluginProgramInput::controller(unsigned channel,unsigned cc,unsigned value,std::uint64_t frame,std::uint64_t inputOrder,bool journal)noexcept{
    auto &s=*impl_;if(channel>15 || cc>127 || value>127 || s.closed)return false;
    const bool failed=s.error.load(std::memory_order_acquire);
    if(failed && !isPedalRelease(cc,value))return false;
    if(journal && !failed && !s.controls.supports(channel,cc)){
        // Bank bytes remain causally attached to the next Program even if the
        // SDK supplies no bank mapping. Its strict preparation then fails with
        // the original request retained, instead of selecting a wrong bank.
        if(cc==0 || cc==32)return s.push({false,channel,cc,value,capacity,frame,0,false,0,inputOrder});
        // The device can fan one manager CC out to several channels. A
        // track-level capability does not imply a mapping on every channel.
        // Keep strict failures for non-device callers and unknown controls.
        if(s.deviceSession && inputOrder)
            for(unsigned ch=0;ch<16;++ch)if(s.controls.supports(ch,cc))
                return s.push({false,channel,cc,value,capacity,frame,0,false,0,inputOrder,false,true});
        return false;
    }
    if(!journal && cc!=64 && cc!=66)return false;
    if(!journal){s.performancePedals.channels|=std::uint16_t(1u<<channel);if(cc==64)s.performancePedals.damper[channel]=value>=64;else s.performancePedals.sostenuto[channel]=value>=64;}
    bool okay=failed || !journal || s.push({false,channel,cc,value,capacity,frame,0,false,0,inputOrder});
    if(cc==64)s.damper[channel]=value>=64;if(cc==66)s.sostenuto[channel]=value>=64;
    if(s.mapped){const auto id=s.mappedParameterIds[channel][cc];if(id!=UINT32_MAX)for(unsigned ch=0;ch<16;++ch){if(s.pedalParameters[ch][0]==id)s.damper[ch]=value>=64;if(s.pedalParameters[ch][1]==id)s.sostenuto[ch]=value>=64;}}
    if(cc==121){s.damper[channel]=false;s.sostenuto[channel]=false;s.performancePedals.damper[channel]=false;s.performancePedals.sostenuto[channel]=false;}
    for(unsigned i=0;i<capacity;++i){auto &slot=s.slots[i];const auto state=slot.state.load(std::memory_order_acquire);if(state!=Impl::Requested && state!=Impl::Published)continue;
        if(slot.cancelled)continue;
        if(s.sourceScoped && slot.channel!=channel)continue;
        // Recovery releases only touch already admitted receivers. The failed
        // continuation journal remains sealed; the recorder owns raw input.
        if(failed && (!slot.audio || slot.audio->playbackPhase()!=Epoch::Playback::Playing))continue;
        // A superseded, released phrase has sealed its input journal. Its
        // natural tail still renders, but must not reject new source controls.
        if(slot.audio){const auto phase=slot.audio->playbackPhase();if(phase!=Epoch::Playback::Waiting && phase!=Epoch::Playback::Playing)continue;}
        // Unmapped foreign CCs need not be sent to a plugin that declares them
        // unsupported. Same-channel rejection is an explicit session failure.
        if(auto view=slot.audio?slot.audio->view():nullptr;view && slot.channel!=16 && slot.channel!=channel && !view->controls.supports(channel,cc))continue;
        okay=s.append(i,{Input::Kind::Controller,frame,0,0,0,cc,value,channel,0,!journal || failed}) && okay;
    }if(cc==121 && okay){okay=masterPitch(channel,0,frame);
        if(s.masterPressure[channel])okay=masterExpression(channel,0,false,frame)&&okay;
        if(s.masterBrightness[channel])okay=masterExpression(channel,64./127,true,frame)&&okay;
    }return okay;
}
bool LivePluginProgramInput::parameter(std::uint32_t id,double value,std::uint64_t frame)noexcept{
    auto &s=*impl_;if(s.closed || s.error.load() || !PluginPresetParameter{id,value}.valid() || !supportsParameter(id))return false;
    if(!s.push({false,0,id,0,capacity,frame,0,true,value}))return false;
    for(unsigned ch=0;ch<16;++ch){if(s.pedalParameters[ch][0]==id)s.damper[ch]=value>=.5;if(s.pedalParameters[ch][1]==id)s.sostenuto[ch]=value>=.5;}
    bool okay=true;
    for(unsigned i=0;i<capacity;++i){auto &slot=s.slots[i];const auto state=slot.state.load(std::memory_order_acquire);if((state!=Impl::Requested && state!=Impl::Published) || slot.cancelled)continue;
        // No new controls belong to an already sealed, tail-only request.
        // Its SDK keeps rendering naturally until reclamation/Stop.
        if(slot.audio){const auto phase=slot.audio->playbackPhase();if(phase!=Epoch::Playback::Waiting && phase!=Epoch::Playback::Playing)continue;}
        okay=s.append(i,{Input::Kind::Parameter,frame,0,0,value,id}) && okay;
    }return okay;
}
bool LivePluginProgramInput::noteOn(std::uint64_t id,unsigned channel,double hz,double velocity,std::uint64_t frame,bool mpeMember)noexcept{
    auto &s=*impl_;if(!id || channel>15 || s.claim(id))return false;
    if(s.current[channel]==capacity &&
       (!(s.deferredOrigins&(1u<<channel)) || !s.request(channel,std::nullopt,frame,0)))return false;
    auto free=s.claim(0);if(!free){s.error=true;return false;}const auto index=s.current[channel];
    Input::Event event{Input::Kind::NoteOn,frame,id,hz,velocity,0,0,channel,s.masterPitch[channel]};
    event.mpeMember=mpeMember;
    event.press=++s.pressSerial;
    if(!s.append(index,event))return false;
    *free={id,index,event.press};return true;
}
bool LivePluginProgramInput::noteOff(std::uint64_t id,std::uint64_t frame)noexcept{
    auto &s=*impl_;auto claim=s.claim(id);if(!id || !claim)return false;
    if(claim->slot!=capacity && !s.append(claim->slot,{Input::Kind::NoteOff,frame,id}))return false;
    *claim={};return true;
}
bool LivePluginProgramInput::expression(std::uint64_t id,unsigned type,double value,std::uint64_t frame,double memberValue)noexcept{
    auto &s=*impl_;auto claim=s.claim(id);if(!id || !claim || type>2)return false;
    if(claim->slot==capacity)return true;
    const auto channel=s.slots[claim->slot].channel;
    return s.append(claim->slot,{type==0?Input::Kind::Pitch:type==1?Input::Kind::Pressure:Input::Kind::Brightness,frame,id,type==0?value:0,type==0?0:value,0,0,16,channel<16?s.masterPitch[channel]:0,false,memberValue});
}
bool LivePluginProgramInput::physicalRelease(std::uint64_t id,std::uint64_t frame)noexcept{
    auto &s=*impl_;auto claim=s.claim(id);
    return id && claim && (claim->slot==capacity || s.append(claim->slot,{Input::Kind::PhysicalRelease,frame,id}));
}
bool LivePluginProgramInput::masterExpression(unsigned channel,std::optional<double> value,bool brightness,std::uint64_t frame)noexcept{
    auto &s=*impl_;if(channel>15 || s.closed || s.error.load())return false;
    auto &cached=brightness?s.masterBrightness[channel]:s.masterPressure[channel];
    if(!value){if(!cached)return true;value=brightness?64./127:0;}
    if(!std::isfinite(*value) || *value<0 || *value>1)return false;
    if(cached==value)return true;
    bool okay=true;
    for(unsigned i=0;i<capacity;++i){auto &slot=s.slots[i];const auto state=slot.state.load(std::memory_order_acquire);
        if((state!=Impl::Requested && state!=Impl::Published) || slot.cancelled || slot.channel!=channel)continue;
        if(slot.audio){const auto phase=slot.audio->playbackPhase();if(phase!=Epoch::Playback::Waiting && phase!=Epoch::Playback::Playing && phase!=Epoch::Playback::Releasing)continue;}
        okay=s.append(i,{brightness?Input::Kind::MasterBrightness:Input::Kind::MasterPressure,frame,0,0,*value})&&okay;
    }
    if(okay)cached=value;else{s.error=true;cancel();}return okay;
}
bool LivePluginProgramInput::masterPitch(unsigned channel,double cents,std::uint64_t frame)noexcept{
    auto &s=*impl_;if(channel>15 || !std::isfinite(cents) || cents < -12800 || cents > 12800 || s.closed || s.error.load())return false;
    if(s.masterPitch[channel]==cents)return true;
    bool okay=true;
    for(unsigned i=0;i<capacity;++i){auto &slot=s.slots[i];const auto state=slot.state.load(std::memory_order_acquire);
        if((state!=Impl::Requested && state!=Impl::Published) || slot.cancelled || slot.channel!=channel)continue;
        if(slot.audio){const auto phase=slot.audio->playbackPhase();if(phase!=Epoch::Playback::Waiting && phase!=Epoch::Playback::Playing && phase!=Epoch::Playback::Releasing)continue;}
        okay=s.append(i,{Input::Kind::MasterPitch,frame,0,0,cents}) && okay;
    }
    if(okay)s.masterPitch[channel]=cents;else{s.error=true;cancel();}return okay;
}
bool LivePluginProgramInput::owns(std::uint64_t id)const noexcept{return id && impl_->claim(id);}
bool LivePluginProgramInput::canAuditionOnOrigin()const noexcept{
    return impl_->deviceSession && !impl_->receivedInput && accepting();
}
unsigned LivePluginProgramInput::takeRejectedNotes()noexcept{
    const auto count=impl_->rejectedNotes;impl_->rejectedNotes=0;return count;
}
bool LivePluginProgramInput::selected(unsigned channel)const noexcept{return channel<16 && (impl_->current[channel]!=capacity || (impl_->deferredOrigins&(1u<<channel)));}
void LivePluginProgramInput::process(std::uint64_t frame)noexcept{
    auto &s=*impl_;s.frame=frame;std::uint64_t retired=0;
    for(unsigned i=0;i<capacity;++i){auto &slot=s.slots[i];if(slot.state.load(std::memory_order_acquire)!=Impl::Published)continue;
        if(!slot.audio)slot.audio=slot.owned.get();
        const auto rollbackLatency=[&]() noexcept {
            if(s.current[slot.channel]==i){
                const auto previous=s.admitted[slot.channel];
                if(previous<capacity && s.slots[previous].audio && s.slots[previous].audio->view()){
                    s.current[slot.channel]=previous;s.slots[previous].selected=true;
                }else s.error.store(true,std::memory_order_release);
            }
            if(!s.closed.load(std::memory_order_acquire))
                for(auto &claim:s.claims)if(claim.id && claim.slot==i)claim.slot=capacity;
            slot.audio->retireRouting(slot.key);retired|=1ull<<i;
        };
        if(slot.audio->latencyRejected()){rollbackLatency();continue;}
        for(unsigned j=0;j<slot.count;++j)if(!slot.audio->append(slot.waiting[j])){slot.cancelled=true;break;}
        slot.count=0;
        if(slot.cancelled || s.closed)slot.audio->cancel();
        auto retire=[&](std::uint64_t key)noexcept{for(unsigned n=0;n<capacity;++n)if(s.slots[n].audio && s.slots[n].key==key){s.slots[n].audio->retireRouting(key);retired|=1ull<<n;}};
        auto initialize=[&](const Epoch::ReceiverView &view,std::uint64_t)noexcept{
            for(bool brightness:{false,true}){const auto &value=brightness?slot.initialBrightness:slot.initialPressure;
                if(value && view.instrument->supportsMpeMasterExpression(brightness) && !view.instrument->setMpeMasterExpression(*value,brightness))return false;
            }
            if(!view.instrument->supportsMpeMasterPitch())return true;
            if(slot.channel>=16 || !view.instrument->setMpeMasterPitch(slot.initialMaster))return false;
            if(slot.restorePerformancePedals){const std::array<MidiCCMessage,2> pedals{{{slot.channel,64,slot.damper[slot.channel]?127u:0u},{slot.channel,66,slot.sostenuto[slot.channel]?127u:0u}}};return view.instrument->sendMidiCCBatch(pedals);}return true;
        };
        auto sink=[&](const Input::Event &event,std::uint64_t,const Epoch::ReceiverView &view,std::uint64_t key)noexcept{
            try{switch(event.kind){
            case Input::Kind::NoteOn:{
                const auto source=event.midiChannel==16?slot.channel:event.midiChannel;
                const auto output=mpeInputNoteChannel(*view.instrument,source,event.mpeMember);
                const auto hz=event.hz*std::exp2(view.instrument->supportsMpeMasterPitch()?-event.masterCents/1200:0);
                return s.bank->noteOn(key,event.id,hz,event.value,{0,output});
            }
            case Input::Kind::NoteOff:return !s.bank->isNoteHeld(event.id) || s.bank->noteOff(event.id);
            case Input::Kind::PhysicalRelease:return !view.instrument->supportsMpeMasterPitch() || !s.bank->isNoteHeld(event.id) || s.bank->noteOff(event.id);
            case Input::Kind::MasterPressure:case Input::Kind::MasterBrightness:{const bool brightness=event.kind==Input::Kind::MasterBrightness;return !view.instrument->supportsMpeMasterExpression(brightness) || view.instrument->setMpeMasterExpression(event.value,brightness);}
            case Input::Kind::MasterPitch:return !view.instrument->supportsMpeMasterPitch() || view.instrument->setMpeMasterPitch(event.value);
            case Input::Kind::Pitch:return view.instrument->supportsMpeMasterPitch() && !s.bank->isNoteHeld(event.id)?true:s.bank->setPitch(event.id,event.hz*std::exp2(view.instrument->supportsMpeMasterPitch()?-event.masterCents/1200:0));
            case Input::Kind::Pressure:if(view.instrument->defersMpeNoteOffForPedals() && !view.instrument->supportsPressure())return true;return view.instrument->supportsMpeMasterPitch() && !s.bank->isNoteHeld(event.id)?true:s.bank->setExpression(event.id,1,view.instrument->supportsMpeMasterExpression(false) && event.memberValue>=0?event.memberValue:event.value);
            case Input::Kind::Brightness:if(view.instrument->defersMpeNoteOffForPedals() && !view.instrument->supportsBrightness())return true;return view.instrument->supportsMpeMasterPitch() && !s.bank->isNoteHeld(event.id)?true:s.bank->setExpression(event.id,2,view.instrument->supportsMpeMasterExpression(true) && event.memberValue>=0?event.memberValue:event.value);
            case Input::Kind::Parameter:{
                if(!view.instrument->supportsParameterAutomation(event.controller) || !view.instrument->setAutomationParameter(event.controller,event.value))return false;
                if(view.mapped)for(unsigned ch=0;ch<16;++ch){if(view.pedalParameters[ch][0]==event.controller)slot.damper[ch]=event.value>=.5;if(view.pedalParameters[ch][1]==event.controller)slot.sostenuto[ch]=event.value>=.5;}
                return true;}
            case Input::Kind::Controller:{const auto channel=event.midiChannel==16?slot.channel:event.midiChannel;const MidiCCMessage cc{channel,event.controller,event.midiValue};
                if(!view.controls.supports(channel,event.controller))return event.translatedPedal || (slot.channel!=16 && channel!=slot.channel);
                if(!view.instrument->sendMidiCCBatch({&cc,1}))return false;
                if(view.instrument->defersMpeNoteOffForPedals() && (cc.controller==64 || cc.controller==66 || cc.controller>=120))
                    s.bank->forgetReleasedReceiverNotes(key);
                if(view.mapped){const auto id=view.mappedParameterIds[channel][event.controller];
                    if(id!=UINT32_MAX)for(unsigned ch=0;ch<16;++ch){if(view.pedalParameters[ch][0]==id)slot.damper[ch]=event.midiValue>=64;if(view.pedalParameters[ch][1]==id)slot.sostenuto[ch]=event.midiValue>=64;}
                    if(event.controller==121){slot.damper[channel]=false;slot.sostenuto[channel]=false;}
                }else{if(event.controller==64)slot.damper[channel]=event.midiValue>=64;
                    if(event.controller==66)slot.sostenuto[channel]=event.midiValue>=64;
                    if(event.controller==121){slot.damper[channel]=false;slot.sostenuto[channel]=false;}}return true;}
            }return false;}catch(...){return false;}
        };
        const auto previousPhase=slot.audio->playbackPhase();
        // An ordinary key on a channel absent from the final event bus is
        // not a failed plug-in. Reject just that key and its queued gestures.
        // Evaluate after admission, since a Program can change the bus layout.
        const auto unsupported=[&](const Input::Event &event,const Epoch::ReceiverView &view)noexcept{
            const auto channel=event.midiChannel==16?slot.channel:event.midiChannel;
            const auto &receiver=*view.instrument;
            const auto mask=receiver.midiNoteChannelMask();
            if(!mask || channel>=16 || (mask&(1u<<mpeInputNoteChannel(receiver,channel,event.mpeMember))))return false;
            if(auto *claim=s.claim(event.id);claim && claim->slot==i && claim->press==event.press)
                claim->slot=capacity;
            ++s.rejectedNotes;
            return true;
        };
        slot.audio->process(frame,retire,initialize,sink,unsupported);
        if(slot.audio->latencyRejected()){rollbackLatency();continue;}
        if(previousPhase==Epoch::Playback::Waiting && slot.audio->playbackPhase()==Epoch::Playback::Playing){
            for(unsigned channel=0;channel<s.current.size();++channel){
                const auto previous=s.admitted[channel];
                // A newer request can be waiting while this Program commits.
                if(s.current[channel]==i || (slot.channel==channel && s.current[channel]<capacity &&
                    (previous==capacity || s.slots[previous].key<slot.key)))s.admitted[channel]=i;
            }
            slot.preparationDelay.store(frame-slot.frame,std::memory_order_release);
        }
        const bool controlsReleased=slot.channel<16 ? !slot.damper[slot.channel] && !slot.sostenuto[slot.channel] : std::none_of(slot.damper.begin(),slot.damper.end(),[](bool b){return b;}) && std::none_of(slot.sostenuto.begin(),slot.sostenuto.end(),[](bool b){return b;});
        // Only future phrases catch up. DeferredProgramInput also requires an
        // empty journal and no dispatched held IDs, so a queued short release
        // or a delayed pedal-up cannot be overtaken. Existing SDK tails continue.
        if(slot.selected && controlsReleased)slot.audio->catchUp(frame,true);
        // Keep the last admitted receiver available while a replacement is
        // still private. Once the new receiver is admitted, the old one can
        // drain under the normal note and pedal rules.
        if(!slot.selected && controlsReleased &&
           (s.error.load(std::memory_order_acquire) || std::find(s.admitted.begin(),s.admitted.end(),i)==s.admitted.end()))
            slot.audio->finish(frame,true);
        if(slot.cancelled || s.closed){slot.audio->retireRouting(slot.key);retired|=1ull<<i;}
        // A failed epoch must surface, rather than silently accepting future keys.
        const auto phase=slot.audio->playbackPhase();
        if(phase==Epoch::Playback::Failed || phase==Epoch::Playback::Cancelled || phase==Epoch::Playback::Finished){if(phase==Epoch::Playback::Failed)s.error=true;slot.audio->retireRouting(slot.key);retired|=1ull<<i;}
    }
    // Every process() above completed its explicit admission ack. Only now may
    // the control owner destroy route holders marked by a retirement callback.
    for(unsigned i=0;i<capacity;++i)if(retired&(1ull<<i))s.clear(i);
}
std::optional<std::uint64_t> LivePluginProgramInput::nextFrame()const noexcept{std::optional<std::uint64_t> result;for(const auto &slot:impl_->slots)if(slot.audio)if(auto at=slot.audio->nextFrame();at && (!result || *at<*result))result=at;return result;}
bool LivePluginProgramInput::render(float *out,int frames)noexcept{
    try{
        auto &s=*impl_;
        const auto lanes=PluginProgramVoices::MonitorWorkers(s.lanes).first(s.readyLanes.load(std::memory_order_acquire));
        const bool okay=s.bank->render(out,frames,0,false,false,nullptr,lanes);
        if(!okay)s.error.store(true,std::memory_order_release);
        return okay;
    }
    catch(...){impl_->error=true;if(out && frames>0 && frames<=256)std::fill_n(out,frames*2,0.f);return false;}
}
bool LivePluginProgramInput::copyOutputBus(std::size_t bus,float *out,int frames)const noexcept{return impl_->bank->copyOutputBus(bus,out,frames);}
void LivePluginProgramInput::setTransport(double bpm,double beat,int numerator,int denominator,bool playing,bool loop,double start,double end,double increment,std::int64_t samplePosition)noexcept{
    try{for(auto &slot:impl_->slots)if(slot.audio)if(auto view=slot.audio->view()){view->instrument->setTransport(bpm,beat,numerator,denominator,playing,loop,start,end);view->instrument->setTempoIncrement(increment);view->instrument->setTransportSamplePosition(samplePosition);}}
    catch(...){impl_->error=true;}
}
bool LivePluginProgramInput::rewindUnused(std::uint64_t deviceSession,const std::string &origin){
    auto &s=*impl_;s.control();
    if(!accepting() || s.receivedInput || s.deviceSession!=deviceSession || s.config.origin!=origin ||
       s.collapsedDevicePrefix || !s.history.empty() || !s.rejectedDeviceControls.empty() ||
       s.preparingProgram!=capacity || s.read!=s.write || s.bank->receiverFailure() ||
       s.performancePedals.channels)return false;
    for(unsigned ch=0;ch<16;++ch){
        if(s.masterPitch[ch]!=0 || s.masterPressure[ch] || s.masterBrightness[ch] ||
           !selected(ch) || s.current[ch]!=s.admitted[ch])return false;
    }
    // The caller discards the whole bank if any slot cannot be rewound.
    for(auto &slot:s.slots){
        if(slot.state==Impl::Free)continue;
        if(slot.state!=Impl::Published || !slot.selected || slot.cancelled || slot.count ||
           !slot.audio || !slot.audio->rewindUnused())return false;
        slot.frame=0;
    }
    s.frame=0;
    return true;
}
void LivePluginProgramInput::cancel()noexcept{
    auto &s=*impl_;s.closed=true;
    for(auto &claim:s.claims)if(claim.slot==capacity)claim={};
    process(s.frame);
}
void LivePluginProgramInput::stopProcessing(){impl_->bank->stopProcessing();}
bool LivePluginProgramInput::failed()const noexcept{return impl_->error.load();}
bool LivePluginProgramInput::accepting()const noexcept{return !impl_->closed.load(std::memory_order_acquire) && !impl_->error.load(std::memory_order_acquire);}
std::uint32_t LivePluginProgramInput::latencyFrames()const noexcept{return impl_->bank->latencyFrames();}
const std::vector<PluginOutputBus> &LivePluginProgramInput::outputBusInfo()const noexcept{return impl_->bank->outputBusInfo();}
}
