// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <charconv>
#include <psapi.h>
#include <tlhelp32.h>
#include "RealtimeAllocationTrace.h"
#include "platform/MiniaudioBackend.h"
#include "core/AudioLoopRecording.h"
#include "core/Model.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "engine/AudioInputBridge.h"
#include "engine/LatencyCalibration.h"
#include "engine/RecordingAlignment.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <future>
#include <mutex>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <new>
#include <sstream>
#include <cstring>
#include <cstddef>
using namespace cw;
using json=nlohmann::json;
namespace {
void require(bool value,const char *message){if(!value)throw std::runtime_error(message);}
struct ReleaseComInterface {
    template<class T> void operator()(T *ptr) const noexcept {ptr->Release();}
};
template<class T> using ComInterface=std::unique_ptr<T,ReleaseComInterface>;

std::wstring decodeWasapiEndpointId(std::string_view encoded){
    // The backend encodes each UTF-16 endpoint unit as four hex digits.
    require(!encoded.empty() && encoded.size()%4==0,"Missing WASAPI endpoint ID");
    std::wstring id;
    id.reserve(encoded.size()/4);
    for(std::size_t i=0;i<encoded.size();i+=4){
        unsigned unit=0;
        const auto *first=encoded.data()+i;
        const auto part=std::from_chars(first,first+4,unit,16);
        require(part.ec==std::errc{} && part.ptr==first+4 && unit!=0,"Invalid WASAPI endpoint ID");
        id.push_back(wchar_t(unit));
    }
    return id;
}
ComInterface<IMMDeviceEnumerator> wasapiEnumerator(){
    IMMDeviceEnumerator *raw=nullptr;
    const auto result=CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&raw));
    ComInterface<IMMDeviceEnumerator> enumerator(raw);
    require(SUCCEEDED(result),"Could not open the WASAPI endpoint enumerator");
    return enumerator;
}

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
std::uint64_t steadyNs(std::chrono::steady_clock::time_point time) noexcept {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
}
json callbackClockAnchor(){
    LARGE_INTEGER frequency{},before{},after{};
    if(!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&before))return nullptr;
    const auto steady=steadyNs(std::chrono::steady_clock::now());
    if(!QueryPerformanceCounter(&after) || frequency.QuadPart<=0 || before.QuadPart>after.QuadPart)return nullptr;
    // Bracket the steady-clock read so ETW correlation has a known uncertainty.
    return {{"qpcFrequencyHz",frequency.QuadPart},{"qpcBefore",before.QuadPart},
        {"steadyNs",steady},{"qpcAfter",after.QuadPart}};
}
struct DeviceClockFit {
    explicit DeviceClockFit(std::uint64_t nominalUnitsPerSecond)
        :frequency(nominalUnitsPerSecond) {}

    const std::uint64_t frequency;
    std::optional<WasapiClockSample> first,last;
    std::uint64_t samples=0,unavailable=0,backwards=0;
    double meanTime=0,meanDeviation=0,timeSquares=0,products=0,sumSquaredResiduals=0;

    void observe(std::optional<WasapiClockSample> sample,bool latestPacket=false) noexcept {
        if(!sample || (latestPacket && last && sample->qpc100ns==last->qpc100ns &&
                       sample->positionUnits==last->positionUnits)){++unavailable;return;}
        if(last && (sample->qpc100ns<=last->qpc100ns || sample->positionUnits<last->positionUnits)){
            ++backwards;
            return;
        }
        if(!first)first=sample;
        last=sample;
        const auto time=double(sample->qpc100ns-first->qpc100ns)*1e-7;
        const auto units=double(sample->positionUnits-first->positionUnits);
        // Fit deviations from the nominal clock. The residual of a long
        // run can be sub-frame even when the observed position is very large.
        const auto deviation=std::fma(-time,double(frequency),units);
        ++samples;
        const auto dt=time-meanTime,delta=deviation-meanDeviation;
        meanTime+=dt/samples;
        meanDeviation+=delta/samples;
        const auto previousTimeSquares=timeSquares;
        timeSquares+=dt*(time-meanTime);
        if(previousTimeSquares>0){
            // Add this observation's leverage-adjusted prediction error.
            // This updates the fitted residual directly without subtracting
            // the explained variance from the much larger total variance.
            const auto error=std::fma(-products/previousTimeSquares,dt,delta);
            const auto weight=double(samples-1)/samples*previousTimeSquares/timeSquares;
            sumSquaredResiduals+=weight*error*error;
        }
        products+=dt*(deviation-meanDeviation);
    }
    double seconds() const noexcept {return first && last?double(last->qpc100ns-first->qpc100ns)*1e-7:0.;}
    double driftUnitsPerSecond() const noexcept {return timeSquares>0?products/timeSquares:0.;}
    double unitsPerSecond() const noexcept {return timeSquares>0?double(frequency)+driftUnitsPerSecond():0.;}
    double slopeStandardError() const noexcept {
        return samples>2 && timeSquares>0 ? std::sqrt(sumSquaredResiduals/(samples-2)/timeSquares) : 0.;
    }
    json report(unsigned nominal) const {
        const auto rate=unitsPerSecond();
        const auto residual=samples && rate>0?std::sqrt(sumSquaredResiduals/samples):0.;
        return {{"samples",samples},{"unavailable",unavailable},{"backwards",backwards},{"spanSeconds",seconds()},
            {"nativeSampleRate",nominal},{"clockFrequency",frequency},
            {"framesPerSecond",frequency?rate/frequency*nominal:0.},
            {"qpcDriftPpm",frequency && rate>0?driftUnitsPerSecond()/frequency*1e6:0.},
            {"rmsResidualFrames",frequency?residual/frequency*nominal:0.},
            {"slopeStandardErrorPpm",frequency && samples>2?json(slopeStandardError()/frequency*1e6):json(nullptr)}};
    }
};

json capturePacketReport(const WasapiCapturePacketTrace &trace) {
    auto first=json::array();
    for(std::size_t i=0;i<std::min<std::uint64_t>(trace.packets,trace.first.size());++i){
        const auto &packet=trace.first[i];
        first.push_back({{"frames",packet.frames},{"position",packet.position},{"qpc100ns",packet.qpc100ns},
            {"flags",packet.flags},{"disrupted",packet.disrupted},
            {"gapFrames",packet.gapFrames?json(*packet.gapFrames):json(nullptr)}});
    }
    return {{"packets",trace.packets},{"discontinuityFlags",trace.discontinuityFlags},
        {"timestampErrors",trace.timestampErrors},{"unflaggedDiscontinuities",trace.unflaggedDiscontinuities},
        {"first",std::move(first)}};
}
json recordingProfileKeyReport(const LatencyDeviceKey &key){
    return {{"input",key.input},{"output",key.output},{"rate",key.rate},
        {"channels",key.channels},{"requestedBuffer",key.requestedBuffer},{"actualBuffer",key.actualBuffer},
        {"inputRate",key.inputRate},{"outputRate",key.outputRate},
        {"inputName",key.inputName},{"outputName",key.outputName}};
}
int inspectDuplexClocks(json &report,const std::filesystem::path &output,std::string inputId,
                        std::string outputId,unsigned rate,unsigned buffer,double seconds,bool restartBeforeSampling,
                        const std::filesystem::path &profilesPath){
    require(!inputId.empty() && !outputId.empty(),"Duplex clock inspection requires explicit input and output endpoints");
    report["duplexClocks"]={{"inputEndpoint",inputId},{"outputEndpoint",outputId},
        {"source","WASAPI capture packet timestamps and IAudioClock playback stream position"},{"stage","opening endpoints"}};
    writeReport(output,report);
    auto engine=std::make_unique<AudioEngine>();
    MiniaudioBackend device(*engine,{outputId,rate,buffer},AudioInputSettings{inputId,1});
    auto &summary=report["duplexClocks"];
    summary["inputName"]=device.inputName();
    summary["outputName"]=device.name();
    summary["engineRate"]=device.sampleRate();
    const auto key=device.recordingLatencyKey();
    require(key && key->input==inputId && key->output==outputId,"Opened devices do not match the recording profile endpoints");
    summary["recordingProfileKey"]=recordingProfileKeyReport(*key);
    if(!profilesPath.empty()){
        const auto profiles=loadLatencyProfiles(profilesPath);
        const auto *match=findLatencyProfile(profiles,*key);
        summary["recordingProfileMatch"]={{"matched",match!=nullptr},
            {"enabled",match && match->enabled},{"advanceFrames",match && match->enabled?match->advanceFrames:0}};
    }
    summary["stage"]="obtaining stream clocks";
    writeReport(output,report);
    require(device.prepareDuplexClockProbe(),"Native clocks unavailable for the selected duplex endpoints");
    const auto frequencies=device.duplexClockFrequencies();
    const auto inRate=device.nativeInputSampleRate(),outRate=device.nativeSampleRate();
    DeviceClockFit input(inRate),inputPolled(frequencies[0]),playback(frequencies[1]);
    using Clock=std::chrono::steady_clock;
    summary["stage"]="starting duplex stream";
    writeReport(output,report);
    device.start();
    if(restartBeforeSampling){
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        require(device.stop(),"Controlled duplex stop before measurement failed");
        const auto stopped=device.deviceEvents();
        summary["capturePacketsBeforeRestart"]=capturePacketReport(device.capturePacketTrace());
        require(stopped.started==1 && stopped.stopped==1 && !stopped.streamDisrupted(),
                "First duplex stream did not complete a clean controlled stop");
        summary["stage"]="restarting the same duplex stream";
        writeReport(output,report);
        device.start();
    }
    summary["stage"]="sampling clocks";
    writeReport(output,report);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto started=Clock::now();
    do{
        const auto sample=device.sampleDuplexClocks();
        input.observe(sample.inputPacket,true);
        inputPolled.observe(sample.input);
        playback.observe(sample.output);
        if(device.deviceEvents().streamDisrupted() || !device.running())break;
        if(Clock::now()-started>=std::chrono::duration<double>(seconds))break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }while(true);
    const auto events=device.deviceEvents();
    require(device.stop(),"Duplex clock inspection failed to stop the device");
    summary["stage"]="finished";
    summary["input"]=input.report(inRate);
    summary["inputPolled"]=inputPolled.report(inRate);
    summary["output"]=playback.report(outRate);
    summary["captureDiscontinuities"]=events.captureDiscontinuities;
    summary["capturePackets"]=capturePacketReport(device.capturePacketTrace());
    summary["firstCaptureGapFrames"]=events.captureGapFrames?json(*events.captureGapFrames):json(nullptr);
    summary["notifications"]={{"started",events.started},{"stoppedBeforeSampleEnd",events.stopped},
                               {"unexpectedStops",events.unexpectedStops},{"disrupted",events.streamDisrupted()}};
    const auto stoppedKey=device.recordingLatencyKey();
    const bool configurationRetained=stoppedKey && key->matchesConfiguration(*stoppedKey);
    summary["recordingProfileRetainedAfterStop"]=configurationRetained;
    const bool passed=input.frequency && playback.frequency && outRate && configurationRetained && !events.streamDisrupted() &&
        !input.backwards && !playback.backwards &&
        (!restartBeforeSampling || (events.started==2 && events.stopped==1)) &&
        input.samples>=3 && playback.samples>=3 && input.seconds()>=seconds-.4 && playback.seconds()>=seconds-.4 &&
        input.unitsPerSecond()>0 && playback.unitsPerSecond()>0;
    if(passed){
        const auto compare=[&](const DeviceClockFit &capture,
                               const char *driftKey,const char *errorKey){
            const auto speedRatio=(capture.unitsPerSecond()/capture.frequency)/(playback.unitsPerSecond()/playback.frequency);
            summary[driftKey]=(speedRatio-1)*1e6;
            // The combined estimate assumes independent residuals.
            summary[errorKey]=speedRatio*1e6*
                std::hypot(capture.slopeStandardError()/capture.unitsPerSecond(),
                           playback.slopeStandardError()/playback.unitsPerSecond());
        };
        compare(input,"relativeInputDriftPpm","relativeDriftFitStandardErrorPpm");
        if(inputPolled.frequency && !inputPolled.backwards && inputPolled.seconds()>=seconds-.4 &&
           inputPolled.samples>=3 && inputPolled.unitsPerSecond()>0)
            compare(inputPolled,"relativePolledInputDriftPpm","relativePolledDriftFitStandardErrorPpm");
    }
    report["status"]=passed?"passed":"failed";
    if(!passed)report["error"]="Incomplete or disrupted native duplex clock observations";
    writeReport(output,report);
    std::cout<<report.dump(2)<<'\n';
    return passed?0:1;
}

