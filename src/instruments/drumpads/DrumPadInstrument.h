// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "core/DrumKit.h"
#include <filesystem>
#include <memory>
namespace cw {
// Check decoded size before allocating. Pad sounds are resident for immediate triggering.
std::size_t drumSampleFrames(const std::filesystem::path &);
std::unique_ptr<IInstrument> makeDrumPadInstrument(const DrumKit &,const std::filesystem::path &base,double rate,bool offline);
}
