// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>
namespace cw {
struct LatencyMeasurement {
    std::array<std::uint32_t,3> delays{};
    double confidence=0,jitterFrames=0,driftPpm=0;
    std::uint32_t frames=0;
    bool stable=false,inverted=false;
};
// Fixed buffers prepared by the owner. process() is the sole audio-thread writer.
// Stop the device before analyze() or destroying the probe.
class LatencyCalibration {
    unsigned rate_,channel_;
    std::vector<float> signal_,capture_;
    std::array<std::uint32_t,3> starts_{};
    std::uint32_t cursor_=0;
    std::atomic<std::uint32_t> published_{0};
    bool invalid_=false,clipped_=false;
  public:
    LatencyCalibration(unsigned rate,unsigned inputChannel=0);
    void process(const float *,unsigned channels,float *,std::uint32_t frames) noexcept;
    bool done() const noexcept {return published_.load(std::memory_order_acquire)==capture_.size();}
    float progress() const noexcept {return float(published_.load(std::memory_order_relaxed))/float(capture_.size());}
    unsigned rate() const noexcept {return rate_;}
    LatencyMeasurement analyze() const;
};
}
