// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
namespace cw {
enum class FileDialogKind {
    AudioFile, PluginFile, InstrumentFile, LanguagePack, ThemePack, RasterToneBank, RasterSfx, ScaleFile, KeyboardMappingFile, ScaleExport, KeyboardMappingExport,
    AdditivePresetOpen, AdditivePresetSave, CustomScaleOpen, CustomScaleSave, ProjectOpen, ProjectSave, ExportFile, SpectralWav, SysExSave, Folder,
    InstrumentKeyLabelsOpen, InstrumentKeyLabelsSave, PresetOpen, PresetSave,
    ExportWav, ExportFlac, ExportOgg, ExportMp3, ExportM4a, ExportMidi, WorkspaceExtension, AudioClip,
    OpenScoreMidi, OpenScoreBackdrop, ExportScoreVideo
};
struct FileDialogSpec {
    bool save = false, folder = false;
    std::vector<std::string> extensions; // lowercase, with dot; empty accepts all files
    std::string defaultExtension;
};
FileDialogSpec fileDialogSpec(FileDialogKind kind);
// Platform dialog. nullopt means none is available and the caller shows the
// built-in browser; an empty path means the user cancelled.
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind kind,
    const std::filesystem::path &initialDirectory = {});
void openFolder(const std::filesystem::path &);
enum class FileContextMenuResult { Dismissed, Invoked, RecycleRequested };
bool fileContextMenuAvailable() noexcept;
FileContextMenuResult showFileContextMenu(const std::filesystem::path &);
void revealInFileManager(const std::filesystem::path &);
// Called only after the application has confirmed the selected item with the user.
void moveToRecycleBin(const std::filesystem::path &);
} // namespace cw
