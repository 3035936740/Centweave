// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/FileDialogs.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "platform/windows/WindowOwner.h"
#include "platform/windows/ModalWindows.h"

#include <commdlg.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <memory>
#include <stdexcept>
#include <algorithm>
namespace cw {
void openFolder(const std::filesystem::path &folder) {
    if (!std::filesystem::is_directory(folder))
        throw std::runtime_error("Recording folder is unavailable");
    const auto absolute=std::filesystem::absolute(folder);
    auto result=ShellExecuteW(nullptr,L"open",absolute.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result)<=32)
        throw std::runtime_error("Cannot open recording folder");
}

static std::filesystem::path chooseAudioFile() {
    wchar_t filename[32768]{};
    OPENFILENAMEW d{};
    d.lStructSize = sizeof(d);
    d.hwndOwner = applicationWindowOwner();
    d.lpstrFile = filename;
    d.nMaxFile = 32768;
    d.lpstrFilter = L"WAV / SF2\0*.wav;*.sf2\0WAV\0*.wav\0SoundFont\0*.sf2\0\0";
    d.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    return GetOpenFileNameW(&d) ? std::filesystem::path(filename) : std::filesystem::path{};
}
static std::filesystem::path scaleFileDialog(const wchar_t *filter) {
    wchar_t filename[32768]{};
    OPENFILENAMEW d{};
    d.lStructSize=sizeof(d); d.hwndOwner=applicationWindowOwner(); d.lpstrFile=filename; d.nMaxFile=32768;
    d.lpstrFilter=filter;
    d.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_EXPLORER;
    return GetOpenFileNameW(&d) ? std::filesystem::path(filename) : std::filesystem::path{};
}
static std::filesystem::path chooseScaleFile() { return scaleFileDialog(L"Scala scale (.scl)\0*.scl\0\0"); }
static std::filesystem::path chooseKeyboardMappingFile() { return scaleFileDialog(L"Scala keyboard mapping (.kbm)\0*.kbm\0\0"); }
static std::filesystem::path fileDialog(bool save, const wchar_t *filter, const wchar_t *ext) {
    wchar_t name[32768]{}; OPENFILENAMEW d{};d.lStructSize=sizeof(d);d.hwndOwner=applicationWindowOwner();d.lpstrFile=name;d.nMaxFile=32768;
    d.lpstrFilter=filter;d.lpstrDefExt=ext;
    d.Flags=OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_EXPLORER|(save?OFN_OVERWRITEPROMPT:OFN_FILEMUSTEXIST);
    return (save?GetSaveFileNameW(&d):GetOpenFileNameW(&d))?std::filesystem::path(name):std::filesystem::path{};
}
static std::filesystem::path chooseScaleExportFile(bool keyboardMapping) {
    auto path=fileDialog(true,keyboardMapping?L"Scala mapping (.kbm)\0*.kbm\0\0":L"Scala scale (.scl)\0*.scl\0\0",keyboardMapping?L"kbm":L"scl");
    auto ext=keyboardMapping?L".kbm":L".scl";
    auto upper=keyboardMapping?L".KBM":L".SCL";
    if(!path.empty() && path.extension()!=ext && path.extension()!=upper) path+=ext;
    return path;
}
static std::filesystem::path choosePluginFile(){return fileDialog(false,L"Audio plugins\0*.clap;*.vst3\0CLAP\0*.clap\0VST3\0*.vst3\0\0",nullptr);}
static std::filesystem::path chooseSpectralWavFile() { auto path=fileDialog(true,L"WAV audio\0*.wav\0\0",L"wav");if(!path.empty() && path.extension()!=L".wav" && path.extension()!=L".WAV")path+=L".wav";return path; }
static std::filesystem::path chooseExportFile() {
    wchar_t name[32768]{}; OPENFILENAMEW d{};d.lStructSize=sizeof(d);d.hwndOwner=applicationWindowOwner();d.lpstrFile=name;d.nMaxFile=32768;
    d.lpstrFilter=L"WAV audio\0*.wav\0OGG Vorbis\0*.ogg\0MP3 audio\0*.mp3\0MIDI notes\0*.mid\0\0";
    d.Flags=OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_EXPLORER|OFN_OVERWRITEPROMPT;
    if(!GetSaveFileNameW(&d))return {};
    std::filesystem::path path(name);
    const wchar_t *extensions[]={L".wav",L".ogg",L".mp3",L".mid"};
    if(path.extension().empty())path+=extensions[std::clamp(int(d.nFilterIndex)-1,0,3)];
    return path;
}
struct ReleaseShellItem {
    void operator()(IUnknown *value) const noexcept { value->Release(); }
};

