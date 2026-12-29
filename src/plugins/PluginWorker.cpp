#include "plugins/WorkerOutputLayout.h"
#include "platform/RealtimeScheduling.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define NOMINMAX
#include <windows.h>
#include "platform/windows/WindowOwner.h"
#include <objbase.h>
#include <optional>
#include "plugins/PluginWorker.h"
#include "plugins/PluginWorkerProtocol.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginStopPolicy.h"
#include "plugins/PluginLocalContext.h"
static_assert(cw::worker::Wire{}.parameters.size()==cw::pluginParameterCapacity);
#include "core/Model.h"
#include "core/Paths.h"
#include <array>
#include <atomic>
#include <thread>
#include <functional>
#include <cstring>
#include <cmath>
#include <stdexcept>
#include <cstdio>
#include <iostream>
#include <chrono>
#include <algorithm>
#include <bit>
#include <cwctype>
#include <utility>
namespace cw {
namespace {
struct Handle {HANDLE value=nullptr;~Handle(){if(value)CloseHandle(value);}Handle(const Handle &)=delete;Handle(HANDLE h):value(h){}};
using worker::Wire;
using worker::RestartNotification;
using worker::EditorOpenState;
constexpr unsigned standbyReadyCommand=27;
struct View {Wire *value;~View(){if(value)UnmapViewOfFile(value);}};
void require(bool okay,const char *message){if(!okay)throw std::runtime_error(message);}
void recordEditorOpenError(std::array<char,256> &buffer,std::string_view error) noexcept {
    const auto bytes=std::min(buffer.size()-1,error.size());
    if(bytes)std::memcpy(buffer.data(),error.data(),bytes);
    buffer[bytes]=0;
}
[[noreturn]] void throwStartupExit(HANDLE process){
    DWORD code=0;
    if(GetExitCodeProcess(process,&code)){
        char error[72];
        std::snprintf(error,sizeof(error),"Plugin worker exited during startup (0x%08lX)",static_cast<unsigned long>(code));
        throw std::runtime_error(error);
    }
    throw std::runtime_error("Plugin worker exited during startup");
}
std::uint32_t expressionFlags(const IInstrument &plugin) {
    return (plugin.supportsPressure()?1u:0u)|(plugin.supportsBrightness()?2u:0u)|
           (plugin.supportsLivePitch()?4u:0u)|(plugin.supportsMpeMasterPitch()?8u:0u)|
           (plugin.supportsMpeMasterExpression(false)?16u:0u)|(plugin.supportsMpeMasterExpression(true)?32u:0u)|
           (plugin.reservesMpeDamperMembers()?worker::mpeDamperMembersFlag:0u)|
           (plugin.defersMpeNoteOffForPedals()?worker::mpeDeferredPedalsFlag:0u)|
           (plugin.reservesMpeSostenutoMembers()?worker::mpeSostenutoMembersFlag:0u)|
           (plugin.usesGlobalPitchBendOnly()?worker::globalPitchBendOnlyFlag:0u)|
           (plugin.usesSharedMidiPitchBend()?worker::sharedMidiPitchBendFlag:0u)|
           (plugin.usesMidi2NotePitch()?worker::midi2NotePitchFlag:0u)|
           (plugin.supportsNotePan()?worker::notePanFlag:0u)|
           (plugin.supportsPedalPitchReserve()?worker::pedalPitchReserveFlag:0u)|
           (std::string_view(plugin.pitchSupport())==rasterToneLegacyPitchStatus?worker::rasterToneLegacyPitchFlag:0u);
}
DWORD waitControlHandles(const HANDLE *handles,DWORD count,DWORD timeout){
    if(!applicationWindowOwner())return WaitForMultipleObjects(count,handles,FALSE,timeout);
    const auto deadline=GetTickCount64()+timeout;
    for(;;){
        const auto now=GetTickCount64();
        if(now>=deadline)return WaitForMultipleObjects(count,handles,FALSE,0);
        const auto result=MsgWaitForMultipleObjectsEx(count,handles,DWORD(deadline-now),QS_SENDMESSAGE,MWMO_INPUTAVAILABLE);
        if(result!=WAIT_OBJECT_0+count)return result;
        // Service synchronous owner/activation messages, not queued user input.
        // PM_NOREMOVE also leaves WM_QUIT for the outer SDL event loop.
        MSG message{};PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
    }
}
}
#ifndef CW_VST2_X86_WORKER
namespace {
// Cold plugin initialization can take longer than a control or render request
// (e.g. Pianoteq 6). Use the state-restore budget for all startup paths.
constexpr DWORD pluginStartupTimeoutMs=15000;
// Workers own the other side of all IPC handles. Only the process handle
// is needed after sending Quit. Do not move a live SDK object across threads.
// Poll on the same control thread. A burst beyond capacity uses normal teardown.
template<std::size_t Capacity> struct WorkerExits {
    struct Pending {Handle process{nullptr};ULONGLONG deadline=0;};
    std::array<Pending,Capacity> entries{};
    std::size_t collect(bool drain=false) noexcept {
        std::size_t pending=0;
        for(auto &item:entries){
            auto &process=item.process.value;
            if(!process)continue;
            const auto now=GetTickCount64();
            const auto wait=drain && now<item.deadline?DWORD(item.deadline-now):0;
            if(WaitForSingleObject(process,wait)==WAIT_TIMEOUT){
                if(!drain && now<item.deadline){++pending;continue;}
                TerminateProcess(process,1);
                if(drain)WaitForSingleObject(process,1000);
            }
            CloseHandle(std::exchange(process,nullptr));
        }
        return pending;
    }
    bool add(HANDLE &process) noexcept {
        collect();
        for(auto &item:entries)if(!item.process.value){
            item.deadline=GetTickCount64()+1000;
            item.process.value=std::exchange(process,nullptr);
            return true;
        }
        return false;
    }
    ~WorkerExits(){collect(true);}
};
thread_local WorkerExits<16> inputExits;
thread_local WorkerExits<128> graphExits;
thread_local unsigned graphExitDepth=0;
}
PluginWorkerAudioClient::GraphExitScope::GraphExitScope() noexcept{++graphExitDepth;}
PluginWorkerAudioClient::GraphExitScope::~GraphExitScope(){--graphExitDepth;}
std::size_t PluginWorkerAudioClient::GraphExitScope::pending() noexcept{return graphExits.collect();}
struct PluginWorkerAudioClient::Impl {
    using Clock=std::chrono::steady_clock;
    struct PreparedLoad {
        std::filesystem::path plugin;
        std::string state;
        double rate;
        int index;
        Clock::time_point requested;
        Result result=Result::Pending;
        bool initialized=false;
    };
    std::optional<PreparedLoad> preparedLoad;
    std::atomic<std::uint64_t> pitchStarts{0},pitchStolen{0},pitchRejected{0},pitchFaults{0};
    std::atomic<unsigned> pitchCapacity{0},pitchPeak{0};
    HostPitchVoices pitchVoices;
    bool deferInputExit=false;
    const PluginLoadStop *insertCancel=nullptr;
    ULONGLONG startupDeadline=0;
    std::uint64_t projectStateCaptureDeadline=0;
    std::uint32_t projectStateBytes=0;
    std::string projectStateBuffer;
    ULONGLONG editorOpenDeadline=0; // GUI owner only.
    std::array<char,256> editorOpenError{};
    Handle mapping{nullptr},request{nullptr},response{nullptr},process{nullptr},directAudio{nullptr},editorRequest{nullptr};
    View view{nullptr};bool pending=false,preparing=true,pairedReplay=false,vst3=false;std::atomic<bool> failed{false};std::uint32_t frames=0,resultFrames=0,validFrames=0,latency=0,expressionMask=0;
    std::uint32_t audioScheduling=0;
    IsolatedStartupTiming startup{};
    bool midiSysEx=false;MidiCCCapabilities midiCC{};MidiProgramCapabilities midiPrograms{};std::atomic<bool> programMetadataInvalid{false},deferredClapRestart{false};std::uint32_t midiNoteChannels=0;std::optional<MidiParameterMap> midiParameters;
    std::optional<MpeOutputConfig> mpeOutput;
    std::vector<PluginAudioConfiguration> audioConfigurations;
    std::optional<std::uint32_t> audioConfiguration,announcedRestartLatency;
    void readAudioConfigurations(){
        const auto &wire=*view.value;
        require(wire.audioConfigurationCount<=wire.audioConfigurations.size(),"Invalid worker audio layout count");
        audioConfigurations.clear();
        for(std::uint32_t i=0;i<wire.audioConfigurationCount;++i){
            const auto &layout=wire.audioConfigurations[i];
            require(layout.id!=UINT32_MAX && layout.name.front()!=0 && layout.name.back()==0 &&
                    layout.inputs<=32 && layout.outputs>0 && layout.outputs<=worker::maxOutputBuses &&
                    std::none_of(audioConfigurations.begin(),audioConfigurations.end(),
                                 [&](const auto &entry){return entry.id==layout.id;}),"Invalid worker audio layout");
            audioConfigurations.push_back({layout.id,layout.name.data(),layout.inputs,layout.outputs});
        }
        audioConfiguration.reset();
        if(wire.audioConfiguration!=UINT32_MAX){
            require(std::any_of(audioConfigurations.begin(),audioConfigurations.end(),
                               [&](const auto &entry){return entry.id==wire.audioConfiguration;}),
                    "Worker selected an unknown audio layout");
            audioConfiguration=wire.audioConfiguration;
        }
    }
    void readMidiParameters(){const auto &w=*view.value;mpeOutput=w.mpeOutput?MpeOutputConfig::unpack(w.mpeOutput):std::nullopt;require(!w.mpeOutput || mpeOutput.has_value(),"Invalid worker MPE output metadata");require(w.midiSysEx<=1,"Invalid worker SysEx metadata");midiSysEx=w.midiSysEx!=0;require(w.midiPrograms.valid(),"Invalid worker Program Change capabilities");midiPrograms=w.midiPrograms;require(w.midiParameterModel<=1,"Invalid worker MIDI parameter model");midiParameters.reset();if(!w.midiParameterModel)return;
        for(unsigned c=0;c<16;++c)for(unsigned cc=0;cc<128;++cc){
            const auto &v=w.midiParameters[c][cc];
            const bool gate=w.pitchStats.capacity && hostPitchGate(cc);
            require(std::isfinite(v.value) && v.value>=0 && v.value<=1 &&
                    (v.id!=UINT32_MAX || v.value==0) && (v.id!=UINT32_MAX || gate)==w.midiCC.supports(c,cc),
                    "Invalid worker MIDI parameter mapping");
        }
        midiParameters=w.midiParameters;
    }
    std::atomic<std::uint64_t> tail{0};std::vector<PluginOutputBus> buses;std::vector<PluginInputBus> inputs;std::vector<std::uint32_t> automatable;
    void setTail(std::optional<std::uint32_t> value){tail.store(value?((std::uint64_t(1)<<32)|*value):0,std::memory_order_release);}
    std::uint32_t timeoutMs=5000;ULONGLONG submittedAt=0;std::atomic<Failure> reason{Failure::None};
    std::array<std::array<float,512>,worker::maxOutputBuses> audio{};
    PluginEditEvents edits;std::atomic<bool> dirty{false},restart{false},tailChanged{false};std::array<std::uint32_t,512> gestures{};unsigned gestureCount=0;
    std::array<std::atomic<bool>,pluginParameterCapacity> gestureActive{};
    std::vector<PluginParameter> cachedParameters;
    std::vector<double> idleDisplayValues; // GUI only, independent of edit and automation feedback.
    bool displayWhileIdle=false;
    std::uint64_t presentationEpoch=0; // GUI only, paired with the last full list.
    std::uint64_t portNameEpoch=0;
    std::optional<worker::PortNames> latestPortNames; // GUI only.
    std::optional<PluginEditorAppearance> lastEditorAppearance;
    void drainPortNames(){
        auto &wire=*view.value;
        const auto read=std::atomic_ref(wire.portNameRead).load(std::memory_order_relaxed);
        const auto write=std::atomic_ref(wire.portNameWrite).load(std::memory_order_acquire);
        require(read<wire.portNames.size() && write<wire.portNames.size(),"Invalid worker port name queue");
        if(read==write)return;
        const auto &next=wire.portNames[read];
        if(next.epoch==portNameEpoch){
            require(matchesWorkerBusLayout(next.inputs,next.inputCount,inputs) &&
                    matchesWorkerBusLayout(next.outputs,next.outputCount,buses),"Worker port names changed the layout");
            for(std::size_t i=0;i<inputs.size();++i)require(next.inputs[i].name.back()==0,"Invalid worker input name");
            for(std::size_t i=0;i<buses.size();++i)require(next.outputs[i].name.back()==0,"Invalid worker output name");
            latestPortNames=next;
        }
        std::atomic_ref(wire.portNameRead).store(write,std::memory_order_release);
    }
    void drainPresentation(bool readIdleValues=false){
        auto &wire=*view.value;
        auto read=std::atomic_ref(wire.presentationRead).load(std::memory_order_relaxed);
        const auto write=std::atomic_ref(wire.presentationWrite).load(std::memory_order_acquire);
        require(read<wire.presentation.size() && write<wire.presentation.size(),"Invalid worker presentation queue");
        while(read!=write){const auto &event=wire.presentation[read];
            if(event.epoch==presentationEpoch){
                require(event.hidden<=1 && event.name.back()==0,"Invalid worker parameter presentation");
                const auto slot=std::lower_bound(parameterSlots.begin(),parameterSlots.end(),event.id,[](const auto &a,auto id){return a.first<id;});
                const bool known=slot!=parameterSlots.end() && slot->first==event.id;
                if(event.sampledValue==-1){
                    require(known,"Unknown worker presentation parameter");
                    cachedParameters[slot->second].name=event.name.data();cachedParameters[slot->second].hidden=event.hidden!=0;
                }else{
                    require(std::isfinite(event.sampledValue) && event.sampledValue>=0 && event.sampledValue<=1,
                            "Invalid worker parameter display value");
                    if(readIdleValues && known)idleDisplayValues[slot->second]=event.sampledValue;
                }
            }
            read=unsigned((read+1)%wire.presentation.size());
            std::atomic_ref(wire.presentationRead).store(read,std::memory_order_release);
        }
    }
    std::vector<std::pair<std::uint32_t,std::size_t>> parameterSlots;
    std::array<std::atomic<double>,pluginParameterCapacity> actualValues{},requestedValues{};
    std::array<std::atomic<std::uint64_t>,pluginParameterCapacity> requestedSerials{},acknowledgedSerials{};
    double snapshotValue(std::size_t i) const noexcept {
        const auto requested=requestedSerials[i].load(std::memory_order_acquire);
        const auto ack=acknowledgedSerials[i].load(std::memory_order_acquire);
        return (requested>ack?requestedValues[i]:actualValues[i]).load(std::memory_order_relaxed);
    }
    void acknowledge(std::uint32_t id,double value,std::uint64_t serial=0){
        const auto slot=std::lower_bound(parameterSlots.begin(),parameterSlots.end(),id,[](const auto &a,auto id){return a.first<id;});
        if(slot==parameterSlots.end() || slot->first!=id)return;const auto i=slot->second;
        actualValues[i].store(value,std::memory_order_relaxed);
        if(serial>acknowledgedSerials[i].load(std::memory_order_relaxed))acknowledgedSerials[i].store(serial,std::memory_order_release);
    }
    std::thread::id owner;
    void readInputs(){
        const auto &wire=*view.value;require(wire.inputBusCount<=wire.inputBuses.size(),"Invalid worker input count");
        std::vector<PluginInputBus> next;
        for(std::uint32_t i=0;i<wire.inputBusCount;++i){const auto &bus=wire.inputBuses[i];require(bus.name.back()==0 && bus.channels>0 && bus.channels<=8 && bus.main<=1 && bus.stableId<=1,"Invalid worker input bus");
            if(bus.stableId)for(const auto &before:next)require(!before.stableId || before.id!=bus.id,"Duplicate stable input ID");
            next.push_back({bus.id,bus.name.data(),bus.channels,bus.main!=0,bus.stableId!=0});
        }
        inputs=std::move(next);
    }
    void publishRestart(RestartNotification notification) noexcept {
        if(notification==RestartNotification::None)return;
        if(notification==RestartNotification::Suspend){
            programMetadataInvalid.store(true,std::memory_order_release);
            deferredClapRestart.store(false,std::memory_order_release);
        }else deferredClapRestart.store(true,std::memory_order_release);
        restart.store(true,std::memory_order_release);
    }
    bool receiveFeedback(RestartNotification *restartReply=nullptr){
        const auto &wire=*view.value;
        if(wire.editCount>wire.edits.size() || wire.gestureCount>wire.gestures.size() || wire.editOverflow>1 || wire.stateDirty>1 || wire.gestureSnapshot>1 || wire.restartRequested>std::uint32_t(RestartNotification::KeepPlaying) || wire.tailChanged>1 || wire.metadataRefreshed>1)return false;
        for(unsigned i=0;i<wire.editCount;++i){const auto &event=wire.edits[i];if(event.kind<PluginEditKind::Begin || event.kind>PluginEditKind::DeferredValue || event.projectFrame< -1 || event.sampleFrame< -1 || ((event.kind==PluginEditKind::Value || event.kind==PluginEditKind::DeferredValue) && (!std::isfinite(event.value) || event.value<0 || event.value>1)))return false;}
        if(wire.command==2){
            if(wire.eventCount>wire.events.size())return false;
            for(std::size_t word=0;word<wire.parameterApplied.size();++word){
                for(auto applied=wire.parameterApplied[word];applied;applied&=applied-1){
                    const auto i=word*64+std::countr_zero(applied);
                    if(i>=wire.eventCount)return false;
                    const auto &event=wire.events[i];
                    if((event.type!=5 && event.type!=8) || event.id>UINT32_MAX ||
                       !std::isfinite(event.hz) || event.hz<0 || event.hz>1 ||
                       (event.type==8 && !event.serial))return false;
                }
            }
            for(unsigned i=0;i<wire.eventCount;++i)if(wire.parameterApplied[i/64]&(std::uint64_t(1)<<(i%64)))acknowledge(std::uint32_t(wire.events[i].id),wire.events[i].hz,wire.events[i].serial);
        }
        for(unsigned i=0;i<wire.editCount;++i)if(wire.edits[i].kind==PluginEditKind::Value)acknowledge(wire.edits[i].parameter,wire.edits[i].value);
        for(unsigned i=0;i<wire.editCount;++i)edits.push(wire.edits[i]);if(wire.editOverflow)edits.markOverflow();if(wire.stateDirty)dirty.store(true,std::memory_order_release);
        if(wire.gestureSnapshot && (gestureCount || wire.gestureCount)){
            gestureCount=wire.gestureCount;
            std::copy_n(wire.gestures.begin(),gestureCount,gestures.begin());
            const auto end=gestures.begin()+gestureCount;
            for(const auto &[id,slot]:parameterSlots)
                gestureActive[slot].store(std::find(gestures.begin(),end,id)!=end,std::memory_order_release);
        }
        const auto notification=static_cast<RestartNotification>(wire.restartRequested);
        if(restartReply)*restartReply=notification;
        else publishRestart(notification);
        if(wire.tailChanged){if(wire.tailKnown>1)return false;setTail(wire.tailKnown?std::optional<std::uint32_t>(wire.tail):std::nullopt);tailChanged.store(true,std::memory_order_release);}
        return true;
    }
    void checkControl(){require(std::this_thread::get_id()==owner,"Worker control requires owner thread");require(!pending && !projectStateCaptureDeadline,"Worker control requires idle audio client");require(!failed,"Worker client failed");}
    void sendControl(unsigned command){
        view.value->command=command;MemoryBarrier();
        if(!SetEvent(request.value)){failed=true;resultFrames=0;reason=Failure::TransportError;edits.markOverflow();gestureCount=0;throw std::runtime_error("Worker control signal failed");}
    }
    bool finishControl(DWORD timeoutMs,bool polling=false){
        if(insertCancel){
            try{waitForInsertReply();}catch(...){failed=true;throw;}
        }else{
            // A VST2 restore can run after the initial load reply. Both phases
            // share one deadline, including chunked transfers of large presets.
            if(preparing && startupDeadline){
                const auto now=GetTickCount64();
                timeoutMs=now<startupDeadline?DWORD(startupDeadline-now):0;
            }
            HANDLE waits[]{process.value,response.value};
            const auto result=polling?WaitForMultipleObjects(2,waits,FALSE,0):waitControlHandles(waits,2,timeoutMs);
            if(polling && result==WAIT_TIMEOUT)return false;
            if(result!=WAIT_OBJECT_0+1){failed=true;resultFrames=0;reason=result==WAIT_OBJECT_0?Failure::ProcessExit:(result==WAIT_TIMEOUT?Failure::Timeout:Failure::TransportError);edits.markOverflow();gestureCount=0;throw std::runtime_error("Worker control exited or timed out (command "+std::to_string(view.value->command)+")");}
        }
        MemoryBarrier();if(!receiveFeedback()){failed=true;reason=Failure::TransportError;resultFrames=0;edits.markOverflow();throw std::runtime_error("Invalid worker feedback");}
        if(view.value->status!=1)edits.markOverflow();require(view.value->status==1,view.value->error.data());
        return true;
    }
    void control(unsigned command,DWORD timeoutMs=5000){
        checkControl();sendControl(command);finishControl(timeoutMs);
    }
    void launch(const std::filesystem::path &executable);
    bool sendLoad(const std::filesystem::path &plugin,double rate,int index,const std::string &state,HWND editorOwner);
    void waitForInsertReply();
    std::vector<PluginParameter> readParameters();
    ~Impl(){if(process.value && WaitForSingleObject(process.value,0)==WAIT_TIMEOUT){
        if(!pending && !projectStateCaptureDeadline && !failed && view.value){
            view.value->command=4;MemoryBarrier();
            const bool sent=SetEvent(request.value)!=0;
            if(sent && !graphExitDepth && deferInputExit && std::this_thread::get_id()==owner && inputExits.add(process.value))return;
        }
        // A stalled or failed worker may not accept Quit. Apply the same exit
        // deadline without making the user interface wait for it here.
        if(graphExitDepth && graphExits.add(process.value))return;
        const HANDLE handles[]{process.value};
        const auto waitForExit=[&]{return std::this_thread::get_id()==owner?
            waitControlHandles(handles,1,1000):WaitForSingleObject(process.value,1000);};
        if(waitForExit()==WAIT_TIMEOUT){TerminateProcess(process.value,1);waitForExit();}
    }}
};
void PluginWorkerAudioClient::Impl::launch(const std::filesystem::path &executable){
    const auto key=L"Local\\CentweaveWorker-"+pathFromUtf8(newId()).wstring();
    mapping.value=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Wire),key.c_str());require(mapping.value,"Worker client mapping failed");
    view.value=static_cast<Wire *>(MapViewOfFile(mapping.value,FILE_MAP_ALL_ACCESS,0,0,sizeof(Wire)));require(view.value,"Worker client map failed");
    auto &wire=*new(view.value) Wire;wire.parent=GetCurrentProcessId();
    request.value=CreateEventW(nullptr,FALSE,FALSE,(key+L".request").c_str());
    response.value=CreateEventW(nullptr,FALSE,FALSE,(key+L".response").c_str());
    directAudio.value=CreateEventW(nullptr,FALSE,FALSE,(key+L".audio").c_str());
    editorRequest.value=CreateEventW(nullptr,FALSE,FALSE,(key+L".editor").c_str());
    require(request.value && response.value && directAudio.value && editorRequest.value,"Worker client events failed");
    std::wstring command=L"\""+executable.wstring()+L"\" --plugin-worker \""+key+L"\"";
    STARTUPINFOW startupInfo{};startupInfo.cb=sizeof(startupInfo);PROCESS_INFORMATION child{};
    const auto started=std::chrono::steady_clock::now();
    require(CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startupInfo,&child)!=0,"Worker client launch failed");
    process.value=child.hProcess;Handle thread(child.hThread);
    startup.launchMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
}
PluginWorkerAudioClient::Standby::Standby(const std::filesystem::path &executable,bool waitUntilReady)
    :executable_(executable),impl_(std::make_unique<Impl>()){
    auto &p=*impl_;
    p.launch(executable_);
    if(!waitUntilReady)return;
    // Creating the process isn't enough. Wait off the control thread until
    // the child has actually entered its command loop.
    p.pending=true;
    p.view.value->command=standbyReadyCommand;
    MemoryBarrier();
    require(SetEvent(p.request.value)!=0,"Worker standby signal failed");
    HANDLE waits[]{p.process.value,p.response.value};
    require(WaitForMultipleObjects(2,waits,FALSE,500)==WAIT_OBJECT_0+1,"Worker standby exited or timed out");
    MemoryBarrier();
    p.pending=false;
    require(p.view.value->status==1,p.view.value->error.data());
}
PluginWorkerAudioClient::Standby::~Standby()=default;
void PluginWorkerAudioClient::Standby::deferInputExit() noexcept {
    if(impl_ && impl_->view.value && !impl_->view.value->editorOwner)impl_->deferInputExit=true;
}
void PluginWorkerAudioClient::pollInputExits() noexcept {inputExits.collect();}