int inspectDuplexEndpointLoss(json &report,const std::filesystem::path &output,
                             const std::string &inputId,const std::string &outputId,
                             unsigned rate,unsigned buffer){
    require(!inputId.empty() && !outputId.empty(),"Endpoint loss inspection requires explicit duplex endpoints");
    report["endpointLossCases"]=json::array();
    using Event=WasapiEndpointProbeEvent;
    const auto settings=AudioDeviceSettings{outputId,rate,buffer};
    const auto capture=AudioInputSettings{inputId,1};
    auto engine=std::make_unique<AudioEngine>();
    std::optional<LatencyDeviceKey> original;
    for(const bool input:{true,false})for(const auto loss:{Event::Unplugged,Event::Removed}){
        MiniaudioBackend device(*engine,settings,capture);
        const auto before=device.recordingLatencyKey();
        require(before && before->input==inputId && before->output==outputId,
                "Device opened the wrong endpoints");
        if(original)require(original->matchesConfiguration(*before),"Reopened endpoints lost their calibration identity");
        else original=before;
        device.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        require(device.running() && !device.deviceEvents().streamDisrupted(),"Duplex stream interrupted before notification");
        for(const auto event:{Event::UnrelatedRemoval,Event::Active,Event::Disabled}){
            require(device.injectEndpointProbeEvent(input,event),"Could not inject endpoint control notification");
            require(device.recordingLatencyKey().has_value(),"Unrelated or non-loss notification invalidated the stream");
        }
        require(device.injectEndpointProbeEvent(input,loss),"Could not inject endpoint loss");
        const auto disrupted=device.deviceEvents();
        require(!device.recordingLatencyKey() && disrupted.interruptionBegan==1 &&
                disrupted.streamDisrupted() && !disrupted.captureDiscontinuities,
                "Endpoint loss did not invalidate the pinned stream before capture packet discontinuity");
        require(device.injectEndpointProbeEvent(input,Event::Active) && !device.recordingLatencyKey(),
                "Endpoint activation reused an interrupted stream's recording calibration");
        require(device.stop(),"Could not stop the interrupted duplex session");
        report["endpointLossCases"].push_back({{"endpoint",input?"capture":"playback"},
            {"notification",loss==Event::Unplugged?"unplugged":"removed"},{"formatKeyInvalidated",true},
            {"interruptionBegan",disrupted.interruptionBegan},{"captureDiscontinuities",disrupted.captureDiscontinuities}});
        writeReport(output,report);
    }
    MiniaudioBackend reopened(*engine,settings,capture);
    const auto key=reopened.recordingLatencyKey();
    require(key && original && original->matchesConfiguration(*key),"New stream could not match the original calibration");
    report["simulation"]="Injected native notification callbacks into pinned WASAPI duplex streams";
    report["reopenedCalibrationKeyMatches"]=true;
    report["status"]="passed";
    writeReport(output,report);
    std::cout<<"PASS 4 pinned duplex endpoint losses; the reopened stream matched its calibration key\n";
    return 0;
}

DWORD wasapiEndpointState(IMMDeviceEnumerator &enumerator,const std::wstring &id){
    IMMDevice *raw=nullptr;
    const auto found=enumerator.GetDevice(id.c_str(),&raw);
    ComInterface<IMMDevice> endpoint(raw);
    if(found==E_NOTFOUND)return DEVICE_STATE_NOTPRESENT;
    require(SUCCEEDED(found),"Could not look up the selected WASAPI endpoint");
    DWORD state=0;
    const auto result=endpoint->GetState(&state);
    if(result==E_NOTFOUND)return DEVICE_STATE_NOTPRESENT;
    require(SUCCEEDED(result),"Could not read the selected WASAPI endpoint state");
    return state;
}
DWORD watchedHotplugEndpointState(DWORD captureState,DWORD playbackState,bool watchCapture){
    require((watchCapture?playbackState:captureState)==DEVICE_STATE_ACTIVE,
            "The unwatched WASAPI endpoint became inactive during the hotplug observation");
    return watchCapture?captureState:playbackState;
}
std::optional<std::string> wasapiStableEndpointId(IMMDeviceEnumerator &enumerator,const std::wstring &id){
    IMMDevice *raw=nullptr;
    const auto found=enumerator.GetDevice(id.c_str(),&raw);
    ComInterface<IMMDevice> endpoint(raw);
    if(FAILED(found))return {};
    IPropertyStore *rawProperties=nullptr;
    const auto opened=endpoint->OpenPropertyStore(STGM_READ,&rawProperties);
    ComInterface<IPropertyStore> properties(rawProperties);
    if(FAILED(opened))return {};
    // PKEY_AudioEndpoint_StableId is absent from the older SDK used by the probe.
    constexpr PROPERTYKEY key{{0x1da5d803,0xd492,0x4edd,{0x8c,0x23,0xe0,0xc0,0xff,0xee,0x7f,0x0e}},12};
    struct PropertyValue {
        PROPVARIANT value{};
        ~PropertyValue(){PropVariantClear(&value);}
    } property;
    if(FAILED(properties->GetValue(key,&property.value)) || property.value.vt!=VT_LPWSTR ||
       !property.value.pwszVal || !*property.value.pwszVal)return {};
    return pathToUtf8(std::filesystem::path(property.value.pwszVal));
}
struct MutedDuplexObserver final:AudioCallbackObserver {
    std::atomic<unsigned> callbacks{0};
    void enter() noexcept override {}
    void leave(float *output,std::uint32_t frames) noexcept override {
        std::fill_n(output,std::size_t(frames)*2,0.f);
        if(frames)callbacks.fetch_add(1,std::memory_order_relaxed);
    }
};
json hotplugStreamState(const MiniaudioBackend &device,const MutedDuplexObserver &observer){
    const auto events=device.deviceEvents();
    const auto &input=*device.inputBridge();
    return {{"running",device.running()},{"callbackCount",observer.callbacks.load(std::memory_order_relaxed)},
        {"inputBridgeFrames",input.frames()},{"inputBridgeMissingFrames",input.missingFrames()},
        {"formatKeyValid",device.recordingLatencyKey().has_value()},{"disrupted",events.streamDisrupted()},
        {"interruptionBegan",events.interruptionBegan},{"unexpectedStops",events.unexpectedStops},
        {"rerouted",events.rerouted},{"captureDiscontinuities",events.captureDiscontinuities},
        {"firstCaptureGapFrames",events.captureGapFrames?json(*events.captureGapFrames):json(nullptr)}};
}
int inspectDuplexHotplug(json &report,const std::filesystem::path &output,
                        const std::string &inputId,const std::string &outputId,
                        unsigned rate,unsigned buffer,double seconds,bool watchCapture){
    require(!inputId.empty() && !outputId.empty(),"Hotplug observation requires explicit duplex endpoints");
    const auto captureId=decodeWasapiEndpointId(inputId),playbackId=decodeWasapiEndpointId(outputId);
    const auto enumerator=wasapiEnumerator();
    auto &summary=report["duplexHotplug"];
    const auto started=std::chrono::steady_clock::now();
    summary={{"stage","opening endpoints"},{"inputEndpoint",inputId},{"outputEndpoint",outputId},
        {"watch",watchCapture?"capture":"playback"},{"timeoutSecondsPerStage",seconds},
        {"requestedRate",rate},{"requestedBuffer",buffer},{"audioSaved",false},{"notificationsInjected",false}};
    const auto states=[&](){
        const auto elapsed=std::chrono::steady_clock::now()-started;
        return json{{"elapsedMs",std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()},
                    {"captureState",wasapiEndpointState(*enumerator,captureId)},
                    {"playbackState",wasapiEndpointState(*enumerator,playbackId)}};
    };
    const auto stableIds=[&](){
        json ids=json::object();
        for(const auto &[role,id]:{std::pair{"capture",&captureId},std::pair{"playback",&playbackId}}){
            const auto stable=wasapiStableEndpointId(*enumerator,*id);
            ids[role]=stable?json(*stable):json(nullptr);
        }
        return ids;
    };
    const auto active=[&](){
        return wasapiEndpointState(*enumerator,captureId)==DEVICE_STATE_ACTIVE &&
            wasapiEndpointState(*enumerator,playbackId)==DEVICE_STATE_ACTIVE;
    };
    const auto checkedWatchedState=[&](){
        const auto captureState=wasapiEndpointState(*enumerator,captureId);
        const auto playbackState=wasapiEndpointState(*enumerator,playbackId);
        return watchedHotplugEndpointState(captureState,playbackState,watchCapture);
    };
    const auto waitUntil=[seconds](auto condition){
        using Clock=std::chrono::steady_clock;
        const auto deadline=Clock::now()+std::chrono::duration<double>(seconds);
        do{
            if(condition())return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }while(Clock::now()<deadline);
        return false;
    };
    require(active(),"Both selected WASAPI endpoints must be active before the hotplug observation");
    summary["initialStableIds"]=stableIds();
    summary["initialEndpoints"]=states();
    writeReport(output,report);
    const AudioDeviceSettings settings{outputId,rate,buffer};
    const AudioInputSettings capture{inputId,1};
    auto engine=std::make_unique<AudioEngine>();
    MutedDuplexObserver observer;
    const auto healthy=[&](const MiniaudioBackend &device){
        const auto &input=*device.inputBridge();
        return device.running() && !device.deviceEvents().streamDisrupted() &&
            observer.callbacks.load(std::memory_order_relaxed)>0 && input.frames()>input.missingFrames();
    };
    LatencyDeviceKey previous;
    {
        MiniaudioBackend device(*engine,settings,capture);
        const auto key=device.recordingLatencyKey();
        require(key && key->input==inputId && key->output==outputId,"Device opened the wrong endpoints");
        previous=*key;
        summary["initialCalibrationKey"]=recordingProfileKeyReport(previous);
        summary["inputName"]=device.inputName();
        summary["outputName"]=device.name();
        device.attachObserver(&observer);
        device.start();
        const bool startedHealthy=waitUntil([&]{return healthy(device);});
        summary["initialStream"]=hotplugStreamState(device,observer);
        require(startedHealthy && active(),"Original duplex stream did not begin healthy capture and playback");
        summary["stage"]="awaiting physical detach";
        writeReport(output,report);
        std::cout<<"Detach the selected "<<(watchCapture?"capture":"playback")
                 <<" endpoint. Wait for the reconnect prompt.\n"<<std::flush;
        DWORD lostState=0;
        const auto readLoss=[&](){
            // A generic stream interruption cannot identify a selected role
            // if the other endpoint disappeared in the same observation.
            const auto state=checkedWatchedState();
            if(state==DEVICE_STATE_NOTPRESENT || state==DEVICE_STATE_UNPLUGGED)lostState=state;
            return lostState && device.deviceEvents().streamDisrupted();
        };
        const bool interrupted=waitUntil(readLoss);
        summary["selectedLossState"]=lostState?json(lostState):json(nullptr);
        summary["endpointsAfterLoss"]=states();
        summary["interruptedStream"]=hotplugStreamState(device,observer);
        require(lostState!=0,"Timed out waiting for the selected endpoint to become absent or unplugged");
        require(interrupted && !device.recordingLatencyKey(),"Old duplex stream did not invalidate its calibration key after endpoint loss");
        summary["stage"]="awaiting physical reconnect";
        writeReport(output,report);
        std::cout<<"Reconnect the detached endpoint.\n"<<std::flush;
        const bool returned=waitUntil([&]{return checkedWatchedState()==DEVICE_STATE_ACTIVE;});
        summary["reconnectedEndpoints"]=states();
        summary["oldStreamAfterReconnect"]=hotplugStreamState(device,observer);
        require(returned,"Timed out waiting for the watched endpoint to return");
        summary["unwatchedEndpointActiveAtPolls"]=true;
        require(!device.recordingLatencyKey(),"The interrupted stream reused its calibration key after reconnection");
        // The disconnected stream may no longer service the normal stop handshake.
        summary["oldStreamStopAcknowledged"]=device.stop();
    }
    summary["reconnectedStableIds"]=stableIds();
    for(const auto *role:{"capture","playback"}){
        const auto &before=summary["initialStableIds"][role];
        const auto &after=summary["reconnectedStableIds"][role];
        require(before.is_null() || after.is_null() || before==after,"Reconnection changed a WASAPI stable endpoint ID");
    }
    summary["stage"]="reopening duplex stream";
    writeReport(output,report);
    observer.callbacks.store(0,std::memory_order_relaxed);
    MiniaudioBackend reopened(*engine,settings,capture);
    const auto key=reopened.recordingLatencyKey();
    summary["reopenedCalibrationKey"]=key?recordingProfileKeyReport(*key):json(nullptr);
    require(key && key->input==inputId && key->output==outputId,"Device reopened with different duplex endpoints");
    const LatencyProfiles previousConfiguration{LatencyProfile{previous}};
    const bool sameCalibration=findLatencyProfile(previousConfiguration,*key)!=nullptr;
    summary["reopenedCalibrationKeyMatches"]=sameCalibration;
    summary["previousCompensationEligibility"]=sameCalibration?"matching configuration":"different configuration";
    reopened.attachObserver(&observer);
    reopened.start();
    const bool resumed=waitUntil([&]{return healthy(reopened);});
    summary["reopenedStream"]=hotplugStreamState(reopened,observer);
    const bool stopped=reopened.stop();
    summary["reopenedStopAcknowledged"]=stopped;
    require(resumed && stopped && active() && !reopened.deviceEvents().streamDisrupted(),
            "Reopened duplex stream did not complete healthy capture and playback");
    summary["stage"]="finished";
    report["status"]="passed";
    writeReport(output,report);
    std::cout<<"PASS observed WASAPI endpoint loss, invalidated the old stream and verified a healthy reopened stream\n";
    if(!sameCalibration)std::cout<<"The previous compensation does not match the reopened audio format.\n";
    return 0;
}

