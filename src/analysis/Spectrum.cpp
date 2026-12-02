// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/Spectrum.h"
#include <kiss_fftr.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <stdexcept>
namespace cw {
SpectrumResult analyzeSpectrum(const SampleAsset &sample,const SpectrumSettings &s){
    validateHarmonicSettings(s.harmonics);
    if(sample.sampleRate<8000 || sample.sampleRate>384000 || sample.stereo.size()%2 || sample.frames()<2 || s.fftSize<256 || s.fftSize>65536 || (s.fftSize&(s.fftSize-1)) || !s.hop || s.hop>s.fftSize || !s.maxWindows || s.maxWindows>256 || !s.maxPeaks || s.maxPeaks>128 || !std::isfinite(s.startSeconds) || s.startSeconds<0 || !std::isfinite(s.durationSeconds) || s.durationSeconds<=0 || s.durationSeconds>600 || !std::isfinite(s.minimumHz) || s.minimumHz<=0 || !std::isfinite(s.maximumHz) || s.maximumHz<=s.minimumHz || !std::isfinite(s.thresholdDb) || s.thresholdDb< -180 || s.thresholdDb>24)
        throw std::invalid_argument("Invalid spectrum settings or sample");
    const auto duration=double(sample.frames())/sample.sampleRate;
    if(s.startSeconds>=duration)throw std::invalid_argument("Spectrum start is outside sample");
    const auto first=std::size_t(std::llround(s.startSeconds*sample.sampleRate));
    const auto available=std::min(sample.frames()-first,std::size_t(std::llround(s.durationSeconds*sample.sampleRate)));
    if(available<2)throw std::invalid_argument("Spectrum range is too short");
    const auto wanted=available<=s.fftSize?1:1+(available-s.fftSize+s.hop-1)/s.hop;
    const auto count=std::min<std::size_t>(wanted,s.maxWindows);const auto bins=s.fftSize/2+1;
    SpectrumResult result;result.sampleRate=sample.sampleRate;result.fftSize=s.fftSize;result.hop=s.hop;result.truncated=wanted>count;
    result.sourceFrames=sample.frames();result.sourceFingerprint=spectralSourceFingerprint(sample.sampleRate,sample.stereo);
    result.stftDb.reserve(count*bins);result.times.reserve(count);std::vector<double> powers(bins),framePower(bins),window(s.fftSize),input(s.fftSize);std::vector<kiss_fft_cpx> output(bins);
    double windowSum=0;for(unsigned i=0;i<s.fftSize;++i){window[i]=.5-.5*std::cos(2*std::numbers::pi*i/s.fftSize);windowSum+=window[i];}
    auto *plan=kiss_fftr_alloc(int(s.fftSize),0,nullptr,nullptr);if(!plan)throw std::bad_alloc();
    std::unique_ptr<std::remove_pointer_t<kiss_fftr_cfg>,decltype(&std::free)> owned(plan,&std::free);
    const auto db=[](double power){return float(std::max(-180.,10*std::log10(std::max(power,1e-18))));};
    auto detect=[&](const std::vector<double> &powers){
    std::vector<SpectralPeak> peaks;const auto minHz=s.minimumHz,maxHz=std::min(s.maximumHz,sample.sampleRate*.5);
    for(unsigned k=1;k+1<bins;++k){
        if(powers[k]<=powers[k-1] || powers[k]<powers[k+1] || db(powers[k])<s.thresholdDb)continue;
        const auto left=std::log(std::max(powers[k-1],1e-30)),middle=std::log(std::max(powers[k],1e-30)),right=std::log(std::max(powers[k+1],1e-30));
        const auto denominator=left-2*middle+right;const auto offset=denominator==0?0:std::clamp(.5*(left-right)/denominator,-.5,.5);
        const auto hz=(k+offset)*sample.sampleRate/s.fftSize;if(hz<minHz || hz>maxHz)continue;
        peaks.push_back({hz,db(powers[k])});
    }
    std::sort(peaks.begin(),peaks.end(),[](const auto &a,const auto &b){return a.db>b.db;});if(peaks.size()>s.maxPeaks)peaks.resize(s.maxPeaks);
    std::sort(peaks.begin(),peaks.end(),[](const auto &a,const auto &b){return a.hz<b.hz;});return peaks;
    };
    std::vector<double> noise;
    const auto harmonicAnalysis=[&](const std::vector<double> &power,const std::vector<SpectralPeak> &peaks){
        noise.clear();for(unsigned k=1;k+1<bins;++k){const auto hz=double(k)*sample.sampleRate/s.fftSize;if(hz>=s.minimumHz && hz<=s.maximumHz)noise.push_back(power[k]);}
        double floor=-180;if(!noise.empty()){const auto middle=noise.begin()+noise.size()/2;std::nth_element(noise.begin(),middle,noise.end());floor=db(*middle);}
        return analyzeHarmonics(peaks,s.harmonics,floor);
    };
    result.minimumHz=s.minimumHz;result.maximumHz=std::min(s.maximumHz,sample.sampleRate*.5);result.heatmapDb.reserve(count*result.heatmapRows);
    for(std::size_t frame=0;frame<count;++frame){
        const auto offset=frame*s.hop;std::fill(framePower.begin(),framePower.end(),0);
        for(unsigned channel=0;channel<2;++channel){
            for(unsigned i=0;i<s.fftSize;++i){double value=offset+i<available?sample.stereo[2*(first+offset+i)+channel]:0;if(!std::isfinite(value))throw std::invalid_argument("Non-finite spectrum input");input[i]=value*window[i];}
            kiss_fftr(plan,input.data(),output.data());
            for(unsigned k=0;k<bins;++k){const auto scale=(k==0 || k+1==bins)?1/windowSum:2/windowSum;framePower[k]+=.5*(output[k].r*output[k].r+output[k].i*output[k].i)*scale*scale;}
        }
        result.framePeaks.push_back(detect(framePower));
        result.frameHarmonics.push_back(harmonicAnalysis(framePower,result.framePeaks.back()));
        for(unsigned row=0;row<result.heatmapRows;++row){
            if(result.maximumHz<=result.minimumHz){result.heatmapDb.push_back(-180);continue;}
            const auto firstHz=std::exp(std::log(result.minimumHz)+(std::log(result.maximumHz)-std::log(result.minimumHz))*double(row)/result.heatmapRows);
            const auto lastHz=std::exp(std::log(result.minimumHz)+(std::log(result.maximumHz)-std::log(result.minimumHz))*double(row+1)/result.heatmapRows);
            const auto begin=std::min<unsigned>(bins-1,unsigned(firstHz*s.fftSize/sample.sampleRate));
            const auto end=std::min<unsigned>(bins-1,unsigned(std::ceil(lastHz*s.fftSize/sample.sampleRate)));
            double peak=0;for(unsigned k=begin;k<=end;++k)peak=std::max(peak,framePower[k]);result.heatmapDb.push_back(db(peak));
        }
        result.times.push_back(double(first+offset)/sample.sampleRate);
        for(unsigned k=0;k<bins;++k){powers[k]+=framePower[k];result.stftDb.push_back(db(framePower[k]));}
    }
    for(auto &power:powers)power/=count;result.averageDb.reserve(bins);for(auto power:powers)result.averageDb.push_back(db(power));
    result.peaks=detect(powers);result.harmonics=harmonicAnalysis(powers,result.peaks);result.analyzedSeconds=double(std::min(available,(count-1)*s.hop+s.fftSize))/sample.sampleRate;result.tracks=trackSpectralPeaks(result,s.tracking);result.fundamentalTracks=trackFundamentals(result,s.tracking,s.harmonics);return result;
}
std::vector<Note> spectralPeakNotes(const std::vector<SpectralPeak> &peaks,const std::string &channel,Beat duration){
    if(channel.empty() || duration.value()<=0 || !std::isfinite(duration.value()) || peaks.size()>128)throw std::invalid_argument("Invalid spectral note target");
    std::vector<Note> notes;notes.reserve(peaks.size());
    for(const auto &peak:peaks){if(!std::isfinite(peak.hz) || peak.hz<=0 || !std::isfinite(peak.db))throw std::invalid_argument("Invalid spectral peak");Note note;note.id=newId();note.duration=duration;note.pitch={PitchBinding::AbsoluteHz,peak.hz,{}};note.channelId=channel;note.velocity=std::clamp(std::pow(10.,peak.db/20),.05,1.);notes.push_back(std::move(note));}return notes;
}
}