namespace {
std::wstring lowerExtension(const std::filesystem::path &plugin){
    auto extension=plugin.extension().wstring();
    std::transform(extension.begin(),extension.end(),extension.begin(),[](wchar_t ch){return wchar_t(std::towlower(ch));});
    return extension;
}
}
bool PluginWorkerAudioClient::Impl::sendLoad(const std::filesystem::path &plugin,double rate,int index,
                                            const std::string &state,HWND editorOwner){
    const auto path=pathToUtf8(plugin);
    auto &wire=*view.value;
    require(path.size()<wire.path.size(),"Worker client path too long");
    wire.rate=rate;wire.index=static_cast<std::uint32_t>(index);
    wire.editorOwner=reinterpret_cast<std::uintptr_t>(editorOwner);
    std::atomic_ref(wire.editorReadGuard).store(0,std::memory_order_release);
    std::memcpy(wire.path.data(),path.c_str(),path.size()+1);
    const auto extension=lowerExtension(plugin);
    vst3=extension==L".vst3";
    // Small VST2 patches can be applied at activation, like VST3 snapshots.
    // Larger banks still use the chunked restore after startup.
    const bool inlineState=(vst3 || extension==L".dll" || extension==L".vst") && !state.empty() && state.size()<=wire.stateChunk.size();
    if(inlineState){
        wire.initialState=1;
        wire.stateBytes=static_cast<std::uint32_t>(state.size());
        std::memcpy(wire.stateChunk.data(),state.data(),state.size());
    }
    wire.command=1;
    MemoryBarrier();
    require(SetEvent(request.value)!=0,"Worker client load signal failed");
    return inlineState;
}
void PluginWorkerAudioClient::Impl::waitForInsertReply(){
    const HANDLE waits[]{process.value,response.value};
    for(;;){
        if(insertCancel->load(std::memory_order_acquire))
            throw std::runtime_error("Plugin loading cancelled");
        const auto now=GetTickCount64();
        const auto slice=now<startupDeadline ? DWORD(std::min<ULONGLONG>(25,startupDeadline-now)) : 0;
        const auto result=WaitForMultipleObjects(2,waits,FALSE,slice);
        if(result==WAIT_OBJECT_0+1)return;
        if(result==WAIT_OBJECT_0)throwStartupExit(process.value);
        if(result!=WAIT_TIMEOUT)throw std::runtime_error("Plugin worker startup wait failed");
        if(!slice)throw std::runtime_error("Plugin worker startup timed out");
    }
}
void PluginWorkerAudioClient::Standby::loadForInsert(const std::filesystem::path &plugin,double rate,
                                                   const std::atomic<bool> &cancel){
    loadPlugin(plugin,rate,0,{},cancel);
}
void PluginWorkerAudioClient::Standby::loadPlugin(const std::filesystem::path &plugin,double rate,int index,
                                                  const std::string &state,const PluginLoadStop &cancel,
                                                  std::string *inputOrigin){
    loadPlaybackPlugin(plugin,rate,index,state,cancel,inputOrigin,0);
}
void PluginWorkerAudioClient::Standby::loadPlaybackPlugin(const std::filesystem::path &plugin,double rate,int index,
        const std::string &state,const PluginLoadStop &cancel,std::string *inputOrigin,std::uintptr_t editorOwner){
    const auto extension=lowerExtension(plugin);
    require(impl_ && !impl_->preparedLoad && !impl_->pending && !impl_->failed &&
            !pluginFileKind(plugin).empty() &&
            index>=0 && std::isfinite(rate) && rate>=8000 && rate<=384000,"Invalid prepared plugin worker configuration");
    require(!cancel.load(std::memory_order_acquire),"Plugin loading cancelled");
    if(const auto target=pluginWorkerExecutableFor(executable_,plugin);target!=executable_){
        impl_=std::make_unique<Impl>();
        executable_=target;
        impl_->launch(executable_);
    }
    PluginWorkerAudioClient client(std::move(impl_));
    auto &p=*client.impl_;
    const auto requested=Impl::Clock::now();
    p.preparedLoad.emplace(Impl::PreparedLoad{plugin,state,rate,index,requested});
    p.owner=std::this_thread::get_id();
    p.insertCancel=&cancel;
    p.startupDeadline=GetTickCount64()+pluginStartupTimeoutMs;
    try{
        p.pending=true;
        const bool inlineState=p.sendLoad(plugin,rate,index,state,reinterpret_cast<HWND>(editorOwner));
        p.waitForInsertReply();
        MemoryBarrier();
        p.pending=false;
        p.startup.replyMs=std::chrono::duration<double,std::milli>(Impl::Clock::now()-requested).count();
        const auto &wire=*p.view.value;
        require(wire.status==1,wire.error.front() && !wire.error.back()?wire.error.data():"Plugin worker rejected startup");
        require(wire.initialState==(inlineState?2u:0u),"Worker did not acknowledge startup state");
        client.finishStartup(extension,state,inlineState);
        if(inputOrigin){
            const auto begin=Impl::Clock::now();
            *inputOrigin=client.saveProjectState();
            p.startup.inputOriginMs=std::chrono::duration<double,std::milli>(Impl::Clock::now()-begin).count();
        }
        require(!cancel.load(std::memory_order_acquire),"Plugin loading cancelled");
    }catch(...){
        if(p.pending || p.failed || cancel.load(std::memory_order_acquire)){
            p.failed=true;
            TerminateProcess(p.process.value,1);
        }
        p.owner={};
        throw;
    }
    p.insertCancel=nullptr;
    p.owner={};
    p.preparedLoad->result=Result::Ready;
    p.preparedLoad->initialized=true;
    impl_=std::move(client.impl_);
}
bool PluginWorkerAudioClient::Standby::beginVst3Load(const std::filesystem::path &plugin,double rate,int index,const std::string &state){
    if(!impl_ || impl_->preparedLoad || impl_->pending || lowerExtension(plugin)!=L".vst3" ||
       state.empty() || state.size()>impl_->view.value->stateChunk.size() ||
       index<0 || !std::isfinite(rate) || rate<8000 || rate>384000)return false;
    auto &p=*impl_;
    p.preparedLoad.emplace(Impl::PreparedLoad{plugin,state,rate,index,Impl::Clock::now()});
    p.owner=std::this_thread::get_id();
    p.sendLoad(plugin,rate,index,state,applicationWindowOwner());
    p.pending=true;
    return true;
}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::Standby::pollVst3Load() noexcept {
    if(!impl_ || !impl_->preparedLoad || impl_->preparedLoad->state.empty() ||
       impl_->owner!=std::this_thread::get_id())return Result::Failed;
    auto &p=*impl_;
    auto &load=*p.preparedLoad;
    if(load.result!=Result::Pending)return load.result;
    HANDLE waits[]{p.process.value,p.response.value};
    const auto reply=WaitForMultipleObjects(2,waits,FALSE,0);
    const auto now=Impl::Clock::now();
    if(reply==WAIT_TIMEOUT && now-load.requested<std::chrono::milliseconds(pluginStartupTimeoutMs))return Result::Pending;
    if(reply==WAIT_OBJECT_0+1){
        MemoryBarrier();
        p.pending=false;
        p.startup.replyMs=std::chrono::duration<double,std::milli>(now-load.requested).count();
        if(p.view.value->status==1 && p.view.value->initialState==2)return load.result=Result::Ready;
    }else p.failed=true;
    return load.result=Result::Failed;
}

PluginWorkerAudioClient::PluginWorkerAudioClient(std::unique_ptr<Impl> impl) noexcept
    :impl_(std::move(impl)){}
