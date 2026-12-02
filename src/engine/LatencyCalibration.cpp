// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/LatencyCalibration.h"
#include <kiss_fftr.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <stdexcept>
namespace cw {
LatencyCalibration::LatencyCalibration(unsigned rate,unsigned channel,Mode mode,Output output,
                                       unsigned driftPulseSpacingSeconds)
    :rate_(rate),channel_(channel),output_(output){
    if(rate<8000 || rate>384000 || channel>1)throw std::invalid_argument("Invalid latency calibration format");
    const auto spacing=std::uint64_t(rate)*(mode==Mode::Drift?driftPulseSpacingSeconds:1u);
    const auto total=std::uint64_t(rate)+rate/4+2*spacing;
    if(!spacing || total>UINT32_MAX)throw std::invalid_argument("Invalid latency pulse spacing for the selected sample rate");
    starts_={rate/4,std::uint32_t(rate/4+spacing),std::uint32_t(rate/4+2*spacing)};
    totalFrames_=std::uint32_t(total);
    signal_.resize(std::size_t(rate)*64/1000);
    windowFrames_=std::uint32_t(signal_.size())+rate/2;
    capture_.resize(std::size_t(windowFrames_)*starts_.size());
    const double duration=double(signal_.size())/rate,high=std::min(6000.,rate*.35);
    for(std::size_t i=0;i<signal_.size();++i){const double t=double(i)/rate;
        const double phase=2*std::numbers::pi*(500*t+(high-500)*t*t/(2*duration));
        signal_[i]=float(.05*(.5-.5*std::cos(2*std::numbers::pi*i/(signal_.size()-1)))*std::sin(phase));
    }
    // Exact zero-mean reference makes DC-offset rejection well defined.
    double mean=0;for(float x:signal_)mean+=x;mean/=signal_.size();for(auto &x:signal_)x-=float(mean);
}
void LatencyCalibration::process(const float *input,unsigned channels,float *output,std::uint32_t frames) noexcept {
    std::fill_n(output,std::size_t(frames)*2,0.f);
    if (cursor_==totalFrames_ || !frames || captureError_.load(std::memory_order_relaxed)!=CaptureError::None)
        return;
    if (!input || channel_>=channels) {
        captureError_.store(CaptureError::InvalidInput,std::memory_order_release);
        return;
    }
    for(std::uint32_t i=0;i<frames && cursor_<totalFrames_;++i,++cursor_){
        const auto x=input[std::size_t(i)*channels+channel_];
        const auto error=!std::isfinite(x) ? CaptureError::InvalidInput :
                         std::abs(x)>=.99f ? CaptureError::ClippedInput : CaptureError::None;
        if (error!=CaptureError::None) {
            std::fill_n(output,std::size_t(frames)*2,0.f);
            captureError_.store(error,std::memory_order_release);
            break;
        }
        if(pulse_+1<starts_.size() && cursor_==starts_[pulse_+1])++pulse_;
        if(cursor_<starts_[pulse_])continue;
        const auto offset=cursor_-starts_[pulse_];
        if(offset<windowFrames_)capture_[std::size_t(pulse_)*windowFrames_+offset]=x;
        if(offset<signal_.size()){
            if(output_!=Output::Right)output[2*i]=signal_[offset];
            if(output_!=Output::Left)output[2*i+1]=signal_[offset];
        }
    }
    published_.store(cursor_,std::memory_order_release);
}
const char *LatencyCalibration::captureError() const noexcept {
    switch(captureError_.load(std::memory_order_acquire)){
    case CaptureError::InvalidInput: return "Latency capture has missing or invalid input";
    case CaptureError::ClippedInput: return "Latency input clipped; lower the input level";
    case CaptureError::None: return nullptr;
    }
    return nullptr;
}
LatencyMeasurement LatencyCalibration::analyze() const {
    if(const auto *error=captureError())throw std::runtime_error(error);
    if(!done())throw std::runtime_error("Latency capture is incomplete");
    const auto length=signal_.size(),window=std::size_t(windowFrames_),maxDelay=window-length;
    std::size_t size=2;while(size<window+length-1)size*=2;
    auto forward=kiss_fftr_alloc(int(size),0,nullptr,nullptr),inverse=kiss_fftr_alloc(int(size),1,nullptr,nullptr);
    std::unique_ptr<std::remove_pointer_t<kiss_fftr_cfg>,decltype(&std::free)> f(forward,&std::free),r(inverse,&std::free);
    if(!f || !r)throw std::bad_alloc();
    std::vector<kiss_fft_scalar> time(size),correlation(size);
    std::vector<kiss_fft_cpx> reference(size/2+1),spectrum(reference.size());
    double referenceEnergy=0;for(std::size_t i=0;i<length;++i){time[length-1-i]=signal_[i];referenceEnergy+=double(signal_[i])*signal_[i];}
    kiss_fftr(f.get(),time.data(),reference.data());
    std::vector<double> sums(window+1),energies(window+1),scores(maxDelay+1);
    LatencyMeasurement result;result.confidence=1;
    for(unsigned pulse=0;pulse<3;++pulse){
        std::fill(time.begin(),time.end(),0);sums[0]=energies[0]=0;
        for(std::size_t i=0;i<window;++i){const double x=capture_[std::size_t(pulse)*window+i];time[i]=kiss_fft_scalar(x);sums[i+1]=sums[i]+x;energies[i+1]=energies[i]+x*x;}
        kiss_fftr(f.get(),time.data(),spectrum.data());
        for(std::size_t i=0;i<spectrum.size();++i){const auto a=spectrum[i],b=reference[i];spectrum[i]={a.r*b.r-a.i*b.i,a.r*b.i+a.i*b.r};}
        kiss_fftri(r.get(),spectrum.data(),correlation.data());
        double best=0;std::size_t lag=0;
        for(std::size_t i=0;i<=maxDelay;++i){const double sum=sums[i+length]-sums[i],energy=std::max(0.,energies[i+length]-energies[i]-sum*sum/length);
            const double score=energy>1e-14?double(correlation[i+length-1])/size/std::sqrt(referenceEnergy*energy):0;
            scores[i]=std::clamp(score,-1.,1.);if(std::abs(scores[i])>best){best=std::abs(scores[i]);lag=i;}
        }
        double other=0;const auto exclusion=std::max(std::size_t(8),std::size_t(rate_)/500);
        for(std::size_t i=0;i<scores.size();++i)if(i+exclusion<lag || i>lag+exclusion)other=std::max(other,std::abs(scores[i]));
        if(best<.55 || best<other*1.7)throw std::runtime_error("No clear loopback signal; check the cable and input channel");
        if(pulse && (scores[lag]<0)!=result.inverted)throw std::runtime_error("Latency signal polarity changed during capture");
        result.inverted=scores[lag]<0;result.delays[pulse]=std::uint32_t(lag);result.confidence=std::min(result.confidence,best);
    }
    auto sorted=result.delays;std::sort(sorted.begin(),sorted.end());result.frames=sorted[1];result.jitterFrames=double(sorted[2]-sorted[0]);
    result.driftSpanFrames=starts_.back()-starts_.front();
    result.driftPpm=(double(result.delays[2])-result.delays[0])/result.driftSpanFrames*1e6;
    result.stable=result.jitterFrames<=std::max(2.,rate_*.0005) && std::abs(result.driftPpm)<=100;
    return result;
}
}
