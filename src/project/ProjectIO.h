// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <atomic>
#include <filesystem>
#include <nlohmann/json_fwd.hpp>
namespace cw {
void saveProject(const Document &, const std::filesystem::path &, const std::filesystem::path &resourceBase = {});
// Creates a new portable folder; never overwrites an existing destination.
std::filesystem::path collectProject(const Document &, const std::filesystem::path &folder,
                                     const std::filesystem::path &resourceBase,
                                     const std::atomic<bool> *cancel = nullptr);
Document loadProject(const std::filesystem::path &);
std::string documentJson(const Document &);
nlohmann::json projectData(const Document &, bool currentSchema);
Document parseProjectData(nlohmann::json);
Document parseEditedProjectData(nlohmann::json,const Document &before);
nlohmann::json loadPresetData(const std::filesystem::path &);
void savePresetData(const nlohmann::json &, const std::filesystem::path &);
void saveScaleAppearancePreset(const std::filesystem::path &path,const PatternPitchGrid &,const ScaleAppearance &,
                               const std::vector<int> &disabledDegrees={});
ScaleAppearance loadScaleAppearancePreset(const std::filesystem::path &path,const PatternPitchGrid &,
                                         std::vector<int> *disabledDegrees=nullptr);
} // namespace cw