LatencyMeasurement runWiredCapture(MiniaudioBackend &device,LatencyCalibration &calibration,
                                   json &summary,const json &report,const std::filesystem::path &output){
    writeReport(output,report);
    device.attachCalibration(&calibration);
    device.start();
    using Clock=std::chrono::steady_clock;
    const auto limit=Clock::now()+std::chrono::seconds(5)+
        std::chrono::milliseconds(std::uint64_t(calibration.totalFrames())*1000/calibration.rate());
    while(!calibration.done() && !calibration.captureError() && device.running() &&
          !device.deviceEvents().streamDisrupted() && Clock::now()<limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool runningAtEnd=device.running();
    require(device.stop(),"Wired loopback could not stop the duplex device");
    device.attachCalibration(nullptr);
    const auto events=device.deviceEvents();
    summary.update({{"captureDiscontinuities",events.captureDiscontinuities},
                    {"unexpectedStops",events.unexpectedStops},{"disrupted",events.streamDisrupted()},
                    {"captureComplete",calibration.done()},{"stage","analyzing capture"}});
    writeReport(output,report);
    require(runningAtEnd && !events.streamDisrupted(),"Duplex device was interrupted during wired loopback");
    if(const auto *error=calibration.captureError())throw std::runtime_error(error);
    require(calibration.done(),"Timed out waiting for the complete wired loopback capture");
    return calibration.analyze();
}

json verifyLoopbackPlacement(unsigned rate,std::uint64_t capturedFrames,
                             const LatencyMeasurement &calibration,const LatencyMeasurement &verification){
    Document document;
    document.tempo={{"placement-start",Beat{},120,true},{"placement-ramp",Beat(8),240,false}};
    const TempoMap tempo(document);
    const auto tolerance=std::int64_t(std::max(2u,rate/2000u));
    bool passed=calibration.stable && verification.stable && calibration.inverted==verification.inverted;
    auto cases=json::array();
    for(const double origin:{0.,4.25,tempo.beatAt(1000.75/rate)}){
        // Recording seek truncates to a frame. The imported clip starts at
        // a representable Beat, which the playback compiler rounds to a frame.
        const auto captureStart=std::int64_t(tempo.secondsAt(origin)*rate);
        const auto position=recordingPlacementAtFrame(tempo,std::uint64_t(captureStart),rate,calibration.frames);
        const auto timing=audioClipTiming(tempo,position.beat,position.sourceOffsetSeconds,capturedFrames,rate,true);
        // Compile the same clip fields created by recording import. The
        // detected offsets stand in for the raw capture, which stays private.
        auto project=document;
        auto &channel=project.channels.front();
        channel.kind="sampler";
        channel.asset="wired-latency-probe.wav";
        channel.sampler.startSeconds=timing.sampleStartSeconds;
        auto &clip=project.clips.front();
        clip.start=timing.start;
        clip.length=timing.length;
        clip.channelId=channel.id;
        project.patterns.front().notes.push_back({"wired-capture",Beat{},timing.length,Pitch{},1,channel.id});
        const auto plan=compilePlayback(project,rate);
        const auto onset=std::find_if(plan.events.begin(),plan.events.end(),[](const auto &event){
            return event.on && !event.pitch && !event.expression;
        });
        require(onset!=plan.events.end() && onset->channel==0,"Recorded clip did not compile to a sampler onset");
        const auto clipFrame=std::int64_t(onset->frame);
        // The sampler converts this seconds field to the integer first frame.
        const auto trim=std::int64_t(channel.sampler.startSeconds*rate);
        const auto mappingError=clipFrame-trim-(captureStart-calibration.frames);
        std::array<std::int64_t,3> residuals{};
        for(std::size_t i=0;i<residuals.size();++i)
            residuals[i]=clipFrame-trim+verification.delays[i]-captureStart;
        passed=passed && mappingError==0 &&
            std::all_of(residuals.begin(),residuals.end(),[&](auto error){return std::abs(error)<=tolerance;});
        cases.push_back({{"originBeat",origin},{"captureStartFrame",captureStart},{"clipBeat",timing.start.value()},
                         {"clipStartFrame",clipFrame},{"trimFrames",trim},{"placementRoundingFrames",mappingError},
                         {"compensatedResidualFrames",residuals}});
    }
    return {{"stage","finished"},{"passed",passed},{"appliedAdvanceFrames",calibration.frames},
        {"placementSource","recording import timing and compiled sampler onset"},
        {"uncompensatedResidualFrames",verification.delays},{"verificationConfidence",verification.confidence},
        {"verificationStable",verification.stable},{"maximumResidualFrames",tolerance},{"cases",std::move(cases)}};
}

int inspectWiredLoopback(json &report,const std::filesystem::path &output,const std::string &inputId,
                        const std::string &outputId,unsigned rate,unsigned buffer,unsigned inputChannel,
                        const std::string &outputChannel,unsigned pulseSpacing,bool verifyPlacement){
    require(!inputId.empty() && !outputId.empty(),"Wired loopback requires explicit input and output endpoints");
    require(inputChannel>=1 && inputChannel<=2 &&
            (outputChannel=="left" || outputChannel=="right"),
            "Specify --input-channel 1 or 2 and --output-channel left or right");

    auto &summary=report["wiredLoopback"];
    summary={{"stage","opening endpoints"},{"inputEndpoint",inputId},{"outputEndpoint",outputId},
             {"inputChannel",inputChannel},{"outputChannel",outputChannel},
             {"requestedRate",rate},{"requestedBuffer",buffer},{"pulseSpacingSeconds",pulseSpacing},{"audioSaved",false}};
    writeReport(output,report);

    auto engine=std::make_unique<AudioEngine>();
    // The non-owning device callback must be destroyed before its calibration.
    std::unique_ptr<LatencyCalibration> calibration;
    // Avoid downmixing a stereo endpoint before measuring its first channel.
    MiniaudioBackend device(*engine,{outputId,rate,buffer},AudioInputSettings{inputId,2});
    const auto channels=device.nativeDuplexChannels();
    const unsigned outputIndex=outputChannel=="left"?1:2;
    require(channels.front()>=inputChannel && channels.back()>=outputIndex,
            "The selected loopback channel does not exist on its native endpoint");
    const auto engineRate=unsigned(device.sampleRate());
    const auto route=outputChannel=="left"?LatencyCalibration::Output::Left:LatencyCalibration::Output::Right;
    calibration=std::make_unique<LatencyCalibration>(engineRate,inputChannel-1,LatencyCalibration::Mode::Drift,
                                                    route,pulseSpacing);
    summary.update({{"inputName",device.inputName()},{"outputName",device.name()},{"engineRate",engineRate},
                    {"nativeInputRate",device.nativeInputSampleRate()},{"nativeOutputRate",device.nativeSampleRate()},
                    {"nativeInputChannels",channels.front()},{"nativeOutputChannels",channels.back()},
                    {"devicePeriodFrames",device.period()},{"captureFrames",calibration->totalFrames()},
                    {"stage","measuring three loopback pulses"}});
    report["physicalOutputMuted"]=false;
    const auto measured=runWiredCapture(device,*calibration,summary,report,output);
    summary.update({{"stage","finished"},{"delaysFrames",measured.delays},{"latencyFrames",measured.frames},
                    {"latencyMs",1000.*measured.frames/engineRate},{"confidence",measured.confidence},
                    {"jitterFrames",measured.jitterFrames},{"driftSpanFrames",measured.driftSpanFrames},
                    {"driftPpm",measured.driftPpm},{"stable",measured.stable},{"inverted",measured.inverted}});
    bool passed=measured.stable;
    if(!passed)report["error"]="Unstable wired loopback latency or drift";
    if(verifyPlacement && measured.stable){
        auto &verification=summary["placementCapture"];
        calibration=std::make_unique<LatencyCalibration>(engineRate,inputChannel-1,LatencyCalibration::Mode::Latency,route);
        verification={{"stage","capturing independent verification pulses"},{"captureFrames",calibration->totalFrames()}};
        const auto second=runWiredCapture(device,*calibration,verification,report,output);
        summary["placement"]=verifyLoopbackPlacement(engineRate,calibration->totalFrames(),measured,second);
        verification["stage"]="finished";
        passed=summary["placement"]["passed"].get<bool>();
        if(!passed)report["error"]="Compensated recording placement did not match the verification pulses";
    }
    report["status"]=passed?"passed":"failed";
    writeReport(output,report);
    std::cout<<report.dump(2)<<'\n';
    return passed?0:1;
}

struct LoopbackPackets {
    struct Anomaly {
        std::uint64_t packet, position, qpc100ns, pollSteadyNs, sinceLastDrainNs;
        std::optional<std::uint64_t> expected;
        UINT32 length;
        DWORD flags;
    };
    std::array<Anomaly,32> anomalies{};
    std::optional<std::uint64_t> nextFrame;
    std::uint64_t packets=0,frames=0,discontinuities=0,badTimestamps=0,missingFrames=0,overlappingPackets=0;
    std::uint64_t anomalyCount=0;

    void observe(std::uint64_t position, UINT32 length, DWORD flags,
                 std::uint64_t qpc100ns, std::uint64_t pollNs, std::uint64_t drainAgeNs) noexcept {
        ++packets;
        frames+=length;
        const bool discontinuous=flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY;
        const bool invalid=(flags&AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || position>UINT64_MAX-length;
        if(discontinuous || invalid || (nextFrame && position!=*nextFrame)){
            if(anomalyCount<anomalies.size())
                anomalies[anomalyCount]={packets,position,qpc100ns,pollNs,drainAgeNs,nextFrame,length,flags};
            ++anomalyCount;
        }
        if(discontinuous)++discontinuities;
        if(invalid){
            ++badTimestamps;
            nextFrame.reset();
            return;
        }
        if(nextFrame){
            if(position>*nextFrame)missingFrames+=position-*nextFrame;
            else if(position<*nextFrame)++overlappingPackets;
        }
        nextFrame=position+length;
    }

    json anomalyReport() const {
        auto list=json::array();
        for(std::size_t i=0;i<std::min<std::uint64_t>(anomalyCount,anomalies.size());++i){
            const auto &sample=anomalies[i];
            list.push_back({{"packet",sample.packet},{"position",sample.position},
                {"expectedPosition",sample.expected?json(*sample.expected):json(nullptr)},
                {"frames",sample.length},{"flags",sample.flags},{"deviceQpc100ns",sample.qpc100ns},
                {"pollSteadyNs",sample.pollSteadyNs},{"sinceLastDrainNs",sample.sinceLastDrainNs}});
        }
        return list;
    }
};

struct LoopbackSnapshot {
    LoopbackPackets packets;
    std::uint64_t maxDrainAgeNs=0,maxDrainStartNs=0,maxDrainEndNs=0;
    UINT32 rate=0,bufferFrames=0;

    bool covers(double seconds) const noexcept {
        return packets.packets>0 && double(packets.frames)+2.*bufferFrames>=seconds*rate;
    }

    bool continuous() const noexcept {
        return !packets.discontinuities && !packets.badTimestamps &&
               !packets.missingFrames && !packets.overlappingPackets;
    }

    json report() const {
        return {{"mixRate",rate},{"bufferFrames",bufferFrames},{"packets",packets.packets},
            {"frames",packets.frames},{"deviceFlaggedDiscontinuities",packets.discontinuities},
            {"invalidTimestamps",packets.badTimestamps},{"missingFrames",packets.missingFrames},
            {"overlappingPackets",packets.overlappingPackets},{"maxSinceLastDrainNs",maxDrainAgeNs},
            {"maxDrainStartSteadyNs",maxDrainStartNs},{"maxDrainEndSteadyNs",maxDrainEndNs},
            {"anomalyCount",packets.anomalyCount},{"firstAnomalies",packets.anomalyReport()}};
    }
};

class RenderLoopback {
public:
    explicit RenderLoopback(std::string_view endpoint) {
        const auto endpointId=decodeWasapiEndpointId(endpoint);
        const auto enumerator=wasapiEnumerator();
        IMMDevice *rawEndpoint=nullptr;
        const auto found=enumerator->GetDevice(endpointId.c_str(),&rawEndpoint);
        ComInterface<IMMDevice> device(rawEndpoint);
        require(SUCCEEDED(found),"Could not open the observed WASAPI render endpoint");
        IAudioClient *rawClient=nullptr;
        const auto activated=device->Activate(__uuidof(IAudioClient),CLSCTX_INPROC_SERVER,nullptr,
                                               reinterpret_cast<void **>(&rawClient));
        client_.reset(rawClient);
        require(SUCCEEDED(activated),"Could not activate WASAPI loopback capture");
        WAVEFORMATEX *rawFormat=nullptr;
        const auto formatResult=client_->GetMixFormat(&rawFormat);
        const std::unique_ptr<WAVEFORMATEX,decltype(&CoTaskMemFree)> format(rawFormat,CoTaskMemFree);
        require(SUCCEEDED(formatResult) && format && format->nSamplesPerSec>0,"Could not read the WASAPI mix format");
        state_.rate=format->nSamplesPerSec;
        require(SUCCEEDED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED,AUDCLNT_STREAMFLAGS_LOOPBACK,
                                              1000000,0,format.get(),nullptr)) &&
                SUCCEEDED(client_->GetBufferSize(&state_.bufferFrames)) && state_.bufferFrames,
                "Could not initialize the WASAPI loopback buffer");
        IAudioCaptureClient *rawCapture=nullptr;
        const auto service=client_->GetService(IID_PPV_ARGS(&rawCapture));
        capture_.reset(rawCapture);
        require(SUCCEEDED(service),"Could not open the WASAPI loopback packet reader");
        require(SUCCEEDED(client_->Start()),"Could not start the WASAPI loopback packet reader");
    }

    ~RenderLoopback() {client_->Stop();}

    bool poll() {
        const auto start=steadyNs(std::chrono::steady_clock::now());
        const auto drainAge=lastDrainNs ? start-lastDrainNs : 0;
        if(drainAge>state_.maxDrainAgeNs){
            state_.maxDrainAgeNs=drainAge;
            state_.maxDrainStartNs=lastDrainNs;
            state_.maxDrainEndNs=start;
        }
        const auto drained=[&]{
            lastDrainNs=steadyNs(std::chrono::steady_clock::now());
            return true;
        };
        for(unsigned read=0;read<128;++read){
            UINT32 pending=0;
            if(FAILED(capture_->GetNextPacketSize(&pending)))return false;
            if(!pending)return drained();
            BYTE *samples=nullptr;
            UINT32 frames=0;
            DWORD flags=0;
            UINT64 position=0,qpc100ns=0;
            const auto packet=capture_->GetBuffer(&samples,&frames,&flags,&position,&qpc100ns);
            if(packet==AUDCLNT_S_BUFFER_EMPTY)return drained();
            if(FAILED(packet))return false;
            // Discard sample data immediately. Only packet metadata is observed.
            if(FAILED(capture_->ReleaseBuffer(frames)))return false;
            if(frames)state_.packets.observe(position,frames,flags,qpc100ns,start,drainAge);
        }
        return false;
    }

    void beginMeasurement() noexcept {
        state_.packets={};
        state_.maxDrainAgeNs=state_.maxDrainStartNs=state_.maxDrainEndNs=0;
    }

    const LoopbackSnapshot &snapshot() const noexcept {return state_;}

private:
    ComInterface<IAudioClient> client_;
    ComInterface<IAudioCaptureClient> capture_;
    LoopbackSnapshot state_;
    std::uint64_t lastDrainNs=0;
};

