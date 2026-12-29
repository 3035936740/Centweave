// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// File browser shared by open, save, and folder-selection actions.
#include "core/Paths.h"
#include "platform/LocalFileOperation.h"
#include "ui/AppShell.h"
#include "ui/BeginnerGuide.h"
#include "ui/ExampleProjects.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <SDL3/SDL_filesystem.h>
#ifdef _WIN32
#include "platform/windows/WindowOwner.h"
#endif
namespace cw {
using gui::Icon;
using gui::Rect;
FileDialogSpec fileDialogSpec(FileDialogKind kind) {
    switch(kind) {
    case FileDialogKind::SoundFontFile: return {false, false, {".sf2", ".sf3"}, {}};
    case FileDialogKind::AudioClip: return {false, false, {".wav", ".flac", ".ogg", ".mp3", ".m4a", ".wv", ".aif", ".aiff"}, {}};
    case FileDialogKind::AudioFile: {
        auto spec = fileDialogSpec(FileDialogKind::AudioClip);
        spec.extensions.push_back(".sf2");
        spec.extensions.push_back(".sf3");
        return spec;
    }
    case FileDialogKind::PluginFile: {
        FileDialogSpec spec{false, false, {".clap", ".vst3"}, {}};
#if defined(_WIN32) || defined(__linux__)
        spec.extensions.push_back(".vst");
#endif
#if defined(_WIN32)
        spec.extensions.push_back(".dll");
#elif defined(__linux__)
        spec.extensions.push_back(".so");
#endif
        return spec;
    }
    case FileDialogKind::InstrumentFile: {
        auto spec=fileDialogSpec(FileDialogKind::AudioFile);
        const auto plugin=fileDialogSpec(FileDialogKind::PluginFile);
        spec.extensions.insert(spec.extensions.end(),plugin.extensions.begin(),plugin.extensions.end());
        return spec;
    }
    case FileDialogKind::LanguagePack: return {false,false,{".json"},{}};
    case FileDialogKind::ThemePack: return {false,false,{".cwt",".zip"},{}};
    case FileDialogKind::WorkspaceExtension: return {false,false,{".zip",".rar",".7z"},{}};
    case FileDialogKind::ScaleFile: return {false, false, {".scl", ".tun", ".swi"}, {}};
    case FileDialogKind::KeyboardMappingFile: return {false, false, {".kbm"}, {}};
    case FileDialogKind::ScaleExport: return {true, false, {".scl"}, ".scl"};
    case FileDialogKind::KeyboardMappingExport: return {true, false, {".kbm"}, ".kbm"};
    case FileDialogKind::AdditivePresetOpen: return {false, false, {".cwa"}, {}};
    case FileDialogKind::DrumKitOpen: return {false, false, {".cwkit"}, {}};
    case FileDialogKind::DrumKitExport:
    case FileDialogKind::DrumKitSave: return {true, false, {".cwkit"}, ".cwkit"};
    case FileDialogKind::AdditivePresetSave: return {true, false, {".cwa"}, ".cwa"};
    case FileDialogKind::CustomScaleOpen: return {false, false, {".cws"}, {}};
    case FileDialogKind::LinkSnapOpen:
    case FileDialogKind::KeyboardLayoutOpen: return {false,false,{".json"},{}};
    case FileDialogKind::LinkSnapSave:
    case FileDialogKind::KeyboardLayoutSave: return {true,false,{".json"},".json"};
    case FileDialogKind::ExtensionPresetOpen: return {false,false,{".json"},{}};
    case FileDialogKind::ExtensionPresetSave: return {true,false,{".json"},".json"};
    case FileDialogKind::CustomScaleSave: return {true, false, {".cws"}, ".cws"};
    case FileDialogKind::ScaleAppearanceOpen: return {false, false, {".json"}, {}};
    case FileDialogKind::ScaleAppearanceSave: return {true, false, {".json"}, ".json"};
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
    case FileDialogKind::ExportMidi2: return {true, false, {".midi2"}, ".midi2"};
    case FileDialogKind::ExportMidi: return {true, false, {".mid", ".midi"}, ".mid"};
    case FileDialogKind::OpenScoreMidi: return {false, false, {".mid", ".midi", ".midi2"}, {}};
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
    case FileDialogKind::SoundFontFile: return "Choose SF2/SF3 file";
    case FileDialogKind::PluginFile: return "Choose plugin";
    case FileDialogKind::InstrumentFile: return "Replace instrument...";
    case FileDialogKind::LanguagePack: return "Import language pack...";
    case FileDialogKind::ThemePack: return "Import theme pack...";
    case FileDialogKind::WorkspaceExtension: return "Add extension package...";
    case FileDialogKind::ScaleFile: return "Import tuning file...";
    case FileDialogKind::KeyboardMappingFile: return "Import Scala .kbm";
    case FileDialogKind::ScaleExport: return "Export Scala .scl";
    case FileDialogKind::KeyboardMappingExport: return "Export Scala .kbm";
    case FileDialogKind::AdditivePresetOpen: return "Import additive preset";
    case FileDialogKind::DrumKitOpen: return "Load drum kit";
    case FileDialogKind::DrumKitSave: return "Save drum kit";
    case FileDialogKind::DrumKitExport: return "Export drum kit";
    case FileDialogKind::AdditivePresetSave: return "Export additive preset";
    case FileDialogKind::CustomScaleOpen: return "Load custom scale...";
    case FileDialogKind::LinkSnapOpen: return "Import snap preset...";
    case FileDialogKind::LinkSnapSave: return "Export snap preset...";
    case FileDialogKind::KeyboardLayoutOpen: return "Load keyboard layout...";
    case FileDialogKind::KeyboardLayoutSave: return "Save keyboard layout...";
    case FileDialogKind::ExtensionPresetOpen: return "Import";
    case FileDialogKind::ExtensionPresetSave: return "Save preset as...";
    case FileDialogKind::CustomScaleSave: return "Save custom scale...";
    case FileDialogKind::ScaleAppearanceOpen: return "Import appearance preset...";
    case FileDialogKind::ScaleAppearanceSave: return "Export appearance preset...";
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
    case FileDialogKind::ExportMidi2:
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
    if(!pluginFileKind(entry.path()).empty())return Icon::Plugin;
    if(entry.is_directory())return Icon::Folder;
    if(ext == ".sf2" || ext == ".sf3")return Icon::SoundFont;
    if(ext == ".cwv")return Icon::Note;
    if(ext == ".scl" || ext == ".kbm" || ext == ".cws")return Icon::Tuning;
    if(ext == ".mid" || ext == ".midi" || ext == ".midi2")return Icon::Midi;
    return ext == ".wav" || ext == ".flac" || ext == ".ogg" || ext == ".mp3" || ext == ".m4a" || ext == ".wv" || ext == ".aif" || ext == ".aiff" ? Icon::AudioFile : Icon::File;
}
} // namespace
static std::filesystem::path directoryHistory(const std::filesystem::path &user, FileDialogKind kind) {
    switch (kind) {
    case FileDialogKind::ProjectOpen: return user / "last-project-open-directory";
    case FileDialogKind::OpenScoreMidi: return user / "last-midi-open-directory";
    case FileDialogKind::LinkSnapOpen:
    case FileDialogKind::LinkSnapSave: return user / "file-dialog-history" / "link-snap";
    case FileDialogKind::KeyboardLayoutSave:
    case FileDialogKind::KeyboardLayoutOpen: return user / "file-dialog-history" / "roll-keyboard";
    case FileDialogKind::SoundFontFile: return user / "file-dialog-history" / "sf2-file";
    case FileDialogKind::AudioFile: return user / "file-dialog-history" / "audio-file";
    case FileDialogKind::PluginFile: return user / "file-dialog-history" / "plugin-file";
    case FileDialogKind::InstrumentFile: return user / "file-dialog-history" / "instrument-file";
    case FileDialogKind::LanguagePack: return user / "file-dialog-history" / "language-pack";
    case FileDialogKind::ThemePack: return user / "file-dialog-history" / "theme-pack";
    case FileDialogKind::ScaleFile: return user / "file-dialog-history" / "scale-file";
    case FileDialogKind::KeyboardMappingFile: return user / "file-dialog-history" / "keyboard-mapping-file";
    case FileDialogKind::ScaleExport: return user / "file-dialog-history" / "scale-export";
    case FileDialogKind::KeyboardMappingExport: return user / "file-dialog-history" / "keyboard-mapping-export";
    case FileDialogKind::AdditivePresetOpen: return user / "file-dialog-history" / "additive-preset-open";
    case FileDialogKind::DrumKitOpen: return user / "file-dialog-history" / "drum-kit-open";
    case FileDialogKind::DrumKitExport:
    case FileDialogKind::DrumKitSave: return user / "file-dialog-history" / "drum-kit-save";
    case FileDialogKind::AdditivePresetSave: return user / "file-dialog-history" / "additive-preset-save";
    case FileDialogKind::CustomScaleOpen: return user / "file-dialog-history" / "custom-scale-open";
    case FileDialogKind::CustomScaleSave: return user / "file-dialog-history" / "custom-scale-save";
    case FileDialogKind::ScaleAppearanceOpen:
    case FileDialogKind::ScaleAppearanceSave: return user / "file-dialog-history" / "scale-appearance";
    case FileDialogKind::ExtensionPresetOpen:
    case FileDialogKind::ExtensionPresetSave: return user / "file-dialog-history" / "extension-preset";
    case FileDialogKind::ProjectSave: return user / "file-dialog-history" / "project-save";
    case FileDialogKind::ExportFile: return user / "file-dialog-history" / "export-file";
    case FileDialogKind::SpectralWav: return user / "file-dialog-history" / "spectral-wav";
    case FileDialogKind::SysExSave: return user / "file-dialog-history" / "sys-ex-save";
    case FileDialogKind::Folder: return user / "file-dialog-history" / "folder";
    case FileDialogKind::InstrumentKeyLabelsOpen: return user / "file-dialog-history" / "instrument-key-labels-open";
    case FileDialogKind::InstrumentKeyLabelsSave: return user / "file-dialog-history" / "instrument-key-labels-save";
    case FileDialogKind::PresetOpen: return user / "file-dialog-history" / "preset-open";
    case FileDialogKind::PresetSave: return user / "file-dialog-history" / "preset-save";
    case FileDialogKind::ExportWav: return user / "file-dialog-history" / "export-wav";
    case FileDialogKind::ExportFlac: return user / "file-dialog-history" / "export-flac";
    case FileDialogKind::ExportOgg: return user / "file-dialog-history" / "export-ogg";
    case FileDialogKind::ExportMp3: return user / "file-dialog-history" / "export-mp3";
    case FileDialogKind::ExportM4a: return user / "file-dialog-history" / "export-m4a";
    case FileDialogKind::ExportMidi2:
    case FileDialogKind::ExportMidi: return user / "file-dialog-history" / "export-midi";
    case FileDialogKind::WorkspaceExtension: return user / "file-dialog-history" / "workspace-extension";
    case FileDialogKind::AudioClip: return user / "file-dialog-history" / "audio-clip";
    case FileDialogKind::OpenScoreBackdrop: return user / "file-dialog-history" / "open-score-backdrop";
    case FileDialogKind::ExportScoreVideo: return user / "file-dialog-history" / "export-score-video";
    }
    return {};
}

static std::filesystem::path readDirectoryHistory(const std::filesystem::path &history) {
    std::ifstream in(history, std::ios::binary);
    const std::string saved{std::istreambuf_iterator<char>(in), {}};
    try { return existingDialogDirectory(pathFromUtf8(saved)); }
    catch (const std::filesystem::filesystem_error &) { return {}; }
}

static std::filesystem::path homeDirectory(const std::filesystem::path &fallback) {
    const auto home = SDL_GetUserFolder(SDL_FOLDER_HOME);
    return home && *home ? pathFromUtf8(home) : fallback;
}

static void rememberDirectory(const std::filesystem::path &history, FileDialogKind kind,
                              const std::filesystem::path &selection) {
    const auto dir = kind == FileDialogKind::Folder ? selection : selection.parent_path();
    if (history.empty() || dir.empty()) return;
    std::error_code error;
    const auto absolute = std::filesystem::absolute(dir, error);
    if (error) return;
    std::filesystem::create_directories(history.parent_path(), error);
    if (error) return;
    std::ofstream out(history, std::ios::binary | std::ios::trunc);
    if (out) out << pathToUtf8(absolute);
}

void AppShell::requestFile(FileDialogKind kind, std::function<void(const std::filesystem::path &)> done,
                           std::filesystem::path shortcutDirectory, std::optional<FileDialogSpec> spec) {
    fileOverwrite_.reset();
    fileRequest_.reset();
    try {
        const auto history = directoryHistory(user_, kind);
        if(auto selection = fileChooser_ ? fileChooser_(kind) : std::nullopt) {
            if(!selection->empty()) {
                rememberDirectory(history, kind, *selection);
                done(*selection);
            }
            return;
        }
        const auto home = homeDirectory(base_);
        fileDirectory_ = readDirectoryHistory(history);
        // A previous choice wins. On first use, respect explicit file locations.
        if(fileDirectory_.empty()) {
            auto configured=[&](StorageLocation slot) {
                if(!storagePaths_[std::size_t(slot)].empty())
                    fileDirectory_=existingDialogDirectory(storageDirectory(slot));
            };
            switch(kind) {
            case FileDialogKind::SoundFontFile:
            case FileDialogKind::AudioFile:
            case FileDialogKind::AudioClip:
            case FileDialogKind::InstrumentFile:
                configured(StorageLocation::Samples);break;
            case FileDialogKind::ProjectSave:
                configured(StorageLocation::Projects);break;
            case FileDialogKind::ExportWav:
            case FileDialogKind::ExportFlac:
            case FileDialogKind::ExportOgg:
            case FileDialogKind::ExportMp3:
            case FileDialogKind::ExportM4a:
            case FileDialogKind::ExportScoreVideo:
                configured(StorageLocation::Exports);break;
            default:break;
            }
        }
        if (fileDirectory_.empty()) fileDirectory_ = home;
        fileRequest_ = FileRequest{kind, std::move(done), std::move(shortcutDirectory), spec ? std::move(*spec) : fileDialogSpec(kind)};
        fileName_.clear();
        if(kind == FileDialogKind::ProjectSave && !projectPath_.empty())fileName_ = pathToUtf8(pathFromUtf8(projectPath_).filename());
        if(kind == FileDialogKind::ScaleAppearanceSave)fileName_ = "scale-appearance.json";
        if(kind == FileDialogKind::LinkSnapSave)fileName_ = "pitch-link-snap.json";
        if(kind == FileDialogKind::KeyboardLayoutSave)fileName_ = "keyboard-layout.json";
        fileSelection_ = -1;
        fileScroll_ = 0;
        refreshFileDialog();
        if (!fileError_.empty() && fileDirectory_ != home) {
            fileDirectory_ = home;
            refreshFileDialog();
        }
        fileAddress_ = pathToUtf8(fileDirectory_);
    } catch(const std::exception &e) {
        fileRequest_.reset();
        status_ = e.what();
    }
}
void AppShell::refreshFileDialog() {
    fileEntries_.clear();
    fileError_.clear();
    if(!fileRequest_)return;
    const auto &spec = fileRequest_->spec;
    std::error_code error;
    for(std::filesystem::directory_iterator it(fileDirectory_, error), end;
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
    const bool previewMidi=guide_.lesson=="score-source-midi" && fileRequest_->kind==FileDialogKind::OpenScoreMidi;
    const bool practiceScale=guide_.markerLesson==MarkerLesson::Scala && fileRequest_->kind==FileDialogKind::ScaleFile;
    const bool practice=guide_.open && !guide_.observed && (previewMidi || practiceScale ||
        (guide_.lesson=="spectrum" && fileRequest_->kind==FileDialogKind::AudioFile) ||
        ((guide_.lesson=="rack-file" || guide_.lesson=="import-wave") && fileRequest_->kind==FileDialogKind::AudioClip));
    const auto practicePath=!practice?std::filesystem::path{}:previewMidi?base_/"example"/examples::practiceMidi:
        practiceScale?base_/"example"/"Practice.scl":
        base_/examples::practiceWave;
    const auto practiceFolder=practicePath.parent_path();
    auto complete = [&](const std::filesystem::path &path) {
        const auto kind = fileRequest_->kind;
        const auto history = directoryHistory(user_, kind);
        auto done = std::move(fileRequest_->done);
        fileRequest_.reset();fileOverwrite_.reset();fileName_.clear();
        try {
            if(!practice || path!=practicePath)rememberDirectory(history,kind,path);
            done(path);
        }catch(const std::exception &e){status_=e.what();}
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
    const auto &spec = fileRequest_->spec;
    const bool saveCopy=guide_.open && guide_.lesson=="save-copy" && fileRequest_->kind==FileDialogKind::ProjectSave;
    const bool video=guide_.open && guide_.lesson=="score-export" && fileRequest_->kind==FileDialogKind::ExportScoreVideo;
    const bool exporting=video || (guide_.open && guide_.lesson.starts_with("export-") &&
                         (fileRequest_->kind==FileDialogKind::ExportWav || fileRequest_->kind==FileDialogKind::ExportMidi ||
                          fileRequest_->kind==FileDialogKind::ExportMidi2));
    const bool guideSave=saveCopy || exporting;
    const bool rename=guideSave && (fileName_.empty() || (!fileError_.empty() && exporting) ||
                      (saveCopy && fileName_==pathToUtf8(pathFromUtf8(projectPath_).filename())));
    bool open = true;
    std::optional<std::filesystem::path> chosen;
    auto navigate = [&](const std::filesystem::path &folder) {
        fileDirectory_ = folder;
        fileAddress_ = pathToUtf8(fileDirectory_);
        if (!spec.save) fileName_.clear();
        fileSelection_ = -1;
        fileScroll_ = 0;
        refreshFileDialog();
    };
    if(g().beginModal("file-dialog", L(dialogTitle(fileRequest_->kind)), std::min(680.f, g().width() - 40), std::min(480.f, g().height() - 40), &open)) {
        const auto &t = g().theme();
        Rect c = g().windowContent().shrink(10);
        const auto cue=[&](Rect box){
            guide_.cue=box;
            guidePopupArrow(g(),box);
        };
        if(guideSave){
            guide_.embedded=true;
            guide_.cue={};
            const auto bar=c.takeTop(42);
            g().panel(bar,t.panelInset,t.border);
            g().textWrapped(bar.shrink(9,5),L(exporting && rename?
                "Pick a folder and type an unused name, for example MyFirstSong. The file extension is added automatically.":rename?
                "Choose a folder and type a new file name, such as Practice.cwv. This keeps the original intact.":
                "Check the folder and file name. Click Save. If the name is taken, go back and use a different one."),t.accent,t.smallFont);
            c=c.cutTop(48);
        } else if(practice){
            guide_.embedded=true;
            guide_.cue={};
            const bool here=fileDirectory_==practiceFolder;
            const auto bar=c.takeTop(42);
            const auto shortcut=bar.takeRight(133).shrink(2,7);
            g().panel(bar,t.panelInset,t.border);
            const auto help=!fileName_.empty()?(previewMidi?"Click Open to preview the MIDI. This does not import notes into the project.":
                    "Click Open to import the selected file. Cancel leaves your project unchanged."):
                previewMidi?(here?"Click False-Testament.mid in the list.":"Click Practice MIDI or choose a MIDI or MIDI 2.0 file."):
                practiceScale?(here?"Click Practice.scl in the list.":"Click Practice scale for the included Scala file, or choose your own."):
                here?"Click Guitar_Db_Minor_74BPM.wav in the list.":"Click Practice WAV for the bundled sample, or choose your own file.";
            g().textWrapped(bar.cutLeft(9).cutRight(168).shrink(0,5),L(help),t.accent,t.smallFont);
            if(g().button(L(practiceScale?"Practice scale":previewMidi?"Practice MIDI":"Practice WAV"),shortcut))navigate(practiceFolder);
            if(!here && fileName_.empty())cue(shortcut);
            c=c.cutTop(48);
        }
        gui::Row top({c.x, c.y, c.w, 24}, 4);
        if(g().iconButton("up", Icon::Up, top.next(24), false, L("Parent folder")) && fileDirectory_.has_parent_path())
            navigate(fileDirectory_.parent_path());
        if(g().iconButton("home", Icon::Home, top.next(24), false, L("Home folder"))) {
            navigate(homeDirectory(base_));
        }
        if(g().iconButton("resources", Icon::SoundFont, top.next(24), false, L("Bundled resources")))navigate(base_ / "resources");
        if (!fileRequest_->shortcutDirectory.empty() &&
            g().iconButton("dialog-location-shortcut", Icon::FolderOpen, top.next(24), false,
                           pathToUtf8(fileRequest_->shortcutDirectory))) {
            const auto &shortcut = fileRequest_->shortcutDirectory;
            std::error_code error;
            if (fileRequest_->kind == FileDialogKind::PresetOpen || fileRequest_->kind == FileDialogKind::PresetSave)
                std::filesystem::create_directories(shortcut, error);
            // Keep the current folder and filename usable if the configured
            // preset drive is missing or read-only.
            if (error) fileError_ = error.message();
            else navigate(shortcut);
        }
#ifdef _WIN32
        const auto currentDrive = pathToUtf8(fileDirectory_.root_name());
        const auto driveLabel = currentDrive.size() == 2 && currentDrive.back() == ':' ? currentDrive : L("Drives");
        if (g().beginCombo("file-dialog-drive", top.next(65), driveLabel, 90, true, L("Drives"))) {
            const DWORD drives = GetLogicalDrives();
            for (unsigned i = 0; i < 26; ++i) {
                if (!(drives & (DWORD{1} << i))) continue;
                const std::string drive{char('A' + i), ':'};
                if (g().selectable(drive, g().menuRow(22), drive == currentDrive)) {
                    auto root = existingDialogDirectory(pathFromUtf8(drive + "/"));
                    if (root.empty()) fileError_ = L("Folder not found");
                    else navigate(root);
                    g().closePopup();
                }
            }
            g().endPopup();
        }
#endif
        if(g().textField("path", top.rest(), fileAddress_, {}, true, true) &&
            fileAddress_ != pathToUtf8(fileDirectory_)) {
            std::error_code error;
            std::string_view address = fileAddress_;
            if(address.size() >= 2 && address.front() == '"' && address.back() == '"')
                address = address.substr(1, address.size() - 2);
            auto target = pathFromUtf8(address);
            if(target.is_relative())target = fileDirectory_ / target;
            if(!address.empty() && std::filesystem::is_directory(target, error))navigate(target.lexically_normal());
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
            if(practice && fileName_.empty() && entry.path()==practicePath)
                cue(row.takeLeft(std::min(row.w,200.f)).intersect(visible));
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
        const Rect nameField{c.x + 74, fy, c.w - 74, 24};
        const auto rejectedName=exporting && !fileError_.empty()?fileName_:std::string{};
        const bool enter = g().textField("name", nameField, fileName_, spec.folder ? L("Current folder") : "", true, true);
        if(!rejectedName.empty() && fileName_!=rejectedName)fileError_.clear();
        if(rename && !fileOverwrite_)cue(nameField);
        if(!fileError_.empty())g().label({c.x, fy + 30, c.w - 200, 24}, fileError_, t.red, t.smallFont);
        else if(!spec.extensions.empty()) {
            std::string filter;
            for(const auto &ext : spec.extensions)filter += (filter.empty() ? "*" : "  *") + ext;
            g().label({c.x, fy + 30, c.w - 200, 24}, filter, t.textDim, t.smallFont);
        }
        gui::Row buttons({c.x, fy + 30, c.w, 24}, 6);
        if(g().button(L("Cancel"), buttons.fromRight(86)))open = false;
        const auto confirm=buttons.fromRight(110);
        const bool ok = g().button(L(spec.save ? "Save" : spec.folder ? "Choose folder" : "Open"), confirm, gui::ButtonStyle::Accent);
        if((practice && !fileName_.empty()) || (guideSave && !rename && !fileOverwrite_))cue(confirm);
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
        } else if (fileRequest_->kind >= FileDialogKind::ExportWav && fileRequest_->kind <= FileDialogKind::ExportMidi2 &&
                   std::filesystem::exists(*chosen, error)) {
            fileError_ = L("Output exists; choose a new filename");
        } else if(spec.save && std::filesystem::exists(*chosen, error)) {
            fileOverwrite_ = *chosen;
        } else if(error)fileError_ = error.message();
        else complete(*chosen);
    } else if(!open)fileRequest_.reset();
}
} // namespace cw
