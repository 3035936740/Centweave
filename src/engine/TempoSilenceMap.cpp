// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoSilenceMap.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cmath>
#include <limits>
#include <stdexcept>
namespace cw {
TempoSilenceMap::TempoSilenceMap(std::span<const float> pcm):pcm_(pcm){
    if(pcm.empty() || pcm.size()%2)throw std::invalid_argument("Invalid stereo envelope source");
    const auto frames=pcm.size()/2;
    const auto blocks=(frames-1)/64+1;
    if(blocks>=std::numeric_limits<std::uint32_t>::max())throw std::invalid_argument("Tempo envelope too large");
    std::vector<double> minima(blocks,std::numeric_limits<double>::infinity()),maxima(blocks,0);
    double maximum=0,previous=0;
    for(std::size_t i=0;i<frames;++i){
        const double a=pcm[2*i],b=pcm[2*i+1];
        const auto leftBits=std::bit_cast<std::uint32_t>(pcm[2*i]);
        const auto rightBits=std::bit_cast<std::uint32_t>(pcm[2*i+1]);
        identicalChannels_ = identicalChannels_ && leftBits==rightBits;
        allPositiveZero_ = allPositiveZero_ && (leftBits|rightBits)==0;
        if(!std::isfinite(a) || !std::isfinite(b))throw std::invalid_argument("Nonfinite tempo stretch source");
        const auto peak=std::max(std::abs(a),std::abs(b));maximum=std::max(maximum,peak);
        // Index the same adjacent-frame peak used by gainAt. A lone zero
        // crossing must not send an otherwise loud block to the scalar path.
        if(i){
            const auto block=(i-1)/64;
            const auto adjacent=std::max(previous,peak);
            minima[block]=std::min(minima[block],adjacent);
            maxima[block]=std::max(maxima[block],adjacent);
        }
        previous=peak;
    }
    minima.back()=std::min(minima.back(),previous);
    maxima.back()=std::max(maxima.back(),previous);
    floor_=maximum*1e-10;
    firstPeakQuiet_=peakAt(0)<=floor_;
    // Prefix counts keep even a wrapped full-source query bounded.
    quietPrefix_.resize(blocks+1);
    audiblePrefix_.resize(blocks+1);
    for(std::size_t block=0;block<blocks;++block){
        quietPrefix_[block+1]=quietPrefix_[block]+(minima[block]<floor_*10);
        audiblePrefix_[block+1]=audiblePrefix_[block]+(maxima[block]>floor_);
    }
}
double TempoSilenceMap::peakAt(long long at)const noexcept{
    const auto frames=static_cast<long long>(pcm_.size()/2);
    if(at<0 || at>=frames)return 0;
    return std::max(std::abs(double(pcm_[2*std::size_t(at)])),std::abs(double(pcm_[2*std::size_t(at)+1])));
}
bool TempoSilenceMap::quietRange(long long first,long long last)const noexcept{
    return quietPrefix_[std::size_t(last/64)+1]!=quietPrefix_[std::size_t(first/64)];
}
bool TempoSilenceMap::mutedRange(long long first,long long last)const noexcept{
    return audiblePrefix_[std::size_t(last/64)+1]==audiblePrefix_[std::size_t(first/64)];
}
TempoSilenceMap::GainMode TempoSilenceMap::gainMode(double first,double end,bool loop)const noexcept{
    // Called only for bounded monotonically increasing source windows. Invalid
    // inputs conservatively select the scalar path, whose gain fails closed.
    if(!std::isfinite(first) || !std::isfinite(end) || end<first || std::abs(first)>1e15 || std::abs(end)>1e15)return GainMode::Varying;
    if(floor_==0)return GainMode::Muted;
    auto a=static_cast<long long>(std::floor(first)),b=static_cast<long long>(std::ceil(end))+1;
    const auto frames=static_cast<long long>(pcm_.size()/2);
    if(!loop){
        if(a>=0 && b<frames && !quietRange(a,b))return GainMode::Unity;
        // The scalar envelope also sees the first sample from source frame -1.
        if(a<=-1 && b>=-1 && !firstPeakQuiet_)return GainMode::Varying;
        const auto low=std::max(0LL,a),high=std::min(frames-1,b);
        return low>high || mutedRange(low,high)?GainMode::Muted:GainMode::Varying;
    }
    const auto length=b-a+1;
    if(length>=frames)return quietRange(0,frames-1)?GainMode::Varying:GainMode::Unity;
    a%=frames;if(a<0)a+=frames;b=a+length-1;
    if(b<frames){
        if(!quietRange(a,b))return GainMode::Unity;
        if((b<frames-1 || firstPeakQuiet_) && mutedRange(a,b))return GainMode::Muted;
    }else{
        if(!quietRange(a,frames-1) && !quietRange(0,b-frames))return GainMode::Unity;
        if(firstPeakQuiet_ && mutedRange(a,frames-1) && mutedRange(0,b-frames))return GainMode::Muted;
    }
    return GainMode::Varying;
}
float TempoSilenceMap::gainAt(double frame,bool loop)const noexcept{
    if(!std::isfinite(frame) || std::abs(frame)>1e15 || floor_==0)return 0;
    auto first=static_cast<long long>(std::floor(frame));
    auto next=first+1;
    if(loop){
        const auto frames=static_cast<long long>(pcm_.size()/2);
        first%=frames;if(first<0)first+=frames;
        next=first+1==frames?0:first+1;
    }
    const auto envelope=std::max(peakAt(first),peakAt(next));
    const auto x=std::clamp((envelope-floor_)/(floor_*9),0.,1.);
    return float(x*x*(3-2*x));
}
}
