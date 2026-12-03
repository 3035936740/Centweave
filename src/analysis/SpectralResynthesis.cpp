// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/SpectralResynthesis.h"
#include "analysis/SpectralSource.h"
#include "core/Model.h"
#include <kiss_fftr.h>
#include <sndfile.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <fcntl.h>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif
namespace cw {
namespace {
void validateSample(const SampleAsset &sample){
    if(sample.stream || sample.sampleRate<8000 || sample.sampleRate>384000 || sample.stereo.size()%2 || sample.frames()<2 || sample.frames()>33554432)
        throw std::invalid_argument("Invalid resynthesis sample");
}
void checkCancelled(const std::atomic<bool> *cancel){
    if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("Spectral resynthesis cancelled");
}

struct ResynthesisRange {std::uint64_t first;std::size_t frames;};
ResynthesisRange resynthesisRange(int rate,std::uint64_t sourceFrames,const SpectralResynthesisSettings &s){
    if(s.fftSize<256 || s.fftSize>65536 || (s.fftSize&(s.fftSize-1)) || !std::isfinite(s.startSeconds) || s.startSeconds<0 || s.startSeconds>=double(sourceFrames)/rate || !std::isfinite(s.durationSeconds) || s.durationSeconds<=0 || s.durationSeconds>600 || !std::isfinite(s.lowerHz) || s.lowerHz<0 || !std::isfinite(s.upperHz) || s.upperHz<=s.lowerHz || s.upperHz>384000 || !std::isfinite(s.gainDb) || s.gainDb< -120 || s.gainDb>24)
        throw std::invalid_argument("Invalid spectral resynthesis settings");
    validateSpectralRegions(s.regions);
    if(s.mask){
        validateSpectralMaskEdit(*s.mask);
        if(s.mask->sourceRate!=unsigned(rate) || s.mask->sourceFrames!=sourceFrames ||
           std::abs(s.mask->startSeconds-s.startSeconds)>1./rate ||
           std::abs(s.mask->grid.durationSeconds-s.durationSeconds)>1./rate)
            throw std::runtime_error("Spectral mask source changed; analyze the original audio again");
    }
    const auto first=std::uint64_t(std::llround(s.startSeconds*rate));
    if(first>=sourceFrames)throw std::invalid_argument("Resynthesis start is outside sample");
    const auto frames=std::size_t(std::min(sourceFrames-first,std::uint64_t(std::llround(s.durationSeconds*rate))));
    if(frames<2)throw std::invalid_argument("Resynthesis range is too short");
    return {first,frames};
}
void verifyFingerprint(const SpectralMaskEdit &mask,const std::string &actual){
    if(mask.fingerprint!=actual)throw std::runtime_error("Spectral mask source changed; analyze the original audio again");
}

class SpectralWavWriter {
    const std::filesystem::path &path_;
    std::filesystem::path temporary_;
    bool created_=false;
    std::unique_ptr<SNDFILE,decltype(&sf_close)> file_{nullptr,&sf_close};
    void removeTemporary(){
        if(created_){
            std::error_code ec;
            std::filesystem::remove(temporary_,ec);
        }
    }
public:
    SpectralWavWriter(const std::filesystem::path &path,int sampleRate):path_(path),temporary_(path){
        if(path.empty() || std::filesystem::exists(path))throw std::runtime_error("Output exists or is empty; choose a new WAV filename");
        temporary_+=L"."+std::filesystem::path(newId()).wstring()+L".tmp";
#ifdef _WIN32
        const int fd=_wopen(temporary_.c_str(),_O_WRONLY|_O_CREAT|_O_EXCL|_O_BINARY,_S_IREAD|_S_IWRITE);
#else
        const int fd=::open(temporary_.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);
#endif
        if(fd<0)throw std::runtime_error("Cannot create spectral WAV temporary file");
        created_=true;
        SF_INFO info{};
        info.samplerate=sampleRate;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        file_.reset(sf_open_fd(fd,SFM_WRITE,&info,SF_TRUE));
        if(!file_){
#ifdef _WIN32
            _close(fd);
#else
            ::close(fd);
#endif
            removeTemporary();
            throw std::runtime_error("Cannot open spectral WAV writer");
        }
    }
    ~SpectralWavWriter(){
        file_.reset();
        removeTemporary();
    }
    void write(std::span<const float> stereo){
        const auto frames=sf_count_t(stereo.size()/2);
        if(sf_writef_float(file_.get(),stereo.data(),frames)!=frames)
            throw std::runtime_error("Cannot complete spectral WAV write");
    }
    void publish(const std::atomic<bool> *cancel){
        if(sf_close(file_.release())!=0)throw std::runtime_error("Cannot complete spectral WAV write");
        checkCancelled(cancel);
#ifdef _WIN32
        if(!MoveFileW(temporary_.c_str(),path_.c_str()))throw std::runtime_error("Cannot publish spectral WAV; destination may already exist");
        created_=false;
#else
        // link() publishes atomically without overwriting a competing destination.
        if(::link(temporary_.c_str(),path_.c_str())!=0)throw std::runtime_error("Cannot publish spectral WAV");
#endif
    }
};
}
void validateSpectralRegions(const std::vector<SpectralRegion> &regions){
    if(regions.size()>64)throw std::invalid_argument("At most 64 spectral regions are supported");
    for(const auto &r:regions)if(!std::isfinite(r.startSeconds) || !std::isfinite(r.endSeconds) || r.startSeconds<0 || r.endSeconds<=r.startSeconds || r.endSeconds>600 || !std::isfinite(r.lowerHz) || !std::isfinite(r.upperHz) || r.lowerHz<0 || r.upperHz<=r.lowerHz || r.upperHz>384000 || !std::isfinite(r.gainDb) || r.gainDb< -120 || r.gainDb>24 || !std::isfinite(r.fadeSeconds) || r.fadeSeconds<0 || r.fadeSeconds>(r.endSeconds-r.startSeconds)*.5)
        throw std::invalid_argument("Invalid spectral region time, frequency, gain or fade");
}
double spectralRegionGainDb(const SpectralRegion &r,double seconds,double hz){
    if(!r.enabled || seconds<r.startSeconds || seconds>=r.endSeconds || hz<r.lowerHz || hz>r.upperHz)return 0;
    double weight=1;
    if(r.fadeSeconds>0){const auto edge=std::min(seconds-r.startSeconds,r.endSeconds-seconds);if(edge<r.fadeSeconds)weight=.5-.5*std::cos(std::numbers::pi*edge/r.fadeSeconds);}
    return r.gainDb*weight;
}
namespace {
template<class Read,class Emit>
void reconstructSpectrum(int sampleRate,ResynthesisRange range,const SpectralResynthesisSettings &s,
                         const std::atomic<bool> *cancel,Read read,Emit emit){
    const auto frames=range.frames;
    const auto n=s.fftSize,hop=n/4,bins=n/2+1;
    std::vector<double> window(n),input(n),inverse(n),sum(2*n),gain(bins),frameGain(bins),baseDb(bins),frameDb(bins);
    std::vector<float> stereo(2*n),output(2*hop);
    for(unsigned i=0;i<n;++i)window[i]=.5-.5*std::cos(2*std::numbers::pi*i/n);
    for(unsigned k=0;k<bins;++k){const auto hz=double(k)*sampleRate/n;baseDb[k]=hz>=s.lowerHz && hz<=s.upperHz?s.gainDb:0;gain[k]=std::pow(10.,baseDb[k]/20);}
    std::vector<kiss_fft_cpx> spectrum(bins);
    using Plan=std::unique_ptr<std::remove_pointer_t<kiss_fftr_cfg>,decltype(&std::free)>;
    Plan forward(kiss_fftr_alloc(int(n),0,nullptr,nullptr),&std::free),backward(kiss_fftr_alloc(int(n),1,nullptr,nullptr),&std::free);
    if(!forward || !backward)throw std::bad_alloc();
    std::size_t loaded=0,written=0;
    const auto ringIndex=[n](std::size_t frame){return 2*(frame&(n-1));};
    // Padding both ends includes every overlapping window, even for a two-sample clip.
    // Four periodic Hann windows have a constant sum of squares of 3/2.
    for(std::int64_t start=-std::int64_t(n)+hop;start<std::int64_t(frames);start+=hop){
        checkCancelled(cancel);
        const auto first=std::size_t(std::max<std::int64_t>(0,start));
        const auto last=std::min(frames,std::size_t(start+n));
        while(loaded<last){
            const auto index=ringIndex(loaded);
            const auto count=std::min(last-loaded,n-index/2);
            auto block=std::span(stereo).subspan(index,2*count);
            read(range.first+loaded,block);
            for(auto value:block)if(!std::isfinite(value))throw std::invalid_argument("Non-finite resynthesis input");
            loaded+=count;
        }
        frameGain=gain;
        const auto seconds=std::clamp((double(start)+n*.5)/sampleRate,0.,double(frames-1)/sampleRate);
        // Region time envelopes are evaluated at the center of each synthesis window.
        if(!s.regions.empty() || s.mask){
            frameDb=baseDb;
            for(const auto &region:s.regions){const auto db=spectralRegionGainDb(region,seconds,region.lowerHz);if(db==0 || region.lowerHz>sampleRate*.5)continue;const auto firstBin=unsigned(std::ceil(region.lowerHz*n/sampleRate)),lastBin=std::min(bins-1,unsigned(std::floor(region.upperHz*n/sampleRate)));for(unsigned k=firstBin;k<=lastBin;++k)frameDb[k]+=db;}
            if(s.mask)for(unsigned k=0;k<bins;++k)frameDb[k]+=spectralMaskGainDb(s.mask->grid,seconds,double(k)*sampleRate/n);
            for(unsigned k=0;k<bins;++k)frameGain[k]=std::pow(10.,std::clamp(frameDb[k],-120.,24.)/20);
        }
        for(unsigned channel=0;channel<2;++channel){
            std::fill(input.begin(),input.end(),0.);
            for(auto frame=first;frame<last;++frame){
                const auto i=std::size_t(std::int64_t(frame)-start);
                input[i]=double(stereo[ringIndex(frame)+channel])*window[i];
            }
            kiss_fftr(forward.get(),input.data(),spectrum.data());
            for(unsigned k=0;k<bins;++k){spectrum[k].r*=frameGain[k];spectrum[k].i*=frameGain[k];}
            kiss_fftri(backward.get(),spectrum.data(),inverse.data());
            for(auto frame=first;frame<last;++frame){
                const auto i=std::size_t(std::int64_t(frame)-start);
                sum[ringIndex(frame)+channel]+=inverse[i]*window[i]/(n*1.5);
            }
        }
        // Future windows start at or after this point and cannot change emitted samples.
        const auto ready=std::min(frames,std::size_t(std::max<std::int64_t>(0,start+hop)));
        for(auto frame=written;frame<ready;++frame){
            const auto index=ringIndex(frame);
            for(unsigned channel=0;channel<2;++channel){
                const auto value=float(sum[index+channel]);
                if(!std::isfinite(value))throw std::runtime_error("Resynthesis output overflow");
                output[2*(frame-written)+channel]=value;
                sum[index+channel]=0.;
            }
        }
        if(ready>written)emit(written,std::span<const float>(output).first(2*(ready-written)));
        written=ready;
    }
    checkCancelled(cancel);
}
}
SampleAsset resynthesizeSpectrum(const SampleAsset &sample,const SpectralResynthesisSettings &s,const std::atomic<bool> *cancel){
    checkCancelled(cancel);
    validateSample(sample);
    const auto range=resynthesisRange(sample.sampleRate,sample.frames(),s);
    if(s.mask)verifyFingerprint(*s.mask,spectralSourceFingerprint(sample.sampleRate,sample.stereo));
    SampleAsset result;
    result.sampleRate=sample.sampleRate;
    result.stereo.resize(range.frames*2);
    reconstructSpectrum(sample.sampleRate,range,s,cancel,[&](std::uint64_t first,std::span<float> stereo){
        std::copy_n(sample.stereo.data()+2*std::size_t(first),stereo.size(),stereo.data());
    },[&](std::size_t first,std::span<const float> stereo){
        std::copy(stereo.begin(),stereo.end(),result.stereo.data()+2*first);
    });
    return result;
}
void resynthesizeSpectrumToWav(const std::filesystem::path &input,const std::filesystem::path &output,
                               const SpectralResynthesisSettings &s,const std::atomic<bool> *cancel){
    checkCancelled(cancel);
    SpectralFileSource source(input,s.mask.has_value(),cancel);
    const auto range=resynthesisRange(source.sampleRate(),source.frames(),s);
    SpectralWavWriter writer(output,source.sampleRate());
    reconstructSpectrum(source.sampleRate(),range,s,cancel,[&](std::uint64_t first,std::span<float> stereo){
        source.read(first,stereo);
    },[&](std::size_t,std::span<const float> stereo){
        writer.write(stereo);
    });
    if(s.mask)verifyFingerprint(*s.mask,source.fingerprint());
    writer.publish(cancel);
}
void saveSpectralWav(const SampleAsset &sample,const std::filesystem::path &path){
    validateSample(sample);
    for(auto value:sample.stereo)if(!std::isfinite(value))throw std::invalid_argument("Non-finite resynthesis output");
    SpectralWavWriter writer(path,sample.sampleRate);
    writer.write(sample.stereo);
    writer.publish(nullptr);
}
}
