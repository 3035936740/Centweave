// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SincVoice.h"
#include <samplerate.h>
#include <cmath>
#include <limits>
#include <algorithm>
#include <stdexcept>
namespace cw {
SincVoice::SincVoice(const SampleAsset &sample,std::size_t first,std::size_t end,bool loop,bool reverse)
    :sample_(sample),first_(first),end_(end),loop_(loop),reverse_(reverse){
    int error=0;state_=src_callback_new(&feed,SRC_SINC_MEDIUM_QUALITY,2,&error,this);
    if(!state_)throw std::runtime_error(src_strerror(error));
}
SincVoice::~SincVoice(){src_delete(state_);}
bool SincVoice::supportsStep(double step) noexcept {
    return std::isfinite(step) && std::abs(step)>=1./256 && std::abs(step)<=256;
}
long SincVoice::feed(void *opaque,float **data){
    auto &voice=*static_cast<SincVoice *>(opaque);*data=voice.input_.data();
    long frames=0;const auto first=std::int64_t(voice.first_),end=std::int64_t(voice.end_),length=end-first;
    for(;frames<512;++frames){
        auto index=voice.cursor_;
        // The one-frame prefix used to establish fractional phase is zero outside a one-shot.
        if(!voice.loop_ && (voice.reverse_?index<first:index>=end))break;
        if(voice.loop_)index=first+((index-first)%length+length)%length;
        float left=0,right=0;
        if(index>=first && index<end && !voice.sample_.readFrame(std::size_t(index),left,right,voice.streamHint_)){voice.feedFailed_=true;break;}
        voice.input_[frames*2]=left;voice.input_[frames*2+1]=right;
        voice.cursor_+=voice.reverse_?-1:1;
    }
    return frames;
}
bool SincVoice::reset(double position,double step) noexcept {
    if(!std::isfinite(position) || position<first_ || position>=end_ || !supportsStep(step) || src_reset(state_))return false;
    // Equivalent pitch-history/source-offset calculations can straddle an
    // integer by a few ULPs. Canonicalise that phase before filter priming:
    // fraction ~1 and fraction 0 must not use different initial filter ratios.
    const auto nearest=std::round(position);
    if(nearest>=first_ && nearest<end_ && std::abs(position-nearest)<=8*std::numeric_limits<double>::epsilon()*std::max(1.,std::abs(position)))position=nearest;
    const auto base=reverse_?std::ceil(position):std::floor(position);
    const auto fraction=reverse_?base-position:position-base;
    cursor_=std::int64_t(base)+(reverse_?1:-1);streamHint_=-1;feedFailed_=false;
    // Discard one output at a controlled ratio to advance the stream by 1+fraction
    // source frames. The next output then starts at the exact requested source phase.
    float discarded[2]{};const auto ratio=1/(1+fraction);
    if(src_set_ratio(state_,ratio) || src_callback_read(state_,ratio,1,discarded)!=1 || feedFailed_)return false;
    return src_set_ratio(state_,1/std::abs(step))==0;
}
int SincVoice::render(float *output,int frames,double step) noexcept {
    if(frames<0 || frames>256 || !supportsStep(step) || src_set_ratio(state_,1/std::abs(step)))return -1;
    const auto generated=src_callback_read(state_,1/std::abs(step),frames,output);
    return src_error(state_) || feedFailed_?-1:int(generated);
}
}
