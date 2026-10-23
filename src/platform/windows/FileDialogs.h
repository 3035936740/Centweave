// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
namespace cw {
std::filesystem::path chooseAudioFile();
std::filesystem::path choosePluginFile();
std::filesystem::path chooseScaleFile();
std::filesystem::path chooseScaleExportFile(bool keyboardMapping = false);
std::filesystem::path chooseKeyboardMappingFile();
std::filesystem::path chooseProjectFile(bool save);
std::filesystem::path chooseExportFile();
std::filesystem::path chooseSpectralWavFile();
std::filesystem::path chooseAudioFolder();
void openFolder(const std::filesystem::path &);
} // namespace cw
