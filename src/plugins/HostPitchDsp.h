// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/HostPitch.h"

namespace cw {
// One clock for all stereo buses of an isolated voice. Begin maps a segment
// of project time to source frames. Source chunks are bounded by the plugin
// block size. No SDK call, allocation or lock takes place inside this class.
class HostPitchDsp {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    static constexpr unsigned block=256;
    static constexpr double minRatio=.25,maxRatio=4.;
    HostPitchDsp(double rate,HostPitchMode mode,unsigned buses,unsigned pluginLatency);
    ~HostPitchDsp();
    unsigned latency() const noexcept;
    void reset() noexcept;
    void setVoiceLane(std::uint64_t ordinal) noexcept;
    int begin(unsigned frames,double ratio) noexcept; // negative means out of range
    void input(unsigned bus,unsigned offset,const float *stereo,unsigned frames) noexcept;
    void output(unsigned bus,float *stereo) noexcept;
    std::uint64_t sourceFrames() const noexcept;
};
} // namespace cw