class LoopbackCollector {
public:
    explicit LoopbackCollector(std::string endpoint) {
        std::promise<void> started;
        auto ready=started.get_future();
        worker_=std::jthread([this,endpoint=std::move(endpoint),started=std::move(started)]
                             (std::stop_token stop) mutable {
            bool initialized=false;
            try {
                require(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),
                        "Loopback collector COM initialization failed");
                struct Apartment {~Apartment(){CoUninitialize();}} apartment;
                RenderLoopback reader(endpoint);
                publish(reader.snapshot());
                started.set_value();
                initialized=true;
                bool inMeasurement=false;
                std::uint64_t reportedAnomalies=0;
                auto nextPublish=std::chrono::steady_clock::now();
                while(!stop.stop_requested()){
                    if(!inMeasurement && measure_.load(std::memory_order_acquire)){
                        inMeasurement=true;
                        reader.beginMeasurement();
                        reportedAnomalies=0;
                    }
                    if(!reader.poll()){
                        failed_.store(true,std::memory_order_release);
                        break;
                    }
                    const auto now=std::chrono::steady_clock::now();
                    const auto &state=reader.snapshot();
                    if(now>=nextPublish || state.packets.anomalyCount!=reportedAnomalies){
                        publish(state);
                        reportedAnomalies=state.packets.anomalyCount;
                        nextPublish=now+std::chrono::milliseconds(250);
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                publish(reader.snapshot());
            } catch(...) {
                if(!initialized)started.set_exception(std::current_exception());
                else failed_.store(true,std::memory_order_release);
            }
        });
        ready.get();
    }

    void beginMeasurement() noexcept {measure_.store(true,std::memory_order_release);}
    bool healthy() const noexcept {return !failed_.load(std::memory_order_acquire);}
    void finish() {
        worker_.request_stop();
        worker_.join();
    }
    LoopbackSnapshot snapshot() const {
        const std::lock_guard lock(mutex_);
        return snapshot_;
    }

private:
    void publish(const LoopbackSnapshot &state) {
        const std::lock_guard lock(mutex_);
        snapshot_=state;
    }

    std::atomic<bool> measure_{false},failed_{false};
    mutable std::mutex mutex_;
    LoopbackSnapshot snapshot_;
    // Destroy and join the reader before the snapshot and atomics.
    std::jthread worker_;
};

struct CallbackOverruns {
    struct Sample {
        std::uint64_t callback=0,startNs=0,renderNs=0,observerNs=0;
        unsigned frames=0;
        DWORD thread=0;
        std::optional<std::uint64_t> renderCycles;
    };
    // One callback writer. Published entries stay immutable for the control
    // reader, and the total remains available if the preallocated table fills.
    std::array<Sample,64> samples{};
    std::atomic<std::uint64_t> count{0},onTimeCycles{0},onTimeCycleSamples{0};
    std::atomic<DWORD> lastThreadId{0};
    std::atomic<std::uint64_t> threadChanges{0};
    void record(const Sample &sample,double rate) noexcept {
        if(!sample.frames)return;
        const auto previous=lastThreadId.load(std::memory_order_relaxed);
        if(previous!=sample.thread){
            if(previous)threadChanges.fetch_add(1,std::memory_order_relaxed);
            lastThreadId.store(sample.thread,std::memory_order_release);
        }
        const double budget=double(sample.frames)*1e9/rate;
        if(double(sample.renderNs)+double(sample.observerNs)<=budget){
            if(sample.renderCycles){
                onTimeCycles.fetch_add(*sample.renderCycles,std::memory_order_relaxed);
                onTimeCycleSamples.fetch_add(1,std::memory_order_relaxed);
            }
            return;
        }
        const auto index=count.load(std::memory_order_relaxed);
        if(index<samples.size())samples[index]=sample;
        count.store(index+1,std::memory_order_release);
    }
    json report() const {
        const auto total=count.load(std::memory_order_acquire);
        const auto saved=std::min<std::uint64_t>(total,samples.size());
        auto events=json::array();
        for(std::size_t i=0;i<saved;++i){
            const auto &s=samples[i];
            events.push_back({{"callback",s.callback},{"steadyStartNs",s.startNs},{"frames",s.frames},
                {"renderWallNs",s.renderNs},{"observerWallNs",s.observerNs},{"threadId",s.thread},
                {"renderThreadCycles",s.renderCycles?json(*s.renderCycles):json(nullptr)}});
        }
        const auto thread=lastThreadId.load(std::memory_order_acquire);
        return {{"overrunsInObserverWindow",total},{"omitted",total-saved},{"events",std::move(events)},
            {"lastAudioThreadId",thread?json(thread):json(nullptr)},
            {"audioThreadChanges",threadChanges.load(std::memory_order_relaxed)},
            {"onTimeRenderCycleSum",onTimeCycles.load(std::memory_order_relaxed)},
            {"onTimeRenderCycleSamples",onTimeCycleSamples.load(std::memory_order_relaxed)}};
    }
};
struct CallbackWindows {
    struct Window {
        std::uint64_t startNs=0,endNs=0;
        DWORD thread=0;
        unsigned frames=0;
    };
    // Allocated before the device starts. Only the audio thread writes these
    // entries. The owner reads and serializes them after stopping the device.
    std::vector<Window> entries;
    void record(std::uint64_t sequence,Window window) noexcept {
        if(sequence && sequence<=entries.size())entries[sequence-1]=window;
    }
    struct Coverage {
        std::uint64_t recorded=0, omitted=0, invalid=0;
        bool complete() const noexcept {return recorded && !omitted && !invalid;}
    };
    Coverage write(std::ostream &out,std::uint64_t completed,
                   std::uint64_t measurementStart,std::uint64_t measurementEnd) const {
        const auto count=std::min<std::uint64_t>(completed,entries.size());
        Coverage coverage{};
        coverage.omitted=completed-count;
        out<<"callback,threadId,frames,steadyStartNs,steadyRenderEndNs\n";
        std::uint64_t previousEnd=0;
        for(std::uint64_t i=0;i<count;++i){
            const auto &window=entries[i];
            if(!window.thread || !window.frames || window.endNs<window.startNs ||
               !window.startNs || window.startNs<previousEnd){
                ++coverage.invalid;
                continue;
            }
            previousEnd=window.endNs;
            if(window.startNs>=measurementEnd || window.endNs<=measurementStart)continue;
            out<<i+1<<','<<window.thread<<','<<window.frames<<','<<window.startNs<<','<<window.endNs<<'\n';
            ++coverage.recorded;
        }
        return coverage;
    }
};
struct TempoPeakReference {
    unsigned block=0;
    std::vector<float> master,insert;
};
TempoPeakReference loadTempoPeakReference(const std::filesystem::path &path,const json &scene,
    unsigned rate,unsigned block,std::uint64_t loopFrames) {
    std::ifstream input(path,std::ios::binary);
    require(bool(input),"Tempo peak reference could not be opened");
    const auto ref=json::parse(input);
    require(ref.at("status")=="reference-complete" && ref.at("mode")=="offline-reference" &&
            ref.at("engineRate")==rate && ref.at("blockFrames")==block && ref.at("tempoLoopFrames")==loopFrames &&
            ref.at("tempoRatio")==scene.at("tempoRatio") && ref.at("sources")==scene.at("sources"),
            "Tempo peak reference has different audio settings or source");
    const auto &master=ref.at("masterPeakByBlock");
    const auto &insert=ref.at("lastSegmentInsertPeakByBlock");
    const auto complete=ref.at("renderedFrames").get<std::uint64_t>()/block;
    require(master.is_array() && insert.is_array() && complete && master.size()==insert.size() &&
            master.size()<=1000000 && complete<=master.size(),"Tempo peak reference has incomplete blocks");
    TempoPeakReference result;
    result.block=block;
    result.master.reserve(std::size_t(complete));
    result.insert.reserve(std::size_t(complete));
    for(std::size_t i=0;i<complete;++i){
        const auto m=master[i].get<float>(),s=insert[i].get<float>();
        require(std::isfinite(m) && std::isfinite(s) && m>=0 && s>=0,"Invalid tempo reference peak");
        result.master.push_back(m);result.insert.push_back(s);
    }
    return result;
}
struct Watch final:AudioCallbackObserver {
    static constexpr float signalThreshold=1e-7f;
    struct Source {
        IInstrument *instrument=nullptr;
        std::size_t bus=0;
        unsigned scheduledVoices=0;
        std::atomic<unsigned> maxVoices{0};
        std::atomic<float> peak{0};
    };
    probe::Allocations heap;
    std::atomic<std::uint64_t> callbacks{0},nonfinite{0};std::atomic<unsigned> maxVoices{0};
    std::atomic<float> masterPeak{0};
    std::array<Source,32> sources{};
    AudioEngine *engine=nullptr;
    unsigned count=0;
    // The tempo scene has no intentional rests. These counters have one
    // audio-thread writer and are read only after stopping the device.
    struct LowSignalBlock {
        std::uint64_t callback=0,begin=0;
        std::uint32_t frames=0;
        float insertPeak=0,masterPeak=0;
    };
    const TempoPeakReference *tempoReference=nullptr;
    struct ReferenceMismatch {
        std::uint64_t begin=0;
        float master=0,insert=0,expectedMaster=0,expectedInsert=0;
    };
    std::array<ReferenceMismatch,16> firstReferenceMismatches{};
    std::uint64_t comparedBlocks=0,uncoveredBlocks=0,mismatchedBlocks=0;
    unsigned sustainedVoices=0;
    std::array<LowSignalBlock,32> firstLowSignalBlocks{};
    std::atomic<unsigned> publishedLowSignalBlocks{0};
    std::atomic<bool> stopping{false};
    bool renderingRequested=false;
    std::uint64_t endFrame=0,skippedStopFrames=0,nonAdvancingCallbacks=0,silentCallbacks=0,incompleteVoiceCallbacks=0;
    double traceRate=0; // Set while stopped. No extra clock calls when disabled.
    CallbackOverruns overruns;
    CallbackWindows windows;
    std::uint64_t renderStartNs=0;
    ULONG64 renderStartCycles=0;
    bool renderStartCyclesValid=false;
    static std::uint64_t nowNs() noexcept {
        return steadyNs(std::chrono::steady_clock::now());
    }
    void previewClock(const PreviewClockBlock &,std::uint64_t) noexcept override {renderingRequested=true;}
    void enter() noexcept override {
        renderingRequested=false;
        probe::enter(&heap);
        if(traceRate){
            renderStartCyclesValid=QueryThreadCycleTime(GetCurrentThread(),&renderStartCycles)!=FALSE;
            renderStartNs=nowNs();
        }
    }
    void compareTempoPeaks(std::uint64_t begin,unsigned frames,float master,float insert) noexcept {
        if(!tempoReference)return;
        const auto block=tempoReference->block;
        const auto index=begin/block;
        if(frames!=block || begin%block || index>=tempoReference->master.size()){
            ++uncoveredBlocks;
            return;
        }
        ++comparedBlocks;
        const auto expectedMaster=tempoReference->master[index],expectedInsert=tempoReference->insert[index];
        const auto matches=[](float actual,float expected){
            const auto tolerance=std::clamp(expected*1e-4f,1e-9f,1e-6f);
            return std::abs(actual-expected)<=tolerance;
        };
        if(!matches(master,expectedMaster) || !matches(insert,expectedInsert)){
            const auto mismatch=mismatchedBlocks++;
            if(mismatch<firstReferenceMismatches.size())
                firstReferenceMismatches[mismatch]={begin,master,insert,expectedMaster,expectedInsert};
        }
    }
    void leave(float *data,std::uint32_t frames) noexcept override {
        const auto renderEndNs=traceRate?nowNs():0;
        std::optional<std::uint64_t> renderCycles;
        if(traceRate && renderStartCyclesValid){
            ULONG64 end=0;
            if(QueryThreadCycleTime(GetCurrentThread(),&end) && end>=renderStartCycles)renderCycles=end-renderStartCycles;
        }
        unsigned voices=0;
        for(unsigned i=0;i<count;++i){
            auto &source=sources[i];
            const auto active=unsigned(source.instrument->logicalVoices());
            voices+=active;
            source.maxVoices.store(std::max(source.maxVoices.load(std::memory_order_relaxed),active),std::memory_order_relaxed);
            const auto peak=engine->busPeak(source.bus);
            if(std::isfinite(peak))source.peak.store(std::max(source.peak.load(std::memory_order_relaxed),peak),std::memory_order_relaxed);
        }
        maxVoices.store(std::max(maxVoices.load(std::memory_order_relaxed),voices),std::memory_order_relaxed);
        float peak=0;
        std::uint64_t invalid=0;
        for(std::size_t i=0;i<std::size_t(frames)*2;++i){
            const auto sample=data[i];
            data[i]=0;
            if(std::isfinite(sample))peak=std::max(peak,std::abs(sample));
            else ++invalid;
        }
        masterPeak.store(std::max(masterPeak.load(std::memory_order_relaxed),peak),std::memory_order_relaxed);
        if(invalid)nonfinite.fetch_add(invalid,std::memory_order_relaxed);
        if(sustainedVoices){
            const auto position=engine->capturePosition();
            // The backend still delivers silence during the explicit stop
            // handshake. Only that branch skips the preview-clock notification.
            if(!renderingRequested && stopping.load(std::memory_order_acquire) && position==endFrame)
                skippedStopFrames+=frames;
            else if(!renderingRequested || position!=endFrame+frames)++nonAdvancingCallbacks;
            else{
                const auto insert=engine->busPeak(sources.front().bus);
                compareTempoPeaks(endFrame,frames,peak,insert);
                if(peak<=signalThreshold){
                    const auto index=silentCallbacks++;
                    if(index<firstLowSignalBlocks.size()){
                        firstLowSignalBlocks[index]={callbacks.load(std::memory_order_relaxed)+1,
                            endFrame,frames,insert,peak};
                        publishedLowSignalBlocks.store(unsigned(index+1),std::memory_order_release);
                    }
                }
                if(voices!=sustainedVoices)++incompleteVoiceCallbacks;
            }
            endFrame=position;
        }
        const auto sequence=callbacks.fetch_add(1,std::memory_order_relaxed)+1;
        if(traceRate){
            const auto thread=GetCurrentThreadId();
            windows.record(sequence,{renderStartNs,renderEndNs,thread,frames});
            overruns.record({sequence,renderStartNs,renderEndNs-renderStartNs,
                nowNs()-renderEndNs,frames,thread,renderCycles},traceRate);
        }
        probe::leave();
    }
    json lowSignalReport(std::uint64_t loopFrames) const {
        auto result=json::array();
        const auto blockCount=publishedLowSignalBlocks.load(std::memory_order_acquire);
        for(unsigned i=0;i<blockCount;++i){
            const auto &block=firstLowSignalBlocks[i];
            result.push_back({{"callback",block.callback},{"projectStartFrame",block.begin},
                {"pass",block.begin/loopFrames},{"frameWithinLoop",block.begin%loopFrames},
                {"frames",block.frames},{"lastSegmentInsertPeak",block.insertPeak},{"masterPeak",block.masterPeak}});
        }
        return result;
    }
    json tempoReferenceReport() const {
        auto details=json::array();
        const auto limit=std::min<std::uint64_t>(mismatchedBlocks,firstReferenceMismatches.size());
        for(std::size_t i=0;i<limit;++i){
            const auto &block=firstReferenceMismatches[i];
            details.push_back({{"projectStartFrame",block.begin},{"masterPeak",block.master},
                {"lastSegmentInsertPeak",block.insert},{"expectedMasterPeak",block.expectedMaster},
                {"expectedLastSegmentInsertPeak",block.expectedInsert}});
        }
        return {{"comparedBlocks",comparedBlocks},{"uncoveredBlocks",uncoveredBlocks},
            {"mismatchedBlocks",mismatchedBlocks},{"firstMismatches",std::move(details)},
            {"peakTolerance","min(1e-6, max(1e-9, expectedPeak * 1e-4))"}};
    }
    json sourceReport() const {
        auto result=json::array();
        for(unsigned i=0;i<count;++i){
            const auto &source=sources[i];
            result.push_back({{"channel",i},{"insert",source.bus},{"scheduledLogicalVoices",source.scheduledVoices},
                {"maxLogicalVoices",source.maxVoices.load()},{"maxFiniteInsertPeak",source.peak.load()}});
        }
        return result;
    }
    bool sourcesProducedSignal() const noexcept {
        return std::all_of(sources.begin(),sources.begin()+count,[](const Source &source){
            return source.maxVoices.load()>=source.scheduledVoices && source.peak.load()>signalThreshold;
        });
    }
};
void renderTempoReference(AudioEngine &engine,const Document &document,json &report,
    const std::filesystem::path &output,unsigned voices,unsigned rate,unsigned block,double seconds) {
    require(rate>=8000 && rate<=384000 && block>=32 && block<=8192,"Invalid tempo reference audio settings");
    const auto frames=std::uint64_t(std::llround(seconds*rate));
    const auto blocks=(frames+block-1)/block;
    require(blocks<=1000000,"Tempo reference exceeds block report capacity");
    engine.setLoop(true);
    engine.prepare(document,std::filesystem::path(CW_SOURCE_DIR),rate,true);
    std::vector<float> stereo(std::size_t(block)*2);
    std::vector<float> masterPeaks,insertPeaks;
    masterPeaks.reserve(std::size_t(blocks));
    insertPeaks.reserve(std::size_t(blocks));
    std::uint64_t quiet=0;
    for(std::uint64_t offset=0;offset<frames;){
        const auto count=unsigned(std::min<std::uint64_t>(block,frames-offset));
        engine.process(stereo.data(),count);
        offset+=count;
        require(engine.capturePosition()==offset,"Tempo reference transport did not advance");
        require(engine.instrument(0)->logicalVoices()==voices,"Tempo reference lost an expected voice");
        float peak=0.f;
        for(std::size_t i=0;i<std::size_t(count)*2;++i){
            require(std::isfinite(stereo[i]),"Tempo reference contains nonfinite output");
            peak=std::max(peak,std::abs(stereo[i]));
        }
        masterPeaks.push_back(peak);
        insertPeaks.push_back(engine.busPeak(std::size_t(document.channels.front().mixer)));
        if(peak<=Watch::signalThreshold)++quiet;
    }
    engine.stopProcessing();
    const auto loopFrames=std::uint64_t(std::llround(document.loopEnd.value()*60/document.bpm*rate));
    for(const auto *key:{"physicalOutputMuted","driverUnderrunCounterAvailable","allocationCoverage","warmupSeconds"})
        report.erase(key);
    report["mode"]="offline-reference";
    report["status"]="reference-complete";
    report["engineRate"]=rate;
    report["blockFrames"]=block;
    report["renderedFrames"]=frames;
    report["tempoLoopFrames"]=loopFrames;
    report["lowSignalThreshold"]=Watch::signalThreshold;
    report["lowSignalBlocks"]=quiet;
    report["masterPeakByBlock"]=std::move(masterPeaks);
    report["lastSegmentInsertPeakByBlock"]=std::move(insertPeaks);
    report["referenceScope"]="Offline engine and source only; no device timing or real-time continuity claim. Entry i starts at i * blockFrames.";
    writeReport(output,report);
    std::cout<<"Tempo reference rendered "<<frames<<" frames across "<<blocks
             <<" blocks; "<<quiet<<" low-signal blocks"<<'\n';
}
json timing(const CallbackTiming::Snapshot &s){return {{"coherent",s.coherent},{"callbacks",s.callbacks},{"frames",s.frames},{"maxProcessingNs",s.maxNs},{"maxCallbackIntervalNs",s.maxIntervalNs},{"overBudgetCallbacks",s.overBudget},{"invalidSamples",s.invalid},{"maxLoad",s.maxLoad},{"p99LoadUpperBound",s.percentile(.99)},{"p999LoadUpperBound",s.percentile(.999)},{"histogramResolution",1./1024}};}
// Control-thread-only snapshots. Private commit can be summed; summed working
// sets may count shared pages more than once and are not physical RAM usage.
json processMemory(DWORD pid){
    json result={{"pid",pid},{"available",false}};
    const auto process=OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ,FALSE,pid);
    if(!process){result["error"]=GetLastError();return result;}
    struct Close{HANDLE value;~Close(){CloseHandle(value);}}close{process};
    PROCESS_MEMORY_COUNTERS_EX counters{};counters.cb=sizeof(counters);
    if(!K32GetProcessMemoryInfo(process,reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters),sizeof(counters))){result["error"]=GetLastError();return result;}
    result["available"]=true;result["privateCommitBytes"]=counters.PrivateUsage;result["workingSetBytes"]=counters.WorkingSetSize;result["peakWorkingSetBytes"]=counters.PeakWorkingSetSize;
    DWORD handles=0;if(GetProcessHandleCount(process,&handles))result["handles"]=handles;
    return result;
}
json memorySnapshot(){
    const auto self=GetCurrentProcessId();json result={{"host",processMemory(self)},{"children",json::array()},{"childInventoryAvailable",false}};
    const auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE){result["childInventoryError"]=GetLastError();return result;}
    struct Close{HANDLE value;~Close(){CloseHandle(value);}}close{snapshot};
    PROCESSENTRY32W entry{};entry.dwSize=sizeof(entry);
    if(!Process32FirstW(snapshot,&entry)){const auto error=GetLastError();if(error!=ERROR_NO_MORE_FILES){result["childInventoryError"]=error;return result;}}
    else {do{if(entry.th32ParentProcessID==self && entry.th32ProcessID!=self)result["children"].push_back(processMemory(entry.th32ProcessID));}while(Process32NextW(snapshot,&entry));const auto error=GetLastError();if(error!=ERROR_NO_MORE_FILES){result["childInventoryError"]=error;return result;}}
    result["childInventoryAvailable"]=true;return result;
}
struct MemoryWatch {
    std::uint64_t samples=0,incomplete=0,peakPrivate=0,peakWorkingSet=0;
    json initial,warmed,last;
    void observe(bool warm=false){
        auto snapshot=memorySnapshot();bool complete=snapshot["childInventoryAvailable"].get<bool>();std::uint64_t bytes=0,working=0;
        auto sum=[&](const json &process){const bool available=process["available"].get<bool>();complete&=available;if(available){bytes+=process["privateCommitBytes"].get<std::uint64_t>();working+=process["workingSetBytes"].get<std::uint64_t>();}};
        sum(snapshot["host"]);for(const auto &child:snapshot["children"])sum(child);
        snapshot["complete"]=complete;snapshot["summedPrivateCommitBytes"]=bytes;snapshot["summedWorkingSetBytes"]=working;
        if(!samples)initial=snapshot;if(warm)warmed=snapshot;last=std::move(snapshot);++samples;if(!complete)++incomplete;else{peakPrivate=std::max(peakPrivate,bytes);peakWorkingSet=std::max(peakWorkingSet,working);}
    }
    json report() const {return {{"samples",samples},{"incompleteSamples",incomplete},{"initial",initial},{"afterWarmup",warmed},{"last",last},{"peakObservedPrivateCommitBytes",peakPrivate},{"peakObservedSummedWorkingSetBytes",peakWorkingSet},{"scope","Control-thread snapshots of host and direct child processes; shared working-set pages may be counted repeatedly; not allocation, leak or lock proof"}};}
};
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
json notifications(const AudioDeviceEvents::Snapshot &s){return {{"started",s.started},{"stopped",s.stopped},{"unexpectedStops",s.unexpectedStops},{"rerouted",s.rerouted},{"interruptionBegan",s.interruptionBegan},{"interruptionEnded",s.interruptionEnded},{"unlocked",s.unlocked},{"scope","Miniaudio device lifecycle notifications; independent atomic counters, not a driver underrun counter"}};}
json renderPadding(const WasapiRenderPaddingSnapshot &s){
    return {{"samples",s.samples},{"zeroQueuedSamples",s.empty},{"belowNativePeriodSamples",s.belowPeriod},
        {"queryFailures",s.queryFailures},{"maxQueryNs",s.maximumQueryNs},
        {"minimumQueuedFrames",s.samples?json(s.minimumFrames):json(nullptr)},
        {"scope","WASAPI shared render queue queried after the application callback, before miniaudio submits its next data. Samples are observations, not distinct driver underruns."}};
}
const char *renderPaddingFailure(const WasapiRenderPaddingSnapshot &s) noexcept {
    if(!s.samples || s.queryFailures)return "WASAPI render padding observation incomplete";
    if(s.empty)return "WASAPI render queue observed empty";
    return nullptr;
}
struct CallbackProgress {
    std::uint64_t atMeasurementStart=0, atLastCheckpoint=0;
    void start(std::uint64_t count) noexcept { atMeasurementStart=atLastCheckpoint=count; }
    bool checkpoint(std::uint64_t count) noexcept {
        const bool advanced=count>atLastCheckpoint;
        atLastCheckpoint=count;
        return advanced;
    }
    std::uint64_t measuredCallbacks(std::uint64_t count) const noexcept {
        return count>atMeasurementStart ? count-atMeasurementStart : 0;
    }
};
void selfTest(){
    require(watchedHotplugEndpointState(DEVICE_STATE_NOTPRESENT,DEVICE_STATE_ACTIVE,true)==DEVICE_STATE_NOTPRESENT &&
            watchedHotplugEndpointState(DEVICE_STATE_ACTIVE,DEVICE_STATE_UNPLUGGED,false)==DEVICE_STATE_UNPLUGGED &&
            watchedHotplugEndpointState(DEVICE_STATE_ACTIVE,DEVICE_STATE_ACTIVE,true)==DEVICE_STATE_ACTIVE,
            "Hotplug state validation did not accept a selected-only loss and return");
    for(const bool watchCapture:{true,false}){
        bool rejected=false;
        try{(void)watchedHotplugEndpointState(DEVICE_STATE_NOTPRESENT,DEVICE_STATE_UNPLUGGED,watchCapture);}
        catch(const std::runtime_error &){rejected=true;}
        require(rejected,"A simultaneous capture and playback loss qualified as a selected-only hotplug");
    }
    LatencyMeasurement measured;
    measured.frames=137;
    measured.stable=true;
    LatencyMeasurement independent;
    independent.stable=true;
    independent.delays={135,137,141};
    const auto placement=verifyLoopbackPlacement(48000,48000,measured,independent);
    const auto &cases=placement["cases"];
    require(placement["passed"]==true && cases.size()==3 && cases[0]["clipStartFrame"]==0 &&
            cases[0]["trimFrames"]==137 && cases[1]["trimFrames"]==0 &&
            cases[0]["compensatedResidualFrames"]==json({-2,0,4}) &&
            cases[1]["compensatedResidualFrames"]==json({-2,0,4}) &&
            cases[2]["captureStartFrame"]==1000 && cases[2]["clipStartFrame"]==863 &&
            cases[2]["placementRoundingFrames"]==0 && cases[2]["compensatedResidualFrames"]==json({-2,0,4}),
            "Compensated placement lost the recorded pulse offsets or crop");
    const auto highRate=verifyLoopbackPlacement(192000,192000,measured,independent);
    require(highRate["passed"]==true && highRate["cases"][0]["trimFrames"]==137 &&
            highRate["cases"][1]["trimFrames"]==0,
            "High-rate recording compensation did not compile to the correct crop");
    for(const int direction:{-1,1}){
        independent.delays.fill(std::uint32_t(std::int64_t(measured.frames)+22*direction));
        const auto boundary=verifyLoopbackPlacement(44100,44100,measured,independent);
        require(boundary["passed"]==true && boundary["maximumResidualFrames"]==22,
                "Placement verification rejected a 44.1 kHz residual within half a millisecond");
        independent.delays.fill(std::uint32_t(std::int64_t(measured.frames)+23*direction));
        require(verifyLoopbackPlacement(44100,44100,measured,independent)["passed"]==false,
                "Placement verification accepted a 44.1 kHz residual above half a millisecond");
    }
    LatencyMeasurement zeroAdvance;
    zeroAdvance.stable=true;
    LatencyMeasurement zeroVerification;
    zeroVerification.stable=true;
    const auto fractional=verifyLoopbackPlacement(48000,48000,zeroAdvance,zeroVerification);
    require(fractional["passed"]==true && fractional["cases"][2]["clipStartFrame"]==1000 &&
            fractional["cases"][2]["placementRoundingFrames"]==0,
            "Zero compensation lost the armed frame for a fractional-beat playhead");
    independent.delays={137,137,162};
    require(verifyLoopbackPlacement(48000,48000,measured,independent)["passed"]==false,
            "Placement verification accepted an out-of-tolerance pulse");
    independent.delays={137,137,137};
    independent.inverted=true;
    require(verifyLoopbackPlacement(48000,48000,measured,independent)["passed"]==false,
            "Placement verification accepted a change of polarity");
    DeviceClockFit fit(48000);
    for(unsigned i=0;i<5;++i)fit.observe(WasapiClockSample{150000+48012*i,200000000+10000000*i});
    fit.observe(fit.last,true);
    fit.observe(std::nullopt);
    fit.observe(WasapiClockSample{9,260000000});
    require(fit.samples==5 && fit.unavailable==2 && fit.backwards==1 && fit.seconds()==4. &&
            std::abs(fit.unitsPerSecond()-48012.)<1e-9 && fit.slopeStandardError()<1e-9,
            "Duplex clock fit or invalid sample accounting failed");
    DeviceClockFit longFit(48000);
    constexpr unsigned clockSamples=9001;
    for(unsigned i=0;i<clockSamples;++i){
        // Pairs on either side of the midpoint have equal jitter, so it
        // contributes no slope. There are 4501 unit offsets with sum one.
        const int jitter=i%4==0?1:i%4==2?-1:0;
        longFit.observe(WasapiClockSample{std::uint64_t(150000+9602*int(i)+jitter),200000000ull+2000000ull*i});
    }
    const double expectedSquares=4501.-1./clockSamples;
    const double timeSquares=.2*.2*clockSamples*(double(clockSamples)*clockSamples-1)/12;
    const double expectedSlopeError=std::sqrt(expectedSquares/(clockSamples-2)/timeSquares);
    require(longFit.samples==clockSamples && std::abs(longFit.seconds()-1800.)<1e-9 &&
            std::abs(longFit.unitsPerSecond()-48010.)<1e-8 &&
            std::abs(longFit.sumSquaredResiduals-expectedSquares)<1e-3 &&
            std::abs(longFit.slopeStandardError()-expectedSlopeError)<1e-10,
            "Long duplex clock fit obscured sub-frame timing jitter");
    LoopbackPackets loopback;
    loopback.observe(1000,480,0,100,10000,1000);
    loopback.observe(1480,480,AUDCLNT_BUFFERFLAGS_SILENT,200,20000,1000);
    loopback.observe(2000,480,AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY,300,30000,8000);
    loopback.observe(2460,480,0,400,40000,1000);
    loopback.observe(0,480,AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR,0,50000,1000);
    loopback.observe(50,480,0,600,60000,1000);
    require(loopback.packets==6 && loopback.frames==2880 && loopback.discontinuities==1 &&
            loopback.badTimestamps==1 && loopback.missingFrames==40 &&
            loopback.overlappingPackets==1 && loopback.nextFrame==530,"WASAPI loopback packet accounting failed");
    const auto anomalies=loopback.anomalyReport();
    require(anomalies.size()==3 && anomalies[0]["expectedPosition"]==1960 &&
            anomalies[0]["deviceQpc100ns"]==300 && anomalies[0]["pollSteadyNs"]==30000 &&
            anomalies[0]["sinceLastDrainNs"]==8000 && anomalies[1]["expectedPosition"]==2480 &&
            anomalies[2]["flags"]==AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR,
            "WASAPI loopback anomaly lost its device and collector timing");
    for(unsigned i=0;i<40;++i)
        loopback.observe(1000+480*i,480,AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY,0,0,0);
    require(loopback.anomalyCount==43 && loopback.anomalyReport().size()==32,
            "WASAPI loopback anomaly report failed to bound its storage");
    CallbackProgress progress;
    progress.start(120);
    require(!progress.measuredCallbacks(120) && progress.checkpoint(121) &&
            !progress.checkpoint(121) && progress.checkpoint(130) &&
            progress.measuredCallbacks(130)==10,
            "Measured callback count lost the warmup boundary or stalled checkpoint");
    const auto absent=renderPadding({});
    const auto observed=renderPadding({7,2,4,1,8000,0});
    require(absent["minimumQueuedFrames"].is_null() && observed["minimumQueuedFrames"]==0 &&
        observed["samples"]==7 && observed["zeroQueuedSamples"]==2 && observed["belowNativePeriodSamples"]==4 &&
        observed["queryFailures"]==1 && observed["maxQueryNs"]==8000,"Render padding report conflated empty queue and unavailable measurements");
    require(renderPaddingFailure({}) && renderPaddingFailure({7,0,0,1,8000,512}) &&
        renderPaddingFailure({7,1,1,0,8000,0}) && !renderPaddingFailure({7,0,2,0,8000,128}),
        "Render padding acceptance did not distinguish incomplete, empty and non-empty observations");
    AudioDeviceEvents events;
    for(auto event:{AudioDeviceEvent::Started,AudioDeviceEvent::Stopped,AudioDeviceEvent::Rerouted,AudioDeviceEvent::InterruptionBegan,AudioDeviceEvent::InterruptionEnded,AudioDeviceEvent::Unlocked})events.record(event);
    events.record(AudioDeviceEvent::Stopped,true);events.record(static_cast<AudioDeviceEvent>(99));
    const auto ev=events.snapshot();require(ev.started==1 && ev.stopped==2 && ev.unexpectedStops==1 && ev.rerouted==1 && ev.interruptionBegan==1 && ev.interruptionEnded==1 && ev.unlocked==1,"Device lifecycle counters or planned-stop classification wrong");
    const auto memory=memorySnapshot();require(memory["host"]["available"].get<bool>() && memory["host"]["pid"]==GetCurrentProcessId() && memory["host"]["privateCommitBytes"].get<std::uint64_t>()>0,"Host memory observation failed");MemoryWatch watch;watch.observe();watch.observe(true);require(watch.samples==2 && !watch.warmed.is_null() && watch.report()["peakObservedPrivateCommitBytes"].get<std::uint64_t>()>0,"Memory checkpoint aggregation failed");
    CallbackTiming stats;stats.record(480,48000,1000000);stats.record(480,48000,20000000);stats.record(0,48000,1);
    const auto s=stats.snapshot();require(s.coherent && s.callbacks==2 && s.frames==960 && s.overBudget==1 && s.invalid==1,"Timing counters wrong");require(s.percentile(.5)>=.1 && s.percentile(.5)<.102 && s.percentile(.999)==2,"Timing percentile wrong");
    probe::Allocations heap;auto *outside=::operator new(17);::operator delete(outside);require(heap.allocations==0,"Unscoped allocation counted");
    probe::enter(&heap);auto *a=::operator new(33);auto *b=::operator new[](67,std::align_val_t(64));auto *c=::operator new(19,std::nothrow);::operator delete(a);::operator delete[](b,std::align_val_t(64));::operator delete(c,std::nothrow);probe::leave();
    require(heap.allocations==3 && heap.deallocations==3 && heap.bytes==119,"Scoped new/delete tracing wrong");std::cout<<"Realtime probe self-test PASS: timing and executable-local C++ allocation scope\n";
    Watch observer;
    float rendered[]{.5f,-.75f,NAN,INFINITY};
    observer.enter();
    observer.leave(rendered,2);
    require(std::all_of(std::begin(rendered),std::end(rendered),[](float sample){return sample==0;}) &&
        observer.masterPeak==.75f && observer.nonfinite==2 && observer.callbacks==1 &&
        observer.heap.allocations==0 && observer.heap.deallocations==0,"Probe must inspect actual samples before silencing device output");
    CallbackOverruns overruns;
    probe::Allocations traceHeap;
    probe::enter(&traceHeap);
    overruns.record({1,100,9000000,1000000,480,12,20},48000);
    for(unsigned i=0;i<66;++i)
        overruns.record({i+2,200+i,9800000,300000,480,12,std::nullopt},48000);
    overruns.record({68,300,9000000,1000000,480,27,std::nullopt},48000);
    probe::leave();
    const auto trace=overruns.report();
    require(trace["lastAudioThreadId"]==27 && trace["audioThreadChanges"]==1 &&
        CallbackOverruns{}.report()["lastAudioThreadId"].is_null(),
        "Callback thread identity must be available even without an overrun");
    const auto anchor=callbackClockAnchor();
    require(anchor.is_object() && anchor["qpcFrequencyHz"].get<std::int64_t>()>0 &&
        anchor["qpcBefore"].get<std::int64_t>()<=anchor["qpcAfter"].get<std::int64_t>() &&
        anchor["steadyNs"].get<std::uint64_t>()>0,"Callback clock anchor unavailable or invalid");
    require(trace["overrunsInObserverWindow"]==66 && trace["omitted"]==2 &&
        trace["onTimeRenderCycleSum"]==20 && trace["onTimeRenderCycleSamples"]==1 &&
        trace["events"].size()==64 && trace["events"][0]["callback"]==2 &&
        trace["events"][63]["callback"]==65 && trace["events"][0]["renderThreadCycles"].is_null() &&
        traceHeap.allocations==0 && traceHeap.deallocations==0,"Callback overrun trace lost ordering, misclassified a budget or allocated");
    CallbackWindows windows;
    windows.entries.resize(4);
    probe::enter(&traceHeap);
    windows.record(1,{10,20,5,256});
    windows.record(2,{30,40,5,256});
    windows.record(3,{50,60,6,128});
    windows.record(4,{70,80,6,128});
    windows.record(5,{90,100,6,256});
    probe::leave();
    std::ostringstream csv;
    const auto coverage=windows.write(csv,4,35,70);
    require(coverage.complete() && coverage.recorded==2 &&
        csv.str()=="callback,threadId,frames,steadyStartNs,steadyRenderEndNs\n2,5,256,30,40\n3,6,128,50,60\n" &&
        !traceHeap.allocations && !traceHeap.deallocations,"Callback DSP intervals lost order, thread, boundary or allocated");
    const auto overflow=windows.write(csv,5,35,70);
    require(overflow.omitted==1 && !overflow.complete(),"Incomplete callback interval capture was accepted");
    windows.entries[1].endNs=25;
    require(windows.write(csv,4,35,70).invalid==1,"Invalid callback interval was accepted");
}
}
int main(int argc,char **argv){
    json report={{"schemaVersion",6},{"status","preparing"},{"physicalOutputMuted",true},{"driverUnderrunCounterAvailable",false},{"allocationCoverage","Executable-linked C++ new/delete in WASAPI callback only; excludes malloc, HeapAlloc, DLL-local allocations, worker processes and locks"}};
    std::filesystem::path output;try{
        if(argc==2 && std::string(argv[1])=="--self-test"){selfTest();return 0;}
        double seconds=10,warmup=2;unsigned rate=48000,buffer=256;std::string scene="mixed-isolated";std::filesystem::path worker=CW_APP_PATH;
        std::filesystem::path soundfont=std::filesystem::path(CW_SOURCE_DIR)/"resources/soundfonts/UprightPianoKW-small.sf2";
        std::filesystem::path rasterTone=L"C:/Program Files/Common Files/VST3/RasterTone.vst3";
        std::filesystem::path magical8bit=L"C:/Program Files/Common Files/VST3/Magical8bitPlug2/Magical8bitPlug2.vst3";
        std::string clockInput,clockOutput;
        std::filesystem::path tempoSource,tempoCompareReference;
        std::optional<double> tempoRatio;
        std::optional<unsigned> tempoLoopBeats;
        bool tempoReference=false;
        std::filesystem::path latencyProfilesPath;
        std::string wiredOutputChannel;
        std::string hotplugEndpoint;
        unsigned wiredInputChannel=0;
        std::optional<unsigned> wiredPulseSpacing;
        bool duplexClock=false,restartDuplexClock=false,wiredLoopback=false,endpointLoss=false,verifyPlacement=false,durationSpecified=false;
        bool list=false,traceOverruns=false,traceWindows=false,observePadding=false,observeLoopback=false;for(int i=1;i<argc;++i){const std::string arg=argv[i];auto next=[&](){require(i+1<argc,"Missing probe argument");return std::string(argv[++i]);};
            if(arg=="--duplex-clock" || arg=="--duplex-clock-restart"){
                duplexClock=true;
                restartDuplexClock=arg=="--duplex-clock-restart";
            }else if(arg=="--wired-loopback")wiredLoopback=true;
            else if(arg=="--duplex-endpoint-loss")endpointLoss=true;
            else if(arg=="--duplex-hotplug"){
                hotplugEndpoint=next();
                require(hotplugEndpoint=="capture" || hotplugEndpoint=="playback",
                        "--duplex-hotplug requires capture or playback");
            }
            else if(arg=="--verify-placement")verifyPlacement=true;
            else if(arg=="--latency-profiles")latencyProfilesPath=pathFromUtf8(next());
            else if(arg=="--input-channel"){
                const auto channel=next();
                require(channel=="1" || channel=="2","Input channel must be 1 or 2");
                wiredInputChannel=unsigned(channel[0]-'0');
            }else if(arg=="--output-channel")wiredOutputChannel=next();
            else if(arg=="--pulse-spacing"){
                const auto value=next();
                unsigned spacing=0;
                const auto end=value.data()+value.size();
                const auto parsed=std::from_chars(value.data(),end,spacing);
                require(parsed.ec==std::errc{} && parsed.ptr==end && spacing,"Pulse spacing must be a positive integer in seconds");
                wiredPulseSpacing=spacing;
            }else if(arg=="--duration"){
                seconds=std::stod(next());
                durationSpecified=true;
            }else if(arg=="--tempo-source")tempoSource=pathFromUtf8(next());
            else if(arg=="--tempo-ratio"){
                const auto ratio=next();
                require(ratio=="0.5" || ratio=="1" || ratio=="2","Tempo ratio must be 0.5, 1 or 2");
                tempoRatio=std::stod(ratio);
            }else if(arg=="--tempo-loop-beats"){
                const auto value=next();
                unsigned beats=0;
                const auto end=value.data()+value.size();
                const auto parsed=std::from_chars(value.data(),end,beats);
                require(parsed.ec==std::errc{} && parsed.ptr==end && beats>=1 && beats<=128,
                        "Tempo loop length must be 1 to 128 beats");
                tempoLoopBeats=beats;
            }else if(arg=="--tempo-reference")tempoReference=true;
            else if(arg=="--tempo-compare-reference")tempoCompareReference=pathFromUtf8(next());
            else if(arg=="--report")output=pathFromUtf8(next());else if(arg=="--warmup")warmup=std::stod(next());else if(arg=="--sample-rate")rate=unsigned(std::stoul(next()));else if(arg=="--buffer")buffer=unsigned(std::stoul(next()));else if(arg=="--scene")scene=next();else if(arg=="--worker")worker=pathFromUtf8(next());else if(arg=="--soundfont")soundfont=pathFromUtf8(next());else if(arg=="--raster-vst3")rasterTone=pathFromUtf8(next());else if(arg=="--magical-vst3")magical8bit=pathFromUtf8(next());else if(arg=="--list-devices")list=true;else if(arg=="--trace-callback-overruns")traceOverruns=true;else if(arg=="--trace-callback-windows")traceWindows=true;else if(arg=="--observe-render-padding")observePadding=true;else if(arg=="--observe-loopback-packets")observeLoopback=true;else if(arg=="--input-endpoint")clockInput=next();else if(arg=="--output-endpoint")clockOutput=next();else throw std::runtime_error("Unknown probe argument: "+arg);
        }
        require(!output.empty(),"Supply --report path");require(std::isfinite(seconds) && seconds>=1 && seconds<=86400 && std::isfinite(warmup) && warmup>=0 && warmup<=60,"Invalid probe duration");const bool tempoScene=scene=="tempo-sampler";
        require(scene=="builtin" || scene=="mixed-isolated" || tempoScene,"Unknown probe scene");
        require(tempoScene==!tempoSource.empty() &&
                (tempoScene || (!tempoRatio && !tempoLoopBeats && !tempoReference && tempoCompareReference.empty())),
                "The tempo-sampler scene requires --tempo-source and accepts tempo reference and loop options");
        require(!tempoReference || (tempoCompareReference.empty() && !observePadding && !observeLoopback && !traceOverruns && !traceWindows &&
                 clockInput.empty() && clockOutput.empty()),"Tempo reference does not open a WASAPI device");
        require(!tempoScene || (!wiredLoopback && !duplexClock && !endpointLoss && hotplugEndpoint.empty() && !list),
                "The tempo-sampler scene requires playback");
        require(unsigned(wiredLoopback)+unsigned(duplexClock)+unsigned(endpointLoss)+unsigned(!hotplugEndpoint.empty())+
                unsigned(list)<=1,"Choose only one device inspection mode");
        require(wiredLoopback || (!wiredInputChannel && wiredOutputChannel.empty() && !wiredPulseSpacing),
                "Channel and pulse options require --wired-loopback");
        require(!wiredLoopback || !durationSpecified,"Use --pulse-spacing to set the wired loopback capture length");
        require(wiredLoopback || !verifyPlacement,"--verify-placement requires --wired-loopback");
        require(duplexClock || latencyProfilesPath.empty(),"--latency-profiles requires duplex clock inspection");
        traceOverruns|=traceWindows;
        const auto comResult=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);require(SUCCEEDED(comResult),"Probe COM initialization failed");struct Com{~Com(){CoUninitialize();}}comScope;
        if(!tempoReference){
            report["devices"]=json::array();
            for(const auto &device:MiniaudioBackend::outputs())
                report["devices"].push_back({{"id",device.id},{"name",device.name},{"default",device.isDefault}});
        }
        if(list){
            report["captureDevices"]=json::array();
            for(const auto &device:MiniaudioBackend::inputs())
                report["captureDevices"].push_back({{"id",device.id},{"name",device.name},{"default",device.isDefault}});
            report["status"]="inventory";writeReport(output,report);std::cout<<report.dump(2)<<"\n";return 0;
        }
        if(wiredLoopback)return inspectWiredLoopback(report,output,clockInput,clockOutput,rate,buffer,wiredInputChannel,
                                                    wiredOutputChannel,wiredPulseSpacing.value_or(15),verifyPlacement);
        if(endpointLoss)return inspectDuplexEndpointLoss(report,output,clockInput,clockOutput,rate,buffer);
        if(!hotplugEndpoint.empty())return inspectDuplexHotplug(report,output,clockInput,clockOutput,rate,buffer,
            durationSpecified?seconds:60.,hotplugEndpoint=="capture");
        if(duplexClock)return inspectDuplexClocks(report,output,std::move(clockInput),std::move(clockOutput),
                                                 rate,buffer,seconds,restartDuplexClock,latencyProfilesPath);
        report["scene"]=scene;report["requestedSeconds"]=seconds;report["warmupSeconds"]=warmup;report["requestedRate"]=rate;report["requestedBuffer"]=buffer;report["workerExecutable"]=pathToUtf8(worker);
        SYSTEM_INFO system{};GetSystemInfo(&system);report["logicalProcessors"]=system.dwNumberOfProcessors;std::array<char,256> cpu{};DWORD cpuBytes=DWORD(cpu.size());if(RegGetValueA(HKEY_LOCAL_MACHINE,"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0","ProcessorNameString",RRF_RT_REG_SZ,nullptr,cpu.data(),&cpuBytes)==ERROR_SUCCESS)report["cpu"]=cpu.data();
        Document d;d.bpm=120;d.channels[0].asset=pathToUtf8(soundfont);d.channels[0].mixer=1;
        if(scene=="mixed-isolated"){
            require(std::filesystem::exists(worker),"Probe worker unavailable");const auto bin=worker.parent_path();
            const std::array plugins={bin/"CentweaveTestSynth.clap",rasterTone,magical8bit};
            for(const auto &path:plugins){require(std::filesystem::exists(path),"Required stability plugin is missing");Channel channel;channel.id=newId();channel.kind=path.extension()==L".clap"?"clap":"vst3";channel.asset=pathToUtf8(path);channel.name=pathToUtf8(path.stem());channel.mixer=int(d.channels.size()+1);d.channels.push_back(channel);}
            d.mixer[2].effects.push_back({"probe-effect",pathToUtf8(plugins[0]),{},0,true});
        }
        d.mixer[1].eqEnabled=true;d.mixer[1].eq[1].gainDb=2;d.mixer[1].reverbEnabled=true;d.mixer[1].reverbMix=.1;d.mixer[0].limiterEnabled=true;d.mixer[0].limiterLookaheadMs=1;
        MemoryWatch memory;Watch observer;AudioEngine engine;
        d.patterns[0].notes.clear();
        unsigned total=0;
        constexpr unsigned tempoVoices=8;
        if(tempoScene){
            const auto source=std::filesystem::absolute(tempoSource);
            require(std::filesystem::is_regular_file(source),"Tempo sampler fixture is missing");
            const auto ratio=tempoRatio.value_or(.5);
            d.bpm=120*ratio;
            auto &channel=d.channels.front();
            channel.kind="sampler";
            channel.asset=pathToUtf8(source);
            channel.sampler.tempoSync=true;
            channel.sampler.sourceBpm=120;
            channel.sampler.tempoVoices=tempoVoices;
            channel.sampler.loop=true;
            channel.sampler.rootHz=440;
            channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;
            channel.sampler.sustain=1;
            d.loopRange=true;
            d.loopEnd=Beat(tempoLoopBeats.value_or(32));
            observer.sources[0].scheduledVoices=observer.sustainedVoices=total=tempoVoices;
            for(unsigned i=0;i<tempoVoices;++i){
                const auto hz=440*std::exp2(double(i%3)/12);
                d.patterns[0].notes.push_back({newId(),Beat(0),d.loopEnd,Pitch{PitchBinding::AbsoluteHz,hz},.0625,channel.id});
            }
            report["tempoRatio"]=ratio;
            report["tempoLoopBeats"]=d.loopEnd.numerator;
        }else for(std::size_t channel=0;channel<d.channels.size();++channel){const unsigned count=scene=="builtin"?128:channel==0?64:channel==1?32:16;
            observer.sources[channel].scheduledVoices=count;
            for(unsigned i=0;i<count;++i){const auto hz=standardHz(48+i%36)*std::exp2((int(i%7)-3)*13./1200);d.patterns[0].notes.push_back({newId(),Beat(0),Beat(8),Pitch{PitchBinding::AbsoluteHz,hz},.25,d.channels[channel].id});++total;}}
        d.clips[0].channelId.clear();d.clips[0].length=tempoScene?d.loopEnd:Beat(8);report["scheduledLogicalVoices"]=total;report["sources"]=json::array();for(const auto &channel:d.channels)report["sources"].push_back({{"kind",channel.kind},{"asset",channel.asset}});
        if(tempoReference){
            renderTempoReference(engine,d,report,output,total,rate,buffer,seconds);
            return 0;
        }
        std::optional<TempoPeakReference> referencePeaks;
        MiniaudioBackend device(engine,{clockOutput,rate,buffer});
        report["bridgeFramesPerInstance"]=device.pluginBridgeFrames();
        engine.setLoop(true);
        engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),device.sampleRate(),false,
            scene=="mixed-isolated"?worker:std::filesystem::path{},device.pluginBridgeFrames());
        const auto *tempoSampler=tempoScene?dynamic_cast<const SamplerInstrument *>(engine.instrument(0)):nullptr;
        require(!tempoScene || tempoSampler,"Tempo scene did not create its sampler");
        const auto tempoLoopFrames=tempoScene?std::uint64_t(
            std::llround(d.loopEnd.value()*60/d.bpm*device.sampleRate())):0;
        if(!tempoCompareReference.empty()){
            referencePeaks=loadTempoPeakReference(tempoCompareReference,report,
                unsigned(device.sampleRate()),buffer,tempoLoopFrames);
            require(double(referencePeaks->master.size())*buffer>=(seconds+warmup)*device.sampleRate(),
                    "Tempo peak reference is shorter than the requested device render");
            observer.tempoReference=&*referencePeaks;
            report["tempoReferenceFile"]=pathToUtf8(std::filesystem::absolute(tempoCompareReference));
        }
        report["workerSchedulers"]=json::array();for(std::size_t i=0;i<d.channels.size();++i)if(auto flags=isolatedSchedulingFlags(*engine.instrument(i)))report["workerSchedulers"].push_back({{"channel",i},{"flags",*flags}});
        for(std::size_t bus=0;bus<d.mixer.size();++bus)for(std::size_t slot=0;slot<d.mixer[bus].effects.size();++slot)if(auto flags=isolatedSchedulingFlags(*engine.effect(bus,slot)))report["workerSchedulers"].push_back({{"bus",bus},{"slot",slot},{"flags",*flags}});
        observer.engine=&engine;
        if(traceOverruns)observer.traceRate=device.sampleRate();
        if(traceWindows){
            const auto expected=std::ceil((seconds+warmup+2)*device.sampleRate()/std::max(1u,buffer/2));
            observer.windows.entries.resize(std::size_t(std::min(4000000.,expected+2048)));
        }
        observer.count=unsigned(d.channels.size());
        for(unsigned i=0;i<observer.count;++i){
            observer.sources[i].instrument=engine.instrument(i);
            observer.sources[i].bus=std::size_t(d.channels[i].mixer);
        }
        device.attachObserver(&observer);device.enableTiming(true);
        report["endpoint"]=device.outputEndpoint();report["device"]=device.name();report["engineRate"]=device.sampleRate();report["nativeRate"]=device.nativeSampleRate();report["nativePeriodFrames"]=device.period();report["engineLatencyFrames"]=engine.latencyFrames();report["status"]="running";memory.observe();report["memory"]=memory.report();
        report["callbackOverrunTraceEnabled"]=traceOverruns;
        report["callbackWindowsEnabled"]=traceWindows;
        if(traceOverruns){
            report["callbackTraceClock"]={{"processId",GetCurrentProcessId()},
                {"anchor",callbackClockAnchor()},{"measurementStartSteadyNs",nullptr},
                {"measurementEndSteadyNs",nullptr}};
        }
        report["renderPaddingObservationEnabled"]=observePadding;
        report["loopbackPacketObservationEnabled"]=observeLoopback;
        std::optional<LoopbackCollector> loopback;
        if(observeLoopback)loopback.emplace(device.outputEndpoint());
        auto writeCheckpoint=[&]{
            const auto mmcss=device.wasapiCallbackMmcss();
            report["wasapiCallbackMmcssRegistered"]=mmcss.has_value()?json(*mmcss):json(nullptr);
            if(traceOverruns)report["callbackOverrunTrace"]=observer.overruns.report();
            if(tempoSampler){
                report["tempoPreparedStarts"]=tempoSampler->preparedTempoStarts();
                report["tempoPreparationMisses"]=tempoSampler->tempoPreparationMisses();
                report["tempoLowSignalBlocks"]=observer.lowSignalReport(tempoLoopFrames);
            }
            if(observePadding)report["renderPadding"]=renderPadding(device.renderPadding());
            if(loopback)report["loopbackPackets"]=loopback->snapshot().report();
            writeReport(output,report);
        };
        writeCheckpoint();
        using Clock=std::chrono::steady_clock;
        device.start();const auto started=Clock::now();auto checkpoint=started;
        std::optional<Clock::time_point> measurementStart;
        std::uint64_t baselineAllocations=0,baselineDeallocations=0;
        CallbackProgress callbackProgress;
        double observedPeak=0;unsigned changes=0;std::string error;
        for(;;){
            const auto now=Clock::now();const double elapsed=std::chrono::duration<double>(now-started).count();engine.mainThreadTick();
            const auto events=device.deviceEvents();report["deviceNotifications"]=notifications(events);
            if(events.unexpectedStops || events.rerouted || events.interruptionBegan || events.started>1 || !device.running()){
                error="Audio device stopped, rerouted, restarted or interrupted during stability probe";break;
            }
            if(engine.takePluginProcessingError()){error=engine.processingErrorReason();break;}if(engine.takePluginRestartRequest()){error="Plugin requested reconfiguration during stability probe";break;}
            if(loopback && !loopback->healthy()){
                error="WASAPI loopback packet observation failed";break;
            }
            observedPeak=std::max(observedPeak,double(engine.busPeak(1)));
            if(!measurementStart && elapsed>=warmup){
                memory.observe(true);
                baselineAllocations=observer.heap.allocations.load();baselineDeallocations=observer.heap.deallocations.load();
                callbackProgress.start(observer.callbacks.load());
                checkpoint=Clock::now();
                measurementStart=Clock::now();
                if(observePadding)device.observeRenderPadding(true);
                if(loopback)loopback->beginMeasurement();
                if(traceOverruns)report["callbackTraceClock"]["measurementStartSteadyNs"]=steadyNs(*measurementStart);
            }
            if(scene=="mixed-isolated" && unsigned(elapsed)>changes){changes=unsigned(elapsed);if(!engine.instrument(1)->setLiveParameter(0,.4+.2*std::sin(elapsed))){error="Live isolated parameter rejected";break;}}
            if(now-checkpoint>=std::chrono::seconds(1)){memory.observe();report["memory"]=memory.report();const auto snap=device.callbackTiming();report["elapsedSeconds"]=elapsed;report["timing"]=timing(snap);report["cppAllocations"]=observer.heap.allocations.load();report["cppDeallocations"]=observer.heap.deallocations.load();report["maxParentLogicalVoices"]=observer.maxVoices.load();report["internalInsertPeak"]=observedPeak;report["bridgeDiagnostics"]=bridgeDiagnostics(engine,d);writeCheckpoint();std::cout<<"probe seconds="<<elapsed<<" callbacks="<<snap.callbacks<<" p999="<<snap.percentile(.999)<<"\n"<<std::flush;
                if(measurementStart && !callbackProgress.checkpoint(observer.callbacks.load())){
                    error="Audio callbacks did not advance for a checkpoint interval";
                    break;
                }
                checkpoint=now;
            }
            if(measurementStart && now-*measurementStart>=std::chrono::duration<double>(seconds))break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const auto measurementEnd=Clock::now();
        const auto measuredCallbacks=measurementStart ?
            callbackProgress.measuredCallbacks(observer.callbacks.load()) : 0;
        device.observeRenderPadding(false);
        const auto measured=measurementStart?std::chrono::duration<double>(measurementEnd-*measurementStart).count():0.;
        if(traceOverruns && measurementStart)
            report["callbackTraceClock"]["measurementEndSteadyNs"]=steadyNs(measurementEnd);
        if(loopback)loopback->finish();
        observer.stopping.store(true,std::memory_order_release);
        require(device.stop(),"Stability device stop handshake failed");memory.observe();report["memory"]=memory.report();const auto final=device.callbackTiming();const auto elapsed=std::chrono::duration<double>(Clock::now()-started).count();
        const auto finalEvents=device.deviceEvents();report["deviceNotifications"]=notifications(finalEvents);
        report["elapsedSeconds"]=elapsed;report["timing"]=timing(final);report["measuredSecondsAfterWarmup"]=measured;report["cppAllocationsAfterWarmup"]=observer.heap.allocations.load()-baselineAllocations;report["cppDeallocationsAfterWarmup"]=observer.heap.deallocations.load()-baselineDeallocations;report["cppAllocationBytesTotal"]=observer.heap.bytes.load();report["nonfiniteOutputSamples"]=observer.nonfinite.load();report["maxParentLogicalVoices"]=observer.maxVoices.load();report["internalInsertPeak"]=observedPeak;report["liveParameterChanges"]=changes;report["bridgeDiagnostics"]=bridgeDiagnostics(engine,d);
        report["renderedMasterPeak"]=observer.masterPeak.load();
        report["sourceObservations"]=observer.sourceReport();
        if(error.empty() && (!observer.sourcesProducedSignal() || observer.masterPeak.load()<=Watch::signalThreshold))
            error="A source did not reach its scheduled logical polyphony or produced no signal at its insert or master";
        if(error.empty() && observePadding)
            if(const auto *failure=renderPaddingFailure(device.renderPadding()))error=failure;
        report["callbacksAfterWarmup"]=measuredCallbacks;
        auto failures=json::array();
        auto gate=[&](bool ok,const char *reason){if(!ok)failures.push_back(reason);};
        gate(finalEvents.started==1 && !finalEvents.unexpectedStops && !finalEvents.rerouted &&
             !finalEvents.interruptionBegan,"device lifecycle");
        gate(!memory.incomplete,"incomplete memory samples");
        gate(final.coherent,"incoherent callback timing");
        gate(measured>=seconds,"requested measurement duration");
        gate(measuredCallbacks>0,"no callbacks within measurement window");
        gate(!final.invalid && !observer.nonfinite.load(),"invalid samples or timing observations");
        gate(!final.overBudget && final.percentile(.999)<.7,"callback budget");
        gate(observer.maxVoices.load()>=total,"logical polyphony");
        if(tempoSampler){
            const auto passes=observer.endFrame/tempoLoopFrames+(observer.endFrame%tempoLoopFrames!=0);
            const auto expectedStarts=passes*tempoVoices;
            report["tempoContinuity"]={{"renderedProjectFrames",observer.endFrame},{"loopFrames",tempoLoopFrames},
                {"completedPasses",observer.endFrame/tempoLoopFrames},{"expectedPreparedStarts",expectedStarts},
                {"nonAdvancingCallbacks",observer.nonAdvancingCallbacks},{"silentCallbacks",observer.silentCallbacks},
                {"incompleteVoiceCallbacks",observer.incompleteVoiceCallbacks},{"stopHandshakeFrames",observer.skippedStopFrames}};
            gate(!observer.nonAdvancingCallbacks && observer.endFrame+observer.skippedStopFrames==final.frames,
                 "tempo transport continuity");
            gate(!observer.incompleteVoiceCallbacks,"tempo sustained voices");
            if(referencePeaks){
                report["tempoReferenceComparison"]=observer.tempoReferenceReport();
                gate(observer.comparedBlocks*buffer==observer.endFrame && !observer.uncoveredBlocks,
                     "tempo reference does not cover each rendered block");
                gate(!observer.mismatchedBlocks,"tempo master or insert peaks differ from the offline reference");
            }else{
                gate(!observer.silentCallbacks,"tempo sustained signal and voices");
            }
            gate(!tempoSampler->tempoPreparationMisses() && tempoSampler->preparedTempoStarts()==expectedStarts,
                 "tempo prepared onsets through loop boundaries");
            gate(!observer.heap.allocations.load() && !observer.heap.deallocations.load(),"tempo startup callback allocation or deallocation");
        }
        gate(observer.heap.allocations.load()==baselineAllocations &&
             observer.heap.deallocations.load()==baselineDeallocations,"callback C++ allocation or deallocation");
        if(loopback){
            const auto capture=loopback->snapshot();
            gate(loopback->healthy(),"WASAPI loopback collector failure");
            gate(capture.covers(measured),"incomplete WASAPI loopback packet coverage");
            gate(capture.continuous(),"WASAPI loopback packet discontinuity or invalid timestamp");
        }
        if(traceWindows && measurementStart){
            auto csvPath=output;
            csvPath+=L".callback-windows.csv";
            std::ofstream csv(csvPath,std::ios::binary|std::ios::trunc);
            require(bool(csv),"Callback interval capture could not be opened");
            // Read after stopping the device: a callback active at the end of
            // measurement belongs in the trace, even if it finishes later.
            const auto capture=observer.windows.write(csv,observer.callbacks.load(),
                steadyNs(*measurementStart),steadyNs(measurementEnd));
            csv.close();
            require(bool(csv),"Callback interval capture could not be written");
            report["callbackWindows"]={{"path",pathToUtf8(std::filesystem::absolute(csvPath))},
                {"recorded",capture.recorded},{"omitted",capture.omitted},{"invalid",capture.invalid},
                {"capacity",observer.windows.entries.size()},
                {"scope","Engine processing only; excludes observer and WASAPI device waits outside the engine"}};
            gate(capture.complete(),"incomplete callback interval capture");
        }
        report["failedAcceptanceChecks"]=failures;
        const bool passed=error.empty() && failures.empty();
        report["status"]=passed?"passed":"failed";if(!error.empty())report["error"]=error;report["acceptanceScope"]="Callback CPU/continuity, device lifecycle notifications, executable-linked C++ new/delete, per-source logical voice IDs and insert signal, and actual master samples checked before device output is silenced; excludes driver underrun, acoustic polyphony, malloc/lock, input-clock, latency and listener verification";writeCheckpoint();std::cout<<report.dump(2)<<"\n";return passed?0:1;
    }catch(const std::exception &e){report["status"]="failed";report["error"]=e.what();if(!output.empty())try{writeReport(output,report);}catch(...){}std::cerr<<"Realtime probe: "<<e.what()<<"\n";return 1;}
}
