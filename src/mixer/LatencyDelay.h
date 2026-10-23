// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>
namespace cw {
class LatencyDelay {
    std::vector<float> ring_;
    std::size_t write_ = 0;

  public:
    void prepare(std::uint32_t frames) {
        if (frames > 480000)
            throw std::runtime_error("Plugin latency exceeds supported 480000 samples");
        ring_.assign(std::size_t(frames) * 2, 0);
        write_ = 0;
    }
    void reset() {
        std::fill(ring_.begin(), ring_.end(), 0.f);
        write_ = 0;
    }
    void process(float *stereo, int frames) noexcept {
        if (ring_.empty())
            return;
        for (int i = 0; i < frames; ++i) {
            std::swap(stereo[2 * i], ring_[write_]);
            std::swap(stereo[2 * i + 1], ring_[write_ + 1]);
            write_ += 2;
            if (write_ == ring_.size())
                write_ = 0;
        }
    }
};
} // namespace cw