PluginWorkerAudioClient::PluginWorkerAudioClient(const std::filesystem::path &executable,const std::filesystem::path &plugin,double rate,int index,std::uint32_t timeoutMs,const std::string &initialState,Standby *standby){
    require(timeoutMs>=10 && timeoutMs<=60000 && index>=0 && std::isfinite(rate) && rate>=8000 && rate<=384000,
        "Invalid worker client configuration");
    const auto workerExecutable=pluginWorkerExecutableFor(executable,plugin);
    const bool loaded=standby && standby->impl_ && standby->impl_->preparedLoad;
    bool initialized=false;
    if(loaded){
        const auto &load=*standby->impl_->preparedLoad;
        initialized=load.initialized;
        require(workerExecutable==standby->executable_ && plugin==load.plugin && rate==load.rate &&
                index==load.index && initialState==load.state,"Prepared worker load does not match the requested plugin");
        if(initialized)require(load.result==Result::Ready && !standby->impl_->preparing,"Prepared plugin worker is not ready");
        else require(standby->pollVst3Load()==Result::Ready,"Prepared VST3 worker is not ready");
    }
    if(standby && standby->executable_==workerExecutable && standby->impl_ &&
       WaitForSingleObject(standby->impl_->process.value,0)==WAIT_TIMEOUT){
        impl_=std::move(standby->impl_);
        if(!initialized)impl_->startup.launchMs=0; // Process creation was outside the handoff.
    }
    if(!impl_){
        if(loaded)throwStartupExit(standby->impl_->process.value);
        impl_=std::make_unique<Impl>();impl_->launch(workerExecutable);
    }
    // Empty processes have no plugin state, window or host control owner.
    auto &p=*impl_;p.owner=std::this_thread::get_id();p.timeoutMs=timeoutMs;
    auto &wire=*p.view.value;
    p.preparedLoad.reset();
    if(initialized)return;
    const auto extension=lowerExtension(plugin);
    // CLAP may need a separate startup restart settled before state restore.
    // Small VST2 and VST3 states fit in the startup request.
    const auto requested=Impl::Clock::now();
    if(!loaded)p.startupDeadline=GetTickCount64()+pluginStartupTimeoutMs;
    const bool inlineState=loaded || p.sendLoad(plugin,rate,index,initialState,applicationWindowOwner());
    if(!loaded){
        p.pending=true;
        HANDLE waits[]{p.process.value,p.response.value};
        const auto result=waitControlHandles(waits,2,pluginStartupTimeoutMs);
        if(result==WAIT_OBJECT_0)throwStartupExit(p.process.value);
        require(result==WAIT_OBJECT_0+1,"Worker client prepare wait failed or timed out");
        p.pending=false;
        MemoryBarrier();
        require(wire.status==1,wire.error.data());
        p.startup.replyMs=std::chrono::duration<double,std::milli>(Impl::Clock::now()-requested).count();
    }
    finishStartup(extension,initialState,inlineState);
}
void PluginWorkerAudioClient::finishStartup(const std::wstring &extension,const std::string &initialState,bool inlineState){
    auto &p=*impl_;
    const auto &wire=*p.view.value;
    const auto replied=Impl::Clock::now();
    const auto milliseconds=[](auto duration){return std::chrono::duration<double,std::milli>(duration).count();};
    p.startup.pluginMs=double(wire.startupPluginNs)/1e6;
    p.startup.workerSetupMs=double(wire.startupSetupNs)/1e6;
    require(!inlineState || wire.initialState==2,"Worker did not acknowledge startup state restore");
    require(wire.expressionMask<=worker::allExpressionFlags,"Invalid worker expression metadata");p.expressionMask=wire.expressionMask;require(wire.midiNoteChannels<=0xffffu,"Invalid worker MIDI note channel mask");p.midiNoteChannels=wire.midiNoteChannels;p.midiCC=wire.midiCC;p.readMidiParameters();
    require(wire.audioScheduling==1 || wire.audioScheduling==3 || wire.audioScheduling==4,"Invalid worker scheduler metadata");p.audioScheduling=wire.audioScheduling;
    require(wire.directAudio==1,"Worker did not enable independent audio RPC");
    require(wire.busCount>0 && wire.busCount<=wire.buses.size(),"Invalid worker output metadata");p.latency=wire.latency;p.setTail(wire.tailKnown?std::optional<std::uint32_t>(wire.tail):std::nullopt);
    for(std::uint32_t i=0;i<wire.busCount;++i){const auto &bus=wire.buses[i];require(bus.name.back()==0 && bus.channels>0 && bus.main<=1 && bus.stableId<=1,"Invalid worker output bus");p.buses.push_back({bus.id,bus.name.data(),bus.channels,bus.main!=0,bus.stableId!=0});}
    require(p.receiveFeedback(),"Invalid worker startup feedback");
    p.readInputs();
    p.readAudioConfigurations();
    if(extension==L".vst3"){
        require(wire.presentationEpoch!=0,"Worker did not publish startup parameters");
        p.readParameters();
    }else if(initialState.empty() || inlineState)parameters();
    else{
        // Service startup callbacks without requesting a parameter table that
        // loadProjectState will immediately replace with the restored values.
        p.control(worker::confirmReplayControls);
    }
    // The worker may process a CLAP startup callback while querying its
    // parameters. Settle that restart before exposing the first receiver.
    if(extension==L".clap" && p.programMetadataInvalid.load(std::memory_order_acquire))
        (void)refreshStoppedMetadata();
    const auto metadataReady=Impl::Clock::now();
    p.startup.metadataMs=milliseconds(metadataReady-replied);
    if(!initialState.empty() && !inlineState){
        loadProjectState(initialState);
        // Some CLAP plugins request a second restart while publishing a restored preset.
        if(extension==L".clap" && p.programMetadataInvalid.load(std::memory_order_acquire))
            (void)refreshStoppedMetadata();
    }
    // A restored VST3 controller can notify after its state is applied.
    // Settle supported metadata changes before publishing the new receiver.
    if(extension==L".vst3" && !initialState.empty() && p.programMetadataInvalid.load(std::memory_order_acquire))
        (void)refreshStoppedMetadata();
    p.startup.restoreMs=milliseconds(Impl::Clock::now()-metadataReady);
    p.preparing=false;
    p.startup.clientMs=milliseconds(Impl::Clock::now()-replied);
}
PluginWorkerAudioClient::~PluginWorkerAudioClient()=default;
bool PluginWorkerAudioClient::submit(const worker::Wire &request){
    return submitBlock(request);
}
bool PluginWorkerAudioClient::submit(const worker::RenderRequest &request,const worker::RenderRequest *replaySuccessor){
    return submitBlock(request,replaySuccessor);
}
template<class Request>
bool PluginWorkerAudioClient::submitBlock(const Request &request,const worker::RenderRequest *replaySuccessor){
    auto &p=*impl_;if(p.pending || p.projectStateCaptureDeadline || p.failed || request.frames<1 || request.frames>256 || request.eventCount>request.events.size() || !worker::validSysExPayload(request) || (request.sysex.messages && !midiSysExTransportSupported()))return false;
    auto &wire=*p.view.value;
    // Offline VST3 must publish controller feedback before the next block.
    // A latency request reported by the controller otherwise depends on
    // when the worker's independent GUI timer next services that feedback.
    const bool settleController=p.vst3 && wire.offlineMode;
    if(settleController && replaySuccessor)return false;
    wire.frames=request.frames;wire.eventCount=request.eventCount;
    std::copy_n(request.events.begin(),request.eventCount,wire.events.begin());
    std::copy_n(request.input.begin(),request.frames*2,wire.input.begin());
    wire.sysex.size=request.sysex.size;wire.sysex.messages=request.sysex.messages;std::copy_n(request.sysex.data.begin(),request.sysex.size,wire.sysex.data.begin());
    for(std::size_t input=1;input<p.inputs.size();++input)std::copy_n(request.auxiliaryInputs[input-1].begin(),request.frames*2,wire.auxiliaryInputs[input-1].begin());
    wire.bpm=request.bpm;wire.beat=request.beat;wire.tempoIncrement=request.tempoIncrement;wire.loopBegin=request.loopBegin;wire.loopEnd=request.loopEnd;wire.projectFrame=request.projectFrame;wire.transportSample=request.transportSample;
    wire.numerator=request.numerator;wire.denominator=request.denominator;wire.playing=request.playing;wire.looping=request.looping;wire.touchGuard=request.touchGuard;
    wire.clockFrame=request.clockFrame;wire.clockStamp=request.clockStamp;wire.clockFrames=request.clockFrames;wire.clockRate=request.clockRate;wire.parameterApplied.fill(0);
    p.pairedReplay=replaySuccessor!=nullptr;
    wire.pairedReplay=p.pairedReplay;
    wire.replayBlocks=0;
    if(replaySuccessor)wire.replayNextBeat=replaySuccessor->beat;
    p.frames=request.frames;p.pending=true;p.submittedAt=GetTickCount64();wire.command=2;
    const auto signal=settleController?p.request.value:p.directAudio.value;
    MemoryBarrier();
    if(!SetEvent(signal)){p.failed=true;p.reason=Failure::TransportError;return false;}
    return true;
}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::poll(float *stereo,std::uint32_t &activeNotes){
    return wait(stereo,activeNotes,0);
}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::wait(float *stereo,std::uint32_t &activeNotes,std::uint32_t waitMs,
                                                             RestartNotification *restartReply,std::span<std::array<float,512>> outputBuses,
                                                             ReplaySuccessor *replaySuccessor){
    auto &p=*impl_;auto fail=[&](Failure reason){p.failed=true;p.pending=false;p.resultFrames=0;p.validFrames=0;p.reason=reason;p.edits.markOverflow();p.gestureCount=0;activeNotes=0;if(stereo)std::fill_n(stereo,p.frames*2,0.f);return Result::Failed;};
    if(p.failed)return fail(p.reason.load());if(!p.pending)return Result::Pending;
    if((!outputBuses.empty() && outputBuses.size()!=p.buses.size()) ||
       (p.pairedReplay && (!replaySuccessor || replaySuccessor->outputBuses.size()!=p.buses.size())))
        return fail(Failure::TransportError);
    if(replaySuccessor){replaySuccessor->processed=false;replaySuccessor->frames=0;}
    HANDLE handles[]{p.process.value,p.response.value};
    const auto result=WaitForMultipleObjects(2,handles,FALSE,std::min(waitMs,5u));
    if(result==WAIT_TIMEOUT){if(GetTickCount64()-p.submittedAt>=p.timeoutMs)return fail(Failure::Timeout);return Result::Pending;}
    if(result!=WAIT_OBJECT_0+1)return fail(result==WAIT_OBJECT_0?Failure::ProcessExit:Failure::TransportError);
    MemoryBarrier();
    const auto &wire=*p.view.value;if(wire.status!=1)return fail(Failure::PluginError);
    if(wire.renderedFrames>p.frames || wire.replayBlocks<1 ||
       wire.replayBlocks>(p.pairedReplay?2u:1u) || !p.receiveFeedback(restartReply))
        return fail(Failure::TransportError);
    const bool two=wire.replayBlocks==2;
    p.validFrames=two?p.frames:wire.renderedFrames;
    const auto sampleBytes=p.frames*2*sizeof(float);
    const auto &first=two?wire.replayFirstOutput:wire.output;
    const auto &firstBuses=two?wire.replayFirstBuses:wire.busAudio;
    if(stereo)std::memcpy(stereo,first.data(),sampleBytes);
    activeNotes=wire.activeNotes;
    if(wire.pitchStats.capacity){
        p.pitchVoices=wire.pitchVoices;
        p.pitchVoices.count=std::min<unsigned>(p.pitchVoices.count,p.pitchVoices.held.size());
        const auto &s=wire.pitchStats;
        p.pitchStarts.store(s.starts,std::memory_order_relaxed);
        p.pitchStolen.store(s.stolen,std::memory_order_relaxed);
        p.pitchRejected.store(s.rejected,std::memory_order_relaxed);
        p.pitchFaults.store(s.faults,std::memory_order_relaxed);
        p.pitchCapacity.store(s.capacity,std::memory_order_relaxed);
        p.pitchPeak.store(s.peak,std::memory_order_relaxed);
    }
    const auto outputs=outputBuses.empty()?std::span(p.audio).first(p.buses.size()):outputBuses;
    for(std::size_t i=0;i<outputs.size();++i)
        std::memcpy(outputs[i].data(),firstBuses[i].data(),sampleBytes);
    if(two){
        replaySuccessor->processed=true;
        replaySuccessor->frames=wire.renderedFrames;
        if(replaySuccessor->stereo)std::memcpy(replaySuccessor->stereo,wire.output.data(),sampleBytes);
        for(std::size_t i=0;i<outputs.size();++i)
            std::memcpy(replaySuccessor->outputBuses[i].data(),wire.busAudio[i].data(),sampleBytes);
    }
    p.resultFrames=outputBuses.empty()?p.frames:0;
    p.pending=false;
    return Result::Ready;
}
PluginWorkerAudioClient::Failure PluginWorkerAudioClient::failureReason() const{return impl_->reason;}
IsolatedStartupTiming PluginWorkerAudioClient::startupTiming() const noexcept{return impl_->startup;}
std::uint32_t PluginWorkerAudioClient::audioSchedulingFlags() const{return impl_->audioScheduling;}
std::uint32_t PluginWorkerAudioClient::workerProcessId() const{return GetProcessId(impl_->process.value);}
std::vector<PluginParameter> PluginWorkerAudioClient::Impl::readParameters(){
    const auto &wire=*view.value;
    require(wire.parameterCount<=wire.parameters.size(),"Invalid worker parameter count");
    std::vector<PluginParameter> result;result.reserve(wire.parameterCount);
    std::vector<std::uint32_t> nextAutomatable;nextAutomatable.reserve(wire.parameterCount);
    decltype(parameterSlots) slots;slots.reserve(wire.parameterCount);
    for(std::uint32_t i=0;i<wire.parameterCount;++i){
        const auto &parameter=wire.parameters[i];
        require(parameter.name.back()==0 && std::isfinite(parameter.value) &&
            parameter.value>=0 && parameter.value<=1 && parameter.automation<=15 &&
            (parameter.defaultValue == -1 || (parameter.defaultValue >= 0 && parameter.defaultValue <= 1)),"Invalid worker parameter response");
        result.push_back({parameter.id,parameter.name.data(),parameter.value,
            bool(parameter.automation&2),bool(parameter.automation&4),bool(parameter.automation&8),
            parameter.defaultValue < 0 ? std::nullopt : std::optional<double>{parameter.defaultValue}});
        if(parameter.automation&1)nextAutomatable.push_back(parameter.id);
        slots.emplace_back(parameter.id,i);
    }
    std::sort(slots.begin(),slots.end());
    require(std::adjacent_find(slots.begin(),slots.end(),[](const auto &a,const auto &b){return a.first==b.first;})==slots.end(),
        "Duplicate worker parameter ID");
    std::sort(nextAutomatable.begin(),nextAutomatable.end());
    cachedParameters=result;
    idleDisplayValues.assign(result.size(),-1);
    parameterSlots=std::move(slots);
    automatable=std::move(nextAutomatable);
    presentationEpoch=wire.presentationEpoch;
    for(std::size_t i=0;i<result.size();++i){
        actualValues[i].store(result[i].value);requestedValues[i].store(result[i].value);
        requestedSerials[i].store(0);acknowledgedSerials[i].store(0);
    }
    return result;
}
std::vector<PluginParameter> PluginWorkerAudioClient::parameters(){
    impl_->control(5);
    return impl_->readParameters();
}
std::vector<PluginParameter> PluginWorkerAudioClient::parameterSnapshot() const {
    auto &p=*impl_;require(std::this_thread::get_id()==p.owner,"Worker snapshot requires owner thread");p.drainPresentation();auto values=p.cachedParameters;
    for(std::size_t i=0;i<values.size();++i)values[i].value=p.snapshotValue(i);
    return values;
}
std::vector<PlaybackParameterValue> PluginWorkerAudioClient::playbackParameterValues() const {
    auto &p=*impl_;
    require(std::this_thread::get_id()==p.owner,"Worker snapshot requires owner thread");
    p.drainPresentation();
    std::vector<PlaybackParameterValue> values;
    values.reserve(p.cachedParameters.size());
    for(const auto &parameter:p.cachedParameters)
        values.push_back({parameter.id,p.snapshotValue(values.size()),parameter.programSelector});
    return values;
}
std::vector<PluginParameter> PluginWorkerAudioClient::displayParameters(bool processing,
                                                                      const KeepHiddenPluginParameter &keepHidden){
    auto &p=*impl_;
    require(std::this_thread::get_id()==p.owner,"Worker parameter display requires owner thread");
    // Discard stopped samples on transition to playback. The live cache
    // carries optimistic host edits and audio-owned automation feedback.
    if(processing && p.displayWhileIdle)std::fill(p.idleDisplayValues.begin(),p.idleDisplayValues.end(),-1);
    p.displayWhileIdle=!processing;
    p.drainPresentation(!processing);
    if(!processing)
        std::atomic_ref(p.view.value->displayRefreshRequested).store(1,std::memory_order_release);
    std::vector<PluginParameter> values;
    for(std::size_t i=0;i<p.cachedParameters.size();++i){
        const auto &parameter=p.cachedParameters[i];
        if(parameter.hidden && (!keepHidden || !keepHidden(parameter.id)))continue;
        auto &value=values.emplace_back(parameter);
        const auto requested=p.requestedSerials[i].load(std::memory_order_acquire);
        const auto acknowledged=p.acknowledgedSerials[i].load(std::memory_order_acquire);
        if(requested>acknowledged)value.value=p.requestedValues[i].load(std::memory_order_relaxed);
        else if(!processing && p.idleDisplayValues[i]>=0)value.value=p.idleDisplayValues[i];
        else value.value=p.actualValues[i].load(std::memory_order_relaxed);
    }
    return values;
}
std::vector<MidiParameterValue> PluginWorkerAudioClient::pendingParameterValues() const {
    const auto &p=*impl_;
    require(std::this_thread::get_id()==p.owner,"Worker pending parameters require owner thread");
    std::vector<MidiParameterValue> pending;
    for(std::size_t i=0;i<p.cachedParameters.size();++i){
        if(p.requestedSerials[i].load(std::memory_order_acquire)>p.acknowledgedSerials[i].load(std::memory_order_acquire))
            pending.push_back({p.cachedParameters[i].id,p.requestedValues[i].load(std::memory_order_relaxed)});
    }
    return pending;
}
bool PluginWorkerAudioClient::requestParameter(std::uint32_t id,double value,std::uint64_t serial){
    auto &p=*impl_;if(std::this_thread::get_id()!=p.owner || !serial || !std::isfinite(value) || value<0 || value>1)return false;
    for(std::size_t i=0;i<p.cachedParameters.size();++i)if(p.cachedParameters[i].id==id){p.requestedValues[i].store(value,std::memory_order_relaxed);p.requestedSerials[i].store(serial,std::memory_order_release);return true;}
    return false;
}
double PluginWorkerAudioClient::setParameter(std::uint32_t id,double value){
    auto &p=*impl_;
    p.checkControl();
    require(std::isfinite(value) && value>=0 && value<=1,"Invalid worker client parameter value");
    auto &wire=*p.view.value;
    wire.parameterId=id;
    wire.parameterValue=value;
    p.control(6);
    require(std::isfinite(wire.parameterValue) && wire.parameterValue>=0 && wire.parameterValue<=1,
            "Invalid worker parameter readback");
    p.drainPresentation();
    const auto slot=std::lower_bound(p.parameterSlots.begin(),p.parameterSlots.end(),id,
                                    [](const auto &entry,auto key){return entry.first<key;});
    if(slot!=p.parameterSlots.end() && slot->first==id){
        // Command 6 is an acknowledged edit, not an idle presentation sample.
        // A CLAP plugin need not echo a host edit. Preserve the accepted step
        // when playback discards the idle cache, without masking newer requests.
        p.idleDisplayValues[slot->second]=wire.parameterValue;
        p.acknowledge(id,wire.parameterValue);
    }
    return wire.parameterValue;
}
std::string PluginWorkerAudioClient::saveProjectState(bool restarting,bool activateLatency){
    beginProjectStateCapture(restarting,activateLatency);
    return finishProjectStateCapture();
}
void PluginWorkerAudioClient::beginProjectStateCapture(bool restarting,bool activateLatency){
    auto &p=*impl_;
    p.checkControl();
    auto &wire=*p.view.value;
    require(!activateLatency || restarting,"Latency activation requires a restart snapshot");
    wire.restartSnapshot=activateLatency?worker::activatedLatencySnapshot:std::uint32_t(restarting);
    p.announcedRestartLatency.reset();
    p.projectStateBytes=0;
    p.sendControl(7);
    p.projectStateCaptureDeadline=GetTickCount64()+5000;
}
std::string PluginWorkerAudioClient::finishProjectStateCapture(){
    return std::move(*pollProjectStateCapture(true));
}
std::optional<std::string> PluginWorkerAudioClient::pollProjectStateCapture(bool wait){
    auto &p=*impl_;
    require(std::this_thread::get_id()==p.owner && p.projectStateCaptureDeadline,
            "Worker state capture requires a pending request on the owner thread");
    auto &wire=*p.view.value;
    const auto capacity=static_cast<std::uint32_t>(wire.stateChunk.size());
    const auto slice=std::chrono::steady_clock::now()+std::chrono::microseconds(750);
    try{
        for(;;){
            const auto now=GetTickCount64();
            const auto remaining=now<p.projectStateCaptureDeadline?DWORD(p.projectStateCaptureDeadline-now):0;
            if(!p.finishControl(remaining,!wait && remaining)){
                // The initial save runs arbitrary plugin code. Never wait for
                // it. Continuations only copy 64 KiB of already captured data.
                // Batch those copies so large presets don't cost a UI frame
                // for every chunk, even at a low display refresh rate.
                if(p.projectStateBytes && std::chrono::steady_clock::now()<slice){
                    std::this_thread::yield();
                    continue;
                }
                return std::nullopt;
            }
            if(!p.projectStateBytes){
                if(wire.restartSnapshot && wire.announcedRestartLatency!=UINT32_MAX)
                    p.announcedRestartLatency=wire.announcedRestartLatency;
                p.projectStateBytes=wire.stateBytes;
                require(p.projectStateBytes>0 && p.projectStateBytes<=128u*1024*1024,"Invalid worker state response size");
                p.projectStateBuffer.reserve(p.projectStateBytes);
            }
            auto offset=static_cast<std::uint32_t>(p.projectStateBuffer.size());
            const auto count=std::min(capacity,p.projectStateBytes-offset);
            require(wire.stateBytes==p.projectStateBytes && wire.stateOffset==offset && wire.chunkBytes==count,
                    offset?"Invalid worker snapshot continuation":"Invalid worker snapshot prefix");
            p.projectStateBuffer.append(wire.stateChunk.data(),count);
            offset+=count;
            if(offset==p.projectStateBytes){
                p.projectStateCaptureDeadline=0;
                return std::exchange(p.projectStateBuffer,std::string{});
            }
            wire.stateOffset=offset;
            wire.chunkBytes=std::min(capacity,p.projectStateBytes-offset);
            p.sendControl(8);
            p.projectStateCaptureDeadline=GetTickCount64()+5000;
            if(!wait && std::chrono::steady_clock::now()>=slice)return std::nullopt;
        }
    }catch(...){
        p.projectStateCaptureDeadline=0;
        std::string{}.swap(p.projectStateBuffer);
        throw;
    }
}
void PluginWorkerAudioClient::loadProjectState(const std::string &state){
    auto &p=*impl_;
    p.checkControl();
    require(!state.empty() && state.size()<=128u*1024*1024,"Invalid worker client state size");
    auto &wire=*p.view.value;
    p.expressionMask=0;p.midiCC={};p.midiSysEx=false;p.midiPrograms={};p.midiNoteChannels=0;p.resultFrames=0;
    wire.stateBytes=static_cast<std::uint32_t>(state.size());
    wire.initialState=p.preparing;
    p.deferredClapRestart.store(false,std::memory_order_release);
    try{
        if(state.size()<=wire.stateChunk.size()){
            std::memcpy(wire.stateChunk.data(),state.data(),state.size());
            p.control(worker::restoreInlineState);
        }else{
            p.control(9);
            for(std::uint32_t offset=0;offset<wire.stateBytes;offset+=wire.chunkBytes){
                wire.stateOffset=offset;
                wire.chunkBytes=std::min(static_cast<std::uint32_t>(wire.stateChunk.size()),wire.stateBytes-offset);
                std::memcpy(wire.stateChunk.data(),state.data()+offset,wire.chunkBytes);
                p.control(10);
            }
            p.control(11);
        }
        p.latency=wire.latency;p.setTail(wire.tailKnown?std::optional<std::uint32_t>(wire.tail):std::nullopt);require(wire.expressionMask<=worker::allExpressionFlags,"Invalid restored expression metadata");p.expressionMask=wire.expressionMask;require(wire.midiNoteChannels<=0xffffu,"Invalid worker MIDI note channel mask");p.midiNoteChannels=wire.midiNoteChannels;p.midiCC=wire.midiCC;p.readMidiParameters();p.resultFrames=0;
        if(p.preparing){
            require(wire.busCount>0 && wire.busCount<=wire.buses.size(),"Invalid restored worker output count");
            std::vector<PluginOutputBus> restored;
            for(std::uint32_t i=0;i<wire.busCount;++i){const auto &bus=wire.buses[i];require(bus.name.back()==0 && bus.channels>0 && bus.channels<=8 && bus.main<=1 && bus.stableId<=1,"Invalid restored worker output bus");restored.push_back({bus.id,bus.name.data(),bus.channels,bus.main!=0,bus.stableId!=0});}
            p.buses=std::move(restored);
            p.readInputs();
        }
        p.portNameEpoch=wire.portNameEpoch;p.latestPortNames.reset();
        p.readAudioConfigurations();
        parameters();}
    catch(...){if(!p.failed){try{p.control(12);}catch(...){p.failed=true;}}throw;}
}
void PluginWorkerAudioClient::setOfflineRender(bool offline){auto &p=*impl_;p.checkControl();p.view.value->offlineMode=offline;p.control(19);require(p.view.value->expressionMask<=worker::allExpressionFlags,"Invalid offline expression metadata");p.expressionMask=p.view.value->expressionMask;require(p.view.value->midiNoteChannels<=0xffffu,"Invalid offline MIDI note channel mask");p.midiNoteChannels=p.view.value->midiNoteChannels;p.midiCC=p.view.value->midiCC;p.readMidiParameters();p.latency=p.view.value->latency;p.setTail(p.view.value->tailKnown?std::optional<std::uint32_t>(p.view.value->tail):std::nullopt);}
bool PluginWorkerAudioClient::configureProjectMidiSource(unsigned channel,bool allDialects){if(channel>15)return false;auto &p=*impl_;p.checkControl();p.view.value->parameterId=channel|(allDialects?16u:0u);p.control(22);return true;}
std::optional<MpeOutputConfig> PluginWorkerAudioClient::mpeOutputConfiguration() const{return impl_->mpeOutput;}
bool PluginWorkerAudioClient::configureMpeOutput(MpeOutputConfig config){
    if(!config.valid() || !midiMetadataValid() || !impl_->mpeOutput)return false;
    auto &p=*impl_;p.checkControl();auto &wire=*p.view.value;
    wire.parameterId=config.packed();p.control(23);
    require(wire.expressionMask<=worker::allExpressionFlags && wire.midiNoteChannels<=0xffffu,"Invalid worker MPE metadata");
    p.expressionMask=wire.expressionMask;p.midiNoteChannels=wire.midiNoteChannels;p.midiCC=wire.midiCC;
    p.readMidiParameters();return p.mpeOutput==config;
}
PluginEditorOpenResult PluginWorkerAudioClient::requestEditorOpen() noexcept {
    auto &p=*impl_;
    if(std::this_thread::get_id()!=p.owner)return PluginEditorOpenResult::Failed;
    if(p.editorOpenDeadline)return PluginEditorOpenResult::Pending;
    p.editorOpenError.front()=0;
    if(p.failed.load() || WaitForSingleObject(p.process.value,0)!=WAIT_TIMEOUT){
        recordEditorOpenError(p.editorOpenError,"The plugin worker is unavailable.");
        return PluginEditorOpenResult::Failed;
    }
    auto &wire=*p.view.value;
    std::atomic_ref state(wire.editorOpenState);
    if(state.load(std::memory_order_acquire)!=EditorOpenState::Idle){
        recordEditorOpenError(p.editorOpenError,"The plugin worker is still handling an editor request.");
        return PluginEditorOpenResult::Failed;
    }
    wire.asyncEditorOwner=reinterpret_cast<std::uintptr_t>(applicationWindowOwner());
    p.editorOpenDeadline=GetTickCount64()+p.timeoutMs;
    state.store(EditorOpenState::Requested,std::memory_order_release);
    if(SetEvent(p.editorRequest.value))return PluginEditorOpenResult::Pending;
    cancelEditorOpen();
    recordEditorOpenError(p.editorOpenError,"Could not signal the plugin editor request.");
    return PluginEditorOpenResult::Failed;
}
PluginEditorOpenResult PluginWorkerAudioClient::pollEditorOpen() noexcept {
    auto &p=*impl_;
    if(std::this_thread::get_id()!=p.owner || !p.editorOpenDeadline)return PluginEditorOpenResult::Failed;
    std::atomic_ref state(p.view.value->editorOpenState);
    const auto value=state.load(std::memory_order_acquire);
    if(p.failed.load() || WaitForSingleObject(p.process.value,0)!=WAIT_TIMEOUT){
        cancelEditorOpen();
        recordEditorOpenError(p.editorOpenError,"The plugin worker stopped while opening the editor.");
        return PluginEditorOpenResult::Failed;
    }
    if(value==EditorOpenState::Opened || value==EditorOpenState::Failed){
        p.editorOpenError=p.view.value->editorOpenError;
        p.editorOpenError.back()=0;
        state.store(EditorOpenState::Idle,std::memory_order_release);
        p.editorOpenDeadline=0;
        return value==EditorOpenState::Opened?PluginEditorOpenResult::Opened:PluginEditorOpenResult::Failed;
    }
    if(GetTickCount64()<p.editorOpenDeadline)return PluginEditorOpenResult::Pending;
    cancelEditorOpen();
    recordEditorOpenError(p.editorOpenError,"The plugin worker timed out opening the editor.");
    return PluginEditorOpenResult::Failed;
}
void PluginWorkerAudioClient::cancelEditorOpen() noexcept {
    auto &p=*impl_;
    if(std::this_thread::get_id()!=p.owner || !p.editorOpenDeadline)return;
    p.editorOpenDeadline=0;
    std::atomic_ref state(p.view.value->editorOpenState);
    auto value=state.load(std::memory_order_acquire);
    while(value==EditorOpenState::Requested || value==EditorOpenState::Opening ||
          value==EditorOpenState::Opened || value==EditorOpenState::Failed){
        const auto next=value==EditorOpenState::Opening?EditorOpenState::Cancelled:
            value==EditorOpenState::Opened?EditorOpenState::CloseRequested:EditorOpenState::Idle;
        if(state.compare_exchange_weak(value,next,std::memory_order_acq_rel)){
            if(next==EditorOpenState::CloseRequested)SetEvent(p.editorRequest.value);
            return;
        }
    }
}
std::string_view PluginWorkerAudioClient::editorOpenError() const noexcept {return impl_->editorOpenError.data();}
bool PluginWorkerAudioClient::showEditor(){
    auto &p=*impl_;p.checkControl();cancelEditorOpen();
    p.view.value->editorOwner=reinterpret_cast<std::uintptr_t>(applicationWindowOwner());
    p.control(17);require(p.view.value->editorOpened<=1,"Invalid editor response");
    p.editorOpenError=p.view.value->editorOpenError;p.editorOpenError.back()=0;
    return p.view.value->editorOpened!=0;
}
void PluginWorkerAudioClient::hideEditor(){cancelEditorOpen();impl_->control(18);}
namespace {
HWND visiblePluginEditor(DWORD worker) noexcept{
    struct EditorWindow {DWORD process; HWND window=nullptr;};
    EditorWindow editor{worker};
    EnumWindows([](HWND window,LPARAM data)->BOOL {
        auto &editor=*reinterpret_cast<EditorWindow *>(data);
        DWORD process=0;
        GetWindowThreadProcessId(window,&process);
        wchar_t name[48]{};
        if(process==editor.process && IsWindowVisible(window) &&
           GetClassNameW(window,name,48) && std::wstring_view(name)==L"CentweavePluginEditor"){
            editor.window=window;return FALSE;
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&editor));
    return editor.window;
}
}
bool PluginWorkerAudioClient::editorVisible() const noexcept{
    const auto &p=*impl_;
    return std::this_thread::get_id()==p.owner && !p.failed.load() &&
        visiblePluginEditor(GetProcessId(p.process.value));
}
bool PluginWorkerAudioClient::closeEditorWhileRendering(){
    auto &p=*impl_;
    if(std::this_thread::get_id()!=p.owner || p.failed.load())return false;
    const auto window=visiblePluginEditor(GetProcessId(p.process.value));
    if(!window)return true;
    // Send the same native close message as the window's title bar. This
    // goes through the plug-in window's capture, focus and hide lifecycle.
    if(!PostMessageW(window,WM_CLOSE,0,0))return false;
    const auto deadline=GetTickCount64()+2000;
    while(IsWindowVisible(window)){
        if(GetTickCount64()>=deadline || WaitForSingleObject(p.process.value,1)!=WAIT_TIMEOUT)return false;
        MSG message{};
        PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
    }
    return true;
}
void PluginWorkerAudioClient::setEditorAppearance(const PluginEditorAppearance &appearance) noexcept {
    auto &p = *impl_;
    auto &wire = *p.view.value;
    std::atomic_ref pending(wire.editorAppearancePending);
    if (p.lastEditorAppearance == appearance || pending.load(std::memory_order_acquire)) return;
    wire.editorAppearance = appearance;
    p.lastEditorAppearance = appearance;
    pending.store(1, std::memory_order_release);
}
PluginPresetAction PluginWorkerAudioClient::takePresetMenuRequest() noexcept {
    const auto action = std::atomic_ref(impl_->view.value->editorPresetMenu).exchange(0, std::memory_order_acq_rel);
    return action <= std::uint32_t(PluginPresetAction::ShowName) ? PluginPresetAction(action) : PluginPresetAction::None;
}
void PluginWorkerAudioClient::stopRemoteProcessing(){auto &p=*impl_;p.control(14);p.resultFrames=0;}
bool PluginWorkerAudioClient::supportsPedalPitchReserve() const {
    return !impl_->failed && (impl_->expressionMask&worker::pedalPitchReserveFlag)!=0;
}
void PluginWorkerAudioClient::preparePedalPitchReserve(){
    auto &p=*impl_;
    p.checkControl();
    p.control(worker::preparePedalPitchReserve);
}
void PluginWorkerAudioClient::preparePitchOffline(unsigned count){
    auto &p=*impl_;
    p.checkControl();
    require(count<=HostPitchConfig::maxOfflineVoices,"Worker pitch reserve exceeds the offline voice limit");
    // A large chord plus release tails can require dozens of independent
    // plugin instances. Acknowledge bounded batches on the stopped owner so
    // progress doesn't trip the control watchdog. Never truncate the pool
    // or extend the timeout for a stuck plugin or the realtime audio path.
    constexpr unsigned batch=8;
    unsigned reserved=std::min(count,p.view.value->pitchStats.capacity);
    do{
        reserved=std::min(count,reserved+batch);
        p.view.value->pitchReserve=reserved;
        p.control(worker::preparePitchOffline);
    }while(reserved<count);
}
const HostPitchVoices &PluginWorkerAudioClient::pitchVoices() const noexcept {return impl_->pitchVoices;}
HostPitchStats PluginWorkerAudioClient::pitchStats() const noexcept {
    const auto &p=*impl_;
    return {p.pitchStarts.load(),p.pitchStolen.load(),p.pitchRejected.load(),p.pitchFaults.load(),
            p.pitchCapacity.load(),p.pitchPeak.load()};
}
void PluginWorkerAudioClient::deferEditorParameter(std::uint32_t id){
    auto &p=*impl_;p.checkControl();
    p.view.value->parameterId=id;
    p.control(worker::deferEditorParameter);
}
void PluginWorkerAudioClient::setEditorReadGuard(std::uint32_t guard) noexcept {
    std::atomic_ref(impl_->view.value->editorReadGuard).store(guard,std::memory_order_release);
}
bool PluginWorkerAudioClient::popPluginEdit(PluginEditEvent &event){return impl_->edits.pop(event);}
bool PluginWorkerAudioClient::takePluginEditOverflow(){return impl_->edits.takeOverflow();}
bool PluginWorkerAudioClient::takeStateDirty(){
    const bool fromReply=impl_->dirty.exchange(false);
    auto *wire=impl_->view.value;
    const bool fromEditor=wire && std::atomic_ref(wire->editorStateDirty).exchange(0,std::memory_order_acquire);
    return fromReply || fromEditor;
}
void PluginWorkerAudioClient::publishRestart(RestartNotification reply) noexcept{impl_->publishRestart(reply);}
bool PluginWorkerAudioClient::confirmReplayControls(std::uint32_t timeoutMs){
    impl_->control(worker::confirmReplayControls,timeoutMs);
    return !restartPending();
}
bool PluginWorkerAudioClient::takeRestartRequest(){return impl_->restart.exchange(false);}
bool PluginWorkerAudioClient::restartPending() const noexcept{return impl_->programMetadataInvalid.load(std::memory_order_acquire);}
bool PluginWorkerAudioClient::deferredRestartPending() const noexcept{
    return impl_->deferredClapRestart.load(std::memory_order_acquire) && !restartPending();
}
void PluginWorkerAudioClient::allowDeferredClapRestart(){impl_->control(worker::enableDeferredClapRestart);}
unsigned PluginWorkerAudioClient::renderedFrames() const noexcept{return impl_->validFrames;}
bool PluginWorkerAudioClient::takeTailChange(){return impl_->tailChanged.exchange(false);}
bool PluginWorkerAudioClient::refreshStoppedMetadata(bool keepPorts){
    auto &p=*impl_;p.checkControl();
    try{
        p.control(keepPorts?worker::refreshStoppedKeepingPorts:21);
        const auto &wire=*p.view.value;
        if(!wire.metadataRefreshed || wire.restartRequested)return false;
        require(matchesWorkerOutputLayout(wire,p.buses) && matchesWorkerInputLayout(wire,p.inputs),"Worker stopped refresh changed bus layout");
        require(wire.expressionMask<=worker::allExpressionFlags && wire.midiNoteChannels<=0xffffu,"Invalid refreshed worker expression metadata");
        p.readParameters();
        p.expressionMask=wire.expressionMask;
        p.midiNoteChannels=wire.midiNoteChannels;
        p.midiCC=wire.midiCC;
        p.readMidiParameters();
        p.latency=wire.latency;
        p.setTail(wire.tailKnown?std::optional<std::uint32_t>(wire.tail):std::nullopt);
        p.resultFrames=0;
        p.restart.store(false,std::memory_order_release);
        p.deferredClapRestart.store(false,std::memory_order_release);
        p.tailChanged.store(false,std::memory_order_release);
        p.programMetadataInvalid.store(false,std::memory_order_release);
        return true;
    }catch(...){
        p.programMetadataInvalid.store(true,std::memory_order_release);
        throw;
    }
}
bool PluginWorkerAudioClient::parameterGestureActive(std::uint32_t id) const{
    const auto &p=*impl_;if(p.failed.load())return false;
    const auto found=std::lower_bound(p.parameterSlots.begin(),p.parameterSlots.end(),id,[](const auto &item,auto key){return item.first<key;});
    return found!=p.parameterSlots.end() && found->first==id && p.gestureActive[found->second].load(std::memory_order_acquire);
}
bool PluginWorkerAudioClient::supportsParameterAutomation(std::uint32_t id) const{return std::binary_search(impl_->automatable.begin(),impl_->automatable.end(),id);}
bool PluginWorkerAudioClient::supportsLivePitch() const{return !impl_->failed && (impl_->expressionMask&4)!=0;}
bool PluginWorkerAudioClient::usesGlobalPitchBendOnly() const{return !impl_->failed && (impl_->expressionMask&worker::globalPitchBendOnlyFlag)!=0;}
bool PluginWorkerAudioClient::usesSharedMidiPitchBend() const{return !impl_->failed && (impl_->expressionMask&worker::sharedMidiPitchBendFlag)!=0;}
bool PluginWorkerAudioClient::usesMidi2NotePitch() const{return !impl_->failed && (impl_->expressionMask&worker::midi2NotePitchFlag)!=0;}
bool PluginWorkerAudioClient::rasterToneNeedsPitchUpgrade() const{return !impl_->failed && (impl_->expressionMask&worker::rasterToneLegacyPitchFlag)!=0;}
bool PluginWorkerAudioClient::supportsMpeMasterPitch() const{return !impl_->failed && !impl_->programMetadataInvalid && (impl_->expressionMask&8)!=0;}
bool PluginWorkerAudioClient::reservesMpeDamperMembers() const {
    return supportsMpeMasterPitch() && (impl_->expressionMask&worker::mpeDamperMembersFlag)!=0;
}
bool PluginWorkerAudioClient::reservesMpeSostenutoMembers() const {
    return reservesMpeDamperMembers() && (impl_->expressionMask&worker::mpeSostenutoMembersFlag)!=0;
}
bool PluginWorkerAudioClient::defersMpeNoteOffForPedals() const {
    return !impl_->failed && !impl_->programMetadataInvalid && (impl_->expressionMask&worker::mpeDeferredPedalsFlag)!=0;
}
bool PluginWorkerAudioClient::supportsMpeMasterExpression(bool brightness) const{return !impl_->failed && !impl_->programMetadataInvalid && (impl_->expressionMask&(brightness?32u:16u))!=0;}
bool PluginWorkerAudioClient::supportsPressure() const{return !impl_->failed && (impl_->expressionMask&1)!=0;}
bool PluginWorkerAudioClient::supportsBrightness() const{return !impl_->failed && (impl_->expressionMask&2)!=0;}
bool PluginWorkerAudioClient::supportsNotePan() const{return !impl_->failed && (impl_->expressionMask&worker::notePanFlag)!=0;}
bool PluginWorkerAudioClient::midiMetadataValid() const{return !impl_->failed && !impl_->programMetadataInvalid.load(std::memory_order_acquire);}
std::optional<MidiParameterMap> PluginWorkerAudioClient::midiParameterMap() const{return midiMetadataValid()?impl_->midiParameters:std::nullopt;}
void PluginWorkerAudioClient::refreshMidiParameterMap(){auto &p=*impl_;p.checkControl();require(midiMetadataValid(),"Worker MIDI mapping requires stopped metadata refresh");p.control(20);p.readMidiParameters();}
bool PluginWorkerAudioClient::midiSysExTransportSupported() const{return !impl_->failed && !impl_->programMetadataInvalid.load(std::memory_order_acquire) && impl_->midiSysEx;}
MidiCCCapabilities PluginWorkerAudioClient::midiCCCapabilities() const{return midiMetadataValid()?impl_->midiCC:MidiCCCapabilities{};}
MidiProgramCapabilities PluginWorkerAudioClient::midiProgramCapabilities() const{return impl_->failed || impl_->programMetadataInvalid.load(std::memory_order_acquire)?MidiProgramCapabilities{}:impl_->midiPrograms;}
std::uint32_t PluginWorkerAudioClient::midiNoteChannelMask() const{return impl_->failed?0:impl_->midiNoteChannels;}
std::uint32_t PluginWorkerAudioClient::latencyFrames() const{return impl_->latency;}
std::optional<std::uint32_t> PluginWorkerAudioClient::announcedRestartLatency() const {
    return impl_->announcedRestartLatency;
}
std::optional<std::uint32_t> PluginWorkerAudioClient::tailFrames() const{const auto tail=impl_->tail.load(std::memory_order_acquire);return (tail>>32)?std::optional<std::uint32_t>(std::uint32_t(tail)):std::nullopt;}
const std::vector<PluginOutputBus> &PluginWorkerAudioClient::outputBusInfo() const{return impl_->buses;}
std::span<const PluginAudioConfiguration> PluginWorkerAudioClient::audioConfigurations() const{return impl_->audioConfigurations;}
std::optional<std::uint32_t> PluginWorkerAudioClient::audioConfiguration() const{return impl_->audioConfiguration;}
const std::vector<PluginInputBus> &PluginWorkerAudioClient::inputBusInfo() const{return impl_->inputs;}
std::vector<PluginOutputBus> PluginWorkerAudioClient::portInfoWithNames(bool input) const{
    auto &p=*impl_;
    auto result=input?p.inputs:p.buses;
    if(std::this_thread::get_id()!=p.owner)return result;
    p.drainPortNames();
    if(p.latestPortNames){
        const auto names=input?std::span<const worker::OutputBus>(p.latestPortNames->inputs):
                               std::span<const worker::OutputBus>(p.latestPortNames->outputs);
        for(std::size_t i=0;i<result.size();++i)result[i].name=names[i].name.data();
    }
    return result;
}
bool PluginWorkerAudioClient::copyOutputBus(std::size_t bus,float *stereo,int frames) const{
    const auto &p=*impl_;if(!stereo || bus>=p.buses.size() || frames<1 || static_cast<std::uint32_t>(frames)>p.resultFrames || p.failed)return false;
    std::memcpy(stereo,p.audio[bus].data(),frames*2*sizeof(float));return true;
}
void probePluginWorkerAsync(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash,bool verifyBuses,bool verifyControls){
    PluginWorkerAudioClient client(executable,plugin);auto request=std::make_unique<Wire>();request->eventCount=1;request->events[0]={91,1,0,440,.8};
    require(client.submit(*request),"Async worker submission rejected");require(!client.submit(*request),"Async worker overwrote pending request");
    if(verifyControls){bool rejected=false;try{client.parameters();}catch(const std::exception &e){rejected=std::string(e.what())=="Worker control requires idle audio client";}require(rejected,"Worker control overwrote in-flight audio");}
    std::array<float,512> audio{};audio.fill(1.f);std::uint32_t notes=0;
    auto await=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);for(;;){auto result=client.poll(audio.data(),notes);if(result!=PluginWorkerAudioClient::Result::Pending)return result;require(std::chrono::steady_clock::now()<deadline,"Async worker probe timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}};
    if(expectCrash){require(await()==PluginWorkerAudioClient::Result::Failed,"Async worker crash not detected");require(!client.submit(*request),"Async failed worker accepted request");for(auto value:audio)require(value==0,"Async worker failure output not silent");std::cout<<"Async worker failure detected; parent survived\n";return;}
    require(await()==PluginWorkerAudioClient::Result::Ready && notes==1,"Async worker response lost");double peak=0;for(auto value:audio)peak=std::max(peak,std::abs(double(value)));require(peak>1e-5,"Async worker silent");
    if(verifyBuses){
        require(client.latencyFrames()==64 && client.tailFrames()==240000 && client.outputBusInfo().size()==worker::maxOutputBuses,"Async worker latency/tail/bus metadata lost");
        std::array<float,512> busAudio{},sum{};
        for(std::size_t bus=0;bus<worker::maxOutputBuses;++bus){const auto &info=client.outputBusInfo()[bus];require(info.id==100+bus && info.channels==2 && info.stableId && info.main==(bus==0),"Async worker output bus identity lost");require(client.copyOutputBus(bus,busAudio.data(),256),"Async worker output bus unavailable");
            for(unsigned frame=0;frame<256;++frame){const float left=bus==1?.125f:bus==2?.3f:float(bus)/100;const float right=bus==1?-.25f:bus==2?.4f:-float(bus)/50;if(bus!=0)require(std::abs(busAudio[frame*2]-left)<1e-7 && std::abs(busAudio[frame*2+1]-right)<1e-7,"Async worker independent bus audio mixed");sum[frame*2]+=busAudio[frame*2];sum[frame*2+1]+=busAudio[frame*2+1];}
        }
        for(std::size_t sample=0;sample<sum.size();++sample)require(std::abs(sum[sample]-audio[sample])<1e-6,"Async worker bus sum differs from default mix");
        require(!client.copyOutputBus(worker::maxOutputBuses,busAudio.data(),256) && !client.copyOutputBus(0,busAudio.data(),257),"Async worker invalid bus copy accepted");
    }
    request->events[0]={91,2,0,0,0};require(client.submit(*request),"Async worker resubmission rejected");require(await()==PluginWorkerAudioClient::Result::Ready && notes==0,"Async worker note off lost");
    if(verifyControls){
        auto parameters=client.parameters();require(parameters.size()==1 && parameters[0].id==0,"Worker client parameter list lost");
        bool wrongThreadRejected=false;std::thread wrong([&]{try{client.parameters();}catch(const std::exception &e){wrongThreadRejected=std::string(e.what())=="Worker control requires owner thread";}});wrong.join();require(wrongThreadRejected,"Worker control wrong thread accepted");
        client.setParameter(0,.25);const auto state=client.saveProjectState();require(state.starts_with("cwv-plugin-state:"),"Worker client project snapshot format lost");
        client.setParameter(0,0);request->eventCount=0;require(client.submit(*request),"Worker client parameter processing rejected");require(await()==PluginWorkerAudioClient::Result::Ready,"Worker client parameter processing failed");require(client.parameters()[0].value==0,"Worker client gain not applied");
        bool rejected=false;try{client.loadProjectState("!");}catch(const std::exception &){rejected=true;}require(rejected,"Worker client corrupt state accepted");require(!client.copyOutputBus(0,audio.data(),256),"Worker client failed restore retained cached audio");
        client.loadProjectState(state);require(client.parameters()[0].value==.25,"Worker client saved gain not restored");
        const auto inlineLimit=std::tuple_size_v<decltype(Wire::stateChunk)>;
        require(state.size()<inlineLimit,"Worker control fixture state must be small");
        auto padded=state;
        for(const auto size:{inlineLimit,inlineLimit+1}){
            padded.resize(size,' '); // Whitespace after JSON preserves the original plugin state.
            client.setParameter(0,0);
            client.loadProjectState(padded);
            require(client.parameters()[0].value==.25,"Worker state restore failed at the inline size boundary");
        }
        request->eventCount=1;request->events[0]={92,1,0,440,.8};require(client.submit(*request),"Worker client restored render rejected");require(await()==PluginWorkerAudioClient::Result::Ready,"Worker client restored render failed");double restoredPeak=0;for(auto sample:audio)restoredPeak=std::max(restoredPeak,std::abs(double(sample)));require(restoredPeak>1e-5,"Worker client restored audio silent");
        client.stopRemoteProcessing();require(!client.copyOutputBus(0,audio.data(),256),"Worker client stopped audio cache retained");
        request->events[0]={92,2,0,0,0};require(client.submit(*request),"Worker client resume rejected");require(await()==PluginWorkerAudioClient::Result::Ready && notes==0,"Worker client resume note off lost");
    }
    std::cout<<"Async worker submit/poll PASS: peak "<<peak<<"\n";
}
void probePluginWorkerRoundTrip(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool exact,int noteKey){
    require(noteKey>=0 && noteKey<=127,"Invalid roundtrip note key");
    PluginWorkerAudioClient original(executable,plugin);const auto before=original.parameters();const auto state=original.saveProjectState();
    PluginWorkerAudioClient restored(executable,plugin);restored.loadProjectState(state);const auto after=restored.parameters();
    require(before.size()==after.size(),"Worker fresh-instance parameter count changed");
    for(const auto &parameter:before){auto found=std::find_if(after.begin(),after.end(),[&](const auto &p){return p.id==parameter.id;});require(found!=after.end() && std::abs(found->value-parameter.value)<=1e-5,"Worker fresh-instance parameter restore mismatch");}
    require(original.latencyFrames()==restored.latencyFrames() && original.outputBusInfo().size()==restored.outputBusInfo().size(),"Worker fresh-instance layout changed");
    auto render=[&](PluginWorkerAudioClient &client){
        std::vector<float> output;output.reserve(16*512);auto request=std::make_unique<Wire>();request->tempoIncrement=0;
        std::array<float,512> audio{};std::uint32_t voices=0;
        for(unsigned block=0;block<17;++block){request->eventCount=block==0 || block==16?1:0;request->events[0]={101,block==0?1u:2u,0,440*std::exp2((noteKey-69)/12.),.8};request->projectFrame=block*256;request->beat=8+block*256*123./(60*48000);
            for(unsigned frame=0;frame<256;++frame){const auto sample=float(.1*std::sin(6.283185307179586*220*(block*256+frame)/48000.));request->input[frame*2]=sample;request->input[frame*2+1]=sample;}
            require(client.submit(*request),"Worker roundtrip render rejected");const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            for(;;){const auto result=client.poll(audio.data(),voices);require(result!=PluginWorkerAudioClient::Result::Failed,"Worker roundtrip process failed");if(result==PluginWorkerAudioClient::Result::Ready)break;require(std::chrono::steady_clock::now()<deadline,"Worker roundtrip timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            if(block<16)output.insert(output.end(),audio.begin(),audio.end());else require(voices==0,"Worker roundtrip note off lost");
        }return output;
    };
    const auto reference=render(original),result=render(restored);double peakBefore=0,peakAfter=0,difference=0;
    for(std::size_t i=0;i<reference.size();++i){require(std::isfinite(reference[i]) && std::isfinite(result[i]),"Worker roundtrip nonfinite audio");peakBefore=std::max(peakBefore,std::abs(double(reference[i])));peakAfter=std::max(peakAfter,std::abs(double(result[i])));difference=std::max(difference,std::abs(double(reference[i])-result[i]));}
    require(peakBefore>1e-5 && peakAfter>1e-5,"Worker roundtrip silent");if(exact)require(difference<=1e-6,"Worker deterministic roundtrip audio mismatch");
    std::cout<<"Worker fresh-instance state PASS: noteKey="<<noteKey<<", parameters="<<before.size()<<", bytes="<<state.size()<<", peakBefore="<<peakBefore<<", peakAfter="<<peakAfter<<", maxDifference="<<difference<<", exact="<<exact<<"\n";
}
void probePluginWorkerTimeout(const std::filesystem::path &executable,const std::filesystem::path &plugin){
    Handle worker(nullptr);const auto cleanupStart=GetTickCount64();
    {
        PluginWorkerAudioClient client(executable,plugin,48000,0,100);worker.value=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,client.workerProcessId());require(worker.value,"Timeout worker observation failed");
        auto request=std::make_unique<Wire>();require(client.submit(*request),"Timeout worker submit failed");std::array<float,512> audio;audio.fill(1);std::uint32_t voices=9;const auto start=GetTickCount64();
        for(;;){const auto result=client.poll(audio.data(),voices);if(result==PluginWorkerAudioClient::Result::Failed)break;require(result==PluginWorkerAudioClient::Result::Pending && GetTickCount64()-start<3000,"Timeout worker did not fail boundedly");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        require(client.failureReason()==PluginWorkerAudioClient::Failure::Timeout && voices==0,"Worker timeout reason lost");for(auto sample:audio)require(sample==0,"Worker timeout output not silent");require(!client.submit(*request),"Timed out worker accepted render");
        require(WaitForSingleObject(worker.value,0)==WAIT_TIMEOUT,"Timeout terminated worker on render path");
    }
    require(WaitForSingleObject(worker.value,1000)==WAIT_OBJECT_0,"Timed out worker not cleaned up");DWORD code=0;GetExitCodeProcess(worker.value,&code);require(code==1,"Timed out worker cleanup exit differs");require(GetTickCount64()-cleanupStart<5000,"Timeout cleanup exceeded probe bound");
    {
        PluginWorkerAudioClient client(executable,plugin);Handle child(OpenProcess(PROCESS_TERMINATE|SYNCHRONIZE,FALSE,client.workerProcessId()));require(child.value,"Control exit observation failed");
        require(TerminateProcess(child.value,17)!=0 && WaitForSingleObject(child.value,1000)==WAIT_OBJECT_0,"Control test child exit failed");
        bool rejected=false;try{client.parameters();}catch(const std::exception &){rejected=true;}
        require(rejected && client.failureReason()==PluginWorkerAudioClient::Failure::ProcessExit,"Control process exit reason lost");
        auto request=std::make_unique<Wire>();require(!client.submit(*request),"Control failed worker accepted render");std::array<float,512> audio{};std::uint32_t voices=9;
        require(client.poll(audio.data(),voices)==PluginWorkerAudioClient::Result::Failed && voices==0,"Control failed worker poll recovered unexpectedly");
    }
    std::cout<<"Worker render timeout PASS: silent failure, deferred child cleanup; control process exit reason PASS\n";
}
int runPluginWorkerParentWait(const std::filesystem::path &name){Handle quit(OpenEventW(SYNCHRONIZE,FALSE,name.c_str()));require(quit.value,"Worker test parent event unavailable");return WaitForSingleObject(quit.value,30000)==WAIT_OBJECT_0?0:2;}
void probePluginWorkerOrphan(const std::filesystem::path &executable,const std::filesystem::path &plugin){
    const auto key=L"Local\\CentweaveOrphan-"+pathFromUtf8(newId()).wstring();
    Handle quit(CreateEventW(nullptr,TRUE,FALSE,(key+L".quit").c_str()));require(quit.value,"Worker orphan quit event failed");
    auto launch=[&](const std::wstring &arguments){std::wstring command=L"\""+executable.wstring()+L"\" "+arguments;STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION child{};require(CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)!=0,"Worker orphan child launch failed");CloseHandle(child.hThread);return child.hProcess;};
    Handle testParent(launch(L"--plugin-worker-parent-wait \""+key+L".quit\""));
    struct Cleanup{HANDLE process;~Cleanup(){if(WaitForSingleObject(process,0)==WAIT_TIMEOUT){TerminateProcess(process,1);WaitForSingleObject(process,1000);}}} parentCleanup{testParent.value};
    Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Wire),key.c_str()));require(mapping.value,"Worker orphan mapping failed");
    View view{static_cast<Wire *>(MapViewOfFile(mapping.value,FILE_MAP_ALL_ACCESS,0,0,sizeof(Wire)))};require(view.value,"Worker orphan map failed");auto &wire=*new(view.value) Wire;wire.parent=GetProcessId(testParent.value);
    const auto path=pathToUtf8(plugin);require(path.size()<wire.path.size(),"Worker orphan path too long");std::memcpy(wire.path.data(),path.c_str(),path.size()+1);
    Handle request(CreateEventW(nullptr,FALSE,FALSE,(key+L".request").c_str())),response(CreateEventW(nullptr,FALSE,FALSE,(key+L".response").c_str()));require(request.value && response.value,"Worker orphan events failed");
    Handle worker(launch(L"--plugin-worker \""+key+L"\""));Cleanup workerCleanup{worker.value};
    wire.command=1;MemoryBarrier();SetEvent(request.value);require(WaitForSingleObject(response.value,5000)==WAIT_OBJECT_0,"Worker orphan prepare timeout");MemoryBarrier();require(wire.status==1,wire.error.data());
    wire.command=2;MemoryBarrier();SetEvent(request.value);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(InterlockedCompareExchange(reinterpret_cast<volatile LONG *>(&wire.processingPhase),0,0)!=1){require(WaitForSingleObject(worker.value,0)==WAIT_TIMEOUT && std::chrono::steady_clock::now()<deadline,"Worker orphan processing not started");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    require(WaitForSingleObject(response.value,0)==WAIT_TIMEOUT,"Worker hang fixture returned unexpectedly");SetEvent(quit.value);
    require(WaitForSingleObject(testParent.value,5000)==WAIT_OBJECT_0,"Worker test parent did not exit");DWORD parentCode=1;GetExitCodeProcess(testParent.value,&parentCode);require(parentCode==0,"Worker test parent exit failed");
    require(WaitForSingleObject(worker.value,5000)==WAIT_OBJECT_0,"Hung worker survived parent exit");DWORD code=0;GetExitCodeProcess(worker.value,&code);require(code==0x43575044u,"Worker supervisor exit code missing");
    std::cout<<"Hung worker parent-death supervisor PASS\n";
}
#endif
int runPluginWorker(const std::filesystem::path &name){
#ifdef CW_WIN64_PLUGIN_CONTEXT
    PluginLocalContext::workerOwner=true;
#endif
    // Workers start before SDL video initialization. Use the same DPI mode as
    // the main window before COM or a plugin can create native windows.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);require(SUCCEEDED(com),"Worker COM initialization failed");
    struct ComScope{~ComScope(){CoUninitialize();}} comScope;

    const auto key=name.wstring();
    Handle mapping(OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,key.c_str()));require(mapping.value,"Worker mapping unavailable");
    View view{static_cast<Wire *>(MapViewOfFile(mapping.value,FILE_MAP_ALL_ACCESS,0,0,sizeof(Wire)))};require(view.value,"Worker map failed");auto &wire=*view.value;
    require(wire.magic==0x43575731 && wire.version==worker::protocolVersion && wire.bytes==sizeof(Wire),"Worker protocol mismatch");
    Handle request(OpenEventW(SYNCHRONIZE,FALSE,(key+L".request").c_str()));
    Handle response(OpenEventW(EVENT_MODIFY_STATE,FALSE,(key+L".response").c_str()));
    Handle directAudio(OpenEventW(SYNCHRONIZE,FALSE,(key+L".audio").c_str()));
    Handle editorRequest(OpenEventW(SYNCHRONIZE,FALSE,(key+L".editor").c_str()));
    const DWORD parentProcess=wire.parent;
    Handle parent(OpenProcess(SYNCHRONIZE,FALSE,parentProcess));require(request.value && response.value && parent.value,"Worker events/parent unavailable");
    Handle supervisorStop(CreateEventW(nullptr,TRUE,FALSE,nullptr));require(supervisorStop.value,"Worker supervisor event failed");
    std::thread supervisor([&]{HANDLE signals[]{supervisorStop.value,parent.value};if(WaitForMultipleObjects(2,signals,FALSE,INFINITE)==WAIT_OBJECT_0+1)TerminateProcess(GetCurrentProcess(),0x43575044u);});
    struct SupervisorJoin{std::thread &thread;HANDLE stop;~SupervisorJoin(){SetEvent(stop);thread.join();}} supervisorJoin{supervisor,supervisorStop.value};
    Handle audioRequest(CreateEventW(nullptr,FALSE,FALSE,nullptr)),audioDone(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    require(audioRequest.value && audioDone.value,"Worker audio events failed");
    std::atomic<bool> finish=false;std::function<void()> job;std::exception_ptr failure;
    std::unique_ptr<IInstrument> plugin;
    std::filesystem::path loadedPath;
    double loadedRate=0;
    int loadedIndex=0;
    bool pitched=false;
    std::string savedState,pendingState;std::uint32_t expectedStateBytes=0;bool uploading=false,stateFault=false;std::vector<std::uint32_t> parameterIds;
    bool restartPending=false,restartReported=false,deferredRestartReported=false;
    bool rendered=false,initialStateUsed=false,initialStateRestore=false;
    bool stoppedMetadataNeedsPublication=false,legacyVst2=false;
    auto stoppedRelease=StoppedRelease::Native;
    // The GUI thread can start a note without any corresponding host event.
    PluginTransportSound transportSound;
    static_assert(std::atomic_ref<std::uint32_t>::is_always_lock_free);
    std::vector<PluginParameter> presentationPending;std::size_t presentationAt=0;
    std::vector<PluginParameter> displaySamples;std::size_t displaySampleAt=0;
    ULONGLONG nextDisplaySample=0;
    auto publishParameters=[&]{
        const auto parameters=plugin->parameters();
        require(parameters.size()<=wire.parameters.size(),"Worker parameter capacity exceeded");
        for(const auto &parameter:parameters)require(std::isfinite(parameter.value) && parameter.value>=0 && parameter.value<=1 && parameter.name.size()<wire.parameters[0].name.size(),"Invalid worker parameter metadata");
        parameterIds.clear();for(const auto &parameter:parameters)parameterIds.push_back(parameter.id);
        require(wire.presentationEpoch!=UINT64_MAX,"Worker presentation generation exhausted");
        ++wire.presentationEpoch;presentationPending.clear();presentationAt=0;
        displaySamples.clear();displaySampleAt=0;
        wire.parameterCount=static_cast<std::uint32_t>(parameters.size());
        for(std::size_t i=0;i<parameters.size();++i){
            const auto &parameter=parameters[i];
            auto &out=wire.parameters[i];out={};out.id=parameter.id;out.value=parameter.value;
            out.defaultValue = parameter.defaultValue.value_or(-1.);
            out.automation=unsigned(plugin->supportsParameterAutomation(parameter.id))|
                (parameter.programSelector?2u:0u)|(parameter.hidden?4u:0u)|(parameter.readOnly?8u:0u);
            std::memcpy(out.name.data(),parameter.name.c_str(),parameter.name.size()+1);
        }
    };
    auto publishPresentation=[&]{
        if(!plugin)return;
        if(plugin->takeParameterPresentationChange()){
            auto next=plugin->parameters();require(next.size()<=pluginParameterCapacity,"Worker presentation capacity exceeded");
            for(const auto &parameter:next)require(parameter.name.size()<256,"Worker parameter presentation name exceeds limit");
            presentationPending=std::move(next);presentationAt=0;
        }
        const auto publish=[&](auto &pending,std::size_t &at,bool values){
            while(at<pending.size()){
                const auto write=std::atomic_ref(wire.presentationWrite).load(std::memory_order_relaxed);
                const auto read=std::atomic_ref(wire.presentationRead).load(std::memory_order_acquire);
                require(write<wire.presentation.size() && read<wire.presentation.size(),"Invalid worker presentation queue");
                const auto next=unsigned((write+1)%wire.presentation.size());if(next==read)break;
                const auto &parameter=pending[at++];auto &event=wire.presentation[write];event={};
                event.epoch=wire.presentationEpoch;event.id=parameter.id;event.hidden=parameter.hidden;
                if(values)event.sampledValue=parameter.value;
                else std::memcpy(event.name.data(),parameter.name.c_str(),parameter.name.size()+1);
                std::atomic_ref(wire.presentationWrite).store(next,std::memory_order_release);
            }
            if(at==pending.size()){pending.clear();at=0;}
        };
        publish(presentationPending,presentationAt,false);
        if(!presentationPending.empty() || !wire.presentationEpoch || uploading || stateFault)return;
        const auto now=GetTickCount64();
        if(displaySamples.empty() && now>=nextDisplaySample &&
           std::atomic_ref(wire.displayRefreshRequested).exchange(0,std::memory_order_acquire)){
            nextDisplaySample=now+250;
            try{
                displaySamples=plugin->displayParameters(false,{});
                std::erase_if(displaySamples,[](const auto &parameter){
                    return !std::isfinite(parameter.value) || parameter.value<0 || parameter.value>1;
                });
            }catch(const std::exception &){
                // A transient display read leaves the previous sample in place.
            }
        }
        publish(displaySamples,displaySampleAt,true);
    };
    bool portNamesPending=false;
    auto publishPortNames=[&]{
        portNamesPending=plugin->takeAudioPortNameChange() || portNamesPending;
        if(!portNamesPending || uploading || stateFault)return;
        const auto write=std::atomic_ref(wire.portNameWrite).load(std::memory_order_relaxed);
        const auto read=std::atomic_ref(wire.portNameRead).load(std::memory_order_acquire);
        require(read<wire.portNames.size() && write<wire.portNames.size(),"Invalid worker port name queue");
        const auto next=std::uint32_t((write+1)%wire.portNames.size());
        if(next==read)return;
        const auto inputs=plugin->inputBusInfo(),outputs=plugin->outputBusInfo();
        auto &names=wire.portNames[write];
        require(matchesWorkerInputLayout(wire,inputs) && matchesWorkerOutputLayout(wire,outputs) &&
                writeWorkerBusLayout(names.inputs,names.inputCount,inputs,true) &&
                writeWorkerBusLayout(names.outputs,names.outputCount,outputs,false),"Invalid worker port name update");
        names.epoch=wire.portNameEpoch;
        std::atomic_ref(wire.portNameWrite).store(next,std::memory_order_release);
        portNamesPending=false;
    };
    const auto syncEditorAppearance = [&] {
        std::atomic_ref pending(wire.editorAppearancePending);
        if (!pending.load(std::memory_order_acquire)) return;
        const auto appearance = wire.editorAppearance;
        pending.store(0, std::memory_order_release);
        plugin->setEditorAppearance(appearance);
    };
    auto tickPlugin=[&]{
        if(!plugin)return;
        syncEditorAppearance();
        if(const auto action=plugin->takePresetMenuRequest();action!=PluginPresetAction::None)
            std::atomic_ref(wire.editorPresetMenu).store(std::uint32_t(action),std::memory_order_release);
        plugin->mainThreadTick();
        publishPresentation();publishPortNames();
    };
    auto publishMidiParameters=[&]{const auto mpe=plugin->mpeOutputConfiguration();require(!mpe || mpe->valid(),"Invalid plugin MPE output metadata");wire.mpeOutput=mpe?mpe->packed():0;wire.midiSysEx=plugin->midiSysExTransportSupported()?1u:0u;wire.midiPrograms=plugin->midiProgramCapabilities();require(wire.midiPrograms.valid(),"Invalid plugin Program Change capabilities");const auto map=plugin->midiParameterMap();wire.midiParameterModel=map?1u:0u;wire.midiParameters=map.value_or(MidiParameterMap{});};
    auto publishAudioConfigurations=[&]{
        const auto layouts=plugin->audioConfigurations();
        require(layouts.size()<=wire.audioConfigurations.size(),"Worker audio layout catalog is too large");
        for(std::size_t i=0;i<layouts.size();++i){
            auto &target=wire.audioConfigurations[i];
            const auto &layout=layouts[i];
            require(layout.name.size()<target.name.size(),"Worker audio layout name too long");
            target={};target.id=layout.id;target.inputs=layout.inputs;target.outputs=layout.outputs;
            std::copy(layout.name.begin(),layout.name.end(),target.name.begin());
        }
        wire.audioConfigurationCount=static_cast<std::uint32_t>(layouts.size());
        wire.audioConfiguration=plugin->audioConfiguration().value_or(UINT32_MAX);
    };
    auto resetReply=[&]{wire.status=0;wire.renderedFrames=0;wire.error.fill(0);wire.editCount=0;wire.editOverflow=0;wire.stateDirty=0;wire.gestureSnapshot=0;wire.gestureCount=0;wire.restartRequested=0;wire.metadataRefreshed=0;wire.tailChanged=0;wire.parameterApplied.fill(0);};
    auto observeRestart=[&]{
        if(!plugin->takeRestartRequest())return false;
        stoppedMetadataNeedsPublication=false;
#ifndef CW_VST2_X86_WORKER
        if(!restartPending && canRenderDeferredClapRestart(*plugin)){
            if(!deferredRestartReported){
                deferredRestartReported=true;
                wire.restartRequested=std::uint32_t(RestartNotification::KeepPlaying);
            }
            return false;
        }
#endif
        restartPending=true;
        return true;
    };
    auto collectFeedback=[&](bool audioOwner){
        if(plugin){
            observeRestart();
            std::optional<std::uint32_t> tail;
            const bool tailChanged=audioOwner?plugin->takeAudioTailChange(tail):plugin->takeTailChange();
            if(tailChanged){
                if(!audioOwner)tail=plugin->tailFrames();
                wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);wire.tailChanged=1;
            }
            if(restartPending && !restartReported){wire.restartRequested=std::uint32_t(RestartNotification::Suspend);restartReported=true;}
            PluginEditEvent edit;for(unsigned i=0;i<wire.edits.size() && plugin->popPluginEdit(edit);++i)wire.edits[wire.editCount++]=edit;
            if(plugin->popPluginEdit(edit))wire.editOverflow=1;
            wire.editOverflow=wire.editOverflow || plugin->takePluginEditOverflow();wire.stateDirty=plugin->takeStateDirty();
        }
    };
    const auto failReply=[&](const char *message) noexcept {
        // Preserve the original command error if feedback also fails.
        if(wire.status!=2)std::snprintf(wire.error.data(),wire.error.size(),"%s",message);
        wire.status=2;
        wire.renderedFrames=0;
    };
    const auto finishReply=[&](bool audioOwner) noexcept {
        // Even rejected controls can carry restart or tail notifications.
        // Only publish success after all plugin callbacks have returned.
        try{
            collectFeedback(audioOwner);
            if(wire.status==0)wire.status=1;
            return;
        }catch(const std::exception &e){failReply(e.what());}
        catch(...){failReply("Unknown worker feedback error");}
        // finishControl reads feedback before status. Discard the incomplete
        // edit batch so the parent cannot acknowledge only part of a gesture.
        wire.editCount=0;
        wire.editOverflow=1;
    };
    auto renderPacket=[&]{
                require(!uploading,"Worker state upload in progress");
                require(!stateFault,"Worker state fault; restore valid state or reload plugin");
                require(plugin && wire.frames>0 && wire.frames<=256,"Invalid worker render");
                require(wire.inputBusCount<=wire.inputBuses.size() && wire.inputBusCount==plugin->inputBusCount(),"Worker input count mismatch");
                rendered=true;
                require(wire.eventCount<=wire.events.size(),"Invalid worker event count");
                require(validSysExPayload(wire),"Invalid worker SysEx payload");
                require(std::isfinite(wire.bpm) && wire.bpm>0 && std::isfinite(wire.beat) && std::isfinite(wire.tempoIncrement) && wire.bpm+wire.tempoIncrement*wire.frames>0 && std::isfinite(wire.bpm+wire.tempoIncrement*wire.frames),"Invalid worker tempo");
                require(wire.numerator>0 && wire.numerator<=65535 && wire.denominator>0 && wire.denominator<=65535 && wire.playing<=1 && wire.looping<=1 &&
                        worker::validReadGuard(wire.touchGuard) && worker::validReadGuard(std::atomic_ref(wire.editorReadGuard).load(std::memory_order_acquire)),
                        "Invalid worker meter or flags");
                require(std::abs(wire.beat)<=1e9 && std::abs(wire.loopBegin)<=1e9 && std::abs(wire.loopEnd)<=1e9 && wire.bpm<=1e6 && wire.bpm+wire.tempoIncrement*wire.frames<=1e6,"Worker transport outside supported range");
                require(std::isfinite(wire.loopBegin) && std::isfinite(wire.loopEnd) && (!wire.looping || wire.loopEnd>wire.loopBegin) && wire.projectFrame>=0 && wire.projectFrame<=INT64_MAX-wire.frames && wire.transportSample<=INT64_MAX-wire.frames,"Invalid worker timeline");
                std::size_t remainingCC=0;
                for(std::uint32_t i=0;i<wire.eventCount;++i){
                    const auto &event=wire.events[i];
                    if(remainingCC){
                        require(event.type==9 && event.offset==wire.events[i-1].offset && event.serial==remainingCC,"Broken worker CC batch boundary");
                    }else if(event.type==9){
                        require(event.serial && event.serial<=maxMidiCCBatch && event.serial<=wire.eventCount-i,"Invalid worker CC batch size");
                        remainingCC=std::size_t(event.serial);
                    }
                    if(remainingCC)--remainingCC;
                    require(event.type>=1 && event.type<=worker::restoreHostGateEvent && event.offset<wire.frames && (!i || event.offset>=wire.events[i-1].offset),"Invalid worker event type or offset");
                    if(event.type==worker::restoreHostGateEvent)
                        require(pitched && (event.hz==0 || event.hz==1) && (event.velocity==0 || event.velocity==1),
                                "Invalid worker host pitch gate");
                    require(event.type==4 || event.type==5 || event.type==8 || event.type==9 || event.type==11 || event.type==12 || event.type==13 || event.type==14 || event.type==15 || event.type==16 || event.id!=0,"Invalid worker note ID");
                    if(event.type==15 || event.type==16)require(event.id==0 && event.velocity==0 && std::isfinite(event.hz) && event.hz>=0 && event.hz<=1,"Invalid worker MPE manager expression");
                    if(event.type==14)require(event.id==0 && event.velocity==0 && validMpeMasterPitch(event.hz,true),"Invalid worker MPE master pitch");
                    if(event.type==11)require(event.id<UINT32_MAX && std::isfinite(event.hz) && event.hz>=0 && event.hz<=1 && event.velocity==0,"Invalid worker normalized MIDI parameter");
                    if(event.type==12){MidiProgramMessage m;require(MidiProgramMessage::unpack(event.id,m) && event.hz==0 && event.velocity==0,"Invalid worker Program Change");}
                    if(event.type==9){MidiCCMessage message;require(MidiCCMessage::unpack(event.id,message) && message.validForPlayback() && event.hz==0 && event.velocity==0,"Invalid worker CC");}
                    if(event.type==1 || event.type==3 || event.type==10)require(std::isfinite(event.hz) && event.hz>0 && event.hz<wire.rate*.5,"Invalid worker frequency");
                    if(event.type==5 || event.type==8)require(event.id<=UINT32_MAX && std::isfinite(event.hz) && event.hz>=0 && event.hz<=1,"Invalid worker automation event");
                    if(event.type==6 || event.type==7)require(std::isfinite(event.hz) && event.hz>=0 && event.hz<=1,"Invalid worker expression value");
                    if(event.type==worker::notePanEvent)
                        require(std::isfinite(event.hz) && event.hz>=0 && event.hz<=1 && event.velocity==0,"Invalid worker note pan");
                    if(event.type==4)require(event.serial<=worker::stoppedTransportPanic,"Invalid worker transport reset");
                    else require(event.type==9 || (event.type==8?event.serial!=0:(event.type==10?event.serial<=worker::fixedPitchSource:event.serial==0)),"Invalid worker parameter serial");
                    if(event.type==1 || event.type==10)require(std::isfinite(event.velocity) && event.velocity>=0 && event.velocity<=1,"Invalid worker velocity");
                }
                require(wire.clockFrame>=-1 && std::isfinite(wire.clockRate) && (wire.clockFrame<0 || (wire.clockRate==wire.rate && wire.clockFrames && wire.clockFrame<=INT64_MAX-wire.clockFrames)),"Invalid worker UI clock");
                    auto muteForRestart=[&](std::uint32_t completed=0){
                        plugin->stopProcessing();
                        require(!plugin->takeProcessingError(),"Worker plugin stop failed during reconfiguration");
                        std::fill(wire.output.begin()+completed*2,wire.output.end(),0.f);
                        for(auto &bus:wire.busAudio)std::fill(bus.begin()+completed*2,bus.end(),0.f);
                        wire.activeNotes=0;
                        // Events in the suspended interval were only queued;
                        // keep the parent's edits pending for the replacement.
                        for(unsigned i=0;i<wire.eventCount;++i)if(wire.events[i].offset>=completed)
                            wire.parameterApplied[i/64]&=~(std::uint64_t(1)<<(i%64));
                    };
                    observeRestart();
                    if(restartPending){muteForRestart();return;}
                    // SDK capabilities may already be invalidated while a packet
                    // compiled against the previous metadata is still in flight.
                    bool supported=true;
                    for(std::uint32_t i=0;i<wire.eventCount && supported;++i){
                        const auto &event=wire.events[i];
                        switch(event.type){
                            case 5: case 8: supported=plugin->supportsParameterAutomation(std::uint32_t(event.id));break;
                            case 6: supported=plugin->supportsPressure();break;
                            case 7: supported=plugin->supportsBrightness();break;
                            case 9: {MidiCCMessage m;MidiCCMessage::unpack(event.id,m);supported=plugin->midiCCCapabilities().supports(m.channel,m.controller);break;}
                            case 11: supported=plugin->supportsMidiParameter(std::uint32_t(event.id));break;
                            case 12: {MidiProgramMessage m;MidiProgramMessage::unpack(event.id,m);supported=plugin->midiProgramCapabilities().supports(m.channel,m.program);break;}
                            case 13: supported=plugin->midiSysExTransportSupported();break;
                            case 14:
                                supported=plugin->supportsMpeMasterPitch() &&
                                    validMpeMasterPitch(event.hz,plugin->defersMpeNoteOffForPedals());
                                break;
                            case 15: case 16: supported=plugin->supportsMpeMasterExpression(event.type==16);break;
                        }
                    }
                    // A controller may replace its parameter, expression or CC
                    // mappings between packet preflight and any event offset.
                    // Keep completed sub-blocks and defer only unrendered edits.
                    // A rejected event with valid mappings is still an error.
                    std::uint32_t cursor=0,index=0;
                    const auto acceptEvent=[&](bool accepted,const char *failure){
                        if(accepted)return true;
                        if(!restartPending && !observeRestart() && !plugin->restartInvalidatedEvents())
                            throw std::runtime_error(failure);
                        stoppedMetadataNeedsPublication=false;
                        restartPending=true;
                        muteForRestart(cursor);
                        return false;
                    };
                    observeRestart();
                    if(!acceptEvent(supported && !restartPending,"Worker event unsupported by current plugin capabilities"))return;
                    plugin->publishUiEventClock(wire.clockFrame,wire.clockFrames,wire.clockRate,wire.clockStamp);
                    plugin->setParameterTouchGuard(wire.touchGuard);
                    while(cursor<wire.frames){
                        while(index<wire.eventCount && wire.events[index].offset==cursor){
                            const auto &event=wire.events[index++];
#ifndef CW_VST2_X86_WORKER
                            if((event.type==5 || event.type==8) && event.velocity==worker::resetBeforeParameter)
                                resetStoppedClapInsert(*plugin);
#endif
                            if(event.type==1 || event.type==10){
                                if(stoppedRelease!=StoppedRelease::Native)transportSound.play();
                                const bool accepted=event.type==1 ? plugin->noteOn(event.id,event.hz,event.velocity) :
                                    event.serial==worker::fixedPitchSource ?
                                    plugin->noteOnFixedPitch(event.id,event.hz,event.velocity,{UINT64_MAX,0}) :
                                    plugin->noteOnMidiChannel(event.id,event.hz,event.velocity,unsigned(event.serial));
                                // A live pool rejection is reported in pitchStats and must not
                                // silence unrelated voices. Incomplete exports always fail.
                                if(!acceptEvent(accepted || (pitched && !wire.offlineMode),"Worker note rejected"))return;
                                if(pitched)wire.pitchVoices.through=event.id;
                            }
                            else if(event.type==worker::restoreHostGateEvent){
                                const bool restored=plugin->restoreMidiNoteState(event.id,event.hz!=0,event.velocity!=0);
                                require(restored || !wire.offlineMode,"Worker could not restore a host pitch gate");
                            }
                            else if(event.type==2)plugin->noteOff(event.id);
                            else if(event.type==3)plugin->setPitch(event.id,event.hz);
                            else if(event.type==worker::notePanEvent){
                                if(plugin->supportsNotePan())plugin->setNotePan(event.id,2.*event.hz-1.);
                            }
                            else if(event.type==15 || event.type==16){
                                if(!acceptEvent(plugin->setMpeMasterExpression(event.hz,event.type==16),"Worker MPE manager expression rejected"))return;
                            }
                            else if(event.type==14){
                                if(!acceptEvent(plugin->setMpeMasterPitch(event.hz),"Worker MPE master pitch rejected"))return;
                            }
                            else if(event.type==4){
                                if(event.serial==worker::stoppedTransportPanic){
                                    if(stoppedRelease!=StoppedRelease::Native && transportSound.stopIfPlaying()){
                                        // Only Pianoteq 9 needs a processing restart in addition to gating.
                                        if(stoppedRelease==StoppedRelease::ResetAndDiscard)plugin->stopProcessing();
                                    }
                                    silencePluginAfterTransportStop(*plugin);
                                }
                                else plugin->silence();
                            }
                            else if(event.type==6 || event.type==7){
                                const bool accepted=event.type==6?plugin->setPressure(event.id,event.hz)
                                                                 :plugin->setBrightness(event.id,event.hz);
                                if(!acceptEvent(accepted,event.type==6?"Worker pressure rejected":"Worker brightness rejected"))return;
                            }
                            else if(event.type==13){
                                std::array<MidiSysExView,maxMidiSysExBatchMessages> batch{};std::size_t count=1;batch[0]=sysExView(wire,event);
                                while(index<wire.eventCount && wire.events[index].offset==cursor && wire.events[index].type==13){require(count<batch.size(),"Worker SysEx batch overflow");batch[count++]=sysExView(wire,wire.events[index++]);}
                                if(!acceptEvent(plugin->sendMidiSysExBatch({batch.data(),count}),"Worker SysEx batch rejected"))return;
                            }
                            else if(event.type==11){
                                std::array<MidiParameterValue,maxMidiCCBatch> batch{};std::size_t count=1;batch[0]={std::uint32_t(event.id),event.hz};
                                while(index<wire.eventCount && wire.events[index].offset==cursor && wire.events[index].type==11){const auto &next=wire.events[index++];batch[count++]={std::uint32_t(next.id),next.hz};}
                                if(!acceptEvent(plugin->sendMidiParameterBatch({batch.data(),count}),"Worker normalized MIDI batch rejected"))return;
                            }
                            else if(event.type==12){
                                std::array<MidiProgramMessage,maxMidiCCBatch> batch{};std::size_t count=1;
                                require(MidiProgramMessage::unpack(event.id,batch[0]),"Invalid worker Program Change");
                                while(index<wire.eventCount && wire.events[index].offset==cursor && wire.events[index].type==12){
                                    require(count<batch.size() && MidiProgramMessage::unpack(wire.events[index++].id,batch[count]),"Invalid worker Program Change batch");++count;
                                }
                                if(!acceptEvent(plugin->sendMidiProgramBatch({batch.data(),count}),"Worker Program Change batch rejected"))return;
                            }
                            else if(event.type==9){
                                std::array<MidiCCMessage,maxMidiCCBatch> batch{};
                                const auto count=std::size_t(event.serial);
                                require(MidiCCMessage::unpack(event.id,batch[0]),"Invalid worker CC");
                                for(std::size_t i=1;i<count;++i)
                                    require(MidiCCMessage::unpack(wire.events[index++].id,batch[i]),"Invalid worker CC batch");
                                if(!acceptEvent(plugin->sendMidiCCBatch({batch.data(),count}),"Worker CC batch rejected"))return;
                            }
                            else {
                                const auto id=static_cast<std::uint32_t>(event.id);
                                if(plugin->isAutomationMirror(id))continue;
                                if(event.type!=8){
                                    if(plugin->automationReadHeld(id,wire.touchGuard))continue;
                                    // A VST editor may already own this control in the next
                                    // take. Do not acknowledge an older, suppressed curve.
                                    const auto editor=std::atomic_ref(wire.editorReadGuard).load(std::memory_order_acquire);
                                    if(editor!=wire.touchGuard && isLatchGuard(editor) && plugin->parameterLatched(id,editor))continue;
                                }
                                const bool accepted=event.type==8?plugin->setManualAutomationParameter(id,event.hz):
                                                                  plugin->setAutomationParameter(id,event.hz);
                                if(!acceptEvent(accepted,"Worker automation rejected"))return;
                                wire.parameterApplied[(index-1)/64]|=std::uint64_t(1)<<((index-1)%64);
                            }
                        }
                        const auto end=index<wire.eventCount?wire.events[index].offset:wire.frames;
                        const auto segmentBeat=wire.beat+(wire.bpm*cursor+.5*wire.tempoIncrement*double(cursor)*cursor)/(60*wire.rate);
                        plugin->setTransport(wire.bpm+wire.tempoIncrement*cursor,segmentBeat,int(wire.numerator),int(wire.denominator),wire.playing!=0,wire.looping!=0,wire.loopBegin,wire.loopEnd);
                        plugin->setTempoIncrement(wire.tempoIncrement);
                        plugin->setEventProjectFrame(wire.projectFrame+cursor);
                        const auto sample=worker::transportSampleAt(wire.transportSample,cursor);
                        plugin->setTransportSamplePosition(sample==worker::unsetTransportSample?std::nullopt:std::optional(sample));
                        for(std::size_t input=0;input<wire.inputBusCount;++input){const auto *source=input?wire.auxiliaryInputs[input-1].data():wire.input.data();require(plugin->setAudioInputBus(input,source+cursor*2),"Worker input bus rejected");}
                        plugin->render(wire.output.data()+cursor*2,int(end-cursor));
                        require(!plugin->takeProcessingError(),"Worker plugin processing failed");
                        const bool requestedRestart=observeRestart();
                        if(requestedRestart && !plugin->completedAudioBeforeRestart()){
                            restartPending=true;muteForRestart(cursor);return;
                        }
                        for(std::uint32_t bus=0;bus<wire.busCount;++bus){auto *out=wire.busAudio[bus].data()+cursor*2;require(plugin->copyOutputBus(bus,out,int(end-cursor)),"Worker output bus copy failed");for(std::uint32_t i=0;i<(end-cursor)*2;++i)require(std::isfinite(out[i]),"Worker nonfinite bus audio");}

                        // Mute stale releases until a new sequencer, MIDI or editor note.
                        // Keep rendering all buses so the editor and DSP remain live.
                        if(stoppedRelease!=StoppedRelease::Native && transportSound.stopped()){
                            std::fill(wire.output.data()+cursor*2,wire.output.data()+end*2,0.f);
                            for(std::uint32_t bus=0;bus<wire.busCount;++bus)
                                std::fill(wire.busAudio[bus].data()+cursor*2,wire.busAudio[bus].data()+end*2,0.f);
                        }
                        cursor=end;
                        wire.renderedFrames=cursor;
                        if(requestedRestart){
                            for(std::size_t i=0;i<cursor*2;++i)require(std::isfinite(wire.output[i]),"Worker nonfinite audio");
                            restartPending=true;muteForRestart(cursor);return;
                        }
                    }
                    for(auto id:parameterIds){
                        if(!plugin->parameterGestureActive(id))continue;
                        require(wire.gestureCount<wire.gestures.size(),"Worker gesture snapshot exceeds capacity");
                        wire.gestures[wire.gestureCount++]=id;
                    }
                    wire.gestureSnapshot=1;
                    wire.activeNotes=static_cast<std::uint32_t>(plugin->logicalVoices());
                    if(pitched){
                        wire.pitchStats=hostPitchStats(*plugin);
                        collectHostPitchVoices(*plugin,wire.pitchVoices);
                    }
                    require(!plugin->takeProcessingError(),"Worker plugin processing failed");
                    for(std::size_t i=0;i<wire.frames*2;++i)require(std::isfinite(wire.output[i]),"Worker nonfinite audio");
    };
    std::atomic<std::uint32_t> audioScheduling{0};
    // Audio RPCs bypass the normal-priority GUI message loop. One parent RPC is
    // in flight; control requests are externally quiescent and still run on GUI.
    std::thread audio([&]{
        std::optional<RealtimeScheduling> scheduling(std::in_place);
        audioScheduling.store(scheduling->flags(),std::memory_order_release);
        audioScheduling.notify_one();
        HANDLE signals[]{audioRequest.value,directAudio.value};
        for(;;){
            const auto event=WaitForMultipleObjects(directAudio.value?2:1,signals,FALSE,INFINITE);
            if(event!=WAIT_OBJECT_0 && event!=WAIT_OBJECT_0+1)break;
            MemoryBarrier();if(finish.load())break;
            InterlockedExchange(reinterpret_cast<volatile LONG *>(&wire.processingPhase),1);
            if(event==WAIT_OBJECT_0){
                // The render-mode control stops processing on this thread
                // before switching the SDK. Offline renders must not share
                // the device's MMCSS priority. Rejoin on the same thread
                // before returning to playback, outside the render callback.
                if(wire.command==19){
                    if(wire.offlineMode)scheduling.reset();
                    else if(!scheduling)scheduling.emplace();
                }
                try{job();}catch(...){failure=std::current_exception();}
                InterlockedExchange(reinterpret_cast<volatile LONG *>(&wire.processingPhase),2);MemoryBarrier();SetEvent(audioDone.value);
            }else{
                auto renderReply=[&]{
                    resetReply();
                    try{renderPacket();}
                    catch(const std::exception &e){failReply(e.what());}
                    catch(...){failReply("Unknown worker render error");}
                    finishReply(true);
                };
                wire.replayBlocks=1;
                if(wire.command!=2 || wire.pairedReplay>1 ||
                   (wire.pairedReplay && (wire.frames!=256 || wire.eventCount || wire.touchGuard ||
                    wire.tempoIncrement!=0 || !std::isfinite(wire.replayNextBeat) ||
                    wire.projectFrame>INT64_MAX-512 || wire.transportSample>INT64_MAX-512))){
                    resetReply();
                    wire.status=2;
                }else{
                    renderReply();
                    if(wire.pairedReplay && wire.status==1 && wire.renderedFrames==wire.frames &&
                       !wire.restartRequested && !wire.editCount && !wire.editOverflow &&
                       !wire.stateDirty && wire.gestureSnapshot && !wire.gestureCount && !wire.tailChanged &&
                       wire.busCount<=wire.replayFirstBuses.size()){
                        wire.replayFirstOutput=wire.output;
                        std::copy_n(wire.busAudio.begin(),wire.busCount,wire.replayFirstBuses.begin());
                        wire.projectFrame+=wire.frames;
                        wire.transportSample=worker::transportSampleAt(wire.transportSample,wire.frames);
                        wire.beat=wire.replayNextBeat;
                        renderReply();
                        wire.replayBlocks=2;
                    }
                }
                InterlockedExchange(reinterpret_cast<volatile LONG *>(&wire.processingPhase),2);MemoryBarrier();SetEvent(response.value);
            }
        }
    });
    struct Join {std::thread &thread;std::atomic<bool> &finish;HANDLE signal;~Join(){finish=true;SetEvent(signal);thread.join();}} join{audio,finish,audioRequest.value};
    auto process=[&](std::function<void()> task){job=std::move(task);failure=nullptr;MemoryBarrier();SetEvent(audioRequest.value);require(WaitForSingleObject(audioDone.value,INFINITE)==WAIT_OBJECT_0,"Worker audio wait failed");MemoryBarrier();if(failure)std::rethrow_exception(failure);};
    auto stop=[&]{if(plugin)process([&]{plugin->stopProcessing();});};
    const auto dispatchOwnerMessages=[&] {
        MSG message{};
        for(unsigned count=0;count<64 && PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++count){
            if(message.message==WM_QUIT){
                PostQuitMessage(static_cast<int>(message.wParam));
                return false;
            }
            // The plugin's on-screen keyboard bypasses host MIDI entirely.
            if(stoppedRelease!=StoppedRelease::Native && message.hwnd && (message.message==WM_LBUTTONDOWN ||
               message.message==WM_LBUTTONDBLCLK || message.message==WM_KEYDOWN))
                transportSound.play();
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return true;
    };
    auto beginStateRestore=[&]{
        require(wire.initialState<=1 && (!wire.initialState || (!rendered && !initialStateUsed)),"Initial layout restore requires unpublished instance");
        initialStateRestore=wire.initialState!=0;
        if(initialStateRestore)initialStateUsed=true;
        stoppedMetadataNeedsPublication=false;
        deferredRestartReported=false;
        stop();
    };
    static_assert(std::atomic_ref<EditorOpenState>::is_always_lock_free);
    std::atomic_ref editorState(wire.editorOpenState);
    bool editorWasOpened=false;
    const auto closeAsyncEditor=[&]() noexcept {if(plugin)try{plugin->hideEditor();}catch(...){} };
    const auto openEditor=[&](std::uint64_t owner){
        wire.editorOpenError.front()=0;
        if(!plugin || uploading || stateFault){
            recordEditorOpenError(wire.editorOpenError,"The plugin instance is not ready to open its editor.");
            return false;
        }
        if(!setExternalEditorWindowOwner(reinterpret_cast<HWND>(std::uintptr_t(owner)),parentProcess)){
            recordEditorOpenError(wire.editorOpenError,"Invalid worker editor owner.");
            return false;
        }
        syncEditorAppearance();
        const bool opened=plugin->showEditor();
        editorWasOpened|=opened;
        recordEditorOpenError(wire.editorOpenError,plugin->editorOpenError());
        return opened;
    };
    const auto serviceEditorRequest=[&]{
        auto expected=EditorOpenState::Requested;
        if(!editorState.compare_exchange_strong(expected,EditorOpenState::Opening,std::memory_order_acq_rel)){
            if(expected==EditorOpenState::CloseRequested){
                closeAsyncEditor();
                editorState.store(EditorOpenState::Idle,std::memory_order_release);
            }
            return;
        }
        bool opened=false;
        try{opened=openEditor(wire.asyncEditorOwner);}
        catch(const std::exception &error){recordEditorOpenError(wire.editorOpenError,error.what());closeAsyncEditor();}
        catch(...){recordEditorOpenError(wire.editorOpenError,"The plugin editor raised an unknown error.");closeAsyncEditor();}
        expected=EditorOpenState::Opening;
        if(!editorState.compare_exchange_strong(expected,opened?EditorOpenState::Opened:EditorOpenState::Failed,
                                               std::memory_order_acq_rel)){
            if(opened)closeAsyncEditor();
            editorState.store(EditorOpenState::Idle,std::memory_order_release);
        }
    };
    HANDLE waits[]{parent.value,request.value,editorRequest.value};
    const DWORD waitCount=editorRequest.value?3:2; // Older probe clients only need the main request pair.
    for(;;){
        // A spare has no plugin editor or parameter feedback to poll.
        const auto event=MsgWaitForMultipleObjectsEx(waitCount,waits,plugin?16:INFINITE,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if(event==WAIT_OBJECT_0){stop();return 0;}
        if(waitCount==3 && event==WAIT_OBJECT_0+2){serviceEditorRequest();continue;}
        if(event==WAIT_OBJECT_0+waitCount || event==WAIT_TIMEOUT){
            if(!dispatchOwnerMessages()){stop();return 0;}
            tickPlugin();
            // The user may be editing a stopped instrument for minutes without
            // sending a render/control packet. Forward just the dirty bit now.
            // Leave all timestamped edits for the normal reply path.
            // A preset dialog may already have closed in dispatchOwnerMessages.
            if(editorWasOpened && plugin && plugin->takeStateDirty())
                std::atomic_ref(wire.editorStateDirty).store(1,std::memory_order_release);
            continue;
        }
        require(event==WAIT_OBJECT_0+1,"Worker request wait failed");MemoryBarrier();
        resetReply();
        try{
            // Controls run only after the parent drains audio. Synchronize controller
            // feedback here; an immediate parameter read/save cannot rely on the
            // next 16-ms GUI tick after the direct audio response.
            // Only continuation reads need the previous snapshot. Ordinary
            // commands also retire a snapshot whose caller abandoned the read.
            if(wire.command!=8 && !savedState.empty())std::string{}.swap(savedState);
            if(wire.command!=2)tickPlugin();
            if(wire.command==standbyReadyCommand){
                require(!plugin,"Worker standby is already prepared");
            }else if(wire.command==1){
                require(!plugin,"Worker already prepared");
                require(setExternalEditorWindowOwner(reinterpret_cast<HWND>(std::uintptr_t(wire.editorOwner)),parentProcess),"Invalid worker editor owner");
                restartPending=false;restartReported=false;deferredRestartReported=false;stoppedMetadataNeedsPublication=false;rendered=false;initialStateUsed=false;
                require(wire.path.back()==0 && std::isfinite(wire.rate) && wire.rate>=8000 && wire.rate<=384000,"Invalid worker configuration");
                require(wire.initialState<=1,"Invalid worker startup state mode");
                std::string initial;
                if(wire.initialState){
                    require(wire.stateBytes>0 && wire.stateBytes<=wire.stateChunk.size(),"Invalid worker startup state size");
                    initial.assign(wire.stateChunk.data(),wire.stateBytes);
                    initialStateUsed=true;
                }
                const auto pluginPath=pathFromUtf8(wire.path.data());
                legacyVst2=pluginFileKind(pluginPath)=="vst2";
                transportSound.reset();
                using Clock=std::chrono::steady_clock;
                const auto startPlugin=Clock::now();
                plugin=makePlugin(pluginPath,wire.rate,int(wire.index),initial);
                plugin->bindEditorReadGuard(&wire.editorReadGuard);
                loadedPath=pluginPath;
                loadedRate=wire.rate;
                loadedIndex=int(wire.index);
                pitched=hasHostPitch(initial);
                wire.pitchStats=hostPitchStats(*plugin);
                const auto pluginReady=Clock::now();
                stoppedRelease=StoppedRelease::Native;
                if(legacyVst2)stoppedRelease=vst2StoppedRelease(*plugin);
#ifndef CW_VST2_X86_WORKER
                else if(pluginFileKind(pluginPath)=="vst3")stoppedRelease=vst3StoppedRelease(*plugin);
#endif
                // Retain the existing fallback for older builds without class metadata.
                if(_wcsicmp(pluginPath.stem().c_str(),L"Pianoteq 9")==0)
                    stoppedRelease=StoppedRelease::ResetAndDiscard;
                if(wire.initialState)wire.initialState=2;
                publishMidiParameters();wire.midiNoteChannels=plugin->midiNoteChannelMask();wire.midiCC=plugin->midiCCCapabilities();wire.expressionMask=expressionFlags(*plugin);wire.latency=plugin->latencyFrames();const auto tail=plugin->tailFrames();wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);
                auto buses=plugin->outputBusInfo();if(buses.empty() && plugin->outputBusCount()==1)buses.push_back({0,"Main",2,true,false});
                const auto inputs=plugin->inputBusInfo();
                require(buses.size()==plugin->outputBusCount() && inputs.size()==plugin->inputBusCount() && writeWorkerLayouts(wire,inputs,buses),"Worker I/O capacity or metadata mismatch");
                publishAudioConfigurations();
                // The audio thread registers independently while the control
                // owner loads the plugin. Only the startup reply needs both.
                audioScheduling.wait(0,std::memory_order_acquire);
                wire.audioScheduling=audioScheduling.load(std::memory_order_acquire);
                wire.directAudio=directAudio.value?1u:0u;
                auto extension=pluginPath.extension().wstring();
                std::transform(extension.begin(),extension.end(),extension.begin(),[](wchar_t ch){return wchar_t(std::towlower(ch));});
                if(extension==L".vst3"){
                    tickPlugin();
                    publishParameters();
                }
                wire.startupPluginNs=std::chrono::duration_cast<std::chrono::nanoseconds>(pluginReady-startPlugin).count();
                wire.startupSetupNs=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-pluginReady).count();

            }else if(wire.command==2){
                // Offline VST3 and raw protocol probes wait for the owner
                // to settle the controller before collecting the reply.
                wire.replayBlocks=1;
                process(renderPacket);tickPlugin();
            }else if(wire.command==5){
                require(bool(plugin),"Worker not prepared");
                publishParameters();
            }else if(wire.command==6){
                require(!uploading,"Worker state upload in progress");
                require(bool(plugin),"Worker not prepared");
                require(std::isfinite(wire.parameterValue) && wire.parameterValue>=0 && wire.parameterValue<=1,"Invalid worker parameter value");
                const auto parameters=plugin->parameters();
                const auto before=std::ranges::find(parameters,wire.parameterId,&PluginParameter::id);
                require(before!=parameters.end(),"Unknown worker parameter ID");
                const auto requested=wire.parameterValue;
                const auto accepted=plugin->applyProjectParameter(wire.parameterId,requested);
                require(accepted.has_value(),"Worker plugin rejected parameter edit");
                wire.parameterValue=*accepted;
                if(legacyVst2 && std::abs(*accepted-before->value)<1e-6 &&
                   std::abs(requested-before->value)>1e-5){
                    // Some legacy editors commit setParameter on their Windows
                    // owner queue. Give delayed timer messages time to arrive.
                    const auto deadline=GetTickCount64()+50;
                    for(;;){
                        require(dispatchOwnerMessages(),"Worker editor owner exited");
                        const auto updated=plugin->parameters();
                        const auto applied=std::ranges::find(updated,wire.parameterId,&PluginParameter::id);
                        require(applied!=updated.end(),"Worker parameter disappeared after edit");
                        wire.parameterValue=applied->value;
                        const auto now=GetTickCount64();
                        if(std::abs(applied->value-before->value)>=1e-6 || now>=deadline)break;
                        if(MsgWaitForMultipleObjectsEx(0,nullptr,DWORD(deadline-now),QS_ALLINPUT,
                                                       MWMO_INPUTAVAILABLE)==WAIT_FAILED)break;
                    }
                }
                displaySamples.clear();displaySampleAt=0;
            }else if(wire.command==7){
                require(plugin && !uploading && !stateFault && wire.restartSnapshot<=worker::activatedLatencySnapshot,"Worker state capture unavailable");stop();
                if(legacyVst2)require(dispatchOwnerMessages(),"Worker editor owner exited");
                auto snapshot=wire.restartSnapshot?capturePluginRestartState(*plugin,wire.restartSnapshot==worker::activatedLatencySnapshot):capturePluginState(*plugin);
                wire.announcedRestartLatency=wire.restartSnapshot?plugin->announcedRestartLatency().value_or(UINT32_MAX):UINT32_MAX;
                require(!snapshot.empty() && snapshot.size()<=128u*1024*1024,"Invalid worker state response size");
                savedState=std::move(snapshot);
                wire.stateBytes=static_cast<std::uint32_t>(savedState.size());
                wire.stateOffset=0;
                wire.chunkBytes=std::min(wire.stateBytes,static_cast<std::uint32_t>(wire.stateChunk.size()));
                std::memcpy(wire.stateChunk.data(),savedState.data(),wire.chunkBytes);
            }else if(wire.command==8){
                require(!savedState.empty(),"Worker state snapshot unavailable");
                require(wire.chunkBytes>0 && wire.chunkBytes<=wire.stateChunk.size() && wire.stateOffset<=savedState.size() && wire.chunkBytes<=savedState.size()-wire.stateOffset,"Invalid worker state read range");
                std::memcpy(wire.stateChunk.data(),savedState.data()+wire.stateOffset,wire.chunkBytes);
                if(wire.chunkBytes==savedState.size()-wire.stateOffset)std::string{}.swap(savedState);
            }else if(wire.command==9){
                require(plugin && !uploading && wire.stateBytes>0 && wire.stateBytes<=128u*1024*1024,"Invalid worker state upload size");
                beginStateRestore();
                pendingState.clear();pendingState.reserve(wire.stateBytes);expectedStateBytes=wire.stateBytes;uploading=true;
            }else if(wire.command==10){
                require(uploading && wire.stateOffset==pendingState.size() && wire.chunkBytes>0 && wire.chunkBytes<=wire.stateChunk.size() && wire.chunkBytes<=expectedStateBytes-pendingState.size(),"Invalid worker state upload range");
                pendingState.append(wire.stateChunk.data(),wire.chunkBytes);
            }else if(wire.command==11 || wire.command==worker::restoreInlineState){
                if(wire.command==worker::restoreInlineState){
                    require(plugin && !uploading && wire.stateBytes>0 && wire.stateBytes<=wire.stateChunk.size(),"Invalid inline worker state");
                    beginStateRestore();
                    pendingState.assign(wire.stateChunk.data(),wire.stateBytes);
                    // The streamed path services owner callbacks between stop and commit.
                    tickPlugin();
                }else require(plugin && uploading && pendingState.size()==expectedStateBytes,"Worker state upload incomplete");
                // The temporary owns the completed upload so even a failed
                // SDK restore releases that storage before the next command.
                const auto restoreState=std::exchange(pendingState,std::string{});
                try{
                    // CLAP and large snapshots arrive in chunks after the SDK
                    // is opened. Build the same graph as an inline snapshot,
                    // on the stopped worker owner, never on the audio thread.
                    if(pitched || hasHostPitch(restoreState)){
                        auto next=makePlugin(loadedPath,loadedRate,loadedIndex,restoreState);
                        next->bindEditorReadGuard(&wire.editorReadGuard);
                        if(wire.offlineMode)next->setOfflineRender(true);
                        plugin=std::move(next);
                        pitched=hasHostPitch(restoreState);
                        wire.pitchStats=hostPitchStats(*plugin);
                    }else restorePluginState(*plugin,restoreState);
                    auto buses=plugin->outputBusInfo();if(buses.empty() && plugin->outputBusCount()==1)buses.push_back({0,"Main",2,true,false});
                    const auto inputs=plugin->inputBusInfo();
                    if(initialStateRestore)require(buses.size()==plugin->outputBusCount() && inputs.size()==plugin->inputBusCount() && writeWorkerLayouts(wire,inputs,buses),"Invalid initial restored I/O layout");
                    else{require(plugin->outputBusCount()==wire.busCount && matchesWorkerOutputLayout(wire,buses),"Worker restored output layout changed");require(plugin->inputBusCount()==wire.inputBusCount && matchesWorkerInputLayout(wire,inputs),"Worker restored input layout changed");}
                    publishMidiParameters();wire.midiNoteChannels=plugin->midiNoteChannelMask();wire.midiCC=plugin->midiCCCapabilities();wire.expressionMask=expressionFlags(*plugin);wire.latency=plugin->latencyFrames();const auto tail=plugin->tailFrames();wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);}catch(...){stateFault=true;throw;}
                publishAudioConfigurations();
                ++wire.portNameEpoch;
                portNamesPending=!initialStateRestore;
                uploading=false;expectedStateBytes=0;stateFault=false;
            }else if(wire.command==12){std::string{}.swap(pendingState);uploading=false;expectedStateBytes=0;}
            else if(wire.command==17){require(bool(plugin) && !uploading && !stateFault,"Worker editor unavailable");
                auto expected=EditorOpenState::CloseRequested;
                editorState.compare_exchange_strong(expected,EditorOpenState::Idle,std::memory_order_acq_rel);
                wire.editorOpened=openEditor(wire.editorOwner);}
            else if(wire.command==19){require(bool(plugin) && !uploading && !stateFault && wire.offlineMode<=1,"Worker render mode unavailable");stop();if(wire.offlineMode)plugin->hideEditor();plugin->setOfflineRender(wire.offlineMode!=0);auto buses=plugin->outputBusInfo();if(buses.empty() && plugin->outputBusCount()==1)buses.push_back({0,"Main",2,true,false});require(plugin->outputBusCount()==wire.busCount && matchesWorkerOutputLayout(wire,buses),"Worker offline output layout changed");require(plugin->inputBusCount()==wire.inputBusCount && matchesWorkerInputLayout(wire,plugin->inputBusInfo()),"Worker offline input layout changed");publishMidiParameters();wire.midiNoteChannels=plugin->midiNoteChannelMask();wire.midiCC=plugin->midiCCCapabilities();wire.expressionMask=expressionFlags(*plugin);wire.latency=plugin->latencyFrames();const auto tail=plugin->tailFrames();wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);}
            else if(wire.command==20){require(bool(plugin) && !uploading && !stateFault,"Worker MIDI preparation unavailable");stop();plugin->setMidiControlPreparation(true);plugin->setMidiControlPreparation(false);publishMidiParameters();}
            else if(wire.command==21 || wire.command==worker::refreshStoppedKeepingPorts){
                const bool keepPorts=wire.command==worker::refreshStoppedKeepingPorts;
                require(plugin && !uploading && !stateFault,"Worker stopped metadata refresh unavailable");stop();
                try{
                    if(stoppedMetadataNeedsPublication && plugin->takeRestartRequest()){
                        stoppedMetadataNeedsPublication=false;
                        restartReported=false;
                    }
                    if(!plugin->logicalVoices() &&
                       (stoppedMetadataNeedsPublication?!keepPorts:plugin->refreshStoppedMetadata(keepPorts))){
                        // If the plugin rescan succeeded, retry only the
                        // failed publication unless it requests another rescan.
                        stoppedMetadataNeedsPublication=true;
                        restartPending=true;
                        tickPlugin();
                        const auto outputs=plugin->outputBusInfo();const auto inputs=plugin->inputBusInfo();
                        require(matchesWorkerOutputLayout(wire,outputs) && matchesWorkerInputLayout(wire,inputs),"Worker stopped refresh changed bus layout");
                        publishMidiParameters();wire.midiCC=plugin->midiCCCapabilities();wire.midiNoteChannels=plugin->midiNoteChannelMask();
                        wire.expressionMask=expressionFlags(*plugin);
                        wire.latency=plugin->latencyFrames();const auto tail=plugin->tailFrames();wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);
                        publishParameters();
                        restartPending=plugin->takeRestartRequest();
                        restartReported=false;
                        deferredRestartReported=false;
                        stoppedMetadataNeedsPublication=false;
                        wire.metadataRefreshed=!restartPending;
                    }
                }catch(...){
                    restartPending=true;
                    throw;
                }
            }
            else if(wire.command==22){require(plugin && !uploading && !stateFault && wire.parameterId<32,"Worker MIDI source unavailable");stop();require(plugin->configureProjectMidiSource(wire.parameterId&15,(wire.parameterId&16)!=0),"Worker rejected project MIDI source binding");}
            else if(wire.command==23){const auto config=MpeOutputConfig::unpack(wire.parameterId);require(plugin && !uploading && !stateFault && !restartPending && config.has_value(),"Worker MPE configuration unavailable");stop();require(plugin->configureMpeOutput(*config),"Worker rejected MPE output configuration");publishMidiParameters();
                wire.midiNoteChannels=plugin->midiNoteChannelMask();wire.midiCC=plugin->midiCCCapabilities();
                wire.expressionMask=expressionFlags(*plugin);
            }
            else if(wire.command==worker::preparePitchOffline){
                require(plugin && pitched && !uploading && !stateFault && !restartPending &&
                        wire.pitchReserve<=HostPitchConfig::maxOfflineVoices,"Worker pitch reserve unavailable");
                stop();
                prepareHostPitchOffline(*plugin,wire.pitchReserve);
            }
            else if(wire.command==worker::preparePedalPitchReserve){
                require(plugin && !uploading && !stateFault && !restartPending,"Worker pitch reserve unavailable");
                stop();
                plugin->preparePedalPitchReserve();
            }
            else if(wire.command==worker::enableDeferredClapRestart){
                require(plugin && !uploading && !stateFault && !restartPending,"Worker deferred restart policy unavailable");
#ifndef CW_VST2_X86_WORKER
                allowDeferredClapRestart(*plugin);
#endif
            }
            else if(wire.command==worker::deferEditorParameter){
                require(plugin && !uploading && !stateFault,"Worker editor parameter unavailable");
                plugin->deferEditorParameter(wire.parameterId);
            }
            else if(wire.command==worker::confirmReplayControls){
                // The owner tick above handles DSP feedback. The response
                // below publishes any resulting metadata notification.
                require(plugin && !uploading && !stateFault,"Worker replay confirmation unavailable");
            }
            else if(wire.command==18){require(bool(plugin),"Worker editor unavailable");plugin->hideEditor();wire.editorOpened=0;}
            else if(wire.command==14){require(bool(plugin),"Worker not prepared");stop();}
            else if(wire.command==3){stop();plugin.reset();std::string{}.swap(pendingState);expectedStateBytes=0;uploading=false;stateFault=false;restartPending=false;restartReported=false;deferredRestartReported=false;stoppedMetadataNeedsPublication=false;}

            else if(wire.command==4){stop();plugin.reset();wire.status=1;MemoryBarrier();SetEvent(response.value);return 0;}
            else throw std::runtime_error("Unknown worker command");
        }catch(const std::exception &e){failReply(e.what());}
        catch(...){failReply("Unknown worker command error");}
        finishReply(false);
        MemoryBarrier();SetEvent(response.value);
    }
}
#ifndef CW_VST2_X86_WORKER
void probePluginWorker(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash,bool verifyParameters,bool verifyState){
    const auto key=L"Local\\CentweaveWorker-"+pathFromUtf8(newId()).wstring();
    Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Wire),key.c_str()));require(mapping.value,"Worker probe mapping failed");
    View view{static_cast<Wire *>(MapViewOfFile(mapping.value,FILE_MAP_ALL_ACCESS,0,0,sizeof(Wire)))};require(view.value,"Worker probe map failed");
    auto &wire=*new(view.value) Wire;wire.parent=GetCurrentProcessId();
    const auto path=pathToUtf8(plugin);require(path.size()<wire.path.size(),"Plugin path too long");std::memcpy(wire.path.data(),path.c_str(),path.size()+1);
    Handle request(CreateEventW(nullptr,FALSE,FALSE,(key+L".request").c_str())),response(CreateEventW(nullptr,FALSE,FALSE,(key+L".response").c_str()));require(request.value && response.value,"Worker probe events failed");
    std::wstring command=L"\""+executable.wstring()+L"\" --plugin-worker \""+key+L"\"";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION child{};
    require(CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)!=0,"Worker launch failed");
    Handle process(child.hProcess),thread(child.hThread);
    struct Cleanup {HANDLE process;~Cleanup(){if(WaitForSingleObject(process,0)==WAIT_TIMEOUT){TerminateProcess(process,1);WaitForSingleObject(process,1000);}}} cleanup{process.value};
    auto send=[&](unsigned command){wire.command=command;MemoryBarrier();SetEvent(request.value);HANDLE waits[]{process.value,response.value};const auto result=WaitForMultipleObjects(2,waits,FALSE,5000);require(result==WAIT_OBJECT_0+1 || (command==4 && result==WAIT_OBJECT_0),"Worker exited or timed out");MemoryBarrier();require(wire.status==1,wire.error.data());};
    send(1);
    if(expectCrash){
        try{send(2);}catch(const std::exception &){
            DWORD code=0;
            if(WaitForSingleObject(process.value,0)==WAIT_OBJECT_0 && GetExitCodeProcess(process.value,&code) && code==0xc0000005u){
                std::cout<<"Plugin worker abnormal exit detected PASS; parent survived\n";return;
            }
            throw;
        }
        throw std::runtime_error("Worker crash fixture did not exit");
    }
    wire.eventCount=2;wire.events[0]={7,1,0,440,.8};wire.events[1]={8,1,0,431,.6};
    send(2);require(wire.activeNotes==2,"Worker independent note IDs lost");double peak=0;for(float sample:wire.output)peak=std::max(peak,std::abs(double(sample)));require(peak>1e-5,"Worker render silent");
    wire.eventCount=0;send(2);require(wire.activeNotes==2,"Worker notes not sustained across blocks");
    if(verifyParameters){
        send(5);require(wire.parameterCount==1 && wire.parameters[0].id==0 && std::string(wire.parameters[0].name.data())=="Gain","Worker parameter metadata lost");
        wire.parameterId=0;wire.parameterValue=0;send(6);send(2);send(2);
        double mutedPeak=0;for(float sample:wire.output)mutedPeak=std::max(mutedPeak,std::abs(double(sample)));
        require(mutedPeak<1e-8,"Worker gain parameter not applied to audio");send(5);require(wire.parameters[0].value==0,"Worker parameter readback lost");
        wire.parameterValue=.5;send(6);send(2);double restoredPeak=0;for(float sample:wire.output)restoredPeak=std::max(restoredPeak,std::abs(double(sample)));require(restoredPeak>1e-5,"Worker gain restoration silent");
        wire.parameterValue=2;bool bad=false;try{send(6);}catch(const std::exception &e){bad=std::string(e.what())=="Invalid worker parameter value";}require(bad,"Worker invalid parameter accepted");
        wire.parameterValue=.5;wire.parameterId=999;bad=false;try{send(6);}catch(const std::exception &e){bad=std::string(e.what())=="Unknown worker parameter ID";}require(bad,"Worker unknown parameter accepted");
        wire.parameterId=0;send(5);require(wire.parameters[0].value==.5,"Worker rejected parameter changed state");
    }

    wire.eventCount=2;wire.events[0]={7,3,64,466.1637615,0};wire.events[1]={8,2,128,0,0};send(2);
    require(wire.activeNotes==1,"Worker independent note off lost");
    wire.eventCount=static_cast<std::uint32_t>(wire.events.size()+1);bool rejected=false;
    try{send(2);}catch(const std::exception &e){rejected=std::string(e.what())=="Invalid worker event count";}
    require(rejected,"Worker oversized event batch accepted");
    wire.eventCount=0;wire.sysex.size=1;wire.sysex.data[0]=0xff;rejected=false;
    try{send(2);}catch(const std::exception &e){rejected=std::string(e.what())=="Invalid worker SysEx payload";}
    require(rejected,"Worker orphan SysEx payload accepted");wire.sysex.clear();
    wire.eventCount=0;wire.bpm=0;rejected=false;
    try{send(2);}catch(const std::exception &e){rejected=std::string(e.what())=="Invalid worker tempo";}
    require(rejected,"Worker invalid tempo accepted");wire.bpm=123;
    wire.eventCount=1;wire.events[0]={7,2,0,0,0};send(2);require(wire.activeNotes==0,"Worker final note off lost");
    if(verifyState){
        wire.eventCount=0;wire.parameterId=0;wire.parameterValue=.25;send(6);send(2);send(7);
        const auto total=wire.stateBytes;require(total>0 && total<=128u*1024*1024,"Worker captured state size invalid");
        std::string state(total,'\0');
        require(wire.stateOffset==0 && wire.chunkBytes==std::min<std::size_t>(total,wire.stateChunk.size()),"Worker did not return the first snapshot chunk");
        const std::string inlineState(wire.stateChunk.data(),wire.chunkBytes);
        wire.stateOffset=total;wire.chunkBytes=1;bool bad=false;try{send(8);}catch(const std::exception &e){bad=std::string(e.what())=="Invalid worker state read range";}require(bad,"Worker state read overrun accepted");
        for(std::uint32_t offset=0;offset<total;){wire.stateOffset=offset;wire.chunkBytes=std::min<std::uint32_t>(17,total-offset);send(8);std::memcpy(state.data()+offset,wire.stateChunk.data(),wire.chunkBytes);offset+=wire.chunkBytes;}
        require(state.compare(0,inlineState.size(),inlineState)==0,"Inline state differs from chunked state");
        wire.stateOffset=0;wire.chunkBytes=1;bad=false;try{send(8);}catch(const std::exception &e){bad=std::string(e.what())=="Worker state snapshot unavailable";}require(bad,"Worker retained a completed snapshot");
        wire.parameterValue=0;send(6);send(2);send(2);send(5);require(wire.parameters[0].value==0,"Worker pre-restore value not changed");
        wire.stateBytes=total;send(9);bad=false;try{send(11);}catch(const std::exception &e){bad=std::string(e.what())=="Worker state upload incomplete";}require(bad,"Worker partial state committed");
        wire.stateOffset=1;wire.chunkBytes=1;bad=false;try{send(10);}catch(const std::exception &e){bad=std::string(e.what())=="Invalid worker state upload range";}require(bad,"Worker unordered state chunk accepted");
        for(std::uint32_t offset=0;offset<total;){wire.stateOffset=offset;wire.chunkBytes=std::min<std::uint32_t>(17,total-offset);std::memcpy(wire.stateChunk.data(),state.data()+offset,wire.chunkBytes);send(10);offset+=wire.chunkBytes;}send(11);
        send(5);require(wire.parameters[0].value==.25,"Worker saved parameter not restored");
        wire.eventCount=1;wire.events[0]={77,1,0,440,.8};send(2);double restoredPeak=0;for(float sample:wire.output)restoredPeak=std::max(restoredPeak,std::abs(double(sample)));require(restoredPeak>1e-5,"Worker restored state silent");
        wire.events[0]={77,2,0,0,0};send(2);
        wire.stateBytes=total;send(9);send(12);wire.eventCount=0;send(2);
        wire.stateBytes=1;send(9);wire.stateOffset=0;wire.chunkBytes=1;wire.stateChunk[0]='!';send(10);bad=false;try{send(11);}catch(const std::exception &){bad=true;}require(bad,"Worker corrupt state accepted");send(12);
        bad=false;try{send(2);}catch(const std::exception &e){bad=std::string(e.what())=="Worker state fault; restore valid state or reload plugin";}require(bad,"Worker rendered after failed state restore");
        wire.stateBytes=total;send(9);for(std::uint32_t offset=0;offset<total;){wire.stateOffset=offset;wire.chunkBytes=std::min<std::uint32_t>(17,total-offset);std::memcpy(wire.stateChunk.data(),state.data()+offset,wire.chunkBytes);send(10);offset+=wire.chunkBytes;}send(11);send(2);send(5);require(wire.parameters[0].value==.25,"Worker state fault recovery lost parameters");

    }
    send(3);send(4);require(WaitForSingleObject(process.value,5000)==WAIT_OBJECT_0,"Worker did not exit");DWORD code=1;GetExitCodeProcess(process.value,&code);require(code==0,"Worker exit failed");
    std::cout<<"Plugin worker IPC PASS: peak "<<peak<<", orderly stop and exit\n";
}
}

