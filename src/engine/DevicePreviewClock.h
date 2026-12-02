// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace cw {
struct PreviewClockBlock {
    std::uint64_t ns=0;
    double nsPerFrame=0;
    double roundingRemainder=0;

    PreviewClockBlock advanced(std::uint32_t frames) const noexcept {
        // Keep nested splits on the same time axis as the original block.
        const auto delta=nsPerFrame*frames+roundingRemainder;
        const auto whole=std::floor(delta+.5);
        return {ns+std::uint64_t(whole),nsPerFrame,delta-whole};
    }
};

// One audio owner. Fixed-size rendering can arrive in bursts within the device
// service period. Keep adjacent sample windows contiguous and slew slowly
// toward wall time so the device and steady clock can drift independently.
class DevicePreviewClock {
    std::uint64_t nextNs_=0;

public:
    void reset() noexcept {nextNs_=0;}

    PreviewClockBlock next(std::uint64_t measuredNs,std::uint32_t frames,
                           double rate,std::uint64_t stallNs) noexcept {
        if(!frames)return {};
        if(!nextNs_ || (measuredNs>nextNs_ && measuredNs-nextNs_>stallNs))
            nextNs_=measuredNs; // Preserve real stalls as gaps.
        const auto phase=measuredNs>=nextNs_?double(measuredNs-nextNs_):-double(nextNs_-measuredNs);
        const auto slew=std::clamp(phase/2e9,-.005,.005);
        const auto duration=std::uint64_t(std::llround(double(frames)*1e9/rate*(1+slew)));
        const PreviewClockBlock block{nextNs_,double(duration)/frames};
        nextNs_+=duration;
        return block;
    }
};
}
