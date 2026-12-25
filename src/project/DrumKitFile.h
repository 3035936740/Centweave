// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/DrumKit.h"
#include <filesystem>

namespace cw {
// Normal saves reference user files in place. Portable exports keep external
// media next to the kit. Factory samples always resolve at the installation.
void saveDrumKit(DrumKit,const std::filesystem::path &,const std::filesystem::path &base,bool portable);
DrumKit loadDrumKit(const std::filesystem::path &,const std::filesystem::path &base);
}