static std::filesystem::path chooseShellItem(FileDialogKind kind) {
    const bool folder = kind == FileDialogKind::Folder;
    const bool save = kind == FileDialogKind::ProjectSave;
    const auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    struct Apartment {
        bool initialized;
        ~Apartment() { if (initialized) CoUninitialize(); }
    } apartment{SUCCEEDED(hr)};
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
        throw std::runtime_error("Cannot initialize Windows file dialog");

    IFileDialog *rawDialog = nullptr;
    const auto &dialogClass = save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    if (FAILED(CoCreateInstance(dialogClass, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rawDialog))))
        throw std::runtime_error("Cannot open Windows file dialog");
    std::unique_ptr<IFileDialog, ReleaseShellItem> dialog(rawDialog);
    if (!folder) {
        // Opening and saving projects share their history, isolated from asset pickers.
        constexpr GUID projectDialogId{0x0d4cab42, 0xb88d, 0x4532, {0x89, 0x38, 0x80, 0x56, 0xa8, 0x35, 0xaa, 0x19}};
        const COMDLG_FILTERSPEC type{L"Centweave project", L"*.cwv"};
        if (FAILED(dialog->SetClientGuid(projectDialogId)) ||
            FAILED(dialog->SetFileTypes(1, &type)) ||
            FAILED(dialog->SetDefaultExtension(L"cwv")))
            throw std::runtime_error("Cannot configure Windows project dialog");

        IShellItem *documents = nullptr;
        if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&documents)))) {
            std::unique_ptr<IShellItem, ReleaseShellItem> defaultDirectory(documents);
            dialog->SetDefaultFolder(defaultDirectory.get());
        }
    }

    FILEOPENDIALOGOPTIONS options{};
    if (FAILED(dialog->GetOptions(&options)))
        throw std::runtime_error("Cannot read Windows file dialog options");
    const auto purpose = folder ? FOS_PICKFOLDERS : save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST;
    if (FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR | purpose)))
        throw std::runtime_error("Cannot configure Windows file dialog options");
    if (FAILED(dialog->Show(applicationWindowOwner())))
        return {};

    IShellItem *rawItem = nullptr;
    if (FAILED(dialog->GetResult(&rawItem)))
        return {};
    std::unique_ptr<IShellItem, ReleaseShellItem> item(rawItem);
    PWSTR rawName = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawName)))
        return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> name(rawName, CoTaskMemFree);
    return std::filesystem::path(name.get());
}
std::optional<std::filesystem::path> nativeFileDialog(FileDialogKind kind) {
    ModalPluginWindows modal;
    switch(kind) {
    case FileDialogKind::AudioFile: return chooseAudioFile();
    case FileDialogKind::PluginFile: return choosePluginFile();
    case FileDialogKind::RasterSfx: return scaleFileDialog(L"RasterTone SFX\0*.json;*.jsonl\0\0");
    case FileDialogKind::RasterToneBank: return scaleFileDialog(L"RasterTone tone bank\0*.vstpreset;*.xml;*.bin;*.json\0\0");
    case FileDialogKind::ScaleFile: return chooseScaleFile();
    case FileDialogKind::KeyboardMappingFile: return chooseKeyboardMappingFile();
    case FileDialogKind::ScaleExport: return chooseScaleExportFile(false);
    case FileDialogKind::KeyboardMappingExport: return chooseScaleExportFile(true);
    case FileDialogKind::AdditivePresetOpen: return fileDialog(false,L"Centweave additive preset (.cwa)\0*.cwa\0\0",L"cwa");
    case FileDialogKind::AdditivePresetSave: return fileDialog(true,L"Centweave additive preset (.cwa)\0*.cwa\0\0",L"cwa");
    case FileDialogKind::ProjectOpen: return chooseShellItem(kind);
    case FileDialogKind::ProjectSave: return chooseShellItem(kind);
    case FileDialogKind::ExportFile: return chooseExportFile();
    case FileDialogKind::SpectralWav: return chooseSpectralWavFile();
    case FileDialogKind::SysExSave: return fileDialog(true,L"MIDI SysEx (.syx)\0*.syx\0\0",L"syx");
    case FileDialogKind::Folder: return chooseShellItem(kind);
    }
    return std::filesystem::path{};
}
} // namespace cw
