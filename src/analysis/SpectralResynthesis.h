// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sampler/SampleAsset.h"
#include <atomic>
#include "core/SpectralMask.h"
#include <optional>
namespace cw {
struct SpectralRegion {
    double startSeconds=0,endSeconds=1,lowerHz=0,upperHz=20000,gainDb=-12,fadeSeconds=0;
    bool enabled=true;
    bool operator==(const SpectralRegion &) const = default;
};
void validateSpectralRegions(const std::vector<SpectralRegion> &);
// Relative to the selected audio range; overlapping region gains add in dB.
double spectralRegionGainDb(const SpectralRegion &,double seconds,double hz);
struct SpectralResynthesisSettings {
    unsigned fftSize=8192;
    double startSeconds=0,durationSeconds=5;
    double lowerHz=0,upperHz=20000,gainDb=0;
    std::vector<SpectralRegion> regions;
    std::optional<SpectralMaskEdit> mask;
};
// Independent stereo complex STFT, band gain, inverse STFT and normalized overlap-add.
SampleAsset resynthesizeSpectrum(const SampleAsset &,const SpectralResynthesisSettings &,
                                 const std::atomic<bool> *cancel=nullptr);
// Decodes the selected frames and writes the reconstructed WAV in bounded blocks.
void resynthesizeSpectrumToWav(const std::filesystem::path &input,const std::filesystem::path &output,
                               const SpectralResynthesisSettings &,const std::atomic<bool> *cancel=nullptr);
// Publishes a new float WAV only after successful close; existing files are never replaced.
void saveSpectralWav(const SampleAsset &,const std::filesystem::path &);
}
