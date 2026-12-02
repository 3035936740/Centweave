// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "analysis/Spectrum.h"
#include "core/Paths.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace cw;
unsigned number(const char *text,unsigned maximum){
    unsigned value=0;const std::string_view s=text;const auto result=std::from_chars(s.data(),s.data()+s.size(),value);
    if(result.ec!=std::errc{} || result.ptr!=s.data()+s.size() || value>maximum)throw std::invalid_argument("Invalid Program probe argument");return value;
}
struct Trial {std::array<double,18> energy{};double rms=0,dispatchDelayMs=0;std::string state;bool metadataChanged=false;};
Trial trial(const std::filesystem::path &plugin,const std::filesystem::path &worker,const std::string &origin,
            unsigned channel,unsigned program,bool volume,bool direct,unsigned settleMs){
    std::vector<PluginPresetControl> history{MidiProgramMessage{channel,program}};
    if(volume)history.emplace_back(MidiCCMessage{channel,7,127});
    std::unique_ptr<IInstrument> owned;
    if(direct)owned=worker.empty()?makePlugin(plugin,48000,0,origin):makeRemotePlugin(worker,plugin,48000,0,origin);
    else {
    PluginPresetPreparationJob job(plugin,48000,0,origin,history,1,worker,512,{},
        PluginPresetPreparationJob::UnavailablePolicy::Fail,PluginPresetPreparationJob::ReceiverMode::PreserveControls);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    std::optional<PreparedPluginPresetReceiver> prepared;
    while(!prepared){job.pump();const auto status=job.status();
        if(status.phase==PluginPresetPreparationJob::Phase::Failed)throw std::runtime_error(status.error);
        if(status.phase==PluginPresetPreparationJob::Phase::Ready)prepared=job.takeReceiver(1);
        if(std::chrono::steady_clock::now()>deadline)throw std::runtime_error("Program preparation timed out");
        if(status.settlingMs)std::this_thread::sleep_for(std::chrono::milliseconds(1));else std::this_thread::yield();}
    owned=std::move(prepared->instrument);
    }
    const auto restoredAt=std::chrono::steady_clock::now();
    auto &source=*owned;source.setOfflineRender(true);
    const auto settleUntil=std::chrono::steady_clock::now()+std::chrono::milliseconds(settleMs);
    while(std::chrono::steady_clock::now()<settleUntil){source.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    Trial result;
    SampleAsset sample;sample.sampleRate=48000;sample.stereo.resize(96000*2);
    std::atomic<bool> finished=false;std::exception_ptr failure;
    std::thread audio([&]{try{
        if(direct){
            result.dispatchDelayMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-restoredAt).count();
            const MidiProgramMessage message{channel,program};std::array<float,512> discarded{};
            if(!source.sendMidiProgramBatch({&message,1}))throw std::runtime_error("Direct SDK Program rejected");
            source.render(discarded.data(),256);
            if(volume){if(!source.sendMidiCC({channel,7,127}))throw std::runtime_error("Direct SDK volume rejected");source.render(discarded.data(),256);}
        }
        if(!source.noteOnMidiChannel(1,440,.8,channel))throw std::runtime_error("Program trial note rejected");
        for(unsigned at=0;at<96000;){const auto count=std::min(256u,96000-at);source.render(sample.stereo.data()+at*2,int(count));at+=count;
            if(source.takeProcessingError())throw std::runtime_error(source.processingErrorReason());}
        source.noteOff(1);source.stopProcessing();
    }catch(...){failure=std::current_exception();try{source.stopProcessing();}catch(...){}}finished.store(true,std::memory_order_release);});
    std::exception_ptr controlFailure;
    while(!finished.load(std::memory_order_acquire)){
        try{source.mainThreadTick();}catch(...){controlFailure=std::current_exception();}
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    audio.join();if(failure)std::rethrow_exception(failure);if(controlFailure)std::rethrow_exception(controlFailure);
    source.mainThreadTick();result.metadataChanged=source.takeRestartRequest();
    if(!direct && result.metadataChanged)throw std::runtime_error("Program trial changed processing metadata");
    result.state=capturePluginActualState(source,source.saveState());
    for(float v:sample.stereo)if(!std::isfinite(v))throw std::runtime_error("Nonfinite Program audio");
    double sum=0;for(unsigned at=24000;at<72000;++at)for(unsigned c=0;c<2;++c){const auto v=sample.stereo[at*2+c];sum+=double(v)*v;}
    result.rms=std::sqrt(sum/96000);result.energy[0]=sum/96000;
    SpectrumSettings settings;settings.fftSize=4096;settings.hop=2048;settings.maxWindows=16;settings.startSeconds=.5;settings.durationSeconds=1;
    const auto spectrum=analyzeSpectrum(sample,settings);
    for(unsigned bin=0;bin<spectrum.averageDb.size();++bin){const auto hz=double(bin)*48000/spectrum.fftSize;
        const auto band=hz<30?0u:std::min(16u,unsigned(std::log2(hz/30)*16/std::log2(24000./30)));
        result.energy[band+1]+=std::pow(10.,double(spectrum.averageDb[bin])/10);}
    return result;
}
double distance(const Trial &a,const Trial &b){double difference=0,aa=0,bb=0;
    for(unsigned i=0;i<a.energy.size();++i){difference+=std::pow(a.energy[i]-b.energy[i],2);aa+=a.energy[i]*a.energy[i];bb+=b.energy[i]*b.energy[i];}
    return std::sqrt(difference/std::max({aa,bb,1e-30}));
}
}
int main(int argc,char **argv){
    if(argc<4){std::cerr<<"Usage: program-probe host-exe plugin report.json [--isolated] [--channel 0..15] [--a 0..127] [--b 0..127] [--direct [--settle-ms 0..5000]]\n";return 2;}
    nlohmann::json report={{"ok",false},{"scope","SDK/private preset preparation and observed rendering only; not full recording/chase/GUI or universal Program compatibility"}};
    try{
        const auto host=std::filesystem::absolute(pathFromUtf8(argv[1])),plugin=std::filesystem::absolute(pathFromUtf8(argv[2]));
        bool isolated=false,direct=false;unsigned settleMs=0;std::optional<unsigned> requestedChannel,requestedA,requestedB;
        for(int i=4;i<argc;++i){const std::string_view flag=argv[i];
            if(flag=="--isolated")isolated=true;
            else if(flag=="--direct")direct=true;
            else if(flag=="--settle-ms" && i+1<argc)settleMs=number(argv[++i],5000);
            else if(flag=="--channel" && i+1<argc)requestedChannel=number(argv[++i],15);
            else if(flag=="--a" && i+1<argc)requestedA=number(argv[++i],127);
            else if(flag=="--b" && i+1<argc)requestedB=number(argv[++i],127);
            else throw std::invalid_argument("Unknown or incomplete Program probe argument");}
        if(settleMs && !direct)throw std::invalid_argument("Settling delay requires --direct; a delay before a private job would not test its post-restore boundary");
        const auto worker=isolated?host:std::filesystem::path{};
        auto seed=isolated?makeRemotePlugin(host,plugin,48000,0):makePlugin(plugin,48000,0,{});
        const auto caps=seed->midiProgramCapabilities();if(!caps.valid())throw std::runtime_error("Invalid advertised Program counts");
        report["plugin"]=pathToUtf8(plugin);report["isolated"]=isolated;report["declaredProgramCounts"]=caps.counts;report["noteChannelMask"]=seed->midiNoteChannelMask();report["noteHz"]=440;
        report["programResponseObserved"]=false;report["pathMode"]=direct?"sdk-direct":"private-prepared";report["settleMs"]=settleMs;
        unsigned channel=16;
        for(unsigned c=0;c<16;++c)if((!requestedChannel || c==*requestedChannel) && caps.counts[c]>=2 && (seed->midiNoteChannelMask()&(1u<<c))){channel=c;break;}
        if(channel==16){report["classification"]="notTestable";report["reason"]="No mapped multi-program note channel; do not infer Program support from a parameter name";}
        else{
            const auto a=requestedA.value_or(0),b=requestedB.value_or(caps.counts[channel]-1);
            if(!caps.supports(channel,a) || !caps.supports(channel,b))throw std::invalid_argument("Requested Program outside declared channel list");
            const auto origin=capturePluginState(*seed);const bool volume=seed->midiCCCapabilities().supports(channel,7);
            std::array<Trial,3> baseline;
            for(auto &value:baseline)value=trial(plugin,worker,origin,channel,a,volume,direct,settleMs);
            const auto changed=trial(plugin,worker,origin,channel,b,volume,direct,settleMs);
            double repeat=0;for(unsigned i=0;i<baseline.size();++i)for(unsigned j=i+1;j<baseline.size();++j)repeat=std::max(repeat,distance(baseline[i],baseline[j]));
            double separation=2;for(const auto &value:baseline)separation=std::min(separation,distance(value,changed));
            const bool audible=std::max(baseline[0].rms,changed.rms)>1e-8;
            const double threshold=std::max(.02,4*repeat);
            const bool metadataChanged=changed.metadataChanged || std::any_of(baseline.begin(),baseline.end(),[](const auto &t){return t.metadataChanged;});
            const bool response=audible && separation>threshold && !metadataChanged;
            report["channel"]=channel;report["programA"]=a;report["programB"]=b;report["postProgramVolumeCC7"]=volume;
            report["baselineRepeats"]=3;report["baselineRms"]={baseline[0].rms,baseline[1].rms,baseline[2].rms};report["changedRms"]=changed.rms;
            report["maximumSameProgramDistance"]=repeat;report["minimumDifferentProgramDistance"]=separation;report["observationThreshold"]=threshold;
            report["audibleReference"]=audible;report["presetStateChanged"]=changed.state!=baseline[0].state;
            report["programResponseObserved"]=response;report["classification"]=response?"responseObserved":"responseNotObserved";
            report["metadataChangeObserved"]=metadataChanged;
            if(direct)report["programDispatchDelayMs"]={baseline[0].dispatchDelayMs,baseline[1].dispatchDelayMs,baseline[2].dispatchDelayMs,changed.dispatchDelayMs};
            if(!response)report["reason"]=metadataChanged?"Processing metadata changed; audio differences do not certify a stable Program response":"Accepted messages did not establish repeatable audible separation; not proof of universal non-support";
        }
        report["ok"]=true;
    }catch(const std::exception &error){report["error"]=error.what();}
    const auto path=pathFromUtf8(argv[3]);std::ofstream output(path);if(!output){std::cerr<<"Cannot create Program report\n";return 1;}
    output<<report.dump(2)<<'\n';if(!output)return 1;std::cout<<report.dump(2)<<'\n';return report["ok"].get<bool>()?0:1;
}
