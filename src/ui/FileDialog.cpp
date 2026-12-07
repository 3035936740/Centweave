// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Built-in file browser used when the platform has no native dialog.
#include "core/Paths.h"
#include "platform/LocalFileOperation.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
namespace cw {
using gui::Icon;
using gui::Rect;
FileDialogSpec fileDialogSpec(FileDialogKind kind) {
    switch(kind) {
    case FileDialogKind::AudioClip: return {false, false, {".wav", ".flac", ".ogg", ".mp3", ".aif", ".aiff"}, {}};
    case FileDialogKind::AudioFile: {
        auto spec = fileDialogSpec(FileDialogKind::AudioClip);
        spec.extensions.push_back(".sf2");
        return spec;
    }
    case FileDialogKind::PluginFile: return {false, false, {".clap", ".vst3"}, {}};
    case FileDialogKind::InstrumentFile: {
        auto spec=fileDialogSpec(FileDialogKind::AudioFile);
        const auto plugin=fileDialogSpec(FileDialogKind::PluginFile);
        spec.extensions.insert(spec.extensions.end(),plugin.extensions.begin(),plugin.extensions.end());
        return spec;
    }
    case FileDialogKind::RasterSfx: return {false,false,{".json",".jsonl"},{}};
    case FileDialogKind::RasterToneBank: return {false,false,{".vstpreset",".xml",".bin",".json"},{}};
    case FileDialogKind::LanguagePack: return {false,false,{".json"},{}};
    case FileDialogKind::ThemePack: return {false,false,{".cwt",".zip"},{}};
    case FileDialogKind::WorkspaceExtension: return {false,false,{".zip",".rar",".7z"},{}};
    case FileDialogKind::ScaleFile: return {false, false, {".scl"}, {}};
    case FileDialogKind::KeyboardMappingFile: return {false, false, {".kbm"}, {}};
    case FileDialogKind::ScaleExport: return {true, false, {".scl"}, ".scl"};
    case FileDialogKind::KeyboardMappingExport: return {true, false, {".kbm"}, ".kbm"};
    case FileDialogKind::AdditivePresetOpen: return {false, false, {".cwa"}, {}};
    case FileDialogKind::AdditivePresetSave: return {true, false, {".cwa"}, ".cwa"};
    case FileDialogKind::CustomScaleOpen: return {false, false, {".cws"}, {}};
    case FileDialogKind::CustomScaleSave: return {true, false, {".cws"}, ".cws"};
    case FileDialogKind::InstrumentKeyLabelsOpen: return {false, false, {".cwkeys"}, {}};
    case FileDialogKind::InstrumentKeyLabelsSave: return {true, false, {".cwkeys"}, ".cwkeys"};
    case FileDialogKind::PresetOpen: return {false, false, {".cwpreset"}, {}};
    case FileDialogKind::PresetSave: return {true, false, {".cwpreset"}, ".cwpreset"};
    case FileDialogKind::ProjectOpen: return {false, false, {".cwv"}, {}};
    case FileDialogKind::ProjectSave: return {true, false, {".cwv"}, ".cwv"};
    case FileDialogKind::ExportFile: return {true, false, {".wav", ".flac", ".ogg", ".mp3", ".m4a", ".mid", ".midi"}, ".wav"};
    case FileDialogKind::ExportWav: return {true, false, {".wav"}, ".wav"};
    case FileDialogKind::ExportFlac: return {true, false, {".flac"}, ".flac"};
    case FileDialogKind::ExportOgg: return {true, false, {".ogg"}, ".ogg"};
    case FileDialogKind::ExportMp3: return {true, false, {".mp3"}, ".mp3"};
    case FileDialogKind::ExportM4a: return {true, false, {".m4a"}, ".m4a"};
    case FileDialogKind::ExportMidi: return {true, false, {".mid", ".midi"}, ".mid"};
    case FileDialogKind::OpenScoreMidi: return {false, false, {".mid", ".midi"}, {}};
    case FileDialogKind::OpenScoreBackdrop: return {false, false, {".png"}, {}};
    case FileDialogKind::ExportScoreVideo: return {true, false, {".mp4"}, ".mp4"};
    case FileDialogKind::SpectralWav: return {true, false, {".wav"}, ".wav"};
    case FileDialogKind::SysExSave: return {true, false, {".syx"}, ".syx"};
    case FileDialogKind::Folder: return {false, true, {}, {}};
    }
    return {};
}
namespace {
std::string lower(std::string s) {
    for(auto &c : s)c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool pluginBundleExtension(std::string_view extension) {
#ifdef __APPLE__
    if(extension==".clap")return true;
#endif
    return extension==".vst3";
}
bool isPluginBundle(FileDialogKind kind, const std::filesystem::path &path) {
    return (kind==FileDialogKind::PluginFile || kind==FileDialogKind::InstrumentFile) &&
        pluginBundleExtension(lower(pathToUtf8(path.extension())));
}
const char *dialogTitle(FileDialogKind kind) {
    switch(kind) {
    case FileDialogKind::AudioClip:
    case FileDialogKind::AudioFile: return "Choose audio file";
    case FileDialogKind::PluginFile: return "Choose plugin";
    case FileDialogKind::InstrumentFile: return "Replace instrument...";
    case FileDialogKind::RasterSfx: return "Import RasterTone SFX";
    case FileDialogKind::RasterToneBank: return "Import RasterTone tone bank";
    case FileDialogKind::LanguagePack: return "Import language pack...";
    case FileDialogKind::ThemePack: return "Import theme pack...";
    case FileDialogKind::WorkspaceExtension: return "Add extension package...";
    case FileDialogKind::ScaleFile: return "Import Scala .scl";
    case FileDialogKind::KeyboardMappingFile: return "Import Scala .kbm";
    case FileDialogKind::ScaleExport: return "Export Scala .scl";
    case FileDialogKind::KeyboardMappingExport: return "Export Scala .kbm";
    case FileDialogKind::AdditivePresetOpen: return "Import additive preset";
    case FileDialogKind::AdditivePresetSave: return "Export additive preset";
    case FileDialogKind::CustomScaleOpen: return "Load custom scale...";
    case FileDialogKind::CustomScaleSave: return "Save custom scale...";
    case FileDialogKind::InstrumentKeyLabelsOpen: return "Load key labels...";
    case FileDialogKind::InstrumentKeyLabelsSave: return "Save key labels...";
    case FileDialogKind::PresetOpen: return "Browse presets...";
    case FileDialogKind::PresetSave: return "Save preset as...";
    case FileDialogKind::ProjectOpen: return "Open .cwv";
    case FileDialogKind::ProjectSave: return "Save as...";
    case FileDialogKind::ExportFile:
    case FileDialogKind::ExportWav:
    case FileDialogKind::ExportFlac:
    case FileDialogKind::ExportOgg:
    case FileDialogKind::ExportMp3:
    case FileDialogKind::ExportM4a:
    case FileDialogKind::ExportMidi: return "Export";
    case FileDialogKind::OpenScoreMidi: return "Open MIDI...";
    case FileDialogKind::OpenScoreBackdrop: return "Choose background image...";
    case FileDialogKind::ExportScoreVideo: return "Export MP4...";
    case FileDialogKind::SpectralWav: return "Save WAV";
    case FileDialogKind::SysExSave: return "Save received SysEx";
    case FileDialogKind::Folder: return "Choose folder";
    }
    return "";
}
Icon entryIcon(const std::filesystem::directory_entry &entry) {
    const auto ext = lower(pathToUtf8(entry.path().extension()));
    if(ext == ".vst3" || ext == ".clap")return Icon::Plugin;
    if(entry.is_directory())return Icon::Folder;
    if(ext == ".sf2")return Icon::SoundFont;
    if(ext == ".cwv")return Icon::Note;
    if(ext == ".scl" || ext == ".kbm" || ext == ".cws")return Icon::Tuning;
    if(ext == ".mid")return Icon::Midi;
    return ext == ".wav" || ext == ".flac" || ext == ".ogg" || ext == ".mp3" || ext == ".aif" || ext == ".aiff" ? Icon::AudioFile : Icon::File;
}
} // namespace
void AppShell::requestFile(FileDialogKind kind, std::function<void(const std::filesystem::path &)> done,
                           std::filesystem::path initialDirectory) {
    fileOverwrite_.reset();
    fileRequest_.reset();
    try {
        if(initialDirectory.empty()) initialDirectory = defaultDialogDirectory(kind);
        initialDirectory = existingDialogDirectory(initialDirectory);
        if(auto native = fileChooser_ ? fileChooser_(kind) : nativeFileDialog(kind, initialDirectory)) {
            if(!native->empty())done(*native);
            return;
        }
    } catch(const std::exception &e) {
        status_ = e.what();
        return;
    }
    fileRequest_ = FileRequest{kind, std::move(done)};
    if(!initialDirectory.empty()) fileDirectory_ = std::move(initialDirectory);
    std::error_code error;
    if(fileDirectory_.empty() || !std::filesystem::is_directory(fileDirectory_, error)) {
        const char *home = std::getenv("HOME");
        fileDirectory_ = home && *home ? pathFromUtf8(home) : base_;
    }
    fileName_.clear();
    if(kind == FileDialogKind::ProjectSave && !projectPath_.empty())fileName_ = pathToUtf8(pathFromUtf8(projectPath_).filename());
    fileSelection_ = -1;
    fileScroll_ = 0;
    refreshFileDialog();
}
void AppShell::refreshFileDialog() {
    fileEntries_.clear();
    fileError_.clear();
    if(!fileRequest_)return;
    const auto spec = fileDialogSpec(fileRequest_->kind);
    std::error_code error;
    for(std::filesystem::directory_iterator it(fileDirectory_, std::filesystem::directory_options::skip_permission_denied, error), end;
        !error && it != end; it.increment(error)) {
        const auto name = pathToUtf8(it->path().filename());
        if(name.empty() || name[0] == '.')continue;
        std::error_code typeError;
        const bool directory = it->is_directory(typeError);
        const auto ext = lower(pathToUtf8(it->path().extension()));
        if(directory && !isPluginBundle(fileRequest_->kind,it->path())) {
            fileEntries_.push_back(*it);
            continue;
        }
        if(spec.folder)continue;
        if(spec.extensions.empty() || std::find(spec.extensions.begin(), spec.extensions.end(), ext) != spec.extensions.end())
            fileEntries_.push_back(*it);
    }
    if(error)fileError_ = error.message();
    std::sort(fileEntries_.begin(), fileEntries_.end(), [](const auto &a, const auto &b) {
        std::error_code e;
        const bool da = a.is_directory(e) && !pluginBundleExtension(pathToUtf8(a.path().extension()));
        const bool db = b.is_directory(e) && !pluginBundleExtension(pathToUtf8(b.path().extension()));
        if(da != db)return da;
        return lower(pathToUtf8(a.path().filename())) < lower(pathToUtf8(b.path().filename()));
    });
}
void AppShell::fileDialogPanel() {
    if(!fileRequest_)return;
    g().deferInputToModal(fileOverwrite_ ? "overwrite-file" : "file-dialog");
    auto complete = [&](const std::filesystem::path &path) {
        auto done = std::move(fileRequest_->done);
        fileRequest_.reset();fileOverwrite_.reset();fileName_.clear();
        try {done(path);} catch(const std::exception &e) {status_ = e.what();}
    };
    if(fileOverwrite_) {
        bool open = true, replace = false;
        if(g().beginModal("overwrite-file", L("Replace existing file?"), 480, 160, &open)) {
            const auto c = g().windowContent().shrink(12);
            g().label(c.takeTop(24), L("This file already exists. Replace it?"));
            g().label({c.x, c.y + 28, c.w, 24}, pathToUtf8(fileOverwrite_->filename()), g().theme().textDim);
            gui::Row buttons({c.x, c.bottom() - 28, c.w, 24}, 6);
            if(g().button(L("Cancel"), buttons.fromRight(86)))open = false;
            replace = g().button(L("Replace"), buttons.fromRight(110), gui::ButtonStyle::Danger);
            if(g().key(gui::Key::Escape))open = false;
        }
        g().endModal();
        if(replace) {
            const auto path = *fileOverwrite_;
            complete(path);
        } else if(!open)fileOverwrite_.reset();
        return;
    }
    const auto spec = fileDialogSpec(fileRequest_->kind);
    bool open = true;
    std::optional<std::filesystem::path> chosen;
    auto navigate = [&](const std::filesystem::path &folder) {
        fileDirectory_ = folder;
        fileSelection_ = -1;
        fileScroll_ = 0;
        refreshFileDialog();
    };
    if(g().beginModal("file-dialog", L(dialogTitle(fileRequest_->kind)), std::min(680.f, g().width() - 40), std::min(480.f, g().height() - 40), &open)) {
        const auto &t = g().theme();
        const Rect c = g().windowContent().shrink(10);
        gui::Row top({c.x, c.y, c.w, 24}, 4);
        if(g().iconButton("up", Icon::Up, top.next(24), false, L("Parent folder")) && fileDirectory_.has_parent_path())
            navigate(fileDirectory_.parent_path());
        if(g().iconButton("home", Icon::Home, top.next(24), false, L("Home folder"))) {
            const char *home = std::getenv("HOME");
            navigate(home && *home ? pathFromUtf8(home) : base_);
        }
        if(g().iconButton("resources", Icon::SoundFont, top.next(24), false, L("Bundled resources")))navigate(base_ / "resources");
        std::string path = pathToUtf8(fileDirectory_);
        if(g().textField("path", top.rest(), path, {}, true, true)) {
            std::error_code error;
            const auto target = pathFromUtf8(path);
            if(std::filesystem::is_directory(target, error))navigate(target);
            else fileError_ = L("Folder not found");
        }
        const float bottom = 64;
        const Rect list{c.x, c.y + 30, c.w, c.h - 30 - bottom};
        g().inset(list);
        const float rowH = 22;
        const auto origin = g().beginScroll("entries", list.shrink(1), float(fileEntries_.size()) * rowH + 4, fileScroll_);
        const Rect visible = list.shrink(1);
        for(std::size_t i = 0; i < fileEntries_.size(); ++i) {
            const Rect row{origin.x + 2, origin.y + 2 + float(i) * rowH, visible.w - 14, rowH};
            if(row.bottom() < visible.y || row.y > visible.bottom())continue;
            const auto &entry = fileEntries_[i];
            gui::Gui::Scope scope(g(), std::uint64_t(i));
            const auto name = pathToUtf8(entry.path().filename());
            std::error_code error;
            const bool directory = entry.is_directory(error) && !isPluginBundle(fileRequest_->kind,entry.path());
            const auto press = g().behavior(g().id("entry"), row);
            if(int(i) == fileSelection_) {g().dl().fill(row, t.selection);g().dl().fill({row.x, row.y, 2, row.h}, t.accent);}
            else if(press.hovered)g().dl().fill(row, t.hover);
            g().icon({row.x + 6, row.y + 4, 14, 14}, entryIcon(entry), directory ? t.accent : t.textDim);
            g().label({row.x + 26, row.y, row.w - 120, row.h}, name, int(i) == fileSelection_ ? t.textBright : t.text);
            if(!directory) {
                const auto size = entry.file_size(error);
                if(!error) {
                    char text[32];
                    if(size >= 1 << 20)std::snprintf(text, sizeof(text), "%.1f MB", double(size) / (1 << 20));
                    else std::snprintf(text, sizeof(text), "%.0f KB", std::ceil(double(size) / 1024));
                    g().label({row.right() - 90, row.y, 84, row.h}, text, t.textDim, t.smallFont, gui::Align::Right);
                }
            }
            if(press.pressed) {
                fileSelection_ = int(i);
                if(!directory || spec.folder)fileName_ = name;
            }
            if(press.doubleClicked) {
                if(directory)navigate(entry.path());
                else chosen = entry.path();
                break;
            }
        }
        g().endScroll();
        if(fileEntries_.empty())g().label(list, L(spec.folder ? "No sub-folders" : "No matching files"), t.textDim, 0, gui::Align::Center);
        const float fy = list.bottom() + 8;
        g().label({c.x, fy, 70, 24}, L(spec.folder ? "Folder" : "File name"), t.textDim);
        const bool enter = g().textField("name", {c.x + 74, fy, c.w - 74, 24}, fileName_, spec.folder ? L("Current folder") : "", true, true);
        if(!fileError_.empty())g().label({c.x, fy + 30, c.w - 200, 24}, fileError_, t.red, t.smallFont);
        else if(!spec.extensions.empty()) {
            std::string filter;
            for(const auto &ext : spec.extensions)filter += (filter.empty() ? "*" : "  *") + ext;
            g().label({c.x, fy + 30, c.w - 200, 24}, filter, t.textDim, t.smallFont);
        }
        gui::Row buttons({c.x, fy + 30, c.w, 24}, 6);
        if(g().button(L("Cancel"), buttons.fromRight(86)))open = false;
        const bool ok = g().button(L(spec.save ? "Save" : spec.folder ? "Choose folder" : "Open"), buttons.fromRight(110), gui::ButtonStyle::Accent);
        if((ok || enter) && !chosen) {
            if(spec.folder) {
                chosen = fileName_.empty() ? fileDirectory_ : fileDirectory_ / pathFromUtf8(fileName_);
            } else if(!fileName_.empty()) {
                auto target = pathFromUtf8(fileName_);
                if(target.is_relative())target = fileDirectory_ / target;
                std::error_code error;
                if(std::filesystem::is_directory(target, error) && !isPluginBundle(fileRequest_->kind,target))navigate(target);
                else if(spec.save) {
                    const auto ext = lower(pathToUtf8(target.extension()));
                    if(!spec.defaultExtension.empty() && std::find(spec.extensions.begin(), spec.extensions.end(), ext) == spec.extensions.end())
                        target += spec.defaultExtension;
                    chosen = target;
                } else if(std::filesystem::exists(target, error))chosen = target;
                else fileError_ = L("File not found");
            }
        }
        if(g().key(gui::Key::Escape))open = false;
    }
    g().endModal();
    if(chosen) {
        std::error_code error;
        if(spec.folder && !std::filesystem::is_directory(*chosen, error)) {
            fileError_ = L("Folder not found");
        } else if (fileRequest_->kind >= FileDialogKind::ExportWav && fileRequest_->kind <= FileDialogKind::ExportMidi &&
                   std::filesystem::exists(*chosen, error)) {
            fileError_ = L("Output exists; choose a new filename");
        } else if(spec.save && std::filesystem::exists(*chosen, error)) {
            fileOverwrite_ = *chosen;
        } else if(error)fileError_ = error.message();
        else complete(*chosen);
    } else if(!open)fileRequest_.reset();
}
} // namespace cw
