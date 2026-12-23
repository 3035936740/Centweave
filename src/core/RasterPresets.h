// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/RasterSettings.h"
#include <filesystem>
#include <string_view>
namespace cw {
inline constexpr int rasterFirstCustomPreset=120;
inline constexpr int rasterFirstCustomTone=15;
RasterSettings initialRasterSettings(int &tone);
struct RasterNamedPreset {int id;std::string_view name;int tone,volume,effect,envelope;};
const std::vector<RasterNamedPreset> &rasterNamedPresets();
void applyRasterNamedPreset(RasterSettings &,int &tone,int id);
struct RasterSfxPreset {RasterSequence sequence;RasterToneBank customTones;};
std::vector<RasterSfxPreset> parseRasterSfx(std::string_view,std::string_view sourceName="SFX");
std::vector<RasterSfxPreset> importRasterSfx(const std::filesystem::path &);
}
