// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <span>
#include <vector>
namespace cw {
// Immutable source-derived envelope. Shared by sibling stretch voices; never
// constructed on audio. The soft floor is 200..180 dB below the source peak.
class TempoSilenceMap {
    std::span<const float> pcm_;
    std::vector<std::uint32_t> quietPrefix_,audiblePrefix_;
    double floor_=0;
    bool identicalChannels_=true;
    bool allPositiveZero_=true;
    bool firstPeakQuiet_=true;
    double peakAt(long long) const noexcept;
    bool quietRange(long long,long long) const noexcept;
    bool mutedRange(long long,long long) const noexcept;
public:
    enum class GainMode { Unity, Muted, Varying };
    explicit TempoSilenceMap(std::span<const float> stereo);
    bool identicalChannels() const noexcept {return identicalChannels_;}
    bool allPositiveZero() const noexcept {return allPositiveZero_;}
    GainMode gainMode(double first,double end,bool loop) const noexcept;
    float gainAt(double sourceFrame,bool loop) const noexcept;
};
}