namespace cw {
void probePluginWorkerMainStall(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    PluginWorkerAudioClient client(exe,plugin);auto request=std::make_unique<worker::Wire>();request->frames=256;request->eventCount=0;
    std::array<float,512> output{};std::uint32_t voices=0;bool overlapped=false;unsigned overlappingReplies=0;double maxMs=0;
    for(unsigned block=0;block<120;++block){
        request->projectFrame=block*256;const auto start=std::chrono::steady_clock::now();require(client.submit(*request),"GUI-stall audio submission failed");
        for(;;){const auto status=client.wait(output.data(),voices,5);require(status!=PluginWorkerAudioClient::Result::Failed,"GUI-stall worker failed");if(status==PluginWorkerAudioClient::Result::Ready)break;require(std::chrono::steady_clock::now()-start<std::chrono::seconds(2),"GUI-stall audio reply timed out");}
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();maxMs=std::max(maxMs,ms);
        require(ms<150,"Audio RPC still waits for the 300-ms GUI callback");
        const auto marker=output[0];require(marker>=0 && std::isfinite(marker),"Fixture main/audio thread contracts violated");
        if(marker>.2f){overlapped=true;++overlappingReplies;}std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(overlapped && overlappingReplies>=20,"No audio replies observed during the actual GUI stall");client.stopRemoteProcessing();
    std::cout<<"Worker GUI-stall PASS: audio replies while main callback sleeps 300 ms, overlap="<<overlappingReplies<<", maxRPCms="<<maxMs<<"\n";
}
void probePluginWorkerExpressionBurst(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    PluginWorkerAudioClient client(exe,plugin);require(client.supportsPressure() && client.supportsBrightness(),"Burst fixture expression unavailable");
    auto wire=std::make_unique<worker::Wire>();wire->frames=256;
    for(std::uint64_t id=1;id<=128;++id){wire->events[wire->eventCount++]={id,1,0,440+double(id-1)*.25,.1};wire->events[wire->eventCount++]={id,6,0,.5,0};wire->events[wire->eventCount++]={id,7,0,.25,0};}
    require(client.submit(*wire),"384-event expression burst rejected");std::array<float,512> audio{};std::uint32_t voices=0;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    for(;;){const auto result=client.poll(audio.data(),voices);if(result==PluginWorkerAudioClient::Result::Ready)break;require(result!=PluginWorkerAudioClient::Result::Failed && std::chrono::steady_clock::now()<deadline,"Expression burst processing failed");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    require(voices==128 && std::any_of(audio.begin(),audio.end(),[](float x){return std::abs(x)>1e-5f;}),"Expression burst lost voices or audio");
    client.stopRemoteProcessing();std::cout<<"Remote expression burst PASS: 384 logical events, 128 active notes, finite nonzero audio\n";
}
#endif
}
