// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/TimeStretch.h"
#include "engine/StretchBackend.h"
#include "engine/ScopedDspDenormals.h"
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>
namespace cw {
namespace {
SNDFILE *openAudio(const std::filesystem::path &path,int mode,SF_INFO &info){
#ifdef _WIN32
    return sf_wchar_open(path.c_str(),mode,&info);
#else
    return sf_open(path.c_str(),mode,&info);
#endif
}
}
void timeStretchFile(const std::filesystem::path &input,const std::filesystem::path &output,std::uint64_t outputFrames,
                     const std::atomic<bool> *cancel,std::atomic<float> *progress){
    auto cancelled=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("Audio stretch cancelled");};
    if(progress)progress->store(0,std::memory_order_relaxed);cancelled();
    if(std::filesystem::exists(output))throw std::runtime_error("Output exists; choose a new filename");
    auto temporary=output;temporary+=".stretch.tmp";
    if(std::filesystem::exists(temporary))throw std::runtime_error("Temporary output exists; choose a new filename");
    SF_INFO info{};std::unique_ptr<SNDFILE,decltype(&sf_close)> source(openAudio(input,SFM_READ,info),sf_close);
    if(!source)throw std::runtime_error("Cannot open time stretch source");
    if(info.frames<2 || info.channels<1 || info.channels>2 || info.samplerate<8000 || info.samplerate>384000)
        throw std::invalid_argument("Time stretch requires mono/stereo audio at 8-384 kHz");
    const auto inputFrames=std::uint64_t(info.frames);const double ratio=double(outputFrames)/inputFrames;
    if(outputFrames<2 || outputFrames>(0xffffff00ull/(sizeof(float)*info.channels)) || ratio<.25 || ratio>4)
        throw std::invalid_argument("Time stretch duration ratio must be between 0.25 and 4");
    if(outputFrames!=inputFrames && inputFrames<32)throw std::invalid_argument("Time stretching requires at least 32 audio frames");
    struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}} cleanup{temporary};
    if(ratio>2 || ratio<.5){
        // Avoid pushing the spectral tracker through an extreme ratio in one
        // pass. Each bounded streaming pass stays in the tested moderate range.
        auto intermediate=output;intermediate+=".stretch-stage.wav";
        if(std::filesystem::exists(intermediate))throw std::runtime_error("Temporary output exists; choose a new filename");
        Cleanup removeStage{intermediate};source.reset();
        const auto middle=std::uint64_t(std::llround(static_cast<long double>(inputFrames)*std::sqrt(ratio)));
        timeStretchFile(input,intermediate,middle,cancel);
        timeStretchFile(intermediate,output,outputFrames,cancel,progress);return;
    }
    SF_INFO target=info;target.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;target.frames=0;
    std::unique_ptr<SNDFILE,decltype(&sf_close)> destination(openAudio(temporary,SFM_WRITE,target),sf_close);
    if(!destination)throw std::runtime_error("Cannot create time stretch output");
    std::uint64_t written=0;
    if(outputFrames==inputFrames){
        std::array<float,8192> data{};
        while(written<inputFrames){
            cancelled();const auto count=sf_count_t(std::min<std::uint64_t>(4096,inputFrames-written));
            if(sf_readf_float(source.get(),data.data(),count)!=count)throw std::runtime_error("Incomplete time stretch source");
            for(std::size_t i=0;i<std::size_t(count)*info.channels;++i)if(!std::isfinite(data[i]))throw std::runtime_error("Nonfinite time stretch source");
            if(sf_writef_float(destination.get(),data.data(),count)!=count)throw std::runtime_error("Time stretch write failed");
            written+=count;if(progress)progress->store(float(double(written)/outputFrames),std::memory_order_relaxed);
        }
    }else{
        ScopedDspDenormals denormals;
        signalsmith::stretch::SignalsmithStretch<float> stretch(0);
        stretch.presetDefault(info.channels,float(info.samplerate));stretch.setTransposeFactor(1);
        const int latency=stretch.inputLatency(),tail=stretch.outputLatency();
        const auto inputCapacity=std::size_t(std::max(latency,4096));
        const auto outputCapacity=std::size_t(std::max(tail,int(std::ceil(4096*ratio))+1));
        std::array<std::vector<float>,2> inputs,outputs;
        std::array<float*,2> in{},out{};
        for(int channel=0;channel<info.channels;++channel){inputs[channel].resize(inputCapacity);outputs[channel].resize(outputCapacity);in[channel]=inputs[channel].data();out[channel]=outputs[channel].data();}
        std::vector<float> interleaved(std::max(inputCapacity,outputCapacity)*info.channels);
        std::uint64_t read=0,processed=0,produced=0;int skip=tail;
        auto readInput=[&](int count){
            const auto available=sf_count_t(std::min<std::uint64_t>(count,inputFrames-read));
            if(available && sf_readf_float(source.get(),interleaved.data(),available)!=available)throw std::runtime_error("Incomplete time stretch source");
            for(int channel=0;channel<info.channels;++channel)for(int frame=0;frame<count;++frame){
                const float value=frame<available?interleaved[std::size_t(frame)*info.channels+channel]:0;
                if(!std::isfinite(value))throw std::runtime_error("Nonfinite time stretch source");inputs[channel][frame]=value;
            }
            read+=available;
        };
        auto writeOutput=[&](int count){
            std::size_t kept=0;
            for(int frame=0;frame<count;++frame){
                for(int channel=0;channel<info.channels;++channel)if(!std::isfinite(outputs[channel][frame]))throw std::runtime_error("Nonfinite time stretch output");
                if(skip){--skip;continue;}if(written+kept>=outputFrames)break;
                for(int channel=0;channel<info.channels;++channel)interleaved[kept*info.channels+channel]=outputs[channel][frame];++kept;
            }
            if(kept && sf_writef_float(destination.get(),interleaved.data(),sf_count_t(kept))!=sf_count_t(kept))throw std::runtime_error("Time stretch write failed");
            written+=kept;if(progress)progress->store(float(double(written)/outputFrames),std::memory_order_relaxed);
        };
        readInput(latency);stretch.seek(in,latency,1/ratio);
        while(processed<inputFrames){
            cancelled();const int count=int(std::min<std::uint64_t>(4096,inputFrames-processed));readInput(count);
            processed+=count;const auto next=processed==inputFrames?outputFrames:std::uint64_t(std::llround(static_cast<long double>(processed)*outputFrames/inputFrames));
            const int countOut=int(next-produced);stretch.process(in,count,out,countOut);writeOutput(countOut);produced=next;
        }
        cancelled();stretch.flush(out,tail,float(1/ratio));writeOutput(tail);
    }
    cancelled();if(written!=outputFrames)throw std::runtime_error("Time stretch output length mismatch");
    if(sf_close(destination.release())!=0)throw std::runtime_error("Time stretch close failed");
    if(std::filesystem::exists(output))throw std::runtime_error("Output exists; choose a new filename");
    std::filesystem::rename(temporary,output);if(progress)progress->store(1,std::memory_order_relaxed);
}
}
