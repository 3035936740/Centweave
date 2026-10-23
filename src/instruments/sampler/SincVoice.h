// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sampler/SampleAsset.h"
#include <array>
#include <cstdint>
struct SRC_STATE_tag;
namespace cw {
// Owns one streaming converter. Construct/destruct only while the device is stopped.
class SincVoice {
    const SampleAsset &sample_;
    std::size_t first_,end_;
    bool loop_,reverse_;
    std::int64_t cursor_=0;
    SRC_STATE_tag *state_=nullptr;
    std::array<float,1024> input_{};
    int streamHint_=-1;
    bool feedFailed_=false;
    static long feed(void *,float **);
  public:
    SincVoice(const SampleAsset &,std::size_t,std::size_t,bool,bool);
    ~SincVoice();
    SincVoice(const SincVoice &)=delete;
    SincVoice &operator=(const SincVoice &)=delete;
    static bool supportsStep(double) noexcept;
    bool reset(double position,double step) noexcept;
    int render(float *,int,double step) noexcept;
};
}
