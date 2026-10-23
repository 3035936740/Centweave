// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include "RealtimeAllocationTrace.h"
#include "platform/windows/MiniaudioBackend.h"
#include "core/Model.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <new>
#include <cstring>
#include <cstddef>
using namespace cw;
using json=nlohmann::json;
namespace {
void require(bool value,const char *message){if(!value)throw std::runtime_error(message);}
void writeReport(const std::filesystem::path &path,const json &report){
    if(!path.parent_path().empty())std::filesystem::create_directories(path.parent_path());auto temporary=path;temporary+=L".tmp";
    {std::ofstream output(temporary,std::ios::binary|std::ios::trunc);require(bool(output),"Report could not be opened");output<<report.dump(2);output.flush();require(bool(output),"Report write failed");}
    // Reuse the recorder checkpoint's Windows POSIX replacement approach so readers
    // holding the previous report do not interrupt an otherwise healthy audio run.
    const auto file=CreateFileW(temporary.c_str(),GENERIC_WRITE|DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(file!=INVALID_HANDLE_VALUE,"Report publication handle failed");struct Close{HANDLE file;~Close(){if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}}close{file};
    const auto name=std::filesystem::absolute(path).wstring();std::vector<std::byte> storage(offsetof(FILE_RENAME_INFO,FileName)+(name.size()+1)*sizeof(wchar_t));auto *rename=reinterpret_cast<FILE_RENAME_INFO *>(storage.data());rename->Flags=FILE_RENAME_FLAG_REPLACE_IF_EXISTS|FILE_RENAME_FLAG_POSIX_SEMANTICS;rename->RootDirectory=nullptr;rename->FileNameLength=DWORD(name.size()*sizeof(wchar_t));std::memcpy(rename->FileName,name.data(),rename->FileNameLength);
    if(SetFileInformationByHandle(file,FileRenameInfoEx,rename,DWORD(storage.size()))){require(FlushFileBuffers(file)!=0,"Report flush failed");return;}
    const auto error=GetLastError();CloseHandle(file);close.file=INVALID_HANDLE_VALUE;
    require(error==ERROR_INVALID_PARAMETER || error==ERROR_NOT_SUPPORTED || error==ERROR_INVALID_FUNCTION,"Report replacement failed");
    require(MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0,"Report replacement fallback failed");
}
struct Watch final:AudioCallbackObserver {
    probe::Allocations heap;
    std::atomic<std::uint64_t> callbacks{0},nonfinite{0};std::atomic<unsigned> maxVoices{0};
    std::array<IInstrument *,32> sources{};unsigned count=0;
    void enter() noexcept override {probe::enter(&heap);}
    void leave(const float *data,std::uint32_t frames) noexcept override {
        unsigned voices=0;for(unsigned i=0;i<count;++i)voices+=unsigned(sources[i]->logicalVoices());
        maxVoices.store(std::max(maxVoices.load(std::memory_order_relaxed),voices),std::memory_order_relaxed);
        for(std::size_t i=0;i<std::size_t(frames)*2;++i)if(!std::isfinite(data[i]))nonfinite.fetch_add(1,std::memory_order_relaxed);
        callbacks.fetch_add(1,std::memory_order_relaxed);probe::leave();
    }
};
json timing(const CallbackTiming::Snapshot &s){return {{"coherent",s.coherent},{"callbacks",s.callbacks},{"frames",s.frames},{"maxProcessingNs",s.maxNs},{"maxCallbackIntervalNs",s.maxIntervalNs},{"overBudgetCallbacks",s.overBudget},{"invalidSamples",s.invalid},{"maxLoad",s.maxLoad},{"p99LoadUpperBound",s.percentile(.99)},{"p999LoadUpperBound",s.percentile(.999)},{"histogramResolution",1./1024}};}
json bridgeDiagnostics(AudioEngine &engine,const Document &d){
    json result=json::array();auto append=[&](IInstrument *instrument,json location){
        if(!instrument)return;if(const auto info=isolatedDiagnostics(*instrument)){
            location["submitted"]=info->submitted;location["completed"]=info->completed;location["pending"]=info->pending;
            location["maxRoundTripNs"]=info->maxRoundTripNs;location["maxQueueNs"]=info->maxQueueNs;location["bridgeFrames"]=info->bridgeFrames;
            location["failureLatched"]=info->failureLatched;location["failure"]=info->failure;location["failureClock"]=info->failureClock;location["failureDue"]=info->failureDue;location["failureQueued"]=info->failureQueued;location["failureRoundTripNs"]=info->failureRoundTripNs;result.push_back(location);
        }
    };
    for(std::size_t i=0;i<d.channels.size();++i)append(engine.instrument(i),{{"channel",i},{"asset",d.channels[i].asset}});
    for(std::size_t bus=0;bus<d.mixer.size();++bus)for(std::size_t slot=0;slot<d.mixer[bus].effects.size();++slot)append(engine.effect(bus,slot),{{"bus",bus},{"slot",slot}});
    return result;
}
void selfTest(){
    CallbackTiming stats;stats.record(480,48000,1000000);stats.record(480,48000,20000000);stats.record(0,48000,1);
    const auto s=stats.snapshot();require(s.coherent && s.callbacks==2 && s.frames==960 && s.overBudget==1 && s.invalid==1,"Timing counters wrong");require(s.percentile(.5)>=.1 && s.percentile(.5)<.102 && s.percentile(.999)==2,"Timing percentile wrong");
    probe::Allocations heap;auto *outside=::operator new(17);::operator delete(outside);require(heap.allocations==0,"Unscoped allocation counted");
    probe::enter(&heap);auto *a=::operator new(33);auto *b=::operator new[](67,std::align_val_t(64));auto *c=::operator new(19,std::nothrow);::operator delete(a);::operator delete[](b,std::align_val_t(64));::operator delete(c,std::nothrow);probe::leave();
    require(heap.allocations==3 && heap.deallocations==3 && heap.bytes==119,"Scoped new/delete tracing wrong");std::cout<<"Realtime probe self-test PASS: timing and executable-local C++ allocation scope\n";
}
}
int main(int argc,char **argv){
    json report={{"schemaVersion",1},{"status","preparing"},{"physicalOutputMuted",true},{"driverUnderrunCounterAvailable",false},{"allocationCoverage","Executable-linked C++ new/delete in WASAPI callback only; excludes malloc, HeapAlloc, DLL-local allocations, worker processes and locks"}};
    std::filesystem::path output;try{
        if(argc==2 && std::string(argv[1])=="--self-test"){selfTest();return 0;}
        double seconds=10,warmup=2;unsigned rate=48000,buffer=256;std::string scene="mixed-isolated";std::filesystem::path worker=CW_APP_PATH;
        bool list=false;for(int i=1;i<argc;++i){const std::string arg=argv[i];auto next=[&](){require(i+1<argc,"Missing probe argument");return std::string(argv[++i]);};
            if(arg=="--report")output=pathFromUtf8(next());else if(arg=="--duration")seconds=std::stod(next());else if(arg=="--warmup")warmup=std::stod(next());else if(arg=="--sample-rate")rate=unsigned(std::stoul(next()));else if(arg=="--buffer")buffer=unsigned(std::stoul(next()));else if(arg=="--scene")scene=next();else if(arg=="--worker")worker=pathFromUtf8(next());else if(arg=="--list-devices")list=true;else throw std::runtime_error("Unknown probe argument: "+arg);
        }
        require(!output.empty(),"Supply --report path");require(std::isfinite(seconds) && seconds>=1 && seconds<=86400 && std::isfinite(warmup) && warmup>=0 && warmup<=60,"Invalid probe duration");require(scene=="builtin" || scene=="mixed-isolated","Unknown probe scene");
        const auto comResult=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);require(SUCCEEDED(comResult),"Probe COM initialization failed");struct Com{~Com(){CoUninitialize();}}comScope;
        report["devices"]=json::array();for(const auto &device:MiniaudioBackend::outputs())report["devices"].push_back({{"id",device.id},{"name",device.name},{"default",device.isDefault}});
        if(list){report["status"]="inventory";writeReport(output,report);std::cout<<report.dump(2)<<"\n";return 0;}
        report["scene"]=scene;report["requestedSeconds"]=seconds;report["warmupSeconds"]=warmup;report["requestedRate"]=rate;report["requestedBuffer"]=buffer;report["workerExecutable"]=pathToUtf8(worker);
        SYSTEM_INFO system{};GetSystemInfo(&system);report["logicalProcessors"]=system.dwNumberOfProcessors;std::array<char,256> cpu{};DWORD cpuBytes=DWORD(cpu.size());if(RegGetValueA(HKEY_LOCAL_MACHINE,"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0","ProcessorNameString",RRF_RT_REG_SZ,nullptr,cpu.data(),&cpuBytes)==ERROR_SUCCESS)report["cpu"]=cpu.data();
        Document d;d.masterGain=0;d.bpm=120;d.channels[0].asset=pathToUtf8(std::filesystem::path(CW_SOURCE_DIR)/"resources/soundfonts/UprightPianoKW-small.sf2");d.channels[0].mixer=1;
        if(scene=="mixed-isolated"){
            require(std::filesystem::exists(worker),"Probe worker unavailable");const auto bin=worker.parent_path();
            const std::array<std::filesystem::path,3> plugins={bin/"CentweaveTestSynth.clap",L"C:/Program Files/Common Files/VST3/RasterTone.vst3",L"C:/Program Files/Common Files/VST3/Magical8bitPlug2/Magical8bitPlug2.vst3"};
            for(const auto &path:plugins){require(std::filesystem::exists(path),"Required stability plugin is missing");Channel channel;channel.id=newId();channel.kind=path.extension()==L".clap"?"clap":"vst3";channel.asset=pathToUtf8(path);channel.name=pathToUtf8(path.stem());channel.mixer=int(d.channels.size()+1);d.channels.push_back(channel);}
            d.mixer[2].effects.push_back({"probe-effect",pathToUtf8(plugins[0]),{},0,true});
        }
        d.mixer[1].eqEnabled=true;d.mixer[1].eq[1].gainDb=2;d.mixer[1].reverbEnabled=true;d.mixer[1].reverbMix=.1;d.mixer[0].limiterEnabled=true;d.mixer[0].limiterLookaheadMs=1;
        d.patterns[0].notes.clear();unsigned total=0;for(std::size_t channel=0;channel<d.channels.size();++channel){const unsigned count=scene=="builtin"?128:channel==0?64:channel==1?32:16;
            for(unsigned i=0;i<count;++i){const auto hz=standardHz(48+i%36)*std::exp2((int(i%7)-3)*13./1200);d.patterns[0].notes.push_back({newId(),Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,hz},.25,d.channels[channel].id});++total;}}
        d.clips[0].channelId.clear();d.clips[0].length=Beat(8);report["scheduledLogicalVoices"]=total;report["sources"]=json::array();for(const auto &channel:d.channels)report["sources"].push_back({{"kind",channel.kind},{"asset",channel.asset}});
        Watch observer;AudioEngine engine;MiniaudioBackend device(engine,{{},rate,buffer});report["bridgeFramesPerInstance"]=device.pluginBridgeFrames();engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),device.sampleRate(),false,scene=="builtin"?std::filesystem::path{}:worker,device.pluginBridgeFrames());engine.setLoop(true);
        report["workerSchedulers"]=json::array();for(std::size_t i=0;i<d.channels.size();++i)if(auto flags=isolatedSchedulingFlags(*engine.instrument(i)))report["workerSchedulers"].push_back({{"channel",i},{"flags",*flags}});
        for(std::size_t bus=0;bus<d.mixer.size();++bus)for(std::size_t slot=0;slot<d.mixer[bus].effects.size();++slot)if(auto flags=isolatedSchedulingFlags(*engine.effect(bus,slot)))report["workerSchedulers"].push_back({{"bus",bus},{"slot",slot},{"flags",*flags}});
        observer.count=unsigned(d.channels.size());for(unsigned i=0;i<observer.count;++i)observer.sources[i]=engine.instrument(i);device.attachObserver(&observer);device.enableTiming(true);
        report["endpoint"]=device.outputEndpoint();report["device"]=device.name();report["engineRate"]=device.sampleRate();report["nativeRate"]=device.nativeSampleRate();report["nativePeriodFrames"]=device.period();report["engineLatencyFrames"]=engine.latencyFrames();report["status"]="running";writeReport(output,report);
        device.start();const auto started=std::chrono::steady_clock::now();auto checkpoint=started;std::uint64_t baselineAllocations=0,baselineDeallocations=0,baselineCallbacks=0;bool warmed=false;double observedPeak=0;unsigned changes=0;std::string error;
        for(;;){
            const auto now=std::chrono::steady_clock::now();const double elapsed=std::chrono::duration<double>(now-started).count();engine.mainThreadTick();
            if(engine.takePluginProcessingError()){error=engine.processingErrorReason();break;}if(engine.takePluginRestartRequest()){error="Plugin requested reconfiguration during stability probe";break;}
            observedPeak=std::max(observedPeak,double(engine.busPeak(1)));
            if(!warmed && elapsed>=warmup){baselineAllocations=observer.heap.allocations.load();baselineDeallocations=observer.heap.deallocations.load();baselineCallbacks=observer.callbacks.load();warmed=true;}
            if(scene=="mixed-isolated" && unsigned(elapsed)>changes){changes=unsigned(elapsed);if(!engine.instrument(1)->setLiveParameter(0,.4+.2*std::sin(elapsed))){error="Live isolated parameter rejected";break;}}
            if(now-checkpoint>=std::chrono::seconds(1)){const auto snap=device.callbackTiming();report["elapsedSeconds"]=elapsed;report["timing"]=timing(snap);report["cppAllocations"]=observer.heap.allocations.load();report["cppDeallocations"]=observer.heap.deallocations.load();report["maxParentLogicalVoices"]=observer.maxVoices.load();report["internalInsertPeak"]=observedPeak;report["bridgeDiagnostics"]=bridgeDiagnostics(engine,d);writeReport(output,report);std::cout<<"probe seconds="<<elapsed<<" callbacks="<<snap.callbacks<<" p999="<<snap.percentile(.999)<<"\n"<<std::flush;
                if(warmed && snap.callbacks==baselineCallbacks && elapsed>warmup+2){error="Audio callbacks did not advance";break;}baselineCallbacks=snap.callbacks;checkpoint=now;}
            if(elapsed>=seconds+warmup)break;std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        require(device.stop(),"Stability device stop handshake failed");const auto final=device.callbackTiming();const auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
        report["elapsedSeconds"]=elapsed;report["timing"]=timing(final);report["measuredSecondsAfterWarmup"]=std::max(0.,elapsed-warmup);report["cppAllocationsAfterWarmup"]=observer.heap.allocations.load()-baselineAllocations;report["cppDeallocationsAfterWarmup"]=observer.heap.deallocations.load()-baselineDeallocations;report["cppAllocationBytesTotal"]=observer.heap.bytes.load();report["nonfiniteOutputSamples"]=observer.nonfinite.load();report["maxParentLogicalVoices"]=observer.maxVoices.load();report["internalInsertPeak"]=observedPeak;report["liveParameterChanges"]=changes;report["bridgeDiagnostics"]=bridgeDiagnostics(engine,d);
        const bool passed=error.empty() && final.coherent && warmed && final.callbacks>0 && !final.invalid && !final.overBudget && final.percentile(.999)<.7 && observer.maxVoices.load()>=128 && observedPeak>1e-7 && !observer.nonfinite.load() && observer.heap.allocations.load()==baselineAllocations && observer.heap.deallocations.load()==baselineDeallocations && elapsed>=seconds+warmup;
        report["status"]=passed?"passed":"failed";if(!error.empty())report["error"]=error;report["acceptanceScope"]="Callback CPU/continuity, executable-linked C++ new/delete, logical voice IDs and finite internal signal; not driver underrun, acoustic polyphony, malloc/lock, input-clock, latency or listener verification";writeReport(output,report);std::cout<<report.dump(2)<<"\n";return passed?0:1;
    }catch(const std::exception &e){report["status"]="failed";report["error"]=e.what();if(!output.empty())try{writeReport(output,report);}catch(...){}std::cerr<<"Realtime probe: "<<e.what()<<"\n";return 1;}
}
