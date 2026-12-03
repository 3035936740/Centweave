// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <string>
#include <span>
#include <vector>
namespace cw {
inline constexpr std::uint64_t maxSpectralSourceFrames = std::uint64_t{1} << 48;

struct SpectralMaskGrid {
    unsigned width=256,height=128;
    double durationSeconds=1,minimumHz=20,maximumHz=20000;
    // Rows are logarithmic-frequency bins, columns are time cells.
    // Exact hundredths of a dB. Zero leaves the original spectrum unchanged.
    std::vector<std::int16_t> gain=std::vector<std::int16_t>(256*128);
    bool operator==(const SpectralMaskGrid &)const=default;
};
struct SpectralMaskEdit {
    std::string id,asset,fingerprint;
    unsigned sourceRate=48000,fftSize=8192;
    std::uint64_t sourceFrames=0;
    double startSeconds=0;
    SpectralMaskGrid grid;
    bool operator==(const SpectralMaskEdit &)const=default;
};
void validateSpectralMask(const SpectralMaskGrid &);
void validateSpectralMaskEdit(const SpectralMaskEdit &);
// Normalized time/log-frequency coordinates. Each stroke replaces touched
// cells; erasing paints zero. A line fills gaps between mouse samples.
void paintSpectralMask(SpectralMaskGrid &,double x0,double y0,double x1,double y1,double radiusX,double radiusY,int gainCentiDb);
void fillSpectralMask(SpectralMaskGrid &,unsigned x0,unsigned y0,unsigned x1,unsigned y1,int gainCentiDb);
void moveSpectralMask(SpectralMaskGrid &,unsigned x0,unsigned y0,unsigned x1,unsigned y1,int dx,int dy);
double spectralMaskGainDb(const SpectralMaskGrid &,double seconds,double hz);
// Full decoded-PCM identity for edit binding, not a security signature.
std::string spectralSourceFingerprint(int rate,std::span<const float> stereo);
}
