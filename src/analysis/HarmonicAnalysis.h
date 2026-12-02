// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <vector>
namespace cw {
struct SpectralPeak;
struct HarmonicSettings {
    double minimumHz=40,maximumHz=2000,toleranceCents=20,minimumSnrDb=12;
    int maximumGroups=4,maximumPartial=16,minimumMatches=3;
};
struct HarmonicPartial {std::size_t peak=0;unsigned number=1;double errorCents=0;};
struct HarmonicGroup {
    double hz=0;
    bool observedFundamental=false,confirmed=false;
    std::vector<HarmonicPartial> partials;
};
struct HarmonicAnalysis {
    double noiseFloorDb=-180;
    std::vector<HarmonicGroup> groups;
    std::vector<std::size_t> residual;
};
void validateHarmonicSettings(const HarmonicSettings &);
// Greedy harmonic-family explanation of resolved peaks, not source-separated
// audio. Coincident partials cannot be uniquely assigned to physical sources.
HarmonicAnalysis analyzeHarmonics(const std::vector<SpectralPeak> &,const HarmonicSettings &,double noiseFloorDb=-180);
}
