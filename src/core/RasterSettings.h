// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <string>
#include <array>
#include <optional>
#include <vector>
namespace cw {
struct RasterCustomTone {
    static constexpr int nativeMaxAmplitude = 7, maxAmplitude = 14;
    static constexpr int nativeMaxTableSpeed = 99, maxTableSpeed = 198;
    static constexpr int nativeMaxTableDepth = 48, maxTableDepth = 96;
    std::array<float,64> waveform{};
    std::array<float,32> pitch{},volume{};
    int waveformType=1,amplitude=4,effect=0,pitchSpeed=16,pitchDepth=12,volumeSpeed=16,volumeDepth=12,volumeCurveType=0;
    bool pitchOneShot=false,volumeOneShot=false;
    bool operator==(const RasterCustomTone &) const=default;
};
using RasterToneBank=std::array<RasterCustomTone,4>;
RasterToneBank defaultRasterToneBank();
struct RasterStep {
    int tick=0,lane=0,note=60,tone=0,volume=4,effect=0,expression=12,pan=0,envelope=0;
    bool operator==(const RasterStep &) const=default;
};
struct RasterSequence {
    std::string name;
    int sourceId=0,rootNote=60,lengthTicks=2;
    double secondsPerTick=.125;
    std::vector<RasterStep> events;
    bool operator==(const RasterSequence &) const=default;
};
struct RasterSettings {
    static constexpr int nativeMaxVolume = 7, previousMaxVolume = 63, maxVolume = 127, defaultVolume = 32;
    static constexpr int nativeMaxExpression = 15, maxExpression = 31;
    static constexpr int nativeMaxPan = 15, maxPan = 31;
    static constexpr double previousMaxRate = 192000, maxRate = 384000;
    static constexpr double previousMaxGain = 20, maxGain = 40;
    static constexpr double previousMaxBars = 256, maxBars = 512;
    double internalRate=22050,gain=.25,bars=4;
    int bits=16,extension=-1,volume=4,effect=0,expression=12,envelope=0;
    int customVolume = defaultVolume;
    double pan = 0; // Native coordinate, including fractional steps. Zero is the legacy center.
    bool smoothing=false,followTempo=false;
    std::optional<RasterToneBank> customTones;
    int namedPreset=-1;
    int intervalDivisions=12; // 0: original five-limit just intonation; 1..93: N-EDO.
    std::optional<RasterSequence> sequence;
    bool operator==(const RasterSettings &) const=default;
};
// Existing opaque source-state field, with an explicit type and payload version.
RasterSettings readRasterSettings(const std::string &);
std::string writeRasterSettings(const RasterSettings &);
void validateRasterSettings(const RasterSettings &);
bool usesExpandedRasterParameters(const RasterSettings &) noexcept;
}
