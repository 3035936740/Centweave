// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
namespace cw {
enum class FileDialogKind {
    AudioFile, PluginFile, InstrumentFile, LanguagePack, ThemePack, ScaleFile, KeyboardMappingFile, ScaleExport, KeyboardMappingExport,
    AdditivePresetOpen, AdditivePresetSave, CustomScaleOpen, CustomScaleSave, ProjectOpen, ProjectSave, ExportFile, SpectralWav, SysExSave, Folder,
    DrumKitOpen, DrumKitSave, DrumKitExport,
    InstrumentKeyLabelsOpen, InstrumentKeyLabelsSave, PresetOpen, PresetSave,
    ScaleAppearanceOpen, ScaleAppearanceSave,
    ExportWav, ExportFlac, ExportOgg, ExportMp3, ExportM4a, ExportMidi, ExportMidi2, WorkspaceExtension, AudioClip,
    OpenScoreMidi, OpenScoreBackdrop, ExportScoreVideo, KeyboardLayoutOpen, KeyboardLayoutSave,
    ExtensionPresetOpen, ExtensionPresetSave, LinkSnapOpen, LinkSnapSave, SoundFontFile
};
struct FileDialogSpec {
    bool save = false, folder = false;
    std::vector<std::string> extensions; // lowercase, with dot; empty accepts all files
    std::string defaultExtension;
};
FileDialogSpec fileDialogSpec(FileDialogKind kind);
void openFolder(const std::filesystem::path &);
enum class FileContextMenuResult { Dismissed, Invoked, RecycleRequested };
bool fileContextMenuAvailable() noexcept;
FileContextMenuResult showFileContextMenu(const std::filesystem::path &);
void revealInFileManager(const std::filesystem::path &);
// Called only after the application has confirmed the selected item with the user.
void moveToRecycleBin(const std::filesystem::path &);
} // namespace cw
