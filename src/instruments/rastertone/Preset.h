// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <string>
#include <cstdint>
#include <memory>
#include <vector>

namespace cw::rastertone
{
enum class PresetKind { instrument, factorySfx, userSfx, importedSfx };

struct StepEvent
{
    int tick = 0;
    int lane = 0;
    int note = 60;
    int tone = 0;
    int volume = 4;
    int effect = 0;
    int expression = 12;
    int pan = 0;
    int envelope = 0;
};

struct CustomToneSettings
{
    std::array<float, 64> waveform {};
    std::array<float, 32> pitch {};
    std::array<float, 32> volume {};
    int waveformType = 1;
    int amplitude = 4;
    int effect = 0;
    int pitchSpeed = 16;
    int pitchDepth = 12;
    bool pitchOneShot = false;
    int volumeSpeed = 16;
    int volumeDepth = 12;
    bool volumeOneShot = false;
    int volumeCurveType = 0; // 0 = logarithmic, 1 = linear
};

using CustomToneBank = std::array<CustomToneSettings, 4>;

struct Preset
{
    std::string name;
    std::string category;
    PresetKind kind = PresetKind::instrument;
    int sourceId = 0;
    int tone = 0;
    int volume = 4;
    int effect = 0;
    int expression = 12;
    float pan = 0.f;
    int envelope = 0;
    double secondsPerTick = 0.125;
    int rootNote = 60;
    int lengthTicks = 1;
    std::vector<StepEvent> events;
    std::array<std::array<float, 64>, 4> waveMemory {};
    CustomToneBank customTones {};
    float customVolumeGain = 1.f;
};

} // namespace cw::rastertone
