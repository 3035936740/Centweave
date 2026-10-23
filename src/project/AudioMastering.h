// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/WavEncoding.h"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
namespace cw {
enum class ExportNormalization {None,TruePeak,IntegratedLoudness};
enum class ExportDither {None,Tpdf};
struct AudioMasteringOptions {
    ExportNormalization normalization=ExportNormalization::None;
    ExportDither dither=ExportDither::None;
    double targetLufs=-14,targetPeakDbtp=-1;
    std::uint64_t ditherSeed=0x43656e7477656176ULL;
    bool enabled() const {return normalization!=ExportNormalization::None || dither!=ExportDither::None;}
};
struct AudioMeasurement {
    std::optional<double> integratedLufs;
    double truePeak=0;
    std::uint64_t frames=0;
};
struct AudioMasteringReport {
    bool completed=false,ditherApplied=false,peakLimited=false,targetReached=false,preLossyEncoding=false;
    double gainDb=0;
    std::uint64_t clippedSamples=0;
    AudioMeasurement before,after;
};
void validateMastering(const AudioMasteringOptions &,WavEncoding);
AudioMeasurement measureAudioFile(const std::filesystem::path &,const std::atomic<bool> *cancel=nullptr);
// Non-realtime, bounded streaming memory. Renders no instruments a second time.
// Output must not exist. Writes a private temporary and commits only verified audio.
AudioMasteringReport masterAudioFile(const std::filesystem::path &floatSource,const std::filesystem::path &output,WavEncoding,const AudioMasteringOptions &,const std::atomic<bool> *cancel=nullptr);
}
