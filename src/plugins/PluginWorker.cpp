#include "plugins/WorkerOutputLayout.h"
#include "platform/windows/RealtimeScheduling.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include "plugins/PluginWorker.h"
#include "plugins/PluginWorkerProtocol.h"
#include "plugins/PluginHost.h"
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
namespace cw {
namespace {
struct Handle {HANDLE value=nullptr;~Handle(){if(value)CloseHandle(value);}Handle(const Handle &)=delete;Handle(HANDLE h):value(h){}};
using worker::Wire;
struct View {Wire *value;~View(){if(value)UnmapViewOfFile(value);}};
void require(bool okay,const char *message){if(!okay)throw std::runtime_error(message);}
}
struct PluginWorkerAudioClient::Impl {
    Handle mapping{nullptr},request{nullptr},response{nullptr},process{nullptr},directAudio{nullptr};
    View view{nullptr};bool pending=false;std::atomic<bool> failed{false};std::uint32_t frames=0,resultFrames=0,latency=0,expressionMask=0;
    std::uint32_t audioScheduling=0;
    std::optional<std::uint32_t> tail;std::vector<PluginOutputBus> buses;std::vector<std::uint32_t> automatable;
    std::uint32_t timeoutMs=5000;ULONGLONG submittedAt=0;std::atomic<Failure> reason{Failure::None};
    std::array<std::array<float,512>,16> audio{};
    PluginEditEvents edits;std::atomic<bool> dirty{false};std::array<std::uint32_t,512> gestures{};unsigned gestureCount=0;
    std::array<std::atomic<bool>,512> gestureActive{};
    std::vector<PluginParameter> cachedParameters;
    std::vector<std::pair<std::uint32_t,std::size_t>> parameterSlots;
    std::array<std::atomic<double>,512> actualValues{},requestedValues{};
    std::array<std::atomic<std::uint64_t>,512> requestedSerials{},acknowledgedSerials{};
    void acknowledge(std::uint32_t id,double value,std::uint64_t serial=0){
        const auto slot=std::lower_bound(parameterSlots.begin(),parameterSlots.end(),id,[](const auto &a,auto id){return a.first<id;});
        if(slot==parameterSlots.end() || slot->first!=id)return;const auto i=slot->second;
        actualValues[i].store(value,std::memory_order_relaxed);
        if(serial>acknowledgedSerials[i].load(std::memory_order_relaxed))acknowledgedSerials[i].store(serial,std::memory_order_release);
    }
    const std::thread::id owner=std::this_thread::get_id();
    bool receiveFeedback(){
        const auto &wire=*view.value;
        if(wire.editCount>wire.edits.size() || wire.gestureCount>wire.gestures.size() || wire.editOverflow>1 || wire.stateDirty>1 || wire.gestureSnapshot>1)return false;
        for(unsigned i=0;i<wire.editCount;++i){const auto &event=wire.edits[i];if(event.kind<PluginEditKind::Begin || event.kind>PluginEditKind::GroupEnd || event.projectFrame< -1 || event.sampleFrame< -1 || (event.kind==PluginEditKind::Value && (!std::isfinite(event.value) || event.value<0 || event.value>1)))return false;}
        if(wire.command==2){
            if(wire.eventCount>wire.events.size())return false;
            for(unsigned i=0;i<wire.events.size();++i)if(wire.parameterApplied[i/64]&(std::uint64_t(1)<<(i%64))){
                if(i>=wire.eventCount)return false;const auto &event=wire.events[i];
                if((event.type!=5 && event.type!=8) || event.id>UINT32_MAX || !std::isfinite(event.hz) || event.hz<0 || event.hz>1 || (event.type==8 && !event.serial))return false;
            }
            for(unsigned i=0;i<wire.eventCount;++i)if(wire.parameterApplied[i/64]&(std::uint64_t(1)<<(i%64)))acknowledge(std::uint32_t(wire.events[i].id),wire.events[i].hz,wire.events[i].serial);
        }
        for(unsigned i=0;i<wire.editCount;++i)if(wire.edits[i].kind==PluginEditKind::Value)acknowledge(wire.edits[i].parameter,wire.edits[i].value);
        for(unsigned i=0;i<wire.editCount;++i)edits.push(wire.edits[i]);if(wire.editOverflow)edits.markOverflow();if(wire.stateDirty)dirty.store(true,std::memory_order_release);
        if(wire.gestureSnapshot){gestureCount=wire.gestureCount;std::copy_n(wire.gestures.begin(),gestureCount,gestures.begin());
            for(const auto &[id,slot]:parameterSlots)gestureActive[slot].store(std::find(gestures.begin(),gestures.begin()+gestureCount,id)!=gestures.begin()+gestureCount,std::memory_order_release);}
        return true;
    }
    void checkControl(){require(std::this_thread::get_id()==owner,"Worker control requires owner thread");require(!pending,"Worker control requires idle audio client");require(!failed,"Worker client failed");}
    void control(unsigned command){
        checkControl();view.value->command=command;MemoryBarrier();
        if(!SetEvent(request.value)){failed=true;resultFrames=0;reason=Failure::TransportError;edits.markOverflow();gestureCount=0;throw std::runtime_error("Worker control signal failed");}
        HANDLE waits[]{process.value,response.value};const auto result=WaitForMultipleObjects(2,waits,FALSE,5000);
        if(result!=WAIT_OBJECT_0+1){failed=true;resultFrames=0;reason=result==WAIT_OBJECT_0?Failure::ProcessExit:(result==WAIT_TIMEOUT?Failure::Timeout:Failure::TransportError);edits.markOverflow();gestureCount=0;throw std::runtime_error("Worker control exited or timed out");}
        MemoryBarrier();if(!receiveFeedback()){failed=true;reason=Failure::TransportError;resultFrames=0;edits.markOverflow();throw std::runtime_error("Invalid worker feedback");}
        if(view.value->status!=1)edits.markOverflow();require(view.value->status==1,view.value->error.data());
    }
    ~Impl(){if(process.value && WaitForSingleObject(process.value,0)==WAIT_TIMEOUT){
        if(!pending && !failed && view.value){view.value->command=4;MemoryBarrier();SetEvent(request.value);}
        if(WaitForSingleObject(process.value,1000)==WAIT_TIMEOUT){TerminateProcess(process.value,1);WaitForSingleObject(process.value,1000);}
    }}
};
PluginWorkerAudioClient::PluginWorkerAudioClient(const std::filesystem::path &executable,const std::filesystem::path &plugin,double rate,int index,std::uint32_t timeoutMs):impl_(std::make_unique<Impl>()){
    auto &p=*impl_;require(timeoutMs>=10 && timeoutMs<=60000,"Invalid worker timeout");p.timeoutMs=timeoutMs;const auto key=L"Local\\CentweaveWorker-"+pathFromUtf8(newId()).wstring();
    require(index>=0 && std::isfinite(rate) && rate>=8000 && rate<=384000,"Invalid worker client configuration");
    p.mapping.value=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Wire),key.c_str());require(p.mapping.value,"Worker client mapping failed");
    p.view.value=static_cast<Wire *>(MapViewOfFile(p.mapping.value,FILE_MAP_ALL_ACCESS,0,0,sizeof(Wire)));require(p.view.value,"Worker client map failed");
    auto &wire=*new(p.view.value) Wire;wire.parent=GetCurrentProcessId();wire.rate=rate;wire.index=static_cast<std::uint32_t>(index);
    const auto path=pathToUtf8(plugin);require(path.size()<wire.path.size(),"Worker client path too long");std::memcpy(wire.path.data(),path.c_str(),path.size()+1);
    p.request.value=CreateEventW(nullptr,FALSE,FALSE,(key+L".request").c_str());p.response.value=CreateEventW(nullptr,FALSE,FALSE,(key+L".response").c_str());p.directAudio.value=CreateEventW(nullptr,FALSE,FALSE,(key+L".audio").c_str());require(p.request.value && p.response.value && p.directAudio.value,"Worker client events failed");
    std::wstring command=L"\""+executable.wstring()+L"\" --plugin-worker \""+key+L"\"";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION child{};
    require(CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)!=0,"Worker client launch failed");
    p.process.value=child.hProcess;Handle thread(child.hThread);
    wire.command=1;MemoryBarrier();SetEvent(p.request.value);HANDLE waits[]{p.process.value,p.response.value};
    require(WaitForMultipleObjects(2,waits,FALSE,5000)==WAIT_OBJECT_0+1,"Worker client prepare exited or timed out");MemoryBarrier();require(wire.status==1,wire.error.data());
    require(wire.expressionMask<=7,"Invalid worker expression metadata");p.expressionMask=wire.expressionMask;
    require(wire.audioScheduling==1 || wire.audioScheduling==3 || wire.audioScheduling==4,"Invalid worker scheduler metadata");p.audioScheduling=wire.audioScheduling;
    require(wire.directAudio==1,"Worker did not enable independent audio RPC");
    require(wire.busCount>0 && wire.busCount<=wire.buses.size(),"Invalid worker output metadata");p.latency=wire.latency;if(wire.tailKnown)p.tail=wire.tail;
    for(std::uint32_t i=0;i<wire.busCount;++i){const auto &bus=wire.buses[i];require(bus.name.back()==0 && bus.channels>0 && bus.main<=1 && bus.stableId<=1,"Invalid worker output bus");p.buses.push_back({bus.id,bus.name.data(),bus.channels,bus.main!=0,bus.stableId!=0});}
    parameters();

}
PluginWorkerAudioClient::~PluginWorkerAudioClient()=default;
bool PluginWorkerAudioClient::submit(const worker::Wire &request){
    auto &p=*impl_;if(p.pending || p.failed || request.frames<1 || request.frames>256 || request.eventCount>request.events.size())return false;
    auto &wire=*p.view.value;wire.frames=request.frames;wire.eventCount=request.eventCount;wire.events=request.events;wire.input=request.input;
    wire.bpm=request.bpm;wire.beat=request.beat;wire.tempoIncrement=request.tempoIncrement;wire.loopBegin=request.loopBegin;wire.loopEnd=request.loopEnd;wire.projectFrame=request.projectFrame;
    wire.numerator=request.numerator;wire.denominator=request.denominator;wire.playing=request.playing;wire.looping=request.looping;wire.touchGuard=request.touchGuard;
    wire.clockFrame=request.clockFrame;wire.clockStamp=request.clockStamp;wire.clockFrames=request.clockFrames;wire.clockRate=request.clockRate;wire.parameterApplied.fill(0);
    p.frames=request.frames;p.pending=true;p.submittedAt=GetTickCount64();wire.command=2;MemoryBarrier();if(!SetEvent(p.directAudio.value)){p.failed=true;p.reason=Failure::TransportError;return false;}return true;
}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::poll(float *stereo,std::uint32_t &activeNotes){
    return wait(stereo,activeNotes,0);
}
PluginWorkerAudioClient::Result PluginWorkerAudioClient::wait(float *stereo,std::uint32_t &activeNotes,std::uint32_t waitMs){
    auto &p=*impl_;auto fail=[&](Failure reason){p.failed=true;p.pending=false;p.resultFrames=0;p.reason=reason;p.edits.markOverflow();p.gestureCount=0;activeNotes=0;if(stereo)std::fill_n(stereo,p.frames*2,0.f);return Result::Failed;};
    if(p.failed)return fail(p.reason.load());if(!p.pending)return Result::Pending;
    const auto alive=WaitForSingleObject(p.process.value,0);if(alive!=WAIT_TIMEOUT)return fail(alive==WAIT_OBJECT_0?Failure::ProcessExit:Failure::TransportError);
    const auto result=WaitForSingleObject(p.response.value,std::min(waitMs,5u));if(result==WAIT_TIMEOUT){if(GetTickCount64()-p.submittedAt>=p.timeoutMs)return fail(Failure::Timeout);return Result::Pending;}
    if(result!=WAIT_OBJECT_0)return fail(Failure::TransportError);MemoryBarrier();
    const auto &wire=*p.view.value;if(wire.status!=1)return fail(Failure::PluginError);
    if(!p.receiveFeedback())return fail(Failure::TransportError);
    if(stereo)std::memcpy(stereo,wire.output.data(),p.frames*2*sizeof(float));activeNotes=wire.activeNotes;for(std::size_t i=0;i<p.buses.size();++i)std::memcpy(p.audio[i].data(),wire.busAudio[i].data(),p.frames*2*sizeof(float));p.resultFrames=p.frames;p.pending=false;return Result::Ready;
}
PluginWorkerAudioClient::Failure PluginWorkerAudioClient::failureReason() const{return impl_->reason;}
std::uint32_t PluginWorkerAudioClient::audioSchedulingFlags() const{return impl_->audioScheduling;}
std::uint32_t PluginWorkerAudioClient::workerProcessId() const{return GetProcessId(impl_->process.value);}
std::vector<PluginParameter> PluginWorkerAudioClient::parameters(){
    auto &p=*impl_;p.control(5);const auto &wire=*p.view.value;require(wire.parameterCount<=wire.parameters.size(),"Invalid worker parameter count");
    std::vector<PluginParameter> result;result.reserve(wire.parameterCount);
    std::vector<std::uint32_t> automatable;automatable.reserve(wire.parameterCount);
    for(std::uint32_t i=0;i<wire.parameterCount;++i){const auto &parameter=wire.parameters[i];require(parameter.name.back()==0 && std::isfinite(parameter.value) && parameter.value>=0 && parameter.value<=1 && parameter.automation<=1,"Invalid worker parameter response");result.push_back({parameter.id,parameter.name.data(),parameter.value});if(parameter.automation)automatable.push_back(parameter.id);}
    for(std::size_t i=0;i<result.size();++i){
        for(std::size_t j=0;j<i;++j)require(result[i].id!=result[j].id,"Duplicate worker parameter ID");
        p.actualValues[i].store(result[i].value);p.requestedValues[i].store(result[i].value);p.requestedSerials[i].store(0);p.acknowledgedSerials[i].store(0);
    }
    p.parameterSlots.clear();p.parameterSlots.reserve(result.size());for(std::size_t i=0;i<result.size();++i)p.parameterSlots.emplace_back(result[i].id,i);std::sort(p.parameterSlots.begin(),p.parameterSlots.end());
    std::sort(automatable.begin(),automatable.end());p.cachedParameters=result;p.automatable=std::move(automatable);return result;
}
std::vector<PluginParameter> PluginWorkerAudioClient::parameterSnapshot() const {
    const auto &p=*impl_;require(std::this_thread::get_id()==p.owner,"Worker snapshot requires owner thread");auto values=p.cachedParameters;
    for(std::size_t i=0;i<values.size();++i){const auto requested=p.requestedSerials[i].load(std::memory_order_acquire),ack=p.acknowledgedSerials[i].load(std::memory_order_acquire);
        values[i].value=requested>ack?p.requestedValues[i].load(std::memory_order_relaxed):p.actualValues[i].load(std::memory_order_relaxed);}
    return values;
}
bool PluginWorkerAudioClient::requestParameter(std::uint32_t id,double value,std::uint64_t serial){
    auto &p=*impl_;if(std::this_thread::get_id()!=p.owner || !serial || !std::isfinite(value) || value<0 || value>1)return false;
    for(std::size_t i=0;i<p.cachedParameters.size();++i)if(p.cachedParameters[i].id==id){p.requestedValues[i].store(value,std::memory_order_relaxed);p.requestedSerials[i].store(serial,std::memory_order_release);return true;}
    return false;
}
void PluginWorkerAudioClient::setParameter(std::uint32_t id,double value){auto &p=*impl_;p.checkControl();require(std::isfinite(value) && value>=0 && value<=1,"Invalid worker client parameter value");p.view.value->parameterId=id;p.view.value->parameterValue=value;p.control(6);}
std::string PluginWorkerAudioClient::saveProjectState(){
    auto &p=*impl_;p.control(7);auto &wire=*p.view.value;const auto bytes=wire.stateBytes;require(bytes>0 && bytes<=128u*1024*1024,"Invalid worker state response size");std::string state(bytes,'\0');
    for(std::uint32_t offset=0;offset<bytes;){wire.stateOffset=offset;wire.chunkBytes=std::min<std::uint32_t>(static_cast<std::uint32_t>(wire.stateChunk.size()),bytes-offset);p.control(8);std::memcpy(state.data()+offset,wire.stateChunk.data(),wire.chunkBytes);offset+=wire.chunkBytes;}return state;
}
void PluginWorkerAudioClient::loadProjectState(const std::string &state){
    auto &p=*impl_;p.checkControl();require(!state.empty() && state.size()<=128u*1024*1024,"Invalid worker client state size");auto &wire=*p.view.value;p.expressionMask=0;p.resultFrames=0;wire.stateBytes=static_cast<std::uint32_t>(state.size());p.control(9);
    try{for(std::uint32_t offset=0;offset<state.size();){wire.stateOffset=offset;wire.chunkBytes=std::min<std::uint32_t>(static_cast<std::uint32_t>(wire.stateChunk.size()),static_cast<std::uint32_t>(state.size()-offset));std::memcpy(wire.stateChunk.data(),state.data()+offset,wire.chunkBytes);p.control(10);offset+=wire.chunkBytes;}p.control(11);p.latency=wire.latency;p.tail=wire.tailKnown?std::optional<std::uint32_t>(wire.tail):std::nullopt;require(wire.expressionMask<=7,"Invalid restored expression metadata");p.expressionMask=wire.expressionMask;p.resultFrames=0;parameters();}
    catch(...){if(!p.failed){try{p.control(12);}catch(...){p.failed=true;}}throw;}
}
void PluginWorkerAudioClient::setOfflineRender(bool offline){auto &p=*impl_;p.checkControl();p.view.value->offlineMode=offline;p.control(19);require(p.view.value->expressionMask<=7,"Invalid offline expression metadata");p.expressionMask=p.view.value->expressionMask;p.latency=p.view.value->latency;p.tail=p.view.value->tailKnown?std::optional<std::uint32_t>(p.view.value->tail):std::nullopt;}
bool PluginWorkerAudioClient::showEditor(){impl_->control(17);require(impl_->view.value->editorOpened<=1,"Invalid editor response");return impl_->view.value->editorOpened!=0;}
void PluginWorkerAudioClient::hideEditor(){impl_->control(18);}
void PluginWorkerAudioClient::stopRemoteProcessing(){auto &p=*impl_;p.control(14);p.resultFrames=0;}
bool PluginWorkerAudioClient::popPluginEdit(PluginEditEvent &event){return impl_->edits.pop(event);}
bool PluginWorkerAudioClient::takePluginEditOverflow(){return impl_->edits.takeOverflow();}
bool PluginWorkerAudioClient::takeStateDirty(){return impl_->dirty.exchange(false);}
bool PluginWorkerAudioClient::parameterGestureActive(std::uint32_t id) const{
    const auto &p=*impl_;if(p.failed.load())return false;
    const auto found=std::lower_bound(p.parameterSlots.begin(),p.parameterSlots.end(),id,[](const auto &item,auto key){return item.first<key;});
    return found!=p.parameterSlots.end() && found->first==id && p.gestureActive[found->second].load(std::memory_order_acquire);
}
bool PluginWorkerAudioClient::supportsParameterAutomation(std::uint32_t id) const{return std::binary_search(impl_->automatable.begin(),impl_->automatable.end(),id);}
bool PluginWorkerAudioClient::supportsLivePitch() const{return !impl_->failed && (impl_->expressionMask&4)!=0;}
bool PluginWorkerAudioClient::supportsPressure() const{return !impl_->failed && (impl_->expressionMask&1)!=0;}
bool PluginWorkerAudioClient::supportsBrightness() const{return !impl_->failed && (impl_->expressionMask&2)!=0;}
std::uint32_t PluginWorkerAudioClient::latencyFrames() const{return impl_->latency;}
std::optional<std::uint32_t> PluginWorkerAudioClient::tailFrames() const{return impl_->tail;}
const std::vector<PluginOutputBus> &PluginWorkerAudioClient::outputBusInfo() const{return impl_->buses;}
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
        require(client.latencyFrames()==64 && client.tailFrames()==240000 && client.outputBusInfo().size()==16,"Async worker latency/tail/bus metadata lost");
        std::array<float,512> busAudio{},sum{};
        for(std::size_t bus=0;bus<16;++bus){const auto &info=client.outputBusInfo()[bus];require(info.id==100+bus && info.channels==2 && info.stableId && info.main==(bus==0),"Async worker output bus identity lost");require(client.copyOutputBus(bus,busAudio.data(),256),"Async worker output bus unavailable");
            for(unsigned frame=0;frame<256;++frame){const float left=bus==1?.125f:bus==2?.3f:float(bus)/100;const float right=bus==1?-.25f:bus==2?.4f:-float(bus)/50;if(bus!=0)require(std::abs(busAudio[frame*2]-left)<1e-7 && std::abs(busAudio[frame*2+1]-right)<1e-7,"Async worker independent bus audio mixed");sum[frame*2]+=busAudio[frame*2];sum[frame*2+1]+=busAudio[frame*2+1];}
        }
        for(std::size_t sample=0;sample<sum.size();++sample)require(std::abs(sum[sample]-audio[sample])<1e-6,"Async worker bus sum differs from default mix");
        require(!client.copyOutputBus(16,busAudio.data(),256) && !client.copyOutputBus(0,busAudio.data(),257),"Async worker invalid bus copy accepted");
    }
    request->events[0]={91,2,0,0,0};require(client.submit(*request),"Async worker resubmission rejected");require(await()==PluginWorkerAudioClient::Result::Ready && notes==0,"Async worker note off lost");
    if(verifyControls){
        auto parameters=client.parameters();require(parameters.size()==1 && parameters[0].id==0,"Worker client parameter list lost");
        bool wrongThreadRejected=false;std::thread wrong([&]{try{client.parameters();}catch(const std::exception &e){wrongThreadRejected=std::string(e.what())=="Worker control requires owner thread";}});wrong.join();require(wrongThreadRejected,"Worker control wrong thread accepted");
        client.setParameter(0,.25);const auto state=client.saveProjectState();require(state.starts_with("cwv-plugin-state:"),"Worker client project snapshot format lost");
        client.setParameter(0,0);request->eventCount=0;require(client.submit(*request),"Worker client parameter processing rejected");require(await()==PluginWorkerAudioClient::Result::Ready,"Worker client parameter processing failed");require(client.parameters()[0].value==0,"Worker client gain not applied");
        bool rejected=false;try{client.loadProjectState("!");}catch(const std::exception &){rejected=true;}require(rejected,"Worker client corrupt state accepted");require(!client.copyOutputBus(0,audio.data(),256),"Worker client failed restore retained cached audio");
        client.loadProjectState(state);require(client.parameters()[0].value==.25,"Worker client saved gain not restored");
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
int runPluginWorker(const std::filesystem::path &name){
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);require(SUCCEEDED(com),"Worker COM initialization failed");
    struct ComScope{~ComScope(){CoUninitialize();}} comScope;

    const auto key=name.wstring();
    Handle mapping(OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,key.c_str()));require(mapping.value,"Worker mapping unavailable");
    View view{static_cast<Wire *>(MapViewOfFile(mapping.value,FILE_MAP_ALL_ACCESS,0,0,sizeof(Wire)))};require(view.value,"Worker map failed");auto &wire=*view.value;
    require(wire.magic==0x43575731 && wire.version==worker::protocolVersion && wire.bytes==sizeof(Wire),"Worker protocol mismatch");
    Handle request(OpenEventW(SYNCHRONIZE,FALSE,(key+L".request").c_str()));
    Handle response(OpenEventW(EVENT_MODIFY_STATE,FALSE,(key+L".response").c_str()));
    Handle directAudio(OpenEventW(SYNCHRONIZE,FALSE,(key+L".audio").c_str()));
    Handle parent(OpenProcess(SYNCHRONIZE,FALSE,wire.parent));require(request.value && response.value && parent.value,"Worker events/parent unavailable");
    Handle supervisorStop(CreateEventW(nullptr,TRUE,FALSE,nullptr));require(supervisorStop.value,"Worker supervisor event failed");
    std::thread supervisor([&]{HANDLE signals[]{supervisorStop.value,parent.value};if(WaitForMultipleObjects(2,signals,FALSE,INFINITE)==WAIT_OBJECT_0+1)TerminateProcess(GetCurrentProcess(),0x43575044u);});
    struct SupervisorJoin{std::thread &thread;HANDLE stop;~SupervisorJoin(){SetEvent(stop);thread.join();}} supervisorJoin{supervisor,supervisorStop.value};
    Handle audioRequest(CreateEventW(nullptr,FALSE,FALSE,nullptr)),audioDone(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    require(audioRequest.value && audioDone.value,"Worker audio events failed");
    std::atomic<bool> finish=false;std::function<void()> job;std::exception_ptr failure;
    std::unique_ptr<IInstrument> plugin;
    std::string savedState,pendingState;std::uint32_t expectedStateBytes=0;bool uploading=false,stateFault=false;std::vector<std::uint32_t> parameterIds;
    auto resetReply=[&]{wire.status=0;wire.error.fill(0);wire.editCount=0;wire.editOverflow=0;wire.stateDirty=0;wire.gestureSnapshot=0;wire.gestureCount=0;wire.parameterApplied.fill(0);};
    auto collectFeedback=[&]{
        if(plugin){
            PluginEditEvent edit;for(unsigned i=0;i<wire.edits.size() && plugin->popPluginEdit(edit);++i)wire.edits[wire.editCount++]=edit;
            if(plugin->popPluginEdit(edit))wire.editOverflow=1;
            wire.editOverflow=wire.editOverflow || plugin->takePluginEditOverflow();wire.stateDirty=plugin->takeStateDirty();
        }
    };
    auto renderPacket=[&]{
                require(!uploading,"Worker state upload in progress");
                require(!stateFault,"Worker state fault; restore valid state or reload plugin");
                require(plugin && wire.frames>0 && wire.frames<=256,"Invalid worker render");
                require(wire.eventCount<=wire.events.size(),"Invalid worker event count");
                require(std::isfinite(wire.bpm) && wire.bpm>0 && std::isfinite(wire.beat) && std::isfinite(wire.tempoIncrement) && wire.bpm+wire.tempoIncrement*wire.frames>0 && std::isfinite(wire.bpm+wire.tempoIncrement*wire.frames),"Invalid worker tempo");
                require(wire.numerator>0 && wire.numerator<=65535 && wire.denominator>0 && wire.denominator<=65535 && wire.playing<=1 && wire.looping<=1 && wire.touchGuard<=1,"Invalid worker meter or flags");
                require(std::abs(wire.beat)<=1e9 && std::abs(wire.loopBegin)<=1e9 && std::abs(wire.loopEnd)<=1e9 && wire.bpm<=1e6 && wire.bpm+wire.tempoIncrement*wire.frames<=1e6,"Worker transport outside supported range");
                require(std::isfinite(wire.loopBegin) && std::isfinite(wire.loopEnd) && (!wire.looping || wire.loopEnd>wire.loopBegin) && wire.projectFrame>=0 && wire.projectFrame<=INT64_MAX-wire.frames,"Invalid worker timeline");
                for(std::uint32_t i=0;i<wire.eventCount;++i){
                    const auto &event=wire.events[i];
                    require(event.type>=1 && event.type<=8 && event.offset<wire.frames && (!i || event.offset>=wire.events[i-1].offset),"Invalid worker event type or offset");
                    require(event.type==4 || event.type==5 || event.type==8 || event.id!=0,"Invalid worker note ID");
                    if(event.type==1 || event.type==3)require(std::isfinite(event.hz) && event.hz>0 && event.hz<wire.rate*.5,"Invalid worker frequency");
                    if(event.type==5 || event.type==8)require(event.id<=UINT32_MAX && std::isfinite(event.hz) && event.hz>=0 && event.hz<=1 && plugin->supportsParameterAutomation(static_cast<std::uint32_t>(event.id)),"Invalid worker automation event");
                    if(event.type==6 || event.type==7)require(std::isfinite(event.hz) && event.hz>=0 && event.hz<=1,"Invalid worker expression value");
                    require(event.type==8?event.serial!=0:event.serial==0,"Invalid worker parameter serial");
                    if(event.type==1)require(std::isfinite(event.velocity) && event.velocity>=0 && event.velocity<=1,"Invalid worker velocity");
                }
                require(wire.clockFrame>=-1 && std::isfinite(wire.clockRate) && (wire.clockFrame<0 || (wire.clockRate==wire.rate && wire.clockFrames && wire.clockFrame<=INT64_MAX-wire.clockFrames)),"Invalid worker UI clock");
                    plugin->publishUiEventClock(wire.clockFrame,wire.clockFrames,wire.clockRate,wire.clockStamp);
                    std::uint32_t cursor=0,index=0;
                    while(cursor<wire.frames){
                        while(index<wire.eventCount && wire.events[index].offset==cursor){
                            const auto &event=wire.events[index++];
                            if(event.type==6 || event.type==7)require(std::isfinite(event.hz) && event.hz>=0 && event.hz<=1,"Invalid worker expression value");
                    if(event.type==1)require(plugin->noteOn(event.id,event.hz,event.velocity),"Worker note rejected");
                            else if(event.type==2)plugin->noteOff(event.id);
                            else if(event.type==3)plugin->setPitch(event.id,event.hz);
                            else if(event.type==4)plugin->silence();
                            else if(event.type==6)require(plugin->setPressure(event.id,event.hz),"Worker pressure rejected");
                            else if(event.type==7)require(plugin->setBrightness(event.id,event.hz),"Worker brightness rejected");
                            else if(event.type==8 || !(wire.touchGuard && plugin->parameterGestureActive(static_cast<std::uint32_t>(event.id)))){
                                require(plugin->setAutomationParameter(static_cast<std::uint32_t>(event.id),event.hz),"Worker automation rejected");
                                wire.parameterApplied[(index-1)/64]|=std::uint64_t(1)<<((index-1)%64);
                            }
                        }
                        const auto end=index<wire.eventCount?wire.events[index].offset:wire.frames;
                        const auto segmentBeat=wire.beat+(wire.bpm*cursor+.5*wire.tempoIncrement*double(cursor)*cursor)/(60*wire.rate);
                        plugin->setTransport(wire.bpm+wire.tempoIncrement*cursor,segmentBeat,int(wire.numerator),int(wire.denominator),wire.playing!=0,wire.looping!=0,wire.loopBegin,wire.loopEnd);
                        plugin->setTempoIncrement(wire.tempoIncrement);
                        plugin->setEventProjectFrame(wire.projectFrame+cursor);
                        plugin->setAudioInput(wire.input.data()+cursor*2);
                        plugin->render(wire.output.data()+cursor*2,int(end-cursor));
                        for(std::uint32_t bus=0;bus<wire.busCount;++bus){auto *out=wire.busAudio[bus].data()+cursor*2;require(plugin->copyOutputBus(bus,out,int(end-cursor)),"Worker output bus copy failed");for(std::uint32_t i=0;i<(end-cursor)*2;++i)require(std::isfinite(out[i]),"Worker nonfinite bus audio");}

                        cursor=end;
                    }
                    wire.gestureSnapshot=1;for(auto id:parameterIds)if(plugin->parameterGestureActive(id))wire.gestures[wire.gestureCount++]=id;
                    wire.activeNotes=static_cast<std::uint32_t>(plugin->logicalVoices());
                    require(!plugin->takeProcessingError(),"Worker plugin processing failed");
                    for(std::size_t i=0;i<wire.frames*2;++i)require(std::isfinite(wire.output[i]),"Worker nonfinite audio");
                require(!plugin->takeRestartRequest(),"Worker plugin requested unsupported reconfiguration");
    };
    std::atomic<std::uint32_t> audioScheduling{0};
    // Audio RPCs bypass the normal-priority GUI message loop. One parent RPC is
    // in flight; control requests are externally quiescent and still run on GUI.
    std::thread audio([&]{
        RealtimeScheduling scheduling;audioScheduling.store(scheduling.flags(),std::memory_order_release);
        HANDLE signals[]{audioRequest.value,directAudio.value};
        for(;;){
            const auto event=WaitForMultipleObjects(directAudio.value?2:1,signals,FALSE,INFINITE);
            if(event!=WAIT_OBJECT_0 && event!=WAIT_OBJECT_0+1)break;
            MemoryBarrier();if(finish.load())break;
            InterlockedExchange(reinterpret_cast<volatile LONG *>(&wire.processingPhase),1);
            if(event==WAIT_OBJECT_0){
                try{job();}catch(...){failure=std::current_exception();}
                InterlockedExchange(reinterpret_cast<volatile LONG *>(&wire.processingPhase),2);MemoryBarrier();SetEvent(audioDone.value);
            }else{
                resetReply();
                try{require(wire.command==2,"Invalid direct audio command");renderPacket();wire.status=1;}
                catch(const std::exception &e){wire.status=2;std::snprintf(wire.error.data(),wire.error.size(),"%s",e.what());}
                collectFeedback();InterlockedExchange(reinterpret_cast<volatile LONG *>(&wire.processingPhase),2);MemoryBarrier();SetEvent(response.value);
            }
        }
    });
    struct Join {std::thread &thread;std::atomic<bool> &finish;HANDLE signal;~Join(){finish=true;SetEvent(signal);thread.join();}} join{audio,finish,audioRequest.value};
    while(!audioScheduling.load(std::memory_order_acquire))std::this_thread::sleep_for(std::chrono::milliseconds(1));
    auto process=[&](std::function<void()> task){job=std::move(task);failure=nullptr;MemoryBarrier();SetEvent(audioRequest.value);require(WaitForSingleObject(audioDone.value,INFINITE)==WAIT_OBJECT_0,"Worker audio wait failed");MemoryBarrier();if(failure)std::rethrow_exception(failure);};
    auto stop=[&]{if(plugin)process([&]{plugin->stopProcessing();});};
    HANDLE waits[]{parent.value,request.value};
    for(;;){
        const auto event=MsgWaitForMultipleObjectsEx(2,waits,16,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if(event==WAIT_OBJECT_0){stop();return 0;}
        if(event==WAIT_OBJECT_0+2 || event==WAIT_TIMEOUT){
            MSG message{};for(unsigned count=0;count<64 && PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++count){if(message.message==WM_QUIT){stop();return 0;}TranslateMessage(&message);DispatchMessageW(&message);}
            if(plugin)plugin->mainThreadTick();continue;
        }
        require(event==WAIT_OBJECT_0+1,"Worker request wait failed");MemoryBarrier();
        resetReply();
        try{
            // Controls run only after the parent drains audio. Synchronize controller
            // feedback here; an immediate parameter read/save cannot rely on the
            // next 16-ms GUI tick after the direct audio response.
            if(plugin && wire.command!=2)plugin->mainThreadTick();
            if(wire.command==1){
                require(!plugin,"Worker already prepared");
                wire.audioScheduling=audioScheduling.load(std::memory_order_acquire);wire.directAudio=directAudio.value?1u:0u;
                require(wire.path.back()==0 && std::isfinite(wire.rate) && wire.rate>=8000 && wire.rate<=384000,"Invalid worker configuration");
                plugin=makePlugin(pathFromUtf8(wire.path.data()),wire.rate,int(wire.index),{});
                wire.expressionMask=(plugin->supportsPressure()?1u:0u)|(plugin->supportsBrightness()?2u:0u)|(plugin->supportsLivePitch()?4u:0u);wire.latency=plugin->latencyFrames();const auto tail=plugin->tailFrames();wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);
                auto buses=plugin->outputBusInfo();if(buses.empty() && plugin->outputBusCount()==1)buses.push_back({0,"Main",2,true,false});
                require(!buses.empty() && buses.size()<=wire.buses.size() && buses.size()==plugin->outputBusCount(),"Worker output bus capacity or metadata mismatch");
                wire.busCount=static_cast<std::uint32_t>(buses.size());
                for(std::size_t i=0;i<buses.size();++i){const auto &bus=buses[i];require(bus.channels>0 && bus.name.size()<wire.buses[i].name.size(),"Invalid worker output bus metadata");auto &out=wire.buses[i];out={};out.id=bus.id;out.channels=bus.channels;out.main=bus.main;out.stableId=bus.stableId;std::memcpy(out.name.data(),bus.name.c_str(),bus.name.size()+1);}

            }else if(wire.command==2){
                // Raw protocol probes without a direct event retain the legacy path.
                process(renderPacket);plugin->mainThreadTick();
                require(!plugin->takeRestartRequest(),"Worker plugin requested unsupported reconfiguration");
            }else if(wire.command==5){
                require(bool(plugin),"Worker not prepared");
                const auto parameters=plugin->parameters();
                require(parameters.size()<=wire.parameters.size(),"Worker parameter capacity exceeded");
                for(const auto &parameter:parameters)require(std::isfinite(parameter.value) && parameter.value>=0 && parameter.value<=1 && parameter.name.size()<wire.parameters[0].name.size(),"Invalid worker parameter metadata");
                parameterIds.clear();for(const auto &parameter:parameters)parameterIds.push_back(parameter.id);
                wire.parameterCount=static_cast<std::uint32_t>(parameters.size());
                for(std::size_t i=0;i<parameters.size();++i){auto &out=wire.parameters[i];out={};out.id=parameters[i].id;out.value=parameters[i].value;out.automation=plugin->supportsParameterAutomation(parameters[i].id);std::memcpy(out.name.data(),parameters[i].name.c_str(),parameters[i].name.size()+1);}
            }else if(wire.command==6){
                require(!uploading,"Worker state upload in progress");
                require(bool(plugin),"Worker not prepared");
                require(std::isfinite(wire.parameterValue) && wire.parameterValue>=0 && wire.parameterValue<=1,"Invalid worker parameter value");
                const auto parameters=plugin->parameters();bool found=false;
                for(const auto &parameter:parameters)if(parameter.id==wire.parameterId){found=true;break;}
                require(found,"Unknown worker parameter ID");
                plugin->setParameter(wire.parameterId,wire.parameterValue);
            }else if(wire.command==7){
                require(plugin && !uploading && !stateFault,"Worker state capture unavailable");stop();
                auto state=capturePluginState(*plugin);savedState=std::move(state);
                wire.stateBytes=static_cast<std::uint32_t>(savedState.size());
            }else if(wire.command==8){
                require(!savedState.empty(),"Worker state snapshot unavailable");
                require(wire.chunkBytes>0 && wire.chunkBytes<=wire.stateChunk.size() && wire.stateOffset<=savedState.size() && wire.chunkBytes<=savedState.size()-wire.stateOffset,"Invalid worker state read range");
                std::memcpy(wire.stateChunk.data(),savedState.data()+wire.stateOffset,wire.chunkBytes);
            }else if(wire.command==9){
                require(plugin && !uploading && wire.stateBytes>0 && wire.stateBytes<=128u*1024*1024,"Invalid worker state upload size");
                stop();pendingState.clear();pendingState.reserve(wire.stateBytes);expectedStateBytes=wire.stateBytes;uploading=true;
            }else if(wire.command==10){
                require(uploading && wire.stateOffset==pendingState.size() && wire.chunkBytes>0 && wire.chunkBytes<=wire.stateChunk.size() && wire.chunkBytes<=expectedStateBytes-pendingState.size(),"Invalid worker state upload range");
                pendingState.append(wire.stateChunk.data(),wire.chunkBytes);
            }else if(wire.command==11){
                require(plugin && uploading && pendingState.size()==expectedStateBytes,"Worker state upload incomplete");
                try{restorePluginState(*plugin,pendingState);auto buses=plugin->outputBusInfo();if(buses.empty() && plugin->outputBusCount()==1)buses.push_back({0,"Main",2,true,false});require(plugin->outputBusCount()==wire.busCount && matchesWorkerOutputLayout(wire,buses),"Worker restored output layout changed");wire.expressionMask=(plugin->supportsPressure()?1u:0u)|(plugin->supportsBrightness()?2u:0u)|(plugin->supportsLivePitch()?4u:0u);wire.latency=plugin->latencyFrames();const auto tail=plugin->tailFrames();wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);}catch(...){stateFault=true;throw;}
                pendingState.clear();uploading=false;stateFault=false;
            }else if(wire.command==12){pendingState.clear();uploading=false;expectedStateBytes=0;}
            else if(wire.command==17){require(bool(plugin) && !uploading && !stateFault,"Worker editor unavailable");wire.editorOpened=plugin->showEditor();}
            else if(wire.command==19){require(bool(plugin) && !uploading && !stateFault && wire.offlineMode<=1,"Worker render mode unavailable");stop();if(wire.offlineMode)plugin->hideEditor();plugin->setOfflineRender(wire.offlineMode!=0);auto buses=plugin->outputBusInfo();if(buses.empty() && plugin->outputBusCount()==1)buses.push_back({0,"Main",2,true,false});require(plugin->outputBusCount()==wire.busCount && matchesWorkerOutputLayout(wire,buses),"Worker offline output layout changed");wire.expressionMask=(plugin->supportsPressure()?1u:0u)|(plugin->supportsBrightness()?2u:0u)|(plugin->supportsLivePitch()?4u:0u);wire.latency=plugin->latencyFrames();const auto tail=plugin->tailFrames();wire.tailKnown=tail.has_value();wire.tail=tail.value_or(0);}
            else if(wire.command==18){require(bool(plugin),"Worker editor unavailable");plugin->hideEditor();wire.editorOpened=0;}
            else if(wire.command==14){require(bool(plugin),"Worker not prepared");stop();}
            else if(wire.command==3){stop();plugin.reset();savedState.clear();pendingState.clear();uploading=false;stateFault=false;}

            else if(wire.command==4){stop();plugin.reset();wire.status=1;MemoryBarrier();SetEvent(response.value);return 0;}
            else throw std::runtime_error("Unknown worker command");
            wire.status=1;
        }catch(const std::exception &e){wire.status=2;std::snprintf(wire.error.data(),wire.error.size(),"%s",e.what());}
        collectFeedback();
        MemoryBarrier();SetEvent(response.value);
    }
}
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
    wire.eventCount=0;wire.bpm=0;rejected=false;
    try{send(2);}catch(const std::exception &e){rejected=std::string(e.what())=="Invalid worker tempo";}
    require(rejected,"Worker invalid tempo accepted");wire.bpm=123;
    wire.eventCount=1;wire.events[0]={7,2,0,0,0};send(2);require(wire.activeNotes==0,"Worker final note off lost");
    if(verifyState){
        wire.eventCount=0;wire.parameterId=0;wire.parameterValue=.25;send(6);send(2);send(7);
        const auto total=wire.stateBytes;require(total>0 && total<=128u*1024*1024,"Worker captured state size invalid");
        std::string state(total,'\0');
        for(std::uint32_t offset=0;offset<total;){wire.stateOffset=offset;wire.chunkBytes=std::min<std::uint32_t>(17,total-offset);send(8);std::memcpy(state.data()+offset,wire.stateChunk.data(),wire.chunkBytes);offset+=wire.chunkBytes;}
        wire.stateOffset=total;wire.chunkBytes=1;bool bad=false;try{send(8);}catch(const std::exception &e){bad=std::string(e.what())=="Invalid worker state read range";}require(bad,"Worker state read overrun accepted");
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
}
