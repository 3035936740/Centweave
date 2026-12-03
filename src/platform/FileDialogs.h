// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
namespace cw {
enum class FileDialogKind {
    AudioFile, PluginFile, RasterToneBank, RasterSfx, ScaleFile, KeyboardMappingFile, ScaleExport, KeyboardMappingExport,
    AdditivePresetOpen, AdditivePresetSave, ProjectOpen, ProjectSave, ExportFile, SpectralWav, SysExSave, Folder
};
struct FileDialogSpec {
    bool save = false, folder = false;
    std::vector<std::string> extensions; // lowercase, with dot; empty accepts all files
    std::string defaultExtension;
};
FileDialogSpec fileDialogSpec(FileDialogKind kind);
// Platform dialog. nullopt means none is available and the caller shows the
// built-in browser; an empty path means the user cancelled.
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind kind);
void openFolder(const std::filesystem::path &);
} // namespace cw
