// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/SpectralResynthesis.h"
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
    if(sample.sampleRate<8000 || sample.sampleRate>384000 || sample.stereo.size()%2 || sample.frames()<2 || sample.frames()>33554432)
        throw std::invalid_argument("Invalid resynthesis sample");
}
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
SampleAsset resynthesizeSpectrum(const SampleAsset &sample,const SpectralResynthesisSettings &s,const std::atomic<bool> *cancel){
    validateSample(sample);
    if(s.fftSize<256 || s.fftSize>65536 || (s.fftSize&(s.fftSize-1)) || !std::isfinite(s.startSeconds) || s.startSeconds<0 || s.startSeconds>=double(sample.frames())/sample.sampleRate || !std::isfinite(s.durationSeconds) || s.durationSeconds<=0 || s.durationSeconds>600 || !std::isfinite(s.lowerHz) || s.lowerHz<0 || !std::isfinite(s.upperHz) || s.upperHz<=s.lowerHz || s.upperHz>384000 || !std::isfinite(s.gainDb) || s.gainDb< -120 || s.gainDb>24)
        throw std::invalid_argument("Invalid spectral resynthesis settings");
    validateSpectralRegions(s.regions);
    if(s.mask){validateSpectralMaskEdit(*s.mask);if(s.mask->sourceRate!=unsigned(sample.sampleRate) || s.mask->sourceFrames!=sample.frames() || s.mask->fingerprint!=spectralSourceFingerprint(sample.sampleRate,sample.stereo) || std::abs(s.mask->startSeconds-s.startSeconds)>1./sample.sampleRate || std::abs(s.mask->grid.durationSeconds-s.durationSeconds)>1./sample.sampleRate)throw std::runtime_error("Spectral mask source changed; analyze the original audio again");}
    auto checkCancel=[&]{if(cancel && cancel->load(std::memory_order_relaxed))throw std::runtime_error("Spectral resynthesis cancelled");};checkCancel();
    const auto first=std::size_t(std::llround(s.startSeconds*sample.sampleRate));
    if(first>=sample.frames())throw std::invalid_argument("Resynthesis start is outside sample");
    const auto frames=std::min(sample.frames()-first,std::size_t(std::llround(s.durationSeconds*sample.sampleRate)));
    if(frames<2)throw std::invalid_argument("Resynthesis range is too short");
    const auto n=s.fftSize,hop=n/4,bins=n/2+1;
    std::vector<double> window(n),input(n),inverse(n),sum(frames),gain(bins),frameGain(bins),baseDb(bins),frameDb(bins);
    for(unsigned i=0;i<n;++i)window[i]=.5-.5*std::cos(2*std::numbers::pi*i/n);
    for(unsigned k=0;k<bins;++k){const auto hz=double(k)*sample.sampleRate/n;baseDb[k]=hz>=s.lowerHz && hz<=s.upperHz?s.gainDb:0;gain[k]=std::pow(10.,baseDb[k]/20);}
    std::vector<kiss_fft_cpx> spectrum(bins);
    using Plan=std::unique_ptr<std::remove_pointer_t<kiss_fftr_cfg>,decltype(&std::free)>;
    Plan forward(kiss_fftr_alloc(int(n),0,nullptr,nullptr),&std::free),backward(kiss_fftr_alloc(int(n),1,nullptr,nullptr),&std::free);
    if(!forward || !backward)throw std::bad_alloc();
    SampleAsset result;result.sampleRate=sample.sampleRate;result.stereo.resize(frames*2);
    for(unsigned channel=0;channel<2;++channel){
        std::fill(sum.begin(),sum.end(),0.);
        // Padding both ends includes every overlapping window, even for a two-sample clip.
        // Four periodic Hann windows have a constant sum of squares of 3/2.
        for(std::int64_t start=-std::int64_t(n)+hop;start<std::int64_t(frames);start+=hop){
            checkCancel();
            frameGain=gain;
            const auto seconds=std::clamp((double(start)+n*.5)/sample.sampleRate,0.,double(frames-1)/sample.sampleRate);
            // Region time envelopes are evaluated at the center of each synthesis window.
            if(!s.regions.empty() || s.mask){
                frameDb=baseDb;
                for(const auto &region:s.regions){const auto db=spectralRegionGainDb(region,seconds,region.lowerHz);if(db==0 || region.lowerHz>sample.sampleRate*.5)continue;const auto firstBin=unsigned(std::ceil(region.lowerHz*n/sample.sampleRate)),lastBin=std::min(bins-1,unsigned(std::floor(region.upperHz*n/sample.sampleRate)));for(unsigned k=firstBin;k<=lastBin;++k)frameDb[k]+=db;}
                if(s.mask)for(unsigned k=0;k<bins;++k)frameDb[k]+=spectralMaskGainDb(s.mask->grid,seconds,double(k)*sample.sampleRate/n);
                for(unsigned k=0;k<bins;++k)frameGain[k]=std::pow(10.,std::clamp(frameDb[k],-120.,24.)/20);
            }
            for(unsigned i=0;i<n;++i){const auto at=start+i;double value=0;if(at>=0 && at<std::int64_t(frames))value=sample.stereo[2*(first+std::size_t(at))+channel];if(!std::isfinite(value))throw std::invalid_argument("Non-finite resynthesis input");input[i]=value*window[i];}
            kiss_fftr(forward.get(),input.data(),spectrum.data());
            for(unsigned k=0;k<bins;++k){spectrum[k].r*=frameGain[k];spectrum[k].i*=frameGain[k];}
            kiss_fftri(backward.get(),spectrum.data(),inverse.data());
            for(unsigned i=0;i<n;++i){const auto at=start+i;if(at>=0 && at<std::int64_t(frames))sum[std::size_t(at)]+=inverse[i]*window[i]/(n*1.5);}
        }
        for(std::size_t i=0;i<frames;++i){const auto value=float(sum[i]);if(!std::isfinite(value))throw std::runtime_error("Resynthesis output overflow");result.stereo[2*i+channel]=value;}
    }
    checkCancel();return result;
}
void saveSpectralWav(const SampleAsset &sample,const std::filesystem::path &path){
    validateSample(sample);
    for(auto value:sample.stereo)if(!std::isfinite(value))throw std::invalid_argument("Non-finite resynthesis output");
    if(path.empty() || std::filesystem::exists(path))throw std::runtime_error("Output exists or is empty; choose a new WAV filename");
    auto temporary=path;temporary+=L"."+std::filesystem::path(newId()).wstring()+L".tmp";

#ifdef _WIN32
    const int fd=_wopen(temporary.c_str(),_O_WRONLY|_O_CREAT|_O_EXCL|_O_BINARY,_S_IREAD|_S_IWRITE);
#else
    const int fd=::open(temporary.c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);
#endif
    if(fd<0)throw std::runtime_error("Cannot create spectral WAV temporary file");
    struct Cleanup{std::filesystem::path path;~Cleanup(){std::error_code ec;std::filesystem::remove(path,ec);}} cleanup{temporary};
    SF_INFO info{};info.samplerate=sample.sampleRate;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
    auto *file=sf_open_fd(fd,SFM_WRITE,&info,SF_TRUE);
    if(!file){
#ifdef _WIN32
        _close(fd);
#else
        ::close(fd);
#endif
        throw std::runtime_error("Cannot open spectral WAV writer");
    }
    const auto written=sf_writef_float(file,sample.stereo.data(),sf_count_t(sample.frames()));
    const auto closed=sf_close(file);
    if(written!=sf_count_t(sample.frames()) || closed!=0)throw std::runtime_error("Cannot complete spectral WAV write");
#ifdef _WIN32
    if(!MoveFileW(temporary.c_str(),path.c_str()))throw std::runtime_error("Cannot publish spectral WAV; destination may already exist");
#else
    // link() publishes atomically without overwriting a competing destination.
    if(::link(temporary.c_str(),path.c_str())!=0)throw std::runtime_error("Cannot publish spectral WAV");
#endif
}
}
