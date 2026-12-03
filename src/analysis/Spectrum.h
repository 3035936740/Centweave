// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/sampler/SampleAsset.h"
#include "core/Model.h"
#include "analysis/HarmonicAnalysis.h"
namespace cw {
struct SpectralTrackingSettings {double toleranceCents=80;unsigned maxGapFrames=1,minFrames=2,maxTracks=8192;bool predictMotion=true,correctInitialOctave=true;};
struct SpectralTrackPoint {double seconds=0,hz=0,db=0;};
struct SpectralTrack {double startSeconds=0,endSeconds=0;std::vector<SpectralTrackPoint> points;};
struct SpectrumSettings {
    unsigned fftSize=8192,hop=2048,maxWindows=256,maxPeaks=32;
    double startSeconds=0,durationSeconds=5,minimumHz=20,maximumHz=20000,thresholdDb=-60;
    SpectralTrackingSettings tracking;
    HarmonicSettings harmonics;
};
struct SpectralPeak {double hz=0,db=0;};
struct SpectrumResult {
    unsigned fftSize=0,hop=0;int sampleRate=0;
    std::vector<double> times;
    std::vector<float> averageDb,stftDb; // Row-major time windows, one-sided bins.
    std::vector<SpectralPeak> peaks;
    std::vector<std::vector<SpectralPeak>> framePeaks;
    unsigned heatmapRows=128;double minimumHz=20,maximumHz=20000;
    std::vector<float> heatmapDb; // Time-major; each logarithmic row retains maximum bin energy.
    std::vector<SpectralTrack> tracks,fundamentalTracks;double analyzedSeconds=0;
    bool truncated=false;
    HarmonicAnalysis harmonics;
    std::vector<HarmonicAnalysis> frameHarmonics;
    std::uint64_t sourceFrames=0;
    std::string sourceFingerprint;
};
std::vector<SpectralTrack> trackSpectralPeaks(const SpectrumResult &,const SpectralTrackingSettings &);
std::vector<SpectralTrack> trackFundamentals(const SpectrumResult &,const SpectralTrackingSettings &,const HarmonicSettings & = {});
std::vector<Note> spectralTrackNotes(const std::vector<SpectralTrack> &,const std::string &,const TempoMap &,double originBeat);
SpectrumResult analyzeSpectrum(const SampleAsset &,const SpectrumSettings &);
SpectrumResult analyzeSpectrum(const std::filesystem::path &,const SpectrumSettings &,
                               const std::atomic<bool> *cancel=nullptr);
std::vector<Note> spectralPeakNotes(const std::vector<SpectralPeak> &,const std::string &channel,Beat duration=Beat(1));
}
